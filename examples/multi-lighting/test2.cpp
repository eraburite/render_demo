// multi-lighting: one render pass, two pipelines (lighting + light_cube)
// sharing that render pass, with per-layer descriptor sets.
#include <chrono>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Camera.h"
#include "GLFWwindow.h"
#include "Geometry.h"
#include "RenderCommon.h"
#include "TextureLoader.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "ImageDump.h"
#include "ImageReadback.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"

#include "shader/light_cube_frag.hpp"
#include "shader/light_cube_vert.hpp"
#include "shader/lighting_frag.hpp"
#include "shader/lighting_vert.hpp"
#include "CommandLine.h"
#include "ExampleHarness.h"
#include "FrameRunner.h"
#include "VerifyContext.h"

namespace {

// std140-compatible mirrors of the structs declared in lighting.frag.
struct DirectionalLightData {
    alignas(16) glm::vec4 direction;
    alignas(16) glm::vec4 color;
};
struct PointLightData {
    alignas(16) glm::vec4 position;
    alignas(16) glm::vec4 color;
    alignas(16) glm::vec4 attenuation;
};
struct SpotLightData {
    alignas(16) glm::vec4 position;
    alignas(16) glm::vec4 direction;
    alignas(16) glm::vec4 color;
    alignas(16) glm::vec4 params;
};

const glm::vec3 POINT_LIGHT_POSITIONS[4] = {
    glm::vec3(2.0f, 2.0f, 1.5f), glm::vec3(-2.0f, 1.5f, -1.0f), glm::vec3(1.5f, -1.5f, 2.0f),
    glm::vec3(-1.5f, -0.5f, -2.0f)};

// Runtime switch for the 1.advanced_lighting A/B comparison.  The reference
// uses Phong exponent 8 and Blinn exponent 32; this example's existing Phong
// path used 32, so the defaults stay 32/64 (same highlight width) and both
// exponents are exposed to reproduce the reference with --phong-exp 8
// --blinn-exp 32.
struct LightingParams {
    alignas(16) glm::vec4 params{0.0f, 32.0f, 64.0f, 0.0f};
};
static_assert(sizeof(LightingParams) == 16, "LightingParams must match the std140 vec4 block");

struct Options {
    bool blinn = false;
    float phongExponent = 32.0f;
    float blinnExponent = 64.0f;
};

LoadedTexture loadTextureAuto(const std::string &primary, const std::string &fallback)
{
    try {
        return loadTexture(primary);
    } catch (const std::exception &) {
        return loadTexture(fallback);
    }
}

// Ten cubes in a 5 x 2 board.  Spacing, board size and camera distance are
// chosen together so every cube (bounding radius ~0.87 after rotation) and all
// four point-light cubes stay inside the 45-degree frustum: at z = 0 the visible
// half-width is 8.6 * tan(22.5) * 4/3 = 4.75 > 2.8 + 0.87.  The previous 1.6
// spacing pushed two columns past the window edges and hid the light cubes.
std::vector<glm::mat4> makeModels(uint32_t count)
{
    std::vector<glm::mat4> models;
    models.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        glm::mat4 model = glm::mat4(1.0f);
        model = glm::translate(model, glm::vec3(static_cast<float>(i % 5) * 1.4f - 2.8f,
                                                static_cast<float>((i / 5) % 2) * 1.4f - 0.7f, 0.0f));
        model = glm::rotate(model, glm::radians(20.0f * static_cast<float>(i)), glm::vec3(1.0f, 0.3f, 0.5f));
        models.push_back(model);
    }
    return models;
}

std::vector<glm::mat4> makeLightModels()
{
    std::vector<glm::mat4> models;
    models.reserve(std::size(POINT_LIGHT_POSITIONS));
    for (const glm::vec3 &position : POINT_LIGHT_POSITIONS) {
        // light_cube.vert scales the cube by 0.25, so the matrix only places it.
        models.push_back(glm::translate(glm::mat4(1.0f), position));
    }
    return models;
}

} // namespace

