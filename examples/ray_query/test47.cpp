// test47 - ray query (VK_KHR_ray_query) in a fragment shader
//
// Migrated from Vulkan-Samples `rayquery`.  The capability under test is the one
// the other ray tracing examples do not touch: no ray tracing pipeline, no
// shader binding table, no traceRayEXT.  The acceleration structure is an
// ordinary descriptor and the shader walks it with rayQueryInitializeEXT /
// rayQueryProceedEXT from inside a normal graphics pipeline -- exactly how an
// application adds ray traced shadows to a rasteriser it already has.
//
// This round replaces the previous compute-only port.  The old version rendered
// a full-screen compute image because the example-side descriptor atlas had no
// acceleration-structure component (DESIGN.md 27.7).  RayTracingComponent now
// provides that component, and AccelerationStructureView makes a top-level
// structure a first-class IDeviceResource, so the reference's hybrid shape is
// reproduced: the floor and two boxes are rasterised by GraphicsPipeline, and
// the fragment shader traces one shadow ray per pixel against the same TLAS.
//
// CLI: --self-test  (pure CPU: geometry, transforms, record layout)
//      --dump [--dump-after N] [--frames N]
//      --verify     (A/B: shadows on vs off, plus the shadowed fraction)
//      --stats

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"
#include "GLFWwindow.h"
#include "Geometry.h"
#include "ImageDump.h"
#include "ImageReadback.h"
#include "RenderCommon.h"
#include "RenderManager.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RayTracingAccelerationStructure.h"
#include "RayTracingCommon.h"
#include "AccelerationStructureView.h"

#include "shader/scene_frag.hpp"
#include "shader/scene_vert.hpp"

namespace {

struct Options {
    bool selfTest = false;
    bool verify = false;
    bool dump = false;
    bool stats = false;
    uint32_t frames = 60;
    uint32_t dumpAfter = 1;
};

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto nextValue = [&](const char *name) {
            if (i + 1 >= argc) {
                throw std::runtime_error(std::string("missing value for ") + name);
            }
            return argv[++i];
        };
        if (arg == "--self-test") {
            options.selfTest = true;
        } else if (arg == "--verify") {
            options.verify = true;
        } else if (arg == "--dump") {
            options.dump = true;
        } else if (arg == "--stats") {
            options.stats = true;
        } else if (arg == "--frames") {
            options.frames = static_cast<uint32_t>(std::stoul(nextValue("--frames")));
        } else if (arg == "--dump-after") {
            options.dumpAfter = static_cast<uint32_t>(std::stoul(nextValue("--dump-after")));
        } else {
            throw std::runtime_error("unknown argument: " + arg);
        }
    }
    return options;
}

// std430 mirror of RayTracingComponentTable::eInstanceRecords: mat4 (64 B) +
// vec4 (16 B), array stride 80.  The vertex shader indexes it with
// gl_InstanceIndex; the fragment shader receives albedo through a varying.
struct RtInstanceRecord {
    alignas(16) glm::mat4 model{1.0f};
    alignas(16) glm::vec4 albedo{1.0f};
};
static_assert(sizeof(RtInstanceRecord) == 80, "instance record must match the std430 stride");

struct ShadowFlags {
    alignas(16) glm::vec4 params; // x = shadow rays enabled
};
static_assert(sizeof(ShadowFlags) == 16, "push constant block must stay 16 B");

struct InstanceSpec {
    glm::vec3 scale;
    glm::vec3 translation;
    glm::vec3 albedo;
};

// Floor plus two blocks.  Small on purpose: the point is the query, and three
// objects give three shading populations to check against each other.  The
// raster draws and the TLAS instances are both derived from this single table.
const std::array<InstanceSpec, 3> kInstances = {{
    {{12.0f, 0.1f, 12.0f}, {0.0f, -0.05f, 0.0f}, {0.70f, 0.70f, 0.72f}},
    {{1.2f, 1.2f, 1.2f}, {-1.2f, 0.60f, 0.2f}, {0.90f, 0.72f, 0.20f}},
    {{1.8f, 1.8f, 1.8f}, {1.4f, 0.90f, -1.6f}, {0.22f, 0.45f, 0.92f}},
}};

constexpr uint32_t kInstanceCount = static_cast<uint32_t>(kInstances.size());

// Must match kLightDirection in scene.frag.  Deliberately oblique: a
// near-vertical light hides every shadow under the block that casts it, which
// would make the A/B check meaningless.
const glm::vec3 kLightDirection = glm::normalize(glm::vec3(0.95f, 0.40f, 0.25f));

