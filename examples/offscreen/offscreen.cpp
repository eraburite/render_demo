// offscreen: render a phong-shaded cube into an offscreen target, then blit it
// to the swapchain with a fullscreen triangle.
//
// Class-based example: Offscreen owns the two passes and the debug view state;
// AppHost / FrameRunner / DumpService / Run<Offscreen> drive the frame loop,
// captures and exit codes.
#include <cstdint>
#include <iomanip>
#include <iostream>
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

#include "shader/phong_frag.hpp"
#include "shader/phong_vert.hpp"
#include "shader/quad_frag.hpp"
#include "shader/quad_vert.hpp"

namespace {

// Same primary/fallback lookup as the other examples (PROJECT_ROOT_PATH-based
// resolution happens inside loadTexture()).
LoadedTexture loadTextureAuto(const std::string &primary, const std::string &fallback)
{
    try {
        return loadTexture(primary);
    } catch (const std::exception &) {
        return loadTexture(fallback);
    }
}

// IAttachmentDetail wrapper that pins the offscreen attachment to 512x512
// instead of the swapchain extent supplied by RenderManager::CreateRenderPass.
class FixedOffscreenDetail final : public IAttachmentDetail {
public:
    FixedOffscreenDetail() :
        m_inner(SimpleAttachmentDetail::Mode::eOffscreen, vk::Format::eR8G8B8A8Unorm, vk::Format::eD24UnormS8Uint,
                vk::ImageLayout::eShaderReadOnlyOptimal, DependencyPreset::eOffscreen)
    {
    }
    bool isSwapChainSized() const override
    {
        return false;
    }
    RenderPassBlueprint build(uint32_t, uint32_t, vk::SampleCountFlagBits msaa) const override
    {
        return m_inner.build(512, 512, msaa);
    }

private:
    SimpleAttachmentDetail m_inner;
};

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
        throw std::runtime_error("failed to create offscreen sampler");
    }
    return std::shared_ptr<vk::Sampler>(new vk::Sampler(sampler), [device](vk::Sampler *p) {
        if (p) {
            device->destroySampler(*p);
        }
        delete p;
    });
}

// The combined sampler owns the VkSampler via its deleter capture, so the
// sampler stays alive exactly as long as the resource using it.
std::shared_ptr<ShaderAssetGroup> makeCombinedAsset(RenderManager &mgr,
                                                    std::shared_ptr<const IDescriptorSetLayoutGroup> layout,
                                                    const std::vector<vk::ImageView> &offscreenViews,
                                                    uint32_t colorCountPerSet)
{
    if (offscreenViews.empty() || colorCountPerSet == 0) {
        throw std::runtime_error("offscreen render pass exposes no color views");
    }
    const uint32_t setCount = static_cast<uint32_t>(offscreenViews.size()) / colorCountPerSet;
    if (setCount == 0) {
        throw std::runtime_error("offscreen render pass exposes no complete color view set");
    }
    auto asset = mgr.CreateShaderAssetGroup(std::move(layout));
    asset->addShaderSpirvCode("vert",
                              std::vector<uint32_t>(shader::QUAD_VERT_SPV.begin(), shader::QUAD_VERT_SPV.end()));
    asset->addShaderSpirvCode("frag",
                              std::vector<uint32_t>(shader::QUAD_FRAG_SPV.begin(), shader::QUAD_FRAG_SPV.end()));

    auto sampler = makeSampler(mgr.getLogicalDevice());
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        // Views are frame-major: slot `frame` renders into and samples its own
        // offscreen image set, so no two in-flight frames share a target.
        const uint32_t slot = frame % setCount;
        const vk::ImageView view = offscreenViews[slot * colorCountPerSet];
        auto combineDeleter = [sampler](TextureSamplerCombine *p) { delete p; };
        auto combine = std::shared_ptr<TextureSamplerCombine>(
            new TextureSamplerCombine(view, *sampler, vk::ImageLayout::eShaderReadOnlyOptimal), combineDeleter);
        asset->addDescriptorResource(ResourceKey::make_key(ResourceId(0, 0), frame), combine);
    }
    return asset;
}

} // namespace

