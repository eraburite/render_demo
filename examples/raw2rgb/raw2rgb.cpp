// raw2rgb: offline RAW12 -> unpacked RAW16 -> RGB float image.  Both compute
// stages share one asset and one (single-buffered) descriptor layout, and run in
// a single submission (CmdOpGroup) with an explicit compute -> compute barrier
// between them: back-to-back dispatches are ordered for execution, but the SSBO
// writes of the unpack stage only become visible to the demosaic stage after a
// memory dependency.
//
// The GPU output is compared against a CPU reference of the exact same MIPI
// unpack + BGGR 3x3 demosaic, so this is a test and not just a file dump: a
// wrong word order, a swapped Bayer phase, a broken row stride or an off-by-one
// read all show up as a non-zero error in the log.
//
// Command line:
//   --width <n> --height <n>   image size, both even (default 64 x 64)
//   --input <file>             packed RAW12 input; synthetic pattern when omitted
//   --out <dir>                output directory (default <system temp>/render_demo/raw2rgb)
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Camera.h"
#include "GLFWwindow.h"
#include "ImageDump.h"

#include "AttachmentDetailConfig.h"
#include "CmdOpComputeBarrier.h"
#include "CmdOpComputeDispatch.h"
#include "CmdOpGroup.h"
#include "CmdSyncDevice.h"
#include "ComputePipeline.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"

#include "Raw2RgbLayoutConfig.h"

#include "shader/raw2rgb_v2_comp.hpp"
#include "shader/rawunpack_comp.hpp"
#include "CommandLine.h"
#include "ExampleHarness.h"
#include "FrameRunner.h"
#include "VerifyContext.h"

namespace {

constexpr uint32_t LOCAL_SIZE = 256;
// Workgroup sizes and dispatch counts are derived from these, so the buffers,
// the CPU reference and the shaders always agree on the same extent.
struct ImageSize {
    uint32_t width = 64;
    uint32_t height = 64;

    uint32_t pixelCount() const { return width * height; }
    uint32_t wordCount() const { return pixelCount() / 2u; }        // two 12/16-bit samples per word
    uint32_t raw12Bytes() const { return pixelCount() * 3u / 2u; }  // 12 bits per sample
    uint32_t rgbFloatCount() const { return pixelCount() * 3u; }
    std::string toString() const { return std::to_string(width) + "x" + std::to_string(height); }
};

struct AppOptions {
    ImageSize size{};
    std::string inputPath;
    std::filesystem::path outputDir;
};

// Push constant payload of both compute stages (see `Params` in the shaders).
struct RawParams {
    uint32_t width;
    uint32_t height;
};
static_assert(sizeof(RawParams) == 8, "RawParams must match the push constant block");

uint32_t parseCount(const char *flag, const char *text)
{
    try {
        return static_cast<uint32_t>(std::stoul(text));
    } catch (const std::exception &) {
        throw std::runtime_error(std::string(flag) + " expects a positive integer, got '" + text + "'");
    }
}

// All three artefacts are disposable derivatives of --width/--height and the
// synthetic pattern (or of --input), so they are written outside the source tree:
// a plain run never leaves files behind in the repository.  `--out` still points
// them somewhere else when a run needs to be kept.
std::filesystem::path defaultOutputDir()
{
    std::error_code error;
    const std::filesystem::path temp = std::filesystem::temp_directory_path(error);
    const std::filesystem::path base = error || temp.empty() ? std::filesystem::current_path(error) / "dump" : temp;
    return base / "render_demo" / "raw2rgb";
}

// Smooth per-channel ramps, mosaiced as BGGR.  Smoothness matters: the 3x3
// interpolation is exact on a plane, so the CPU/GPU comparison can use a tight
// tolerance.  A checkerboard would make the two differ legitimately at edges.
std::vector<uint8_t> makeSyntheticRaw12(const ImageSize &size)
{
    std::vector<uint16_t> samples(size.pixelCount());
    for (uint32_t y = 0; y < size.height; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(size.height - 1);
        for (uint32_t x = 0; x < size.width; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(size.width - 1);
            const float r = 0.05f + 0.90f * u;
            const float g = 0.05f + 0.90f * v;
            const float b = 0.05f + 0.90f * (1.0f - 0.5f * (u + v));
            const bool evenX = (x & 1u) == 0u;
            const bool evenY = (y & 1u) == 0u;
            // BGGR: (even,even) and (odd,odd) = G, (odd,even) = B, (even,odd) = R.
            const float value = ((evenX == evenY)) ? g : (evenY ? b : r);
            samples[static_cast<size_t>(y) * size.width + x] =
                static_cast<uint16_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 4095.0f));
        }
    }

    // MIPI RAW12: two 12-bit samples per 3 bytes.  Byte 0/1 are the high 8 bits
    // of the two samples; byte 2 packs their low nibbles (low nibble = first).
    std::vector<uint8_t> raw(static_cast<size_t>(size.raw12Bytes()), 0u);
    for (uint32_t word = 0; word < size.wordCount(); ++word) {
        const uint32_t a = samples[static_cast<size_t>(word) * 2u + 0u];
        const uint32_t b = samples[static_cast<size_t>(word) * 2u + 1u];
        raw[static_cast<size_t>(word) * 3u + 0u] = static_cast<uint8_t>((a >> 4u) & 0xFFu);
        raw[static_cast<size_t>(word) * 3u + 1u] = static_cast<uint8_t>((b >> 4u) & 0xFFu);
        raw[static_cast<size_t>(word) * 3u + 2u] =
            static_cast<uint8_t>((a & 0x0Fu) | ((b & 0x0Fu) << 4u));
    }
    return raw;
}

