// gbuffer: MRT geometry pass into fixed-size G-Buffer attachments, followed by
// a deferred fullscreen-triangle lighting pass into the swapchain.
//
// Class-based example: GBuffer owns the two passes and the G-Buffer; AppHost /
// FrameRunner / DumpService / Run<GBuffer> drive the frame loop, captures and
// exit codes.
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Camera.h"
#include "GLFWwindow.h"
#include "Geometry.h"
#include "RenderCommon.h"

#include "AttachmentDetailConfig.h"
#include "DebugViewMode.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "ShaderAssetGroup.h"
#include "TextureSamplerCombine.h"

#include "harness/AppHost.h"
#include "harness/Example.h"
#include "harness/Run.h"

#include "VerifyContext.h"

#include "shader/deferred_frag.hpp"
#include "shader/deferred_vert.hpp"
#include "shader/mrt_frag.hpp"
#include "shader/mrt_vert.hpp"

namespace {

ViewEyePoint makeEye(const Camera &camera)
{
    return ViewEyePoint{MakeEyePoint(camera)};
}

struct SamplerOwner {
    std::shared_ptr<vk::Device> device;
    void operator()(vk::Sampler sampler) const
    {
        device->destroySampler(sampler, nullptr);
    }
};

std::shared_ptr<vk::Sampler> makeSampler(const std::shared_ptr<vk::Device> &device)
{
    vk::SamplerCreateInfo info{};
    info.magFilter = vk::Filter::eLinear;
    info.minFilter = vk::Filter::eLinear;
    info.mipmapMode = vk::SamplerMipmapMode::eLinear;
    info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
    info.minLod = 0.0f;
    info.maxLod = 1.0f;

    vk::Sampler sampler{};
    if (device->createSampler(&info, nullptr, &sampler) != vk::Result::eSuccess) {
        throw std::runtime_error("failed to create gbuffer sampler");
    }
    return std::shared_ptr<vk::Sampler>(new vk::Sampler(sampler), [device](vk::Sampler *p) {
        if (p) {
            device->destroySampler(*p);
        }
        delete p;
    });
}

// Three cubes side by side.  Spacing and camera distance are chosen together so
// the rotated cubes (bounding radius ~0.87) stay inside the 45-degree frustum:
// half-width at z = 0 is 4.5 * tan(22.5) * 4/3 = 2.49 > 1.4 + 0.87.
std::vector<glm::mat4> makeModels(uint32_t count)
{
    std::vector<glm::mat4> models;
    models.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        glm::mat4 model = glm::mat4(1.0f);
        model = glm::translate(model, glm::vec3(static_cast<float>(i) * 1.4f - 1.4f, 0.0f, 0.0f));
        model = glm::rotate(model, glm::radians(20.0f * static_cast<float>(i)), glm::vec3(1.0f, 0.3f, 0.5f));
        models.push_back(model);
    }
    return models;
}

} // namespace

