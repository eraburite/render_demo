// hdr: tone mapping over an RGBA16F render target, migrated from
// LearnOpenGL/src/5.advanced_lighting/6.hdr.
//
// The reference renders a tunnel lit by four point lights (one with radiance
// 200) into GL_RGBA16F, then applies `1 - exp(-hdr * exposure)` and a 1/2.2
// display encode in a fullscreen pass.  The whole point is the intermediate
// format: an RGBA8 target would clip the 200 unit light to white before the
// tone map could compress it, and exposure would stop changing the picture.
//
// Two deliberate differences from the reference:
//   * The tunnel is a procedural checker instead of a textured model, so the
//     dump is reproducible without an external asset.
//   * The light positions are expressed relative to a camera looking down -Z
//     (Vulkan's forward direction here) rather than the reference's +Z tunnel.
//
// Class-based example: HDR owns the scene / tone-map passes, both assets and
// their per-frame sync ops; AppHost / FrameRunner / DumpService / Run<HDR>
// drive the frame loop, captures and exit codes.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"
#include "RenderCommon.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "ImageDump.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "ShaderAssetGroup.h"
#include "SwapChain.h"
#include "TextureSamplerCombine.h"

#include "harness/AppHost.h"
#include "harness/Example.h"
#include "harness/Run.h"

#include "VerifyContext.h"

#include "shader/scene_frag.hpp"
#include "shader/scene_vert.hpp"
#include "shader/screen_vert.hpp"
#include "shader/tonemap_frag.hpp"

namespace {

constexpr float kNearPlane = 0.1f;
constexpr float kFarPlane = 100.0f;

struct HdrSceneUBO {
    alignas(16) glm::mat4 viewProj{1.0f};
    alignas(16) glm::vec4 eye{0.0f};
    // x = exposure, y = HDR enable, z = raw Reinhard view, w unused.
    alignas(16) glm::vec4 params{0.0f};
};
static_assert(sizeof(HdrSceneUBO) == 96, "HdrSceneUBO must match the std140 HdrBlock");

struct ToneUBO {
    alignas(16) glm::vec4 params{0.0f};
};
static_assert(sizeof(ToneUBO) == 16, "ToneUBO must match ToneBlock");

struct Instance {
    alignas(16) glm::mat4 model{1.0f};
    // rgb = base colour or emissive radiance, a > 0.5 selects emissive.
    alignas(16) glm::vec4 material{1.0f};
};
static_assert(sizeof(Instance) == 80, "Instance must be model(64) + material(16)");

enum class SceneComponent { eSceneBlock };
using SceneConfig = DescriptorComponentSpec<SceneComponent>;
inline constexpr auto SceneComponentTable =
    std::make_tuple(SceneConfig{SceneComponent::eSceneBlock, vk::DescriptorType::eUniformBuffer, 1,
                                vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment});

enum class SceneInstanceComponent { eInstances };
using SceneInstanceConfig = DescriptorComponentSpec<SceneInstanceComponent>;
inline constexpr auto SceneInstanceComponentTable = std::make_tuple(SceneInstanceConfig{
    SceneInstanceComponent::eInstances, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eVertex});

enum class ToneComponent { eParams, eHdrColor };
using ToneConfig = DescriptorComponentSpec<ToneComponent>;
inline constexpr auto ToneComponentTable = std::make_tuple(
    ToneConfig{ToneComponent::eParams, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eFragment},
    ToneConfig{ToneComponent::eHdrColor, vk::DescriptorType::eCombinedImageSampler, 1,
               vk::ShaderStageFlagBits::eFragment});

// Same cube winding as examples/csm: 36 vertices, CCW from outside.  The
// tunnel is this cube seen from inside with culling disabled, so normals also
// have to be inverted by the renderer for the shading to face the camera.
std::vector<Vertex> makeCubeVertices()
{
    std::vector<Vertex> vertices;
    vertices.reserve(36);
    const std::array<glm::vec3, 6> normals = {glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f),
                                              glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f),
                                              glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 0.0f, -1.0f)};
    for (const glm::vec3 &normal : normals) {
        const glm::vec3 up = std::abs(normal.y) > 0.9f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 right = glm::normalize(glm::cross(up, normal));
        const glm::vec3 up2 = glm::cross(normal, right);
        const std::array<glm::vec2, 4> uvs = {glm::vec2(0.0f, 0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(1.0f, 1.0f),
                                              glm::vec2(0.0f, 1.0f)};
        const std::array<glm::vec3, 4> corners = {(-right - up2) * 0.5f, (right - up2) * 0.5f, (right + up2) * 0.5f,
                                                  (-right + up2) * 0.5f};
        for (uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u}) {
            Vertex vertex;
            vertex.position = corners[index] + normal * 0.5f;
            vertex.normal = normal;
            vertex.color = glm::vec3(1.0f);
            vertex.texCoord = uvs[index];
            vertices.push_back(vertex);
        }
    }
    return vertices;
}