// The shaders address the packed input as uint32 words (one word per two
// samples), so the compact 3-byte MIPI stream is expanded to one word per pair
// before upload: `a` in bits 0..11, `b` in bits 12..23, top byte zero.
// Byte order follows MIPI RAW12: byte 0/1 are the high bytes, byte 2 holds both
// low nibbles.
std::vector<uint8_t> expandRaw12ToWords(const std::vector<uint8_t> &raw12, uint32_t wordCount)
{
    std::vector<uint8_t> words(static_cast<size_t>(wordCount) * sizeof(uint32_t), 0u);
    for (uint32_t word = 0; word < wordCount; ++word) {
        const size_t byteIndex = static_cast<size_t>(word) * 3u;
        const uint32_t b0 = raw12[byteIndex + 0u];
        const uint32_t b1 = raw12[byteIndex + 1u];
        const uint32_t b2 = raw12[byteIndex + 2u];
        const uint32_t a = (b0 << 4u) | (b2 & 0x0Fu);
        const uint32_t b = (b1 << 4u) | (b2 >> 4u);
        const uint32_t packed = a | (b << 12u);
        words[static_cast<size_t>(word) * 4u + 0u] = static_cast<uint8_t>(packed & 0xFFu);
        words[static_cast<size_t>(word) * 4u + 1u] = static_cast<uint8_t>((packed >> 8u) & 0xFFu);
        words[static_cast<size_t>(word) * 4u + 2u] = static_cast<uint8_t>((packed >> 16u) & 0xFFu);
        words[static_cast<size_t>(word) * 4u + 3u] = 0u;
    }
    return words;
}

std::vector<uint8_t> readFile(const std::string &path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("cannot open input '" + path + "'");
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        throw std::runtime_error("input '" + path + "' is empty");
    }
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char *>(bytes.data()), size)) {
        throw std::runtime_error("failed while reading input '" + path + "'");
    }
    return bytes;
}

// ---- CPU reference: mirrors the two shaders operation for operation --------