class GBuffer final : public examples::Example {
public:
    GBuffer() :
        m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 4.5f))),
        // Keys 0..5 select the Debug View; slot 0 (final) is the default.  The
        // list is the supported subset for the deferred path, and the key index
        // maps onto it, so the keys stay 0..5 regardless of the enum's ordering.
        m_debugView({DebugViewMode::eFinal, DebugViewMode::eAlbedo, DebugViewMode::eNormal, DebugViewMode::ePosition,
                     DebugViewMode::eLinearDepth, DebugViewMode::eLightingOnly})
    {
    }

    std::shared_ptr<Camera> camera() const override
    {
        return m_camera;
    }

    void configure(examples::RunOptions &options) override
    {
        m_view = options.view;
        m_viewSpecified = options.viewSpecified;
    }

    void setup(examples::AppHost &host) override
    {
        RenderManager &mgr = host.manager();
        auto vertices = CubeVertices(glm::vec3(1.0f));
        const auto models = makeModels(3);

        // ---- MRT layout: empty placeholders keep set IDs 1 and 3 in place --
        auto mrtLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto empty0 = DescriptorLayoutAtlas::makeSet<GlobalComponent, GlobalComponentTable>(
            0, {}, UpdateFrequency::eStatic, true);
        auto empty2 = DescriptorLayoutAtlas::makeSet<FrameComponent, FrameComponentTable>(
            2, {}, UpdateFrequency::eEachFrame, false);
        auto cameraSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
            1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
        cameraSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};
        auto instanceSet = DescriptorLayoutAtlas::makeSet<InstanceComponent, InstanceComponentTable>(
            3, {InstanceComponent::eModelMatrix}, UpdateFrequency::eEachInstance, false);
        instanceSet.specs[0] = GBufferSpec{static_cast<uint32_t>(models.size()),
                                           static_cast<uint32_t>(sizeof(glm::mat4)), DataTypes::eCustom};
        mrtLayout->setDetails({empty0, cameraSet, empty2, instanceSet});
        mrtLayout->setPushConstant(static_cast<uint32_t>(sizeof(ObjectParams)), vk::ShaderStageFlagBits::eVertex);

        auto vertexInput = std::make_shared<VertexInputAtlas>(
            0,
            std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eColor, VertexComponent::eUV,
                                         VertexComponent::eNormal},
            static_cast<uint32_t>(vertices.size()), 0u, DataTypes::eUnsignedInt, false, 0u,
            static_cast<uint32_t>(models.size()));
        m_mrtAsset = mgr.CreateShaderAssetGroup(vertexInput, mrtLayout);
        m_mrtAsset->addShaderSpirvCode("vert",
                                       std::vector<uint32_t>(shader::MRT_VERT_SPV.begin(), shader::MRT_VERT_SPV.end()));
        m_mrtAsset->addShaderSpirvCode("frag",
                                       std::vector<uint32_t>(shader::MRT_FRAG_SPV.begin(), shader::MRT_FRAG_SPV.end()));

        // ---- deferred layout: set2 frame data + set4 gbuffer samplers -----
        auto deferredLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto empty1 = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
            1, {}, UpdateFrequency::eEachFrame, false);
        auto empty3 = DescriptorLayoutAtlas::makeSet<InstanceComponent, InstanceComponentTable>(
            3, {}, UpdateFrequency::eEachInstance, false);
        auto frameSet = DescriptorLayoutAtlas::makeSet<FrameComponent, FrameComponentTable>(
            2, {FrameComponent::eViewEyePosition, FrameComponent::eLightSource}, UpdateFrequency::eEachFrame, false);
        frameSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(ViewEyePoint)), DataTypes::eCustom};
        frameSet.specs[1] = GBufferSpec{1, static_cast<uint32_t>(sizeof(LightSource)), DataTypes::eCustom};
        auto inputSet = DescriptorLayoutAtlas::makeSet<InputAttachmentComponent, InputAttachmentComponentTable>(
            4,
            {InputAttachmentComponent::ePosition, InputAttachmentComponent::eNormalMap,
             InputAttachmentComponent::eAlbedo},
            UpdateFrequency::eEachFrame, false);
        deferredLayout->setDetails({empty0, empty1, frameSet, empty3, inputSet});
        // Debug View switch lives in deferred.frag; one 32-byte push constant is
        // all it needs (see DebugViewPushConstant).
        deferredLayout->setPushConstant(static_cast<uint32_t>(sizeof(DebugViewPushConstant)),
                                        vk::ShaderStageFlagBits::eFragment);

        m_deferredAsset = mgr.CreateShaderAssetGroup(deferredLayout);
        m_deferredAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::DEFERRED_VERT_SPV.begin(), shader::DEFERRED_VERT_SPV.end()));
        m_deferredAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::DEFERRED_FRAG_SPV.begin(), shader::DEFERRED_FRAG_SPV.end()));

        // ---- render passes -------------------------------------------------
        m_passA = mgr.CreateRenderPass(std::make_shared<GBufferAttachmentDetail>(*mgr.getSwapChain()->getImageFormat(),
                                                                                 mgr.DefaultDepthFormat(), 2048, 2048));
        m_passA->createFramebuffers({}, m_passA->extent());
        m_passB = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eDirect, *mgr.getSwapChain()->getImageFormat(), mgr.DefaultDepthFormat()));

        const auto &offscreenViews = m_passA->offscreenViews();
        const uint32_t colorCount = m_passA->offscreenColorCountPerSet();
        if (colorCount != 3 || offscreenViews.size() < colorCount) {
            throw std::runtime_error("GBuffer pass did not expose three color views per frame set");
        }
        m_colorCount = colorCount;
        m_setCount = static_cast<uint32_t>(offscreenViews.size()) / colorCount;
        auto sampler = makeSampler(mgr.getLogicalDevice());
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
            const uint32_t set = frame % m_setCount;
            for (uint32_t slot = 0; slot < colorCount; ++slot) {
                // Views are laid out frame-major: [set * colorCount + slot].
                // Each in-flight frame samples the G-Buffer set it rendered
                // into, so the deferred pass never reads an attachment another
                // frame is writing.
                const vk::ImageView view = offscreenViews[set * colorCount + slot];
                auto combineDeleter = [sampler](TextureSamplerCombine *p) { delete p; };
                auto combine = std::shared_ptr<TextureSamplerCombine>(
                    new TextureSamplerCombine(view, *sampler, vk::ImageLayout::eShaderReadOnlyOptimal), combineDeleter);
                m_deferredAsset->addDescriptorResource(ResourceKey::make_key(ResourceId(4, slot), frame), combine);
            }
        }

        auto mrtPipeline = mgr.CreatePipeline(vertexInput, mrtLayout, m_mrtAsset, m_passA, 0);
        auto emptyVertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                   DataTypes::eUnsignedInt, true, 0u);
        auto deferredPipeline = mgr.CreatePipeline(emptyVertexInput, deferredLayout, m_deferredAsset, m_passB, 0);

        // ---- upload static data --------------------------------------------
        auto upload = mgr.UploadSequence();
        auto syncOp = std::make_shared<CmdSyncDevice>(m_mrtAsset);
        syncOp->OnUpdateRawData(ResourceTypes::eVertex, vertices);
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
            syncOp->OnUpdateRawData(ResourceId(3, 0), frame, models);
        }
        upload->submit(syncOp, m_mrtAsset);

        m_mrtDraw = std::make_shared<CmdOpDrawFrame>(mrtPipeline);
        m_deferredDraw = std::make_shared<CmdOpDrawFrame>(deferredPipeline);
        m_frameSync = std::make_shared<CmdSyncDevice>(m_mrtAsset);
        m_deferredFrameSync = std::make_shared<CmdSyncDevice>(m_deferredAsset);

        if (m_viewSpecified) {
            m_debugView.select(m_view);
        }
        const examples::RunOptions &run = host.options();
        std::cout << "[debug] press 0..5 to inspect the G-Buffer channels, P to dump them to dump/*.ppm\n"
                  << "[debug] scripted runs: --view <index> --capture <frames>\n";
        if (run.capture) {
            std::cout << "[debug] auto-capture after " << run.captureAfter << " frames\n";
        }
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        GLFWwindow &window = host.window();
        m_debugView.poll(window.input(), GLFW_KEY_0);
        if (m_debugView.changed()) {
            std::cout << "[debug] view = " << DebugViewModeName(m_debugView.mode()) << "\n";
        }

        LoopSequence &sequence = host.sequence();
        const uint32_t slot = frame.frameInFlight;
        auto cameraMatrix = MakeCameraMatrix(*m_camera, frame.extent);
        auto model = MakeSpinningModel(frame.time);
        LightSource light{};
        light.position = glm::vec4(1.5f, 2.0f, 2.0f, 1.0f);
        light.ambient = glm::vec4(0.12f, 0.12f, 0.14f, 1.0f);
        light.diffuse = glm::vec4(0.7f, 0.7f, 0.65f, 1.0f);
        light.specular = glm::vec4(0.9f, 0.9f, 0.85f, 1.0f);

        m_mrtDraw->OnUpdateRawData(ResourceId(1, 0), slot, cameraMatrix);
        // Declared by the layout but not read by mrt.vert (kept for parity).
        m_mrtDraw->OnUpdateRawData(ResourceTypes::ePushConst, slot, model);
        m_deferredDraw->OnUpdateRawData(ResourceId(2, 0), slot, makeEye(*m_camera));
        m_deferredDraw->OnUpdateRawData(ResourceId(2, 1), slot, light);
        // The debug switch is per-frame state: push constant storage is indexed
        // by frame-in-flight, so it has to be re-uploaded every frame.
        m_deferredDraw->OnUpdateRawData(ResourceTypes::ePushConst, slot,
                                        m_debugView.pushConstant(frame.extent, vk::Extent2D{2048, 2048}));

        sequence.record(m_frameSync);
        sequence.record(m_deferredFrameSync);
        sequence.recordPass(m_passA, [&]() { sequence.record(m_mrtDraw); });
        sequence.recordPass(m_passB, [&]() { sequence.record(m_deferredDraw); });
    }

    // Colour slots follow GBufferAttachmentDetail::build(): 0 = position,
    // 1 = normal, 2 = albedo.  --dump / --capture / --golden / P key all go
    // through these requests.
    std::vector<DumpRequest> captureRequests(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        (void)host;
        const std::vector<vk::Image> &images = m_passA->offscreenImages();
        const uint32_t set = frame.frameInFlight % m_setCount;
        const vk::Extent2D gbufferExtent = m_passA->extent();

        const auto makeRequest = [&](std::string label, uint32_t slot, DumpEncoding encoding) {
            DumpRequest request;
            request.label = std::move(label);
            request.image = images[set * m_colorCount + slot];
            request.format = m_passA->offscreenColorFormat(slot);
            request.extent = gbufferExtent;
            request.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
            request.encoding = encoding;
            // Same constants as DebugViewState::pushConstant(), so the file and
            // the on-screen view encode a channel identically.
            request.referenceScale = 5.0f;
            request.eyePosition = m_camera->position();
            request.nearPlane = 0.1f;
            request.farPlane = 100.0f;
            return request;
        };

        std::vector<DumpRequest> requests;
        requests.push_back(makeRequest("gbuffer-albedo", 2, DumpEncoding::eColor));
        requests.push_back(makeRequest("gbuffer-normal", 1, DumpEncoding::eNormal));
        requests.push_back(makeRequest("gbuffer-position", 0, DumpEncoding::ePosition));
        // Depth is not stored (the pass discards it), so it is reconstructed
        // from the position channel -- the same thing deferred.frag does for
        // DebugViewMode::eLinearDepth.
        requests.push_back(makeRequest("gbuffer-linear-depth", 0, DumpEncoding::eLinearDepth));
        return requests;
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
    std::shared_ptr<Camera> m_camera;
    std::shared_ptr<ShaderAssetGroup> m_mrtAsset;
    std::shared_ptr<ShaderAssetGroup> m_deferredAsset;
    std::shared_ptr<IRenderPass> m_passA;
    std::shared_ptr<IRenderPass> m_passB;
    std::shared_ptr<CmdOpDrawFrame> m_mrtDraw;
    std::shared_ptr<CmdOpDrawFrame> m_deferredDraw;
    std::shared_ptr<CmdSyncDevice> m_frameSync;
    std::shared_ptr<CmdSyncDevice> m_deferredFrameSync;
    DebugViewState m_debugView;
    uint32_t m_colorCount = 0;
    uint32_t m_setCount = 1;
    uint32_t m_view = 0;
    bool m_viewSpecified = false;
};

int main(int argc, char **argv)
{
    return examples::Run<GBuffer>(argc, argv, "gbuffer");
}