std::vector<Instance> makeScene()
{
    std::vector<Instance> instances;
    // Tunnel.  Material alpha 0 means "lit by the point lights".
    // Camera at z=12 sits inside this cube (z in [-40, 20]); the reference
    // does the same by centring its tunnel at z=25 with a 27.5 half-extent.
    glm::mat4 tunnel = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f));
    tunnel = glm::scale(tunnel, glm::vec3(3.0f, 3.0f, 60.0f));
    instances.push_back({tunnel, glm::vec4(0.42f, 0.40f, 0.38f, 0.0f)});

    // The four emitters have to match LIGHT_POS / LIGHT_COLOR in scene.frag.
    struct Light {
        glm::vec3 position;
        glm::vec3 radiance;
    };
    static const Light lights[] = {
        {glm::vec3(0.0f, 0.0f, -35.0f), glm::vec3(200.0f)},
        {glm::vec3(-1.4f, -1.9f, -2.0f), glm::vec3(0.10f, 0.0f, 0.0f)},
        {glm::vec3(0.0f, -1.8f, -8.0f), glm::vec3(0.0f, 0.0f, 0.20f)},
        {glm::vec3(0.8f, -1.7f, -5.0f), glm::vec3(0.0f, 0.10f, 0.0f)},
    };
    for (const Light &light : lights) {
        glm::mat4 model = glm::translate(glm::mat4(1.0f), light.position);
        model = glm::scale(model, glm::vec3(0.35f));
        instances.push_back({model, glm::vec4(light.radiance, 1.0f)});
    }
    return instances;
}

std::shared_ptr<vk::Sampler> makeLinearSampler(const std::shared_ptr<vk::Device> &device)
{
    vk::SamplerCreateInfo info{};
    info.magFilter = vk::Filter::eLinear;
    info.minFilter = vk::Filter::eLinear;
    info.mipmapMode = vk::SamplerMipmapMode::eLinear;
    info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
    info.minLod = 0.0f;
    info.maxLod = 0.0f;
    vk::Sampler sampler{};
    if (device->createSampler(&info, nullptr, &sampler) != vk::Result::eSuccess) {
        throw std::runtime_error("hdr: failed to create the HDR sampler");
    }
    return std::shared_ptr<vk::Sampler>(new vk::Sampler(sampler), [device](vk::Sampler *pointer) {
        if (pointer) {
            device->destroySampler(*pointer);
        }
        delete pointer;
    });
}

} // namespace