std::vector<uint32_t> unpackReference(const std::vector<uint8_t> &raw)
{
    std::vector<uint32_t> words(raw.size() / 4u, 0u);
    std::memcpy(words.data(), raw.data(), words.size() * sizeof(uint32_t));
    std::vector<uint32_t> unpacked(words.size(), 0u);
    for (size_t i = 0; i < words.size(); ++i) {
        const uint32_t word = words[i];
        const uint32_t a = word & 0x00000FFFu;
        const uint32_t b = (word >> 12u) & 0x00000FFFu;
        unpacked[i] = a | (b << 16u);
    }
    return unpacked;
}

std::vector<float> demosaicReference(const std::vector<uint32_t> &unpacked, const ImageSize &size)
{
    const auto sample12 = [&](uint32_t x, uint32_t y) {
        x = std::min(x, size.width - 1u);
        y = std::min(y, size.height - 1u);
        const uint32_t wordIndex = (y * size.width + x) / 2u;
        const uint32_t word = unpacked[wordIndex];
        const uint32_t value = ((x & 1u) == 0u) ? (word & 0x0000FFFFu) : (word >> 16u);
        return static_cast<float>(value) / 4095.0f;
    };

    std::vector<float> rgb(static_cast<size_t>(size.rgbFloatCount()), 0.0f);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const uint32_t xm = x > 0u ? x - 1u : 0u;
            const uint32_t xp = std::min(x + 1u, size.width - 1u);
            const uint32_t ym = y > 0u ? y - 1u : 0u;
            const uint32_t yp = std::min(y + 1u, size.height - 1u);

            const float p11 = sample12(x, y);
            const float p01 = sample12(x, ym);
            const float p21 = sample12(x, yp);
            const float p10 = sample12(xm, y);
            const float p12 = sample12(xp, y);
            const float p00 = sample12(xm, ym);
            const float p02 = sample12(xp, ym);
            const float p20 = sample12(xm, yp);
            const float p22 = sample12(xp, yp);

            const uint32_t selector = (y & 1u) * 2u + (x & 1u);
            float r = 0.0f;
            float g = 0.0f;
            float b = 0.0f;
            if (selector == 0u) { // G1 (top-left green)
                g = p11;
                b = (p10 + p12) * 0.5f;
                r = (p01 + p21) * 0.5f;
            } else if (selector == 1u) { // B
                b = p11;
                g = (p01 + p21 + p10 + p12) * 0.25f;
                r = (p00 + p02 + p20 + p22) * 0.25f;
            } else if (selector == 2u) { // R
                r = p11;
                g = (p01 + p21 + p10 + p12) * 0.25f;
                b = (p00 + p02 + p20 + p22) * 0.25f;
            } else { // G2 (bottom-right green)
                g = p11;
                r = (p10 + p12) * 0.5f;
                b = (p01 + p21) * 0.5f;
            }
            const size_t index = (static_cast<size_t>(y) * size.width + x) * 3u;
            rgb[index + 0u] = r;
            rgb[index + 1u] = g;
            rgb[index + 2u] = b;
        }
    }
    return rgb;
}

struct ChannelDelta {
    float maxAbs = 0.0f;
    double sumSquares = 0.0;
    size_t count = 0;
    size_t worstIndex = 0;

    float rms() const { return count > 0 ? static_cast<float>(std::sqrt(sumSquares / static_cast<double>(count))) : 0.0f; }
};

ChannelDelta compareFloats(const std::vector<float> &gpu, const std::vector<float> &reference)
{
    ChannelDelta delta;
    const size_t count = std::min(gpu.size(), reference.size()) / 3u * 3u;
    delta.count = count;
    for (size_t i = 0; i < count; ++i) {
        const double diff = static_cast<double>(gpu[i]) - static_cast<double>(reference[i]);
        delta.sumSquares += diff * diff;
        const float absDiff = std::fabs(gpu[i] - reference[i]);
        if (absDiff > delta.maxAbs) {
            delta.maxAbs = absDiff;
            delta.worstIndex = i;
        }
    }
    return delta;
}

uint8_t toByte(float value)
{
    return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

std::string formatFloat(float value)
{
    std::ostringstream out;
    out << std::setprecision(3) << std::scientific << value;
    return out.str();
}

} // namespace