class Offscreen final : public examples::Example {
public:
    Offscreen() :
        m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f))),
        // The forward/offscreen path has no G-Buffer, so the useful debug views
        // are the screen-space ones: uv gradient, luminance and a 1:1 pixel view.
        m_debugView({DebugViewMode::eFinal, DebugViewMode::eUv, DebugViewMode::eLuminance, DebugViewMode::eNativeScale})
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
        auto texture = loadTextureAuto("assets/textures/awesomeface.png", "build/textures/awesomeface.png");

        // ---- pass A: phong layout (set 0 carries the base-colour texture) --
        auto phongLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        // Pass A samples a real texture so the offscreen target holds
        // texture-mapped albedo: pass B then shows the exact same image, which
        // is the point of this example.
        auto baseColorSet = DescriptorLayoutAtlas::makeSet<GlobalComponent, GlobalComponentTable>(
            0, {GlobalComponent::ebaseColor}, UpdateFrequency::eStatic, true);
        baseColorSet.specs[0] =
            TextureImageSpec{static_cast<uint32_t>(texture.width), static_cast<uint32_t>(texture.height),
                             static_cast<uint32_t>(texture.channels), (texture.mipLevels)};
        auto environmentSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
            1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
        environmentSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};
        auto frameSet = DescriptorLayoutAtlas::makeSet<FrameComponent, FrameComponentTable>(
            2, {FrameComponent::eViewEyePosition, FrameComponent::eLightSource}, UpdateFrequency::eEachFrame, false);
        frameSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(ViewEyePoint)), DataTypes::eCustom};
        frameSet.specs[1] = GBufferSpec{1, static_cast<uint32_t>(sizeof(LightSource)), DataTypes::eCustom};
        phongLayout->setDetails({baseColorSet, environmentSet, frameSet});
        phongLayout->setPushConstant(static_cast<uint32_t>(sizeof(ObjectParams)), vk::ShaderStageFlagBits::eVertex);

        auto vertexInput = std::make_shared<VertexInputAtlas>(
            0,
            std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eColor, VertexComponent::eUV,
                                         VertexComponent::eNormal},
            static_cast<uint32_t>(vertices.size()), 0u, DataTypes::eUnsignedInt, false, 0u);
        m_phongAsset = mgr.CreateShaderAssetGroup(vertexInput, phongLayout);
        m_phongAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::PHONG_VERT_SPV.begin(), shader::PHONG_VERT_SPV.end()));
        m_phongAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::PHONG_FRAG_SPV.begin(), shader::PHONG_FRAG_SPV.end()));

        // ---- pass B: quad layout -------------------------------------------
        auto quadLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto offscreenSet = DescriptorLayoutAtlas::makeSet<InputAttachmentComponent, InputAttachmentComponentTable>(
            0, {InputAttachmentComponent::ebaseColor}, UpdateFrequency::eEachFrame, false);
        quadLayout->setDetails({offscreenSet});
        // Debug View switch lives in quad.frag (32-byte push constant).
        quadLayout->setPushConstant(static_cast<uint32_t>(sizeof(DebugViewPushConstant)),
                                    vk::ShaderStageFlagBits::eFragment);

        // ---- render passes -------------------------------------------------
        m_passA = mgr.CreateRenderPass(std::make_shared<FixedOffscreenDetail>());
        m_passA->createFramebuffers({}, m_passA->extent());
        m_passB = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eDirect, *mgr.getSwapChain()->getImageFormat(), mgr.DefaultDepthFormat()));

        m_quadAsset =
            makeCombinedAsset(mgr, quadLayout, m_passA->offscreenViews(), m_passA->offscreenColorCountPerSet());

        auto phongPipeline = mgr.CreatePipeline(vertexInput, phongLayout, m_phongAsset, m_passA, 0);
        auto emptyVertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                   DataTypes::eUnsignedInt, true, 0u);
        auto quadPipeline = mgr.CreatePipeline(emptyVertexInput, quadLayout, m_quadAsset, m_passB, 0);

        // ---- upload static vertex data -------------------------------------
        auto upload = mgr.UploadSequence();
        auto syncOp = std::make_shared<CmdSyncDevice>(m_phongAsset);
        syncOp->OnUpdateRawData(ResourceTypes::eVertex, vertices);
        syncOp->OnUpdateRawData(ResourceId(0, 0), 0u, texture.pixels);
        upload->submit(syncOp, m_phongAsset);

        m_phongDraw = std::make_shared<CmdOpDrawFrame>(phongPipeline);
        m_quadDraw = std::make_shared<CmdOpDrawFrame>(quadPipeline);
        m_frameSync = std::make_shared<CmdSyncDevice>(m_phongAsset);

        if (m_viewSpecified) {
            m_debugView.select(m_view);
        }
        const examples::RunOptions &run = host.options();
        std::cout << "[debug] press 0..3: final / uv / luminance / native-1:1, P to dump the offscreen image\n"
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
        // Pass A renders into a fixed 512 x 512 target while pass B stretches
        // that square over the whole window, so pass A must use the *window*
        // aspect: the horizontal squash in the offscreen image and the stretch
        // in pass B cancel exactly.  frame.extent is the live swapchain extent.
        auto cameraMatrix = MakeCameraMatrix(*m_camera, frame.extent);
        ViewEyePoint eye{};
        eye.position = MakeEyePoint(*m_camera);
        LightSource light{};
        light.position = glm::vec4(2.0f, 3.0f, 2.0f, 1.0f);
        light.ambient = glm::vec4(0.12f, 0.12f, 0.14f, 1.0f);
        light.diffuse = glm::vec4(0.7f, 0.65f, 0.6f, 1.0f);
        light.specular = glm::vec4(0.9f, 0.9f, 0.85f, 1.0f);
        auto model = MakeSpinningModel(frame.time);

        m_phongDraw->OnUpdateRawData(ResourceId(1, 0), slot, cameraMatrix);
        m_phongDraw->OnUpdateRawData(ResourceId(2, 0), slot, eye);
        m_phongDraw->OnUpdateRawData(ResourceId(2, 1), slot, light);
        m_phongDraw->OnUpdateRawData(ResourceTypes::ePushConst, slot, model);
        // Per-frame: push constant storage is indexed by frame-in-flight.
        m_quadDraw->OnUpdateRawData(ResourceTypes::ePushConst, slot,
                                    m_debugView.pushConstant(frame.extent, vk::Extent2D{512, 512}));

        sequence.record(m_frameSync);
        sequence.recordPass(m_passA, [&]() { sequence.record(m_phongDraw); });
        sequence.recordPass(m_passB, [&]() { sequence.record(m_quadDraw); });
    }

    // P writes the offscreen target itself (before the blit); --dump / --capture
    // / --golden all go through this request.
    std::vector<DumpRequest> captureRequests(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        (void)host;
        const std::vector<vk::Image> &images = m_passA->offscreenImages();
        if (images.empty() || m_passA->offscreenColorCountPerSet() == 0) {
            std::cout << "[dump] offscreen pass exposes no colour image\n";
            return {};
        }
        const uint32_t setCount = static_cast<uint32_t>(images.size()) / m_passA->offscreenColorCountPerSet();
        const uint32_t set = frame.frameInFlight % setCount;

        DumpRequest request;
        request.label = "offscreen-color";
        request.image = images[set];
        request.format = m_passA->offscreenColorFormat(0);
        request.extent = m_passA->extent();
        request.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        request.encoding = DumpEncoding::eColor;
        return {request};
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
    std::shared_ptr<ShaderAssetGroup> m_phongAsset;
    std::shared_ptr<ShaderAssetGroup> m_quadAsset;
    std::shared_ptr<IRenderPass> m_passA;
    std::shared_ptr<IRenderPass> m_passB;
    std::shared_ptr<CmdOpDrawFrame> m_phongDraw;
    std::shared_ptr<CmdOpDrawFrame> m_quadDraw;
    std::shared_ptr<CmdSyncDevice> m_frameSync;
    DebugViewState m_debugView;
    uint32_t m_view = 0;
    bool m_viewSpecified = false;
};

int main(int argc, char **argv)
{
    return examples::Run<Offscreen>(argc, argv, "offscreen");
}