class HDR final : public examples::Example {
public:
    HDR() : m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 12.0f)))
    {
        m_camera->setMovementSpeed(6.0f);
    }

    std::shared_ptr<Camera> camera() const override
    {
        return m_camera;
    }

    void defineOptions(examples::CommandLine &cli) override
    {
        cli.onOption(
            "--exposure",
            [this](const std::string &value) {
                m_exposure = std::clamp(examples::ParseFloat("--exposure", value), 0.0f, 100.0f);
            },
            "曝光（clamp 0..100，默认 1）", "F");
        cli.onFlag("--no-hdr", [this]() { m_noHdr = true; }, "关闭 HDR 管线");
        cli.onFlag("--debug-raw", [this]() { m_debugRaw = true; }, "输出原始 HDR 视图");
    }

    void configure(examples::RunOptions &opts) override
    {
        if (!opts.widthSet) {
            opts.width = 1280;
        }
        if (!opts.heightSet) {
            opts.height = 720;
        }
    }

    void setup(examples::AppHost &host) override
    {
        RenderManager &mgr = host.manager();

        const vk::Format depthFormat = mgr.DefaultDepthFormat();
        const std::vector<Vertex> vertices = makeCubeVertices();
        const std::vector<Instance> instances = makeScene();
        const uint32_t instanceCount = static_cast<uint32_t>(instances.size());

        std::cout << "[hdr] " << instanceCount << " instances (1 tunnel + " << (instanceCount - 1)
                  << " emissive lights), RGBA16F target, exposure " << m_exposure << "\n";

        // ----- render passes ----------------------------------------------------
        auto hdrDetail = std::make_shared<SimpleAttachmentDetail>(SimpleAttachmentDetail::Mode::eOffscreen, kHdrFormat,
                                                                  depthFormat, vk::ImageLayout::eShaderReadOnlyOptimal,
                                                                  DependencyPreset::eOffscreen);
        m_hdrPass = mgr.CreateRenderPass(hdrDetail);
        m_hdrPass->createFramebuffers({}, m_hdrPass->extent());

        m_screenPass = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eDirect, *mgr.getSwapChain()->getImageFormat(), depthFormat));

        // ----- descriptor layouts ----------------------------------------------
        auto sceneLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto sceneBlockSet = DescriptorLayoutAtlas::makeSet<SceneComponent, SceneComponentTable>(
            0, {SceneComponent::eSceneBlock}, UpdateFrequency::eEachFrame, false);
        sceneBlockSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(HdrSceneUBO)), DataTypes::eCustom};
        auto sceneInstanceSet = DescriptorLayoutAtlas::makeSet<SceneInstanceComponent, SceneInstanceComponentTable>(
            1, {SceneInstanceComponent::eInstances}, UpdateFrequency::eStatic, true);
        sceneInstanceSet.specs[0] =
            GBufferSpec{instanceCount, static_cast<uint32_t>(sizeof(Instance)), DataTypes::eCustom};
        sceneLayout->setDetails({sceneBlockSet, sceneInstanceSet});

        auto toneLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto toneBlockSet = DescriptorLayoutAtlas::makeSet<ToneComponent, ToneComponentTable>(
            0, {ToneComponent::eParams}, UpdateFrequency::eEachFrame, false);
        toneBlockSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(ToneUBO)), DataTypes::eCustom};
        auto toneColorSet = DescriptorLayoutAtlas::makeSet<ToneComponent, ToneComponentTable>(
            1, {ToneComponent::eHdrColor}, UpdateFrequency::eEachFrame, false);
        toneLayout->setDetails({toneBlockSet, toneColorSet});

        // ----- assets -----------------------------------------------------------
        m_sceneAsset = mgr.CreateShaderAssetGroup(sceneLayout);
        m_sceneAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCENE_VERT_SPV.begin(), shader::SCENE_VERT_SPV.end()));
        m_sceneAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::SCENE_FRAG_SPV.begin(), shader::SCENE_FRAG_SPV.end()));

        m_toneAsset = mgr.CreateShaderAssetGroup(toneLayout);
        m_toneAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCREEN_VERT_SPV.begin(), shader::SCREEN_VERT_SPV.end()));
        m_toneAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::TONEMAP_FRAG_SPV.begin(), shader::TONEMAP_FRAG_SPV.end()));

        // The HDR target view must be bound before pipeline creation: descriptor
        // sets are written once, when the pipeline is built.
        // 采样器挂在成员上：combine 只保存裸 VkSampler，必须活过整个帧循环。
        m_sampler = makeLinearSampler(mgr.getLogicalDevice());
        const std::vector<vk::ImageView> &hdrViews = m_hdrPass->offscreenViews();
        if (hdrViews.size() != MAX_FRAMES_IN_FLIGHT || m_hdrPass->offscreenColorCountPerSet() != 1) {
            throw std::runtime_error("hdr: expected one HDR target per in-flight frame");
        }
        m_hdrSetCount = static_cast<uint32_t>(hdrViews.size());
        m_hdrResources.resize(MAX_FRAMES_IN_FLIGHT);
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
            auto combine = std::shared_ptr<TextureSamplerCombine>(
                new TextureSamplerCombine(hdrViews[frame], *m_sampler, vk::ImageLayout::eShaderReadOnlyOptimal),
                [](TextureSamplerCombine *pointer) { delete pointer; });
            m_toneAsset->addDescriptorResource(ResourceKey::make_key(ResourceId(1, 0), frame), combine);
            m_hdrResources[frame] = std::move(combine);
        }

        // ----- pipelines --------------------------------------------------------
        auto sceneVertexInput = std::make_shared<VertexInputAtlas>(
            0, std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eNormal, VertexComponent::eUV},
            static_cast<uint32_t>(vertices.size()), 0u, DataTypes::eUnsignedInt, false, 0u, instanceCount);
        GraphicsPipelineConfig sceneConfig;
        // The tunnel is seen from inside; back-face culling would remove every wall.
        sceneConfig.cullMode = vk::CullModeFlagBits::eNone;
        auto scenePipeline = mgr.CreatePipeline(sceneVertexInput, sceneLayout, m_sceneAsset, m_hdrPass, 0, sceneConfig);

        auto emptyVertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                   DataTypes::eUnsignedInt, true, 0u);
        GraphicsPipelineConfig toneConfig;
        toneConfig.depthTestEnable = false;
        toneConfig.depthWriteEnable = false;
        auto tonePipeline = mgr.CreatePipeline(emptyVertexInput, toneLayout, m_toneAsset, m_screenPass, 0, toneConfig);

        // ----- uploads ----------------------------------------------------------
        auto upload = mgr.UploadSequence();
        {
            auto sync = std::make_shared<CmdSyncDevice>(m_sceneAsset);
            sync->OnUpdateRawData(ResourceTypes::eVertex, vertices);
            sync->OnUpdateRawData(ResourceId(1, 0), 0u, instances);
            upload->submit(sync, m_sceneAsset);
        }

        // ----- frame ops --------------------------------------------------------
        m_sceneDraw = std::make_shared<CmdOpDrawFrame>(scenePipeline);
        m_toneDraw = std::make_shared<CmdOpDrawFrame>(tonePipeline);
        // Uniform data changes when the user presses a key, so the per-frame
        // copies must be recorded every frame (a one-shot upload is not enough).
        m_sceneFrameSync = std::make_shared<CmdSyncDevice>(m_sceneAsset);
        m_toneFrameSync = std::make_shared<CmdSyncDevice>(m_toneAsset);
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        LoopSequence &sequence = host.sequence();
        const uint32_t slot = frame.frameInFlight;
        const vk::Extent2D extent = frame.extent;
        const float aspect =
            static_cast<float>(extent.width) / static_cast<float>(extent.height > 0 ? extent.height : 1);

        const glm::mat4 view = m_camera->viewMatrix();
        glm::mat4 projection = glm::perspective(glm::radians(m_camera->fovDegrees()), aspect, kNearPlane, kFarPlane);
        projection[1][1] *= -1.0f; // Vulkan NDC is y-down

        HdrSceneUBO sceneUbo;
        sceneUbo.viewProj = projection * view;
        sceneUbo.eye = glm::vec4(m_camera->position(), 1.0f);
        // w = inverted normals: the camera is inside the tunnel cube.
        sceneUbo.params = glm::vec4(m_exposure, m_noHdr ? 0.0f : 1.0f, m_debugRaw ? 1.0f : 0.0f, 1.0f);
        ToneUBO toneUbo;
        toneUbo.params = sceneUbo.params;

        m_sceneDraw->OnUpdateRawData(ResourceId(0, 0), slot, sceneUbo);
        m_toneDraw->OnUpdateRawData(ResourceId(0, 0), slot, toneUbo);

        sequence.record(m_sceneFrameSync);
        sequence.record(m_toneFrameSync);
        sequence.recordPass(m_hdrPass, [&]() { sequence.record(m_sceneDraw); });
        sequence.recordPass(m_screenPass, [&]() { sequence.record(m_toneDraw); });
    }

    std::vector<DumpRequest> captureRequests(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        RenderManager &mgr = host.manager();

        DumpRequest frameRequest;
        frameRequest.label = m_noHdr ? "frame-no-hdr" : m_debugRaw ? "frame-raw" : "frame";
        frameRequest.image = mgr.getSwapChain()->getImages()[frame.imageIndex];
        frameRequest.format = *mgr.getSwapChain()->getImageFormat();
        frameRequest.extent = frame.extent;
        frameRequest.layout = vk::ImageLayout::ePresentSrcKHR;
        frameRequest.encoding = DumpEncoding::eColor;

        DumpRequest hdrRequest;
        hdrRequest.label = "hdr-color";
        hdrRequest.image = m_hdrPass->offscreenImages()[frame.frameInFlight % m_hdrSetCount];
        hdrRequest.format = kHdrFormat;
        hdrRequest.extent = m_hdrPass->extent();
        hdrRequest.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        // Reinhard is fixed and independent of the exposure switch, so the
        // HDR capture is directly comparable across runs.
        hdrRequest.encoding = DumpEncoding::eToneMap;

        return {frameRequest, hdrRequest};
    }

    void verify(examples::AppHost *host, examples::VerifyContext &checks) override
    {
        const examples::RunOptions &run = host->options();
        if (run.frameLimit() > 0) {
            checks.checkEqual("presented frames", host->framesPresented(), run.frameLimit());
        } else {
            checks.check("presented frames", host->framesPresented() > 0,
                         "rendered=" + std::to_string(host->framesPresented()));
        }
        if (run.dump || run.capture) {
            checks.check("capture written", host->dumpsWritten() > 0, "files=" + std::to_string(host->dumpsWritten()));
        }
    }

    void stats(examples::AppHost &host) override
    {
        if (!host.options().stats) {
            return;
        }
        std::cout << "[stats] frames=" << host.framesPresented() << " dumps=" << host.dumpsWritten() << "\n";
    }

private:
    static constexpr vk::Format kHdrFormat = vk::Format::eR16G16B16A16Sfloat;

    std::shared_ptr<Camera> m_camera;
    std::shared_ptr<IRenderPass> m_hdrPass;
    std::shared_ptr<IRenderPass> m_screenPass;
    std::shared_ptr<ShaderAssetGroup> m_sceneAsset;
    std::shared_ptr<ShaderAssetGroup> m_toneAsset;
    std::shared_ptr<CmdOpDrawFrame> m_sceneDraw;
    std::shared_ptr<CmdOpDrawFrame> m_toneDraw;
    std::shared_ptr<CmdSyncDevice> m_sceneFrameSync;
    std::shared_ptr<CmdSyncDevice> m_toneFrameSync;
    std::shared_ptr<vk::Sampler> m_sampler;
    std::vector<std::shared_ptr<TextureSamplerCombine>> m_hdrResources;
    uint32_t m_hdrSetCount = MAX_FRAMES_IN_FLIGHT;
    float m_exposure = 1.0f;
    bool m_noHdr = false;
    bool m_debugRaw = false;
};

int main(int argc, char **argv)
{
    return examples::Run<HDR>(argc, argv, "hdr");
}
