#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Pure-CPU image comparison for golden tests.
//
// Works on the 8-bit RGB (P6 PPM) buffers written by extensions/debug's
// ImageDump.  No Vulkan, no third-party imaging library: enough for per-pixel
// tolerance, ROI comparison and a stable hash for baseline identity checks.
// ---------------------------------------------------------------------------

struct RgbImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgb8; // row-major, 3 bytes per pixel, row 0 = top

    bool valid() const { return width > 0 && height > 0 && rgb8.size() == static_cast<size_t>(width) * height * 3; }
};

struct ImageRegion {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct ImageCompareOptions {
    // A channel difference at or below this value is not counted as a
    // mismatched pixel.  Mean / max / RMS still reflect the raw difference.
    uint8_t channelTolerance = 0;
    bool useRegion = false;
    ImageRegion region{};
};

struct ImageCompareResult {
    bool ok = false; // files loaded, dimensions and region are valid
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t comparedPixels = 0;
    uint64_t mismatchedPixels = 0;
    uint32_t maxAbsDiff = 0;
    double meanAbsDiff = 0.0; // mean of |a-b| over all compared channels, 0..255 scale
    double rmsDiff = 0.0;
    uint64_t hashA = 0;
    uint64_t hashB = 0;
    std::string error;
};

bool LoadPpmRgb8(const std::filesystem::path &path, RgbImage &image, std::string *error = nullptr);
uint64_t HashRgb8(const RgbImage &image);
ImageCompareResult CompareRgbImages(const RgbImage &a, const RgbImage &b,
                                    const ImageCompareOptions &options = {});
ImageCompareResult ComparePpmFiles(const std::filesystem::path &a, const std::filesystem::path &b,
                                   const ImageCompareOptions &options = {});