glm::mat4 ModelOf(const InstanceSpec &spec)
{
    glm::mat4 model = glm::translate(glm::mat4(1.0f), spec.translation);
    return glm::scale(model, spec.scale);
}

// VkTransformMatrixKHR is a 3x4 row-major matrix; glm is column-major.
vk::TransformMatrixKHR TransformOf(const glm::mat4 &model)
{
    vk::TransformMatrixKHR transform{};
    for (uint32_t row = 0; row < 3; ++row) {
        for (uint32_t column = 0; column < 4; ++column) {
            transform.matrix[row][column] = model[column][row];
        }
    }
    return transform;
}

int runSelfTest()
{
    int failures = 0;
    const auto check = [&failures](bool condition, const char *what) {
        std::cout << "[self-test] " << (condition ? "PASS " : "FAIL ") << what << "\n";
        if (!condition) {
            ++failures;
        }
    };

    // The cube the rasteriser and the acceleration structure share.  Both read
    // the framework's interleaved Vertex; the AS declared vertexStride 56 and
    // position at offset 0, so the triangle corners must be the cube corners.
    const std::vector<Vertex> vertices = CubeVertices(glm::vec3(1.0f));
    const std::vector<uint32_t> indices = CubeIndices();
    check(vertices.size() == 36 && indices.size() == 36, "cube is 36 vertices / 12 triangles");
    check(sizeof(Vertex) == 56, "interleaved vertex stride stays 56 B");
    // A cube face must be planar and outward-facing after CubeVertices' fix;
    // the AS only needs positions, but the raster lighting relies on normals.
    glm::vec3 normalSum(0.0f);
    for (const Vertex &vertex : vertices) {
        normalSum += vertex.normal;
    }
    check(glm::length(normalSum) < 1e-3f, "cube face normals cancel out (all six faces present)");

    // Instance record layout is shared with GLSL std430.
    check(sizeof(RtInstanceRecord) == sizeof(glm::mat4) + sizeof(glm::vec4), "instance record is mat4 + vec4");
    check(sizeof(ShadowFlags) == 16, "shadow flag push constant is one vec4");

    // The light must come from above and slightly to one side, otherwise nothing
    // casts a shadow onto the floor and the shadow query has nothing to find.
    check(kLightDirection.y > 0.2f, "light points down onto the floor");
    check(std::abs(kLightDirection.x) > 0.1f, "light is off-axis, so shadows land beside the blocks");

    // Raster model and TLAS transform must describe the same placement.  Check
    // a corner: model * (0.5,0.5,0.5) must land where the row-major transform
    // puts it, otherwise the ray traced shadow leaves the visible geometry.
    bool transformsAgree = true;
    for (const InstanceSpec &spec : kInstances) {
        const glm::mat4 model = ModelOf(spec);
        const vk::TransformMatrixKHR transform = TransformOf(model);
        const glm::vec3 corner(0.5f, 0.5f, 0.5f);
        const glm::vec3 rounded = glm::vec3(transform.matrix[0][0] * corner.x + transform.matrix[0][1] * corner.y
                                                + transform.matrix[0][2] * corner.z + transform.matrix[0][3],
                                            transform.matrix[1][0] * corner.x + transform.matrix[1][1] * corner.y
                                                + transform.matrix[1][2] * corner.z + transform.matrix[1][3],
                                            transform.matrix[2][0] * corner.x + transform.matrix[2][1] * corner.y
                                                + transform.matrix[2][2] * corner.z + transform.matrix[2][3]);
        const glm::vec3 expected = glm::vec3(model * glm::vec4(corner, 1.0f));
        transformsAgree = transformsAgree && glm::distance(rounded, expected) < 1e-6f;
    }
    check(transformsAgree, "raster model matrices match the TLAS instance transforms");
    check(kInstanceCount == 3, "floor + two blocks");

    std::cout << "[self-test] " << (failures == 0 ? "all checks passed" : "FAILURES") << " (" << failures
              << " failed)\n";
    return failures == 0 ? 0 : 1;
}