void test(const AppOptions &options, const examples::RunOptions &run)
{
    const ImageSize &size = options.size;
    std::cout << "[raw2rgb] output dir: " << options.outputDir.string() << "\n";

    auto camera = std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f));
    GLFWwindow window(run.width, run.height, camera, run.hidden);
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT);

    // ---- single-buffered compute layout ----------------------------------
    PushConstantDetail push{static_cast<uint32_t>(sizeof(RawParams)), vk::ShaderStageFlagBits::eCompute, 0};
    auto layout = std::make_shared<Raw2RgbLayoutAtlas>(
        std::vector<Raw2RgbComponent>{Raw2RgbComponent::eRawImage, Raw2RgbComponent::eUnpackedImage,
                                      Raw2RgbComponent::eRgbImage},
        MAX_FRAMES_IN_FLIGHT, true, push);
    layout->setSpec(0, GBufferSpec{size.wordCount(), static_cast<uint32_t>(sizeof(uint32_t)), DataTypes::eUnsignedInt});
    layout->setSpec(1, GBufferSpec{size.wordCount(), static_cast<uint32_t>(sizeof(uint32_t)), DataTypes::eUnsignedInt});
    layout->setSpec(2, GBufferSpec{size.rgbFloatCount(), static_cast<uint32_t>(sizeof(float)), DataTypes::eFloat});

    auto asset = mgr->CreateShaderAssetGroup(layout);
    asset->addShaderSpirvCode("rawunpack", std::vector<uint32_t>(shader::RAWUNPACK_COMP_SPV.begin(),
                                                                shader::RAWUNPACK_COMP_SPV.end()));
    asset->addShaderSpirvCode("raw2rgb", std::vector<uint32_t>(shader::RAW2RGB_V2_COMP_SPV.begin(),
                                                              shader::RAW2RGB_V2_COMP_SPV.end()));

    // ---- input ------------------------------------------------------------
    std::vector<uint8_t> raw12;
    const bool synthetic = options.inputPath.empty();
    if (synthetic) {
        raw12 = makeSyntheticRaw12(size);
    } else {
        raw12 = readFile(options.inputPath);
        const size_t expected = size.raw12Bytes();
        if (raw12.size() < expected) {
            throw std::runtime_error("input '" + options.inputPath + "' holds " + std::to_string(raw12.size()) +
                                     " bytes, " + std::to_string(expected) + " are needed for " + size.toString());
        }
        if (raw12.size() > expected) {
            std::cout << "[raw2rgb] input has " << (raw12.size() - expected) << " trailing bytes, ignored\n";
            raw12.resize(expected);
        }
    }

    // Expand the compact RAW12 stream to word pairs once; the shader (and the
    // CPU reference below) then work on the same word buffer that is uploaded.
    const std::vector<uint8_t> rawWords = expandRaw12ToWords(raw12, size.wordCount());

    auto upload = mgr->UploadSequence();
    auto syncOp = std::make_shared<CmdSyncDevice>(asset);
    syncOp->OnUpdateRawData(ResourceId(0, 0), 0u, rawWords);
    upload->submit(syncOp, asset);

    const RawParams params{size.width, size.height};
    asset->UpdateConstantsResource(0, &params, static_cast<uint32_t>(sizeof(params)));

    // ---- two compute pipelines over the same asset -----------------------
    auto unpackPipeline = mgr->CreateComputePipeline(layout, asset, "rawunpack");
    auto rgbPipeline = mgr->CreateComputePipeline(layout, asset, "raw2rgb");

    // One submission for both stages; the barrier in between is what makes the
    // unpacked SSBO visible to the demosaic stage.  Without it the chain relies
    // on submission order alone, which only orders execution.
    auto chain = std::make_shared<CmdOpGroup>();
    chain->add(std::make_shared<CmdOpComputeDispatch>(
        unpackPipeline, DispatchSize::FromInvocationCount(size.wordCount(), LOCAL_SIZE)));
    chain->add(std::make_shared<CmdOpComputeBarrier>());
    chain->add(std::make_shared<CmdOpComputeDispatch>(
        rgbPipeline, DispatchSize::FromInvocationCount(size.pixelCount(), LOCAL_SIZE)));

    auto once = mgr->UploadSequence();
    once->submit(chain, asset);

    // ---- read back results ------------------------------------------------
    const auto rgbBytes = once->ReadBack(asset, ResourceKey::make_key(ResourceId(0, 2), 0),
                                        size.rgbFloatCount() * static_cast<uint32_t>(sizeof(float)));
    const auto unpackedBytes = once->ReadBack(asset, ResourceKey::make_key(ResourceId(0, 1), 0),
                                              size.wordCount() * static_cast<uint32_t>(sizeof(uint32_t)));
    if (rgbBytes.size() < size.rgbFloatCount() * sizeof(float) || unpackedBytes.empty()) {
        throw std::runtime_error("raw2rgb readback returned no data");
    }

    // ---- verify against the CPU reference --------------------------------
    const std::vector<uint32_t> referenceUnpacked = unpackReference(rawWords);
    size_t unpackMismatches = 0;
    {
        const auto *gpuWords = reinterpret_cast<const uint32_t *>(unpackedBytes.data());
        const size_t wordCount = std::min(unpackedBytes.size() / sizeof(uint32_t),
                                          static_cast<size_t>(size.wordCount()));
        for (size_t i = 0; i < wordCount; ++i) {
            if (gpuWords[i] != referenceUnpacked[i]) {
                ++unpackMismatches;
            }
        }
    }

    std::vector<float> gpuRgb(size.rgbFloatCount(), 0.0f);
    std::memcpy(gpuRgb.data(), rgbBytes.data(),
                std::min(rgbBytes.size(), gpuRgb.size() * sizeof(float)));
    const std::vector<float> referenceRgb = demosaicReference(referenceUnpacked, size);
    const ChannelDelta delta = compareFloats(gpuRgb, referenceRgb);

    std::cout << "[raw2rgb] " << size.toString() << " (" << (synthetic ? "synthetic BGGR" : options.inputPath)
              << ")\n"
              << "[raw2rgb] unpack: " << unpackMismatches << " / " << size.wordCount() << " words differ\n"
              << "[raw2rgb] demosaic: max |gpu-cpu| = " << formatFloat(delta.maxAbs)
              << ", rms = " << formatFloat(delta.rms()) << " over " << delta.count << " channels\n";

    // A driver is allowed to contract a*b+c into an FMA, so bit-identical output
    // is not guaranteed; anything beyond 2e-5 already means the values are being
    // combined differently.  Past 1e-3 it is an algorithmic mismatch, not
    // rounding, and the example fails instead of writing a plausible-looking file.
    constexpr float kRoundingTolerance = 2e-5f;
    constexpr float kFailureTolerance = 1e-3f;
    auto &verify = examples::CurrentVerify();
    verify.checkEqual("raw16 unpack mismatches", unpackMismatches, size_t{0});
    verify.checkRange("demosaic max |gpu-cpu|", delta.maxAbs, 0.0, kFailureTolerance,
                      "rms=" + formatFloat(delta.rms()) + " over " + std::to_string(delta.count) + " channels");
    if (delta.maxAbs > kRoundingTolerance) {
        std::cout << "[raw2rgb] warning: max error exceeds the rounding tolerance " << kRoundingTolerance
                  << " (still under " << kFailureTolerance << ")\n";
    }

    // ---- write the image out ---------------------------------------------
    std::error_code error;
    std::filesystem::create_directories(options.outputDir, error);
    if (error) {
        throw std::runtime_error("cannot create output directory " + options.outputDir.string() + ": " +
                                 error.message());
    }

    std::vector<uint8_t> rgb8(static_cast<size_t>(size.pixelCount()) * 3u, 0u);
    for (size_t i = 0; i < rgb8.size(); ++i) {
        rgb8[i] = toByte(gpuRgb[i]);
    }
    std::vector<std::string> comments = {
        "render_demo raw2rgb",
        std::string("source: ") + (synthetic ? "synthetic BGGR pattern" : options.inputPath),
        "layout: MIPI RAW12 (3 bytes/2 pixels) -> 12-bit 2-per-word -> 3 x float32",
        "demosaic: BGGR 3x3 neighbourhood interpolation",
        "demosaic max |gpu-cpu|: " + formatFloat(delta.maxAbs),
        "row order: image row 0 first (no vertical flip)",
    };
    const std::string stem = "output_rgb_" + size.toString();
    const std::filesystem::path ppmPath = options.outputDir / (stem + ".ppm");
    WritePpmRgb8(ppmPath, size.width, size.height, rgb8, comments);

    const std::filesystem::path raw16Path = options.outputDir / ("output_unpack_raw16_" + size.toString() + ".raw");
    {
        std::ofstream raw16(raw16Path, std::ios::binary);
        if (!raw16) {
            throw std::runtime_error("cannot write " + raw16Path.string());
        }
        raw16.write(reinterpret_cast<const char *>(unpackedBytes.data()),
                    static_cast<std::streamsize>(unpackedBytes.size()));
    }

    // Keep the synthetic input around so it can be fed back through --input.
    if (synthetic) {
        const std::filesystem::path inputCopy = options.outputDir / ("input_raw12_" + size.toString() + ".raw");
        std::ofstream inputFile(inputCopy, std::ios::binary);
        if (inputFile) {
            inputFile.write(reinterpret_cast<const char *>(raw12.data()),
                            static_cast<std::streamsize>(raw12.size()));
        }
    }

    std::cout << "[raw2rgb] wrote " << ppmPath.string() << "\n[raw2rgb] wrote " << raw16Path.string() << "\n";
    verify.check("PPM output written", std::filesystem::exists(ppmPath) &&
                                           std::filesystem::file_size(ppmPath) > 0);
    verify.check("RAW16 output written", std::filesystem::exists(raw16Path) &&
                                            std::filesystem::file_size(raw16Path) > 0);

    // ---- one empty present pass so the window/surface stays valid --------
    auto presentPass = mgr->CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
        SimpleAttachmentDetail::Mode::eDirect, *mgr->getSwapChain()->getImageFormat(), mgr->DefaultDepthFormat()));
    auto sequence = mgr->DrawFrameSequence();
    if (sequence->prepareFrame()) {
        sequence->beginRecording();
        sequence->recordPass(presentPass, []() {});
        sequence->endRecording();
        sequence->submitFrame();
        (void)sequence->presentFrame();
    }
}