void test(const Options &options, const examples::RunOptions &run)
{
    // Slightly elevated, pitched 8 degrees down so the whole 5 x 2 cube board and
    // the point lights are framed: the view ray from (0, 1.2, 8.5) hits y = 0 at
    // the origin, which keeps the board centred.
    auto camera = std::make_shared<Camera>(glm::vec3(0.0f, 1.2f, 8.5f), glm::vec3(0.0f, 1.0f, 0.0f), -90.0f, -8.0f);
    GLFWwindow window(run.width, run.height, camera, run.hidden);
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT);

    auto vertices = CubeVertices(glm::vec3(1.0f));
    auto baseColor = loadTextureAuto("assets/textures/awesomeface.png", "build/textures/awesomeface.png");
    auto specular = loadTextureAuto("assets/textures/container2_specular.png",
                                    "build/textures/container2_specular.png");

    const std::vector<MaterialParams> materials{{0, 1, 0.8f, 0.2f}, {1, 1, 0.6f, 0.1f}};
    const auto cubeModels = makeModels(10);
    const auto lightModels = makeLightModels();

    std::vector<PointLightData> pointLights;
    for (const glm::vec3 &position : POINT_LIGHT_POSITIONS) {
        pointLights.push_back(PointLightData{glm::vec4(position, 1.0f), glm::vec4(0.7f, 0.7f, 0.6f, 1.0f),
                                             glm::vec4(0.09f, 0.032f, 0.0f, 0.0f)});
    }

    // ---- descriptor layout (one atlas shared by both pipelines) ----------
    auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);

    auto globalSet = DescriptorLayoutAtlas::makeSet<GlobalComponent, GlobalComponentTable>(
        0, {GlobalComponent::ebaseColor, GlobalComponent::eSpecularMap, GlobalComponent::eMaterialParams},
        UpdateFrequency::eStatic, true);
    globalSet.specs[0] = TextureImageSpec{static_cast<uint32_t>(baseColor.width),
                                          static_cast<uint32_t>(baseColor.height), static_cast<uint32_t>(baseColor.channels),
                                          (baseColor.mipLevels)};
    globalSet.specs[1] = TextureImageSpec{static_cast<uint32_t>(specular.width),
                                          static_cast<uint32_t>(specular.height), static_cast<uint32_t>(specular.channels),
                                          (specular.mipLevels)};
    globalSet.specs[2] = GBufferSpec{static_cast<uint32_t>(materials.size()), static_cast<uint32_t>(sizeof(MaterialParams)),
                                     DataTypes::eCustom};

    auto environmentSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
        1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
    environmentSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};

    // Binding order must match the shader: eye(0), light(1), directional(2),
    // pointLights(3), spot(4), lighting params(5).
    auto frameSet = DescriptorLayoutAtlas::makeSet<FrameComponent, FrameComponentTable>(
        2,
        {FrameComponent::eViewEyePosition, FrameComponent::eLightSource, FrameComponent::eDirectionalLight,
         FrameComponent::ePointLights, FrameComponent::eSpotlight, FrameComponent::eLightingParams},
        UpdateFrequency::eEachFrame, false);
    frameSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(ViewEyePoint)), DataTypes::eCustom};
    frameSet.specs[1] = GBufferSpec{1, static_cast<uint32_t>(sizeof(LightSource)), DataTypes::eCustom};
    frameSet.specs[2] = GBufferSpec{1, static_cast<uint32_t>(sizeof(DirectionalLightData)), DataTypes::eCustom};
    frameSet.specs[3] = GBufferSpec{static_cast<uint32_t>(pointLights.size()), static_cast<uint32_t>(sizeof(PointLightData)),
                                    DataTypes::eCustom};
    frameSet.specs[4] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SpotLightData)), DataTypes::eCustom};
    frameSet.specs[5] = GBufferSpec{1, static_cast<uint32_t>(sizeof(LightingParams)), DataTypes::eCustom};

    // LightingParams::w is unused; the other three components carry the
    // Phong/Blinn switch and both exponents to lighting.frag.
    const LightingParams lightingParams{glm::vec4(options.blinn ? 1.0f : 0.0f, options.phongExponent,
                                                  options.blinnExponent, 0.0f)};

    auto instanceSet = DescriptorLayoutAtlas::makeSet<InstanceComponent, InstanceComponentTable>(
        3, {InstanceComponent::eModelMatrix}, UpdateFrequency::eEachInstance, false);
    instanceSet.specs[0] = GBufferSpec{static_cast<uint32_t>(cubeModels.size()), static_cast<uint32_t>(sizeof(glm::mat4)),
                                       DataTypes::eCustom};

    layout->setDetails({globalSet, environmentSet, frameSet, instanceSet});
    layout->setPushConstant(static_cast<uint32_t>(sizeof(ObjectParams)), vk::ShaderStageFlagBits::eVertex);

    // ---- light pipeline layout: set1 + set3 only -------------------------
    // light_cube.vert reads the camera (set1) and the instance table (set3), so
    // the second pipeline uses its own layout: no duplicated textures/material
    // table, and switching subpasses invalidates the binding cache because the
    // pipeline layout changes.  Descriptor sets must stay dense (setId == index),
    // hence the empty placeholders for set0 and set2.
    auto lightLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
    auto lightEmpty0 = DescriptorLayoutAtlas::makeSet<GlobalComponent, GlobalComponentTable>(
        0, {}, UpdateFrequency::eStatic, true);
    auto lightCameraSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
        1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
    lightCameraSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};
    auto lightEmpty2 = DescriptorLayoutAtlas::makeSet<FrameComponent, FrameComponentTable>(
        2, {}, UpdateFrequency::eEachFrame, false);
    auto lightInstanceSet = DescriptorLayoutAtlas::makeSet<InstanceComponent, InstanceComponentTable>(
        3, {InstanceComponent::eModelMatrix}, UpdateFrequency::eEachInstance, false);
    lightInstanceSet.specs[0] = GBufferSpec{static_cast<uint32_t>(lightModels.size()),
                                            static_cast<uint32_t>(sizeof(glm::mat4)), DataTypes::eCustom};
    lightLayout->setDetails({lightEmpty0, lightCameraSet, lightEmpty2, lightInstanceSet});

    // ---- two independent assets, one per pipeline layout -----------------
    // Each draw is instanced over its own model table (gl_InstanceIndex).
    const std::vector<VertexComponent> vertexComponents{VertexComponent::ePosition, VertexComponent::eColor,
                                                        VertexComponent::eUV, VertexComponent::eNormal};
    auto lightingVertexInput = std::make_shared<VertexInputAtlas>(
        0, vertexComponents, static_cast<uint32_t>(vertices.size()), 0u, DataTypes::eUnsignedInt, false, 0u,
        static_cast<uint32_t>(cubeModels.size()));
    auto lightVertexInput = std::make_shared<VertexInputAtlas>(
        0, std::vector<VertexComponent>{VertexComponent::ePosition}, static_cast<uint32_t>(vertices.size()), 0u,
        DataTypes::eUnsignedInt, false, 0u, static_cast<uint32_t>(lightModels.size()));

    auto lightingAsset = mgr->CreateShaderAssetGroup(lightingVertexInput, layout);
    lightingAsset->addShaderSpirvCode("vert", std::vector<uint32_t>(shader::LIGHTING_VERT_SPV.begin(),
                                                                    shader::LIGHTING_VERT_SPV.end()));
    lightingAsset->addShaderSpirvCode("frag", std::vector<uint32_t>(shader::LIGHTING_FRAG_SPV.begin(),
                                                                    shader::LIGHTING_FRAG_SPV.end()));

    // The light asset only owns what light_cube.* consumes: a vertex buffer,
    // per-frame camera UBOs and its four instance matrices.
    auto lightAsset = mgr->CreateShaderAssetGroup(lightVertexInput, lightLayout);
    lightAsset->addShaderSpirvCode("vert", std::vector<uint32_t>(shader::LIGHT_CUBE_VERT_SPV.begin(),
                                                                 shader::LIGHT_CUBE_VERT_SPV.end()));
    lightAsset->addShaderSpirvCode("frag", std::vector<uint32_t>(shader::LIGHT_CUBE_FRAG_SPV.begin(),
                                                                 shader::LIGHT_CUBE_FRAG_SPV.end()));

    // ---- one shared render pass, two pipelines ---------------------------
    // Subpass 0 draws the lit scene, subpass 1 overlays the light cubes without
    // ending the render pass (color/depth stay attachment-optimal).
    auto detail = std::make_shared<SimpleAttachmentDetail>(
        SimpleAttachmentDetail::Mode::eMSAA, *mgr->getSwapChain()->getImageFormat(), mgr->DefaultDepthFormat(),
        vk::ImageLayout::ePresentSrcKHR, DependencyPreset::eMultiSubpass);
    auto renderPass = mgr->CreateRenderPass(detail);
    auto lightingPipeline = mgr->CreatePipeline(lightingVertexInput, layout, lightingAsset, renderPass, 0);
    auto lightPipeline = mgr->CreatePipeline(lightVertexInput, lightLayout, lightAsset, renderPass, 1);

    // ---- one-shot upload -------------------------------------------------
    auto upload = mgr->UploadSequence();
    auto lightingSync = std::make_shared<CmdSyncDevice>(lightingAsset);
    lightingSync->OnUpdateRawData(ResourceTypes::eVertex, vertices);
    lightingSync->OnUpdateRawData(ResourceId(0, 0), 0u, baseColor.pixels);
    lightingSync->OnUpdateRawData(ResourceId(0, 1), 0u, specular.pixels);
    lightingSync->OnUpdateRawData(ResourceId(0, 2), 0u, materials);
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        lightingSync->OnUpdateRawData(ResourceId(3, 0), frame, cubeModels);
    }
    upload->submit(lightingSync, lightingAsset);

    auto lightSync = std::make_shared<CmdSyncDevice>(lightAsset);
    lightSync->OnUpdateRawData(ResourceTypes::eVertex, vertices);
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        lightSync->OnUpdateRawData(ResourceId(3, 0), frame, lightModels);
    }
    upload->submit(lightSync, lightAsset);

    // ---- frame loop ------------------------------------------------------
    auto sequence = mgr->DrawFrameSequence();
    auto lightingDraw = std::make_shared<CmdOpDrawFrame>(lightingPipeline);
    auto lightDraw = std::make_shared<CmdOpDrawFrame>(lightPipeline);
    auto lightingFrameSync = std::make_shared<CmdSyncDevice>(lightingAsset);
    auto lightFrameSync = std::make_shared<CmdSyncDevice>(lightAsset);

    uint32_t dumpsWritten = 0;

    examples::FrameRunner runner(run);
    while (!window.shouldClose() && runner.shouldContinue()) {
        // Pump the GLFW message queue first: processInputEvents() only reads the
        // cached key state, so without polling the resize callback never fires
        // (no swapchain rebuild) and the close button / ESC are ignored.
        window.poolEvents();
        runner.applyScriptedResize(window);
        float currentTime = 0.0f;
        window.processInputEvents(currentTime);
        currentTime = runner.frameTime(currentTime);
        if (!sequence->prepareFrame()) {
            continue;
        }
        const uint32_t frame = sequence->getFrameInFlight();

        const vk::Extent2D extent = *mgr->getSwapChain()->getExtent2D();
        auto cameraMatrix = MakeCameraMatrix(*camera, extent);
        ViewEyePoint eye{};
        eye.position = MakeEyePoint(*camera);
        LightSource light{};
        light.position = glm::vec4(1.2f, 1.0f, 2.0f, 1.0f);
        light.ambient = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
        light.diffuse = glm::vec4(0.55f, 0.55f, 0.5f, 1.0f);
        light.specular = glm::vec4(0.8f, 0.8f, 0.75f, 1.0f);
        DirectionalLightData directional{glm::vec4(-0.4f, -1.0f, -0.6f, 0.0f),
                                         glm::vec4(0.25f, 0.25f, 0.3f, 1.0f)};
        SpotLightData spot{glm::vec4(camera->position(), 1.0f), glm::vec4(camera->front(), 0.0f),
                           glm::vec4(0.9f, 0.9f, 0.8f, 1.0f),
                           glm::vec4(0.0f, glm::cos(glm::radians(18.0f)), 0.0f, 0.0f)};
        auto model = MakeSpinningModel(currentTime);

        lightingDraw->OnUpdateRawData(ResourceId(1, 0), frame, cameraMatrix);
        lightingDraw->OnUpdateRawData(ResourceId(2, 0), frame, eye);
        lightingDraw->OnUpdateRawData(ResourceId(2, 1), frame, light);
        lightingDraw->OnUpdateRawData(ResourceId(2, 2), frame, directional);
        lightingDraw->OnUpdateRawData(ResourceId(2, 3), frame, pointLights);
        lightingDraw->OnUpdateRawData(ResourceId(2, 4), frame, spot);
        lightingDraw->OnUpdateRawData(ResourceId(2, 5), frame, lightingParams);
        lightingDraw->OnUpdateRawData(ResourceTypes::ePushConst, frame, model);
        // light_cube only reads the camera (set1); its instance table is static.
        lightDraw->OnUpdateRawData(ResourceId(1, 0), frame, cameraMatrix);

        sequence->beginRecording();
        sequence->record(lightingFrameSync);
        sequence->record(lightFrameSync);
        sequence->recordPass(renderPass, [&]() {
            sequence->record(lightingDraw);
            sequence->nextSubpass(); // subpass 1: light cubes reuse color + depth
            sequence->record(lightDraw);
        });
        sequence->endRecording();
        sequence->submitFrame();

        if (runner.dumpDue(runner.rendered())) {
            ImageReadback readback(mgr->getLogicalDevice(), mgr->memoryProperties(), mgr->getMemoryAllocator(),
                                   mgr->getGraphicsQueue(), *mgr->getQueueFamilyIndices().graphicsFamily);
            DumpRequest request;
            request.label = options.blinn ? "frame-blinn" : "frame-phong";
            request.image = mgr->getSwapChain()->getImages()[sequence->getImageIndex()];
            request.format = *mgr->getSwapChain()->getImageFormat();
            request.extent = extent;
            request.layout = vk::ImageLayout::ePresentSrcKHR;
            request.encoding = DumpEncoding::eColor;
            const auto results = DumpImages(readback, {request}, run.dumpDir, 0);
            std::cout << "[dump] " << results[0].path.string() << " mode="
                      << (options.blinn ? "Blinn-Phong" : "Phong") << " phongExp=" << options.phongExponent
                      << " blinnExp=" << options.blinnExponent << "\n";
            ++dumpsWritten;
        }

        if (!sequence->presentFrame()) {
            continue;
        }
        runner.onFramePresented();
    }

    auto &verify = examples::CurrentVerify();
    if (run.frameLimit() > 0) {
        verify.checkEqual("presented frames", runner.rendered(), run.frameLimit());
    } else {
        verify.check("presented frames", runner.rendered() > 0,
                     "rendered=" + std::to_string(runner.rendered()));
    }
    if (run.dump) {
        verify.check("capture written", dumpsWritten > 0, "batches=" + std::to_string(dumpsWritten));
    }
    if (run.stats) {
        std::cout << "[stats] frames=" << runner.rendered() << "\n";
    }
}

int main(int argc, char **argv)
{
    return examples::RunMain(argc, argv, "multi-lighting", [](examples::CommandLine &cli) {
        Options options;
        cli.onFlag("--blinn", [&]() { options.blinn = true; }, "使用 Blinn-Phong 高光");
        cli.onOption("--phong-exp", [&](const std::string &value) {
            options.phongExponent = std::max(1.0f, examples::ParseFloat("--phong-exp", value, -1.0e30f, 1.0e30f));
        }, "Phong 指数（>0，默认 32）", "F");
        cli.onOption("--blinn-exp", [&](const std::string &value) {
            options.blinnExponent = std::max(1.0f, examples::ParseFloat("--blinn-exp", value, -1.0e30f, 1.0e30f));
        }, "Blinn 指数（>0，默认 64）", "F");
        examples::RunOptions run = cli.parse();
        if (!run.widthSet) run.width = 800;
        if (!run.heightSet) run.height = 600;
        test(options, run);
        return 0;
    });
}