void render(const Options &options)
{
    auto camera = std::make_shared<Camera>(glm::vec3(0.0f, 3.0f, 6.6f));
    camera->setFovDegrees(45.0f);
    GLFWwindow window(900, 640, camera);

    DeviceRequirement requirement;
    requirement.rayQuery = true;
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT, requirement);

    const vk::Device device = *mgr->getLogicalDevice();
    const vk::PhysicalDevice physicalDevice = *mgr->getPhysicalDevice();
    const vk::Queue queue = *mgr->getGraphicsQueue();
    const uint32_t queueFamily = *mgr->getQueueFamilyIndices().graphicsFamily;
    const vk::PhysicalDeviceMemoryProperties memProps = mgr->memoryProperties();

    const rt::Capabilities caps = rt::Capabilities::Query(physicalDevice);
    std::cout << "[rt] " << caps.Describe() << "\n";
    if (!caps.canQueryRays()) {
        throw std::runtime_error("ray_query: device does not support the acceleration-structure + ray-query chain");
    }
    rt::Dispatch dispatch;
    dispatch.Load(device);
    if (!dispatch.accelerationStructureReady()) {
        throw std::runtime_error("ray_query: missing entry points: " + dispatch.missing());
    }

    // ---- geometry shared by the rasteriser and the acceleration structure ----
    const std::vector<Vertex> vertices = CubeVertices(glm::vec3(1.0f));
    const std::vector<uint32_t> indices = CubeIndices();
    const vk::BufferUsageFlags asInputUsage = vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR;

    rt::DeviceAddressBuffer asVertices;
    asVertices.Create(device, memProps, dispatch, vertices.size() * sizeof(Vertex), asInputUsage, true);
    asVertices.Upload(vertices.data(), vertices.size() * sizeof(Vertex));

    rt::DeviceAddressBuffer asIndices;
    asIndices.Create(device, memProps, dispatch, indices.size() * sizeof(uint32_t), asInputUsage, true);
    asIndices.Upload(indices.data(), indices.size() * sizeof(uint32_t));

    rt::AccelerationStructureBuilder builder(device, memProps, queue, queueFamily, dispatch);
    rt::TriangleGeometry geometry;
    geometry.vertexBuffer = asVertices;
    geometry.indexBuffer = asIndices;
    geometry.vertexCount = static_cast<uint32_t>(vertices.size());
    geometry.indexCount = static_cast<uint32_t>(indices.size());
    // The framework's Vertex is position-first, so the AS can consume the same
    // bytes the raster VBO uses even though it carries color/UV/normal after it.
    geometry.vertexStride = sizeof(Vertex);
    geometry.hasIndices = true;
    rt::AccelerationStructure bottomLevel = builder.BuildBottomLevel(geometry);

    std::vector<vk::AccelerationStructureInstanceKHR> tlasInstances;
    tlasInstances.reserve(kInstanceCount);
    for (uint32_t i = 0; i < kInstanceCount; ++i) {
        vk::AccelerationStructureInstanceKHR instance{};
        instance.transform = TransformOf(ModelOf(kInstances[i]));
        instance.instanceCustomIndex = i;
        instance.mask = 0xFF;
        instance.instanceShaderBindingTableRecordOffset = 0;
        instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        instance.accelerationStructureReference = bottomLevel.address;
        tlasInstances.push_back(instance);
    }
    rt::AccelerationStructure topLevel = builder.BuildTopLevel(tlasInstances);

    // ---- framework render pass: swapchain color + depth ---------------------
    const vk::Format swapFormat = *mgr->getSwapChain()->getImageFormat();
    auto renderPass = mgr->CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
        SimpleAttachmentDetail::Mode::eDirect, swapFormat, mgr->DefaultDepthFormat(),
        vk::ImageLayout::ePresentSrcKHR, DependencyPreset::eSwapChain));

    // set0 (static, shared): TLAS + instance records.  set1 (per frame): camera.
    // The shared TLAS descriptor is what used to force this example into a
    // compute shader; with AccelerationStructureView it is just another
    // descriptor resource.
    auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
    auto rtSet = DescriptorLayoutAtlas::makeSet<RayTracingComponent, RayTracingComponentTable>(
        0, {RayTracingComponent::eTopLevelAS, RayTracingComponent::eInstanceRecords}, UpdateFrequency::eStatic,
        true);
    rtSet.specs[0] = GBufferSpec{1, 1, DataTypes::eCustom};
    rtSet.specs[1] = GBufferSpec{kInstanceCount, static_cast<uint32_t>(sizeof(RtInstanceRecord)), DataTypes::eCustom};
    auto cameraSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
        1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
    cameraSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};
    layout->setDetails({rtSet, cameraSet});
    layout->setPushConstant(sizeof(ShadowFlags), vk::ShaderStageFlagBits::eFragment);

    // The raster path only needs position + normal; the same VBO bytes feed the
    // AS (position at offset 0, stride 56).  Three instances, 36 indices.
    auto vertexInput = std::make_shared<VertexInputAtlas>(
        0, std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eNormal},
        static_cast<uint32_t>(vertices.size()), static_cast<uint32_t>(indices.size()), DataTypes::eUnsignedInt,
        false, 0, kInstanceCount);

    auto asset = mgr->CreateShaderAssetGroup(vertexInput, layout);
    asset->addShaderSpirvCode("vert", std::vector<uint32_t>(shader::SCENE_VERT_SPV.begin(),
                                                            shader::SCENE_VERT_SPV.end()));
    asset->addShaderSpirvCode("frag", std::vector<uint32_t>(shader::SCENE_FRAG_SPV.begin(),
                                                            shader::SCENE_FRAG_SPV.end()));

    // Shared set0 only ever writes/binds frame 0, so one descriptor is enough.
    auto asView = std::make_shared<rt::AccelerationStructureView>(topLevel.handle);
    asset->addDescriptorResource(ResourceKey::make_key(ResourceId(0, 0), 0), asView);

    auto pipeline = mgr->CreatePipeline(vertexInput, layout, asset, renderPass, 0);
    auto draw = std::make_shared<CmdOpDrawFrame>(pipeline);
    auto frameSync = std::make_shared<CmdSyncDevice>(asset);

    // ---- one-time uploads ---------------------------------------------------
    std::vector<RtInstanceRecord> records(kInstanceCount);
    for (uint32_t i = 0; i < kInstanceCount; ++i) {
        records[i].model = ModelOf(kInstances[i]);
        records[i].albedo = glm::vec4(kInstances[i].albedo, 1.0f);
    }

    {
        auto upload = mgr->UploadSequence();
        auto sync = std::make_shared<CmdSyncDevice>(asset);
        sync->OnUpdateRawData(ResourceTypes::eVertex, vertices);
        sync->OnUpdateRawData(ResourceTypes::eIndex, indices);
        // set0/binding1 is shared: all frames alias the frame-0 resource.
        sync->OnUpdateRawData(ResourceId(0, 1), 0, records);
        upload->submit(sync, asset);
    }

    auto sequence = mgr->DrawFrameSequence();
    uint32_t framesRendered = 0;
    bool dumpDone = false;
    bool verifyDone = false;
    int verifyStage = 0;
    std::vector<uint8_t> litFrame;
    float shadowedFraction = 0.0f;
    // The loop pushes the flag every frame, so the A/B toggle lives here rather
    // than in a one-time constant upload.
    bool shadowsEnabled = true;
    // Pass 1 and 2 of --verify are frames 1 and 2; frame 3 is the first one with
    // the normal (shadowed) state restored, so a combined --verify --dump run
    // must not stop at the baseline frame.
    const uint32_t effectiveDumpAfter = options.verify ? std::max(options.dumpAfter, 3u) : options.dumpAfter;

    while (!window.shouldClose()) {
        window.poolEvents();
        float currentTime = 0.0f;
        window.processInputEvents(currentTime);
        if (!sequence->prepareFrame()) {
            continue;
        }

        const uint32_t frame = sequence->getFrameInFlight();
        const vk::Extent2D extent = *mgr->getSwapChain()->getExtent2D();
        const CameraMatrix cameraMatrix = MakeCameraMatrix(*camera, extent, camera->fovDegrees());
        draw->OnUpdateRawData(ResourceId(1, 0), frame, cameraMatrix);
        ShadowFlags flags{};
        flags.params = glm::vec4(shadowsEnabled ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        draw->OnUpdateRawData(ResourceTypes::ePushConst, frame, flags);

        sequence->beginRecording();
        // Staging copies must stay outside the render pass.
        sequence->record(frameSync);
        sequence->recordPass(renderPass, [&]() { sequence->record(draw); });
        sequence->endRecording();
        sequence->submitFrame();
        ++framesRendered;

        ImageReadback readback(mgr->getLogicalDevice(), memProps, mgr->getMemoryAllocator(), mgr->getGraphicsQueue(),
                               queueFamily);

        if (options.verify && !verifyDone) {
            // The pass leaves the swapchain image in PRESENT_SRC; capture it
            // before present so the presentation engine does not take it away.
            const vk::Image swapImage = mgr->getSwapChain()->getImages()[sequence->getImageIndex()];
            const ImageReadback::Capture capture =
                readback.capture(swapImage, swapFormat, extent, vk::ImageLayout::ePresentSrcKHR);
            const bool bgra = IsBgraFormat(swapFormat);
            const uint32_t channel[3] = {bgra ? 2u : 0u, 1u, bgra ? 0u : 2u};
            const uint32_t width = extent.width;
            const uint32_t height = extent.height;

            if (verifyStage == 0) {
                // Pass 1: shadow rays on.  Keep the frame, then re-run the
                // identical view with the query disabled.  An absolute "dark
                // pixel" count would depend on the surface transfer function
                // (an _SRGB swapchain encodes the 0.18 ambient floor to ~118,
                // not 46), so the A/B difference is the only stable measure.
                litFrame = capture.pixels;
                shadowsEnabled = false;
                verifyStage = 1;
            } else {
                // Pass 2: same geometry, shadow query skipped.  Every pixel that
                // changes is a pixel the shadow ray decided.
                double sum = 0.0;
                double sumChanged = 0.0;
                uint32_t changed = 0;
                uint32_t darker = 0;
                for (uint32_t y = 0; y < height; ++y) {
                    for (uint32_t x = 0; x < width; ++x) {
                        const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
                        int delta = 0;
                        int withShadows = 0;
                        int withoutShadows = 0;
                        for (uint32_t c = 0; c < 3; ++c) {
                            const int a = static_cast<int>(litFrame[offset + channel[c]]);
                            const int b = static_cast<int>(capture.pixels[offset + channel[c]]);
                            delta += std::abs(a - b);
                            withShadows += a;
                            withoutShadows += b;
                        }
                        sum += delta / 3.0;
                        if (delta > 24) {
                            ++changed;
                            sumChanged += delta / 3.0;
                            if (withShadows < withoutShadows) {
                                ++darker;
                            }
                        }
                    }
                }
                const double pixelCount = static_cast<double>(width) * static_cast<double>(height);
                const float meanDifference = static_cast<float>(sum / pixelCount);
                const float changedFraction = static_cast<float>(changed / pixelCount);
                const float darkerFraction =
                    changed == 0 ? 0.0f : static_cast<float>(darker) / static_cast<float>(changed);
                const float meanShadowDepth =
                    changed == 0 ? 0.0f : static_cast<float>(sumChanged / static_cast<double>(changed));
                // The fraction of the frame the query decided is the shadow
                // coverage; report it through the same field --stats prints.
                shadowedFraction = changedFraction;
                std::cout << "[verify] shadows-on vs off: meanAll=" << meanDifference
                          << " changedFraction=" << changedFraction << " meanShadowDepth=" << meanShadowDepth
                          << " darkerShare=" << darkerFraction << "\n";
                verifyDone = true;
                // The A/B comparison is done; restore the normal frame from here
                // on so a long run (or a later --dump) shows the shadowed scene.
                shadowsEnabled = true;

                if (changedFraction < 0.02f) {
                    throw std::runtime_error("ray_query: the shadow query changed too few pixels");
                }
                if (meanShadowDepth < 20.0f) {
                    throw std::runtime_error("ray_query: the shadowed pixels are barely darker");
                }
                if (darkerFraction < 0.95f) {
                    throw std::runtime_error("ray_query: shadow rays brightened part of the frame");
                }
            }
        }

        // --verify needs a second frame (shadows off), so the dump waits for the
        // verification to finish instead of stopping at dumpAfter.
        const bool verifyBlocksDump = options.verify && !verifyDone;
        if (options.dump && !dumpDone && !verifyBlocksDump && framesRendered >= effectiveDumpAfter) {
            DumpRequest request;
            request.label = "ray-query";
            request.image = mgr->getSwapChain()->getImages()[sequence->getImageIndex()];
            request.format = swapFormat;
            request.extent = extent;
            request.layout = vk::ImageLayout::ePresentSrcKHR;
            request.encoding = DumpEncoding::eColor;
            for (const DumpResult &result : DumpImages(readback, {request}, "dump", 0)) {
                std::cout << "[dump] " << result.path.string() << " mean=(" << result.meanColor.r << ","
                          << result.meanColor.g << "," << result.meanColor.b << ")\n";
            }
            dumpDone = true;
            if (!sequence->presentFrame()) {
                continue;
            }
            break;
        }

        if (!sequence->presentFrame()) {
            continue;
        }
        if (framesRendered >= options.frames) {
            break;
        }
    }

    if (options.stats) {
        std::cout << "[stats] frames=" << framesRendered << " instances=" << kInstanceCount
                  << " vertices=" << vertices.size() << " triangles=" << indices.size() / 3
                  << " shadowedFraction=" << shadowedFraction << "\n";
    }

    // The TLAS and its backing buffers are still referenced by the last
    // submission; destroy after the device is idle (see DESIGN.md 27.8).
    device.waitIdle();
    topLevel.Destroy(device, dispatch);
    bottomLevel.Destroy(device, dispatch);
    asIndices.Destroy(device);
    asVertices.Destroy(device);
}

} // namespace

int main(int argc, char **argv)
{
    try {
        const Options options = parseOptions(argc, argv);
        if (options.selfTest) {
            return runSelfTest();
        }
        render(options);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "ray_query: " << error.what() << "\n";
        return 1;
    }
}