int main(int argc, char **argv)
{
    return examples::RunMain(argc, argv, "raw2rgb", [](examples::CommandLine &cli) {
        AppOptions options;
        options.outputDir = defaultOutputDir();
        cli.onOption("--input-width", [&](const std::string &value) {
            const uint32_t width = examples::ParseU32("--input-width", value, 4);
            if ((width & 1u) != 0) {
                throw std::runtime_error("--input-width must be even");
            }
            options.size.width = width;
        }, "输入 RAW 宽度（偶数且 >=4，默认 64）", "N");
        cli.onOption("--input-height", [&](const std::string &value) {
            const uint32_t height = examples::ParseU32("--input-height", value, 4);
            if ((height & 1u) != 0) {
                throw std::runtime_error("--input-height must be even");
            }
            options.size.height = height;
        }, "输入 RAW 高度（偶数且 >=4，默认 64）", "N");
        cli.onOption("--input", [&](const std::string &value) { options.inputPath = value; },
                     "输入 RAW12 文件（默认合成 BGGR 图案）", "PATH");
        cli.onOption("--out", [&](const std::string &value) { options.outputDir = value; },
                     "输出目录（默认系统临时目录）", "DIR");
        const examples::RunOptions &run = cli.parse();
        test(options, run);
        return 0;
    });
}
