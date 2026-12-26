// simplest: one render pass (MSAA), one global texture, one camera UBO and a
// per-object model push constant.
//
// Class-based example: Simplest owns the scene resources and answers
// setup / record / verify; AppHost, FrameRunner, DumpService and Run<Simplest>
// provide the window, frame loop, captures and exit codes.
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Camera.h"
#include "Geometry.h"
#include "RenderCommon.h"
#include "TextureLoader.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "ShaderAssetGroup.h"

#include "harness/AppHost.h"
#include "harness/Example.h"
#include "harness/Run.h"

#include "VerifyContext.h"

#include "shader/depth_buffer_frag.hpp"
#include "shader/depth_buffer_vert.hpp"

namespace {

LoadedTexture loadTextureAuto(const std::string &primary, const std::string &fallback)
{
    try {
        return loadTexture(primary);
    } catch (const std::exception &) {
        return loadTexture(fallback);
    }
}

} // namespace

class Simplest final : public examples::Example {
public:
    Simplest() :
        m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f)))
    {
    }

    std::shared_ptr<Camera> camera() const override { return m_camera; }

    void setup(examples::AppHost &host) override
    {
        RenderManager &mgr = host.manager();

        auto vertices = CubeVertices(glm::vec3(1.0f));
        auto texture = loadTextureAuto("assets/textures/awesomeface.png", "build/textures/awesomeface.png");

        // ---- descriptor layout ---------------------------------------------
        auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);

        auto globalSet = DescriptorLayoutAtlas::makeSet<GlobalComponent, GlobalComponentTable>(
            0, {GlobalComponent::ebaseColor}, UpdateFrequency::eStatic, true);
        globalSet.specs[0] = TextureImageSpec{static_cast<uint32_t>(texture.width),
                                              static_cast<uint32_t>(texture.height),
                                              static_cast<uint32_t>(texture.channels), (texture.mipLevels)};

        auto environmentSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
            1, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
        environmentSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(CameraMatrix)), DataTypes::eCustom};

        layout->setDetails({globalSet, environmentSet});
        layout->setPushConstant(static_cast<uint32_t>(sizeof(ObjectParams)), vk::ShaderStageFlagBits::eVertex);

        // ---- vertex input / asset ------------------------------------------
        auto vertexInput = std::make_shared<VertexInputAtlas>(
            0,
            std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eColor, VertexComponent::eUV,
                                         VertexComponent::eNormal},
            static_cast<uint32_t>(vertices.size()), 0u, DataTypes::eUnsignedInt, false, 0u);

        m_asset = mgr.CreateShaderAssetGroup(vertexInput, layout);
        m_asset->addShaderSpirvCode("vert", std::vector<uint32_t>(shader::DEPTH_BUFFER_VERT_SPV.begin(),
                                                                  shader::DEPTH_BUFFER_VERT_SPV.end()));
        m_asset->addShaderSpirvCode("frag", std::vector<uint32_t>(shader::DEPTH_BUFFER_FRAG_SPV.begin(),
                                                                  shader::DEPTH_BUFFER_FRAG_SPV.end()));

        // ---- render pass / pipeline ----------------------------------------
        auto detail = std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eMSAA, *mgr.getSwapChain()->getImageFormat(), mgr.DefaultDepthFormat());
        m_renderPass = mgr.CreateRenderPass(detail);
        auto pipeline = mgr.CreatePipeline(vertexInput, layout, m_asset, m_renderPass, 0);

        // ---- one-shot upload -----------------------------------------------
        auto upload = mgr.UploadSequence();
        auto syncOp = std::make_shared<CmdSyncDevice>(m_asset);
        syncOp->OnUpdateRawData(ResourceTypes::eVertex, vertices);
        syncOp->OnUpdateRawData(ResourceId(0, 0), 0u, texture.pixels);
        upload->submit(syncOp, m_asset);

        m_drawOp = std::make_shared<CmdOpDrawFrame>(pipeline);
        m_frameSync = std::make_shared<CmdSyncDevice>(m_asset);
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        LoopSequence &sequence = host.sequence();
        const uint32_t slot = frame.frameInFlight;
        // The projection follows the live extent from FrameContext, so a resize
        // (swapchain rebuild) never leaves the cube stretched.
        auto cameraMatrix = MakeCameraMatrix(*m_camera, frame.extent);
        auto model = MakeSpinningModel(frame.time);
        m_drawOp->OnUpdateRawData(ResourceId(1, 0), slot, cameraMatrix);
        m_drawOp->OnUpdateRawData(ResourceTypes::ePushConst, slot, model);

        sequence.record(m_frameSync);
        sequence.recordPass(m_renderPass, [&]() { sequence.record(m_drawOp); });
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
            checks.check("capture written", host->dumpsWritten() > 0,
                         "files=" + std::to_string(host->dumpsWritten()));
        }
    }

    void stats(examples::AppHost &host) override
    {
        const examples::RunOptions &run = host.options();
        if (!run.stats) {
            return;
        }
        std::cout << "[stats] frames=" << host.framesPresented();
        if (run.dump || run.capture) {
            std::cout << " dumps=" << host.dumpsWritten();
        }
        std::cout << "\n";
    }

private:
    std::shared_ptr<Camera> m_camera;
    std::shared_ptr<ShaderAssetGroup> m_asset;
    std::shared_ptr<IRenderPass> m_renderPass;
    std::shared_ptr<CmdOpDrawFrame> m_drawOp;
    std::shared_ptr<CmdSyncDevice> m_frameSync;
};

int main(int argc, char **argv)
{
    return examples::Run<Simplest>(argc, argv, "simplest");
}
