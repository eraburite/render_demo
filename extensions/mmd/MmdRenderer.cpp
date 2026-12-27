#include "MmdRenderer.h"

#include "MmdShadow.h"
#include "MmdTexture.h"

#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "ShaderAssetGroup.h"
#include "TextureSamplerCombine.h"

#include "shader/mmd_bg_frag.hpp"
#include "shader/mmd_bg_vert.hpp"
#include "shader/mmd_edge_frag.hpp"
#include "shader/mmd_edge_vert.hpp"
#include "shader/mmd_frag.hpp"
#include "shader/mmd_grid_frag.hpp"
#include "shader/mmd_grid_vert.hpp"
#include "shader/mmd_ground_shadow_frag.hpp"
#include "shader/mmd_ground_shadow_vert.hpp"
#include "shader/mmd_shadow_frag.hpp"
#include "shader/mmd_shadow_geom.hpp"
#include "shader/mmd_shadow_vert.hpp"
#include "shader/mmd_vert.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace mmd {
namespace {

// ---------------------------------------------------------------------------
// UBO 布局（与 shader 中的 SceneBlock / MaterialBlock std140 块逐字节对应）
// ---------------------------------------------------------------------------
struct MaterialBlock {
    alignas(16) glm::vec4 diffuse;    // rgb + 材质 alpha
    alignas(16) glm::vec4 ambient;    // xyz = ambient，w = specularPower
    alignas(16) glm::vec4 specular;   // xyz
    alignas(16) glm::vec4 edgeColor;  // rgba
    alignas(16) glm::vec4 edgeParams; // x = edgeSize
    alignas(16) glm::vec4 modes;      // x texMode，y toonMode，z sphereMode，w 1=MMD 路径
    alignas(16) glm::vec4 flags;      // x shadowReceiver
};
static_assert(sizeof(MaterialBlock) == 7 * 16, "MaterialBlock 必须与 std140 布局一致");

struct SceneBlock {
    alignas(16) glm::mat4 view;
    alignas(16) glm::mat4 proj;
    alignas(16) glm::mat4 model;
    alignas(16) glm::mat4 lightWVP[4];
    alignas(16) glm::mat4 groundShadowMatrix;
    alignas(16) glm::vec4 lightColor;
    alignas(16) glm::vec4 lightDirView;
    alignas(16) glm::vec4 splitPositions; // splits[0..3]
    alignas(16) glm::vec4 splitFar;       // x = splits[4]
    alignas(16) glm::vec4 groundShadowColor;
    alignas(16) glm::vec4 screenSize;   // xy = 尺寸，zw = 1/尺寸
    alignas(16) glm::vec4 shadowParams; // x 自阴影开关，y 深度偏移
    alignas(16) glm::vec4 bgColorTop;
    alignas(16) glm::vec4 bgColorBottom;
    alignas(16) glm::vec4 skinParams; // x = 1 启用 GPU 蒙皮（调用方提供关节矩阵）
};
static_assert(sizeof(SceneBlock) == 8 * 64 + 10 * 16, "SceneBlock 必须与 std140 布局一致");

// 逐顶点数据：主/描边/地面影/阴影四个 pass 共用 64 B 布局。
// 静态模型的 boneIndices/boneWeights 全 0；skinParams.x=0 时着色器直接走原始
// 顶点（与加入蒙皮前逐字节一致），蒙皮模型才读取骨骼属性。
struct ModelVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 texCoord;
    glm::uvec4 boneIndices;
    glm::vec4 boneWeights;
};
static_assert(sizeof(ModelVertex) == 64, "ModelVertex 必须是紧密的 64 字节");

struct GridVertex {
    glm::vec3 position;
    glm::vec3 color;
};
static_assert(sizeof(GridVertex) == 24, "GridVertex 必须是紧密的 24 字节");

// ---------------------------------------------------------------------------
// 自带的 IVertexInputStateGroup 实现（框架的 VertexInputAtlas 在
// examples/common，属于示例层，拓展层不能依赖）。
// ---------------------------------------------------------------------------
class StaticVertexInput final : public IVertexInputStateGroup {
public:
    StaticVertexInput(std::vector<vk::VertexInputAttributeDescription> attributes, uint32_t stride,
                      uint32_t vertexCount, uint32_t indexCount, DataTypes indexType, bool emptyInput,
                      uint32_t drawVertexCount) :
        m_attributes(std::move(attributes)), m_stride(stride), m_vertexCount(vertexCount),
        m_indexCount(indexCount), m_indexType(indexType), m_emptyInput(emptyInput),
        m_drawVertexCount(drawVertexCount)
    {
        rebuild();
    }

    StaticVertexInput(const StaticVertexInput &other) :
        IVertexInputStateGroup(), m_attributes(other.m_attributes), m_stride(other.m_stride),
        m_vertexCount(other.m_vertexCount), m_indexCount(other.m_indexCount), m_indexType(other.m_indexType),
        m_emptyInput(other.m_emptyInput), m_drawVertexCount(other.m_drawVertexCount)
    {
        rebuild();
    }

    vk::PipelineVertexInputStateCreateInfo pipelineVertexInputState() const override { return m_info; }
    uint32_t vertexByteSize() const override { return m_stride; }
    uint32_t vertexCount() const override { return m_vertexCount; }
    uint32_t indexCount() const override { return m_indexCount; }
    DataTypes indexType() const override { return m_indexType; }
    bool hasIndexBuffer() const override { return m_indexCount > 0; }
    bool isEmptyInputState() const override { return m_emptyInput; }
    uint32_t getVertexCount() const override { return m_drawVertexCount; }
    uint32_t drawInstanceCount() const override { return 1; }
    void setDrawInstanceCount(uint32_t) override {}
    std::shared_ptr<IVertexInputStateGroup> sharedClone() const override
    {
        return std::make_shared<StaticVertexInput>(*this);
    }

private:
    void rebuild()
    {
        m_bindings.clear();
        if (!m_emptyInput) {
            vk::VertexInputBindingDescription binding{};
            binding.binding = 0;
            binding.stride = m_stride;
            binding.inputRate = vk::VertexInputRate::eVertex;
            m_bindings.push_back(binding);
        }
        vk::PipelineVertexInputStateCreateInfo info{};
        info.vertexBindingDescriptionCount = static_cast<uint32_t>(m_bindings.size());
        info.pVertexBindingDescriptions = m_bindings.empty() ? nullptr : m_bindings.data();
        info.vertexAttributeDescriptionCount = static_cast<uint32_t>(m_attributes.size());
        info.pVertexAttributeDescriptions = m_attributes.empty() ? nullptr : m_attributes.data();
        m_info = info;
    }

    std::vector<vk::VertexInputBindingDescription> m_bindings;
    std::vector<vk::VertexInputAttributeDescription> m_attributes;
    vk::PipelineVertexInputStateCreateInfo m_info{};
    uint32_t m_stride = 0;
    uint32_t m_vertexCount = 0;
    uint32_t m_indexCount = 0;
    DataTypes m_indexType = DataTypes::eUnsignedInt;
    bool m_emptyInput = false;
    uint32_t m_drawVertexCount = 0;
};

vk::VertexInputAttributeDescription makeAttribute(uint32_t location, vk::Format format, uint32_t offset)
{
    vk::VertexInputAttributeDescription attribute{};
    attribute.location = location;
    attribute.binding = 0;
    attribute.format = format;
    attribute.offset = offset;
    return attribute;
}

// 每个 pass 只声明它真正读取的属性：管线里多余的顶点属性会被验证层报
// “attribute not consumed by vertex shader”。各语义使用固定 location（位置 0、
// 法线 1、UV 2、骨骼索引 3、骨骼权重 4），因此同一套着色器对静态/蒙皮顶点
// 都成立，不声明 UV 的 pass 也不会把后面属性的 location 往前挤。
enum class ModelAttribute {
    ePosition,
    eNormal,
    eTexCoord,
    eBoneIndices,
    eBoneWeights,
};

uint32_t modelAttributeLocation(ModelAttribute component)
{
    switch (component) {
    case ModelAttribute::ePosition:
        return 0;
    case ModelAttribute::eNormal:
        return 1;
    case ModelAttribute::eTexCoord:
        return 2;
    case ModelAttribute::eBoneIndices:
        return 3;
    case ModelAttribute::eBoneWeights:
        return 4;
    }
    return 0;
}

std::shared_ptr<StaticVertexInput> makeModelVertexInput(const std::vector<ModelAttribute> &components,
                                                        uint32_t vertexCount, uint32_t indexCount)
{
    std::vector<vk::VertexInputAttributeDescription> attributes;
    for (const ModelAttribute component : components) {
        const uint32_t location = modelAttributeLocation(component);
        switch (component) {
        case ModelAttribute::ePosition:
            attributes.push_back(makeAttribute(location, vk::Format::eR32G32B32Sfloat,
                                               static_cast<uint32_t>(offsetof(ModelVertex, position))));
            break;
        case ModelAttribute::eNormal:
            attributes.push_back(makeAttribute(location, vk::Format::eR32G32B32Sfloat,
                                               static_cast<uint32_t>(offsetof(ModelVertex, normal))));
            break;
        case ModelAttribute::eTexCoord:
            attributes.push_back(makeAttribute(location, vk::Format::eR32G32Sfloat,
                                               static_cast<uint32_t>(offsetof(ModelVertex, texCoord))));
            break;
        case ModelAttribute::eBoneIndices:
            attributes.push_back(makeAttribute(location, vk::Format::eR32G32B32A32Uint,
                                               static_cast<uint32_t>(offsetof(ModelVertex, boneIndices))));
            break;
        case ModelAttribute::eBoneWeights:
            attributes.push_back(makeAttribute(location, vk::Format::eR32G32B32A32Sfloat,
                                               static_cast<uint32_t>(offsetof(ModelVertex, boneWeights))));
            break;
        }
    }
    return std::make_shared<StaticVertexInput>(std::move(attributes), static_cast<uint32_t>(sizeof(ModelVertex)),
                                               vertexCount, indexCount, DataTypes::eUnsignedInt, false, 0);
}

std::shared_ptr<StaticVertexInput> makeGridVertexInput(uint32_t vertexCount)
{
    std::vector<vk::VertexInputAttributeDescription> attributes = {
        makeAttribute(0, vk::Format::eR32G32B32Sfloat, static_cast<uint32_t>(offsetof(GridVertex, position))),
        makeAttribute(1, vk::Format::eR32G32B32Sfloat, static_cast<uint32_t>(offsetof(GridVertex, color))),
    };
    return std::make_shared<StaticVertexInput>(std::move(attributes), static_cast<uint32_t>(sizeof(GridVertex)),
                                               vertexCount, 0, DataTypes::eUnsignedInt, false, 0);
}

std::shared_ptr<StaticVertexInput> makeEmptyVertexInput(uint32_t drawVertexCount)
{
    return std::make_shared<StaticVertexInput>(std::vector<vk::VertexInputAttributeDescription>{}, 0, 0, 0,
                                               DataTypes::eUnsignedInt, true, drawVertexCount);
}

// ---------------------------------------------------------------------------
// 描述符布局：set 0 = 逐材质静态资源（diffuse / sphere / toon 贴图 + 材质 UBO），
// set 1 = 每帧场景 UBO + 4 层阴影贴图。背景/网格只用到 set 1 的 SceneBlock，
// 所以它们共用一个“空 set 0 + 仅 SceneBlock 的 set 1”布局。
// ---------------------------------------------------------------------------
enum class MmdComponent {
    eDiffuse,
    eSphere,
    eToon,
    eMaterial,
    eScene,
    eShadowMap,
    eJointMatrices,
};
using MmdComponentConfig = DescriptorComponentSpec<MmdComponent>;
inline constexpr auto kMmdComponentTable = std::make_tuple(
    MmdComponentConfig{MmdComponent::eDiffuse, vk::DescriptorType::eCombinedImageSampler, 1,
                       vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eSphere, vk::DescriptorType::eCombinedImageSampler, 1,
                       vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eToon, vk::DescriptorType::eCombinedImageSampler, 1,
                       vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eMaterial, vk::DescriptorType::eUniformBuffer, 1,
                       vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eScene, vk::DescriptorType::eUniformBuffer, 1,
                       vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eGeometry
                           | vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eShadowMap, vk::DescriptorType::eCombinedImageSampler, 1,
                       vk::ShaderStageFlagBits::eFragment},
    MmdComponentConfig{MmdComponent::eJointMatrices, vk::DescriptorType::eStorageBuffer, 1,
                       vk::ShaderStageFlagBits::eVertex});

using MmdLayoutTemplate = DescriptorSetDetailTemplate<MmdComponent, kMmdComponentTable>;

std::shared_ptr<MmdLayoutTemplate> makeMaterialLayout(uint32_t maxFrames, uint32_t jointCapacity)
{
    std::vector<SetDetailConfig<MmdComponent>> sets;
    sets.emplace_back(0,
                      std::vector<MmdComponent>{MmdComponent::eDiffuse, MmdComponent::eSphere,
                                                MmdComponent::eToon, MmdComponent::eMaterial},
                      UpdateFrequency::eStatic, true);
    sets.emplace_back(1,
                      std::vector<MmdComponent>{MmdComponent::eScene, MmdComponent::eShadowMap,
                                                MmdComponent::eJointMatrices},
                      UpdateFrequency::eEachFrame, false);
    auto layout = std::make_shared<MmdLayoutTemplate>(std::move(sets), maxFrames);
    // 绑定序号 = 组件在列表中的位置（见 DescriptorSetDetailTemplate 的构造）。
    layout->setSpec(0, 3, GBufferSpec{1, static_cast<uint32_t>(sizeof(MaterialBlock)), DataTypes::eCustom});
    layout->setSpec(1, 0, GBufferSpec{1, static_cast<uint32_t>(sizeof(SceneBlock)), DataTypes::eCustom});
    // set1 binding2：关节矩阵 SSBO（mat4 数组，std430 步长 64 B）。容量固定为
    // max(1, joints.size())，静态模型也有一份 1 项占位缓冲。
    layout->setSpec(1, 2, GBufferSpec{jointCapacity, static_cast<uint32_t>(sizeof(glm::mat4)), DataTypes::eCustom});
    return layout;
}

std::shared_ptr<MmdLayoutTemplate> makeSceneOnlyLayout(uint32_t maxFrames)
{
    std::vector<SetDetailConfig<MmdComponent>> sets;
    sets.emplace_back(0, std::vector<MmdComponent>{}, UpdateFrequency::eStatic, true);
    sets.emplace_back(1, std::vector<MmdComponent>{MmdComponent::eScene}, UpdateFrequency::eEachFrame, false);
    auto layout = std::make_shared<MmdLayoutTemplate>(std::move(sets), maxFrames);
    layout->setSpec(1, 0, GBufferSpec{1, static_cast<uint32_t>(sizeof(SceneBlock)), DataTypes::eCustom});
    return layout;
}

// ---------------------------------------------------------------------------
// 渲染通道
// ---------------------------------------------------------------------------

// 主 pass：交换链颜色 + 主深度，布局与 examples/common 的
// SimpleAttachmentDetail::eDirect 相同；额外加一条对阴影 pass 深度写入的
// acquire 依赖（与 examples/shadow_mapping 的 ShadowSamplingMainPassDetail 同）。
class MainPassDetail final : public IAttachmentDetail {
public:
    MainPassDetail(vk::Format colorFormat, vk::Format depthFormat, bool sampleShadow,
                   vk::SampleCountFlagBits sampleCount) :
        m_colorFormat(colorFormat), m_depthFormat(depthFormat), m_sampleShadow(sampleShadow),
        m_sampleCount(sampleCount)
    {
    }

    bool isSwapChainSized() const override { return true; }

    RenderPassBlueprint build(uint32_t, uint32_t, vk::SampleCountFlagBits) const override
    {
        RenderPassBlueprint blueprint;
        blueprint.swapChainSized = true;
        blueprint.colorAttachmentCount = 1;
        const vk::SampleCountFlagBits samples = m_sampleCount;
        const bool useResolve = samples != vk::SampleCountFlagBits::e1;
        blueprint.sampleCount = samples;

        vk::AttachmentDescription color{};
        color.format = m_colorFormat;
        color.samples = samples;
        color.loadOp = vk::AttachmentLoadOp::eClear;
        color.storeOp = useResolve ? vk::AttachmentStoreOp::eDontCare : vk::AttachmentStoreOp::eStore;
        color.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        color.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        color.initialLayout = vk::ImageLayout::eUndefined;
        color.finalLayout = useResolve ? vk::ImageLayout::eColorAttachmentOptimal : vk::ImageLayout::ePresentSrcKHR;
        blueprint.attachments.push_back(color);

        vk::AttachmentDescription depth{};
        depth.format = m_depthFormat;
        depth.samples = samples;
        depth.loadOp = vk::AttachmentLoadOp::eClear;
        depth.storeOp = vk::AttachmentStoreOp::eDontCare;
        depth.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        depth.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        depth.initialLayout = vk::ImageLayout::eUndefined;
        depth.finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        blueprint.attachments.push_back(depth);

        SubpassBlueprint subpass;
        subpass.colorAttachments.push_back(vk::AttachmentReference(0, vk::ImageLayout::eColorAttachmentOptimal));
        subpass.depthStencil = vk::AttachmentReference(1, vk::ImageLayout::eDepthStencilAttachmentOptimal);
        if (useResolve) {
            // MSAA 颜色/深度目标由 BasicRenderPass 内部创建（transient），
            // resolve 目标才是交换链图像（finalLayout == ePresentSrcKHR 时
            // BasicRenderPass 会把它接到 swapchain view 上）。
            vk::AttachmentDescription resolve{};
            resolve.format = m_colorFormat;
            resolve.samples = vk::SampleCountFlagBits::e1;
            resolve.loadOp = vk::AttachmentLoadOp::eDontCare;
            resolve.storeOp = vk::AttachmentStoreOp::eStore;
            resolve.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
            resolve.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
            resolve.initialLayout = vk::ImageLayout::eUndefined;
            resolve.finalLayout = vk::ImageLayout::ePresentSrcKHR;
            blueprint.attachments.push_back(resolve);
            subpass.resolveAttachments.push_back(
                vk::AttachmentReference(2, vk::ImageLayout::eColorAttachmentOptimal));
        }
        blueprint.subpasses.push_back(subpass);

        // 与 SimpleAttachmentDetail 的 eSwapChain 依赖预设一致。
        blueprint.dependencies.push_back(vk::SubpassDependency(
            VK_SUBPASS_EXTERNAL, 0, vk::PipelineStageFlagBits::eBottomOfPipe,
            vk::PipelineStageFlagBits::eColorAttachmentOutput | vk::PipelineStageFlagBits::eEarlyFragmentTests,
            vk::AccessFlagBits::eMemoryRead,
            vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite
                | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
            vk::DependencyFlagBits::eByRegion));
        blueprint.dependencies.push_back(vk::SubpassDependency(
            0, VK_SUBPASS_EXTERNAL,
            vk::PipelineStageFlagBits::eColorAttachmentOutput | vk::PipelineStageFlagBits::eLateFragmentTests,
            vk::PipelineStageFlagBits::eBottomOfPipe | vk::PipelineStageFlagBits::eColorAttachmentOutput
                | vk::PipelineStageFlagBits::eEarlyFragmentTests,
            vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite
                | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
            vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eColorAttachmentRead
                | vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
            vk::DependencyFlagBits::eByRegion));
        if (m_sampleShadow) {
            // 阴影 pass 在另一条 render pass 里写深度；交换链预设不提供
            // “外部深度写 -> 本 pass 片元采样”的 acquire。
            blueprint.dependencies.push_back(vk::SubpassDependency(
                VK_SUBPASS_EXTERNAL, 0, vk::PipelineStageFlagBits::eLateFragmentTests,
                vk::PipelineStageFlagBits::eFragmentShader, vk::AccessFlagBits::eDepthStencilAttachmentWrite,
                vk::AccessFlagBits::eShaderRead, vk::DependencyFlagBits::eByRegion));
        }

        // 背景会整屏覆盖颜色，这里清屏色只是兜底（沿用框架示例的默认深色）。
        blueprint.clearValues.push_back(vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.05f, 0.06f, 0.09f, 1.0f})));
        blueprint.clearValues.push_back(vk::ClearValue(vk::ClearDepthStencilValue(1.0f, 0)));
        if (useResolve) {
            blueprint.clearValues.push_back(vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f})));
        }
        return blueprint;
    }

private:
    vk::Format m_colorFormat;
    vk::Format m_depthFormat;
    bool m_sampleShadow = false;
    vk::SampleCountFlagBits m_sampleCount = vk::SampleCountFlagBits::e1;
};

// 自阴影 pass：4 层深度的离屏 2D 数组（几何阶段用 gl_Layer 一次写 4 层），
// 做法与 examples/csm 的 ShadowMapAttachmentDetail 相同。
class ShadowPassDetail final : public IAttachmentDetail {
public:
    ShadowPassDetail(vk::Format depthFormat, uint32_t resolution, uint32_t layers) :
        m_depthFormat(depthFormat), m_resolution(resolution), m_layers(layers)
    {
    }

    bool isSwapChainSized() const override { return false; }

    RenderPassBlueprint build(uint32_t, uint32_t, vk::SampleCountFlagBits) const override
    {
        RenderPassBlueprint blueprint;
        blueprint.swapChainSized = false;
        blueprint.colorAttachmentCount = 0;
        blueprint.sampleCount = vk::SampleCountFlagBits::e1;
        blueprint.layers = m_layers;

        vk::AttachmentDescription depth{};
        depth.format = m_depthFormat;
        depth.samples = vk::SampleCountFlagBits::e1;
        depth.loadOp = vk::AttachmentLoadOp::eClear;
        depth.storeOp = vk::AttachmentStoreOp::eStore;
        depth.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        depth.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        depth.initialLayout = vk::ImageLayout::eUndefined;
        depth.finalLayout = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
        blueprint.attachments.push_back(depth);

        OffscreenTargetSpec target;
        target.attachmentIndex = 0;
        target.format = m_depthFormat;
        target.extraUsage = vk::ImageUsageFlagBits::eSampled;
        target.fixedSize = true;
        target.width = m_resolution;
        target.height = m_resolution;
        target.layers = m_layers;
        blueprint.offscreenTargets.push_back(target);

        SubpassBlueprint subpass;
        subpass.depthStencil = vk::AttachmentReference(0, vk::ImageLayout::eDepthStencilAttachmentOptimal);
        blueprint.subpasses.push_back(subpass);

        const auto depthWrite = vk::AccessFlagBits::eDepthStencilAttachmentWrite;
        blueprint.dependencies.push_back(vk::SubpassDependency(
            VK_SUBPASS_EXTERNAL, 0, vk::PipelineStageFlagBits::eLateFragmentTests,
            vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
            depthWrite, depthWrite | vk::AccessFlagBits::eDepthStencilAttachmentRead,
            vk::DependencyFlagBits::eByRegion));
        blueprint.dependencies.push_back(vk::SubpassDependency(
            0, VK_SUBPASS_EXTERNAL, vk::PipelineStageFlagBits::eLateFragmentTests,
            vk::PipelineStageFlagBits::eFragmentShader, depthWrite, vk::AccessFlagBits::eShaderRead,
            vk::DependencyFlagBits::eByRegion));

        blueprint.clearValues.push_back(vk::ClearValue(vk::ClearDepthStencilValue(1.0f, 0)));
        return blueprint;
    }

private:
    vk::Format m_depthFormat;
    uint32_t m_resolution = 1;
    uint32_t m_layers = 1;
};

// 与 saba ShadowMap 相同的硬件比较采样：GL_LINEAR（2x2 比较 PCF）、
// CLAMP_TO_BORDER 白色边界、比较函数 GL_LESS（对应 Vulkan eLess）。
// 若设备不支持该深度格式的线性过滤采样，退化为 NEAREST（saba 的 GL_LINEAR
// 退化形态），不直接报错。
std::shared_ptr<vk::Sampler> makeShadowSampler(const std::shared_ptr<RenderManager> &manager, vk::Format depthFormat)
{
    const vk::FormatProperties formatProperties = manager->getPhysicalDevice()->getFormatProperties(depthFormat);
    const bool linearFilter = (formatProperties.optimalTilingFeatures
                               & vk::FormatFeatureFlagBits::eSampledImageFilterLinear) != vk::FormatFeatureFlags{};

    vk::SamplerCreateInfo info{};
    info.magFilter = linearFilter ? vk::Filter::eLinear : vk::Filter::eNearest;
    info.minFilter = linearFilter ? vk::Filter::eLinear : vk::Filter::eNearest;
    info.mipmapMode = vk::SamplerMipmapMode::eNearest;
    info.addressModeU = vk::SamplerAddressMode::eClampToBorder;
    info.addressModeV = vk::SamplerAddressMode::eClampToBorder;
    info.addressModeW = vk::SamplerAddressMode::eClampToBorder;
    info.borderColor = vk::BorderColor::eFloatOpaqueWhite;
    info.anisotropyEnable = VK_FALSE;
    info.compareEnable = VK_TRUE;
    info.compareOp = vk::CompareOp::eLess;
    info.minLod = 0.0f;
    info.maxLod = 0.0f;

    const std::shared_ptr<vk::Device> device = manager->getLogicalDevice();
    vk::Sampler sampler{};
    if (device->createSampler(&info, nullptr, &sampler) != vk::Result::eSuccess) {
        throw std::runtime_error("mmd: failed to create the shadow comparison sampler");
    }
    return std::shared_ptr<vk::Sampler>(new vk::Sampler(sampler), [device](vk::Sampler *pointer) {
        if (pointer != nullptr) {
            if (*pointer) {
                device->destroySampler(*pointer);
            }
            delete pointer;
        }
    });
}

// saba Grid::Initialize 的顶点表：轴线加粗（0.8），每 bold 条网格线加粗，
// 其余 0.5；gridCount = 10，bold = 5，gridSize = 场景单位尺度。
std::vector<GridVertex> buildGridVertices(float gridSize)
{
    constexpr int kGridCount = 10;
    constexpr int kBold = 5;
    const float gridLen = gridSize * static_cast<float>(kGridCount);
    const glm::vec3 lineColor(0.5f);
    const glm::vec3 boldColor(0.8f);

    std::vector<GridVertex> vertices;
    auto addSegment = [&vertices](const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &color) {
        vertices.push_back(GridVertex{a, color});
        vertices.push_back(GridVertex{b, color});
    };

    addSegment(glm::vec3(0.0f, 0.0f, gridLen), glm::vec3(0.0f, 0.0f, -gridLen), boldColor);
    addSegment(glm::vec3(gridLen, 0.0f, 0.0f), glm::vec3(-gridLen, 0.0f, 0.0f), boldColor);
    for (int grid = 1; grid < kGridCount + 1; ++grid) {
        const glm::vec3 color = ((grid % kBold) == 0 || grid == kGridCount) ? boldColor : lineColor;
        const float g = static_cast<float>(grid) * gridSize;
        addSegment(glm::vec3(g, 0.0f, gridLen), glm::vec3(g, 0.0f, -gridLen), color);
        addSegment(glm::vec3(-g, 0.0f, gridLen), glm::vec3(-g, 0.0f, -gridLen), color);
        addSegment(glm::vec3(gridLen, 0.0f, g), glm::vec3(-gridLen, 0.0f, g), color);
        addSegment(glm::vec3(gridLen, 0.0f, -g), glm::vec3(-gridLen, 0.0f, -g), color);
    }
    return vertices;
}

std::shared_ptr<GraphicsPipeline> createPipeline(const std::shared_ptr<RenderManager> &manager,
                                                 const std::shared_ptr<IVertexInputStateGroup> &vertexInput,
                                                 const std::shared_ptr<const IDescriptorSetLayoutGroup> &layout,
                                                 const std::shared_ptr<ShaderAssetGroup> &asset,
                                                 const std::shared_ptr<IRenderPass> &renderPass,
                                                 GraphicsPipelineConfig config)
{
    return manager->CreatePipeline(vertexInput, layout, asset, renderPass, 0, std::move(config));
}

// 请求的 MSAA 采样数按 8 -> 4 -> 2 -> 1 降级到设备颜色/深度都支持的值。
vk::SampleCountFlagBits chooseSampleCount(const std::shared_ptr<RenderManager> &manager, uint32_t requested)
{
    const vk::PhysicalDeviceLimits &limits = manager->deviceProperties().limits;
    const vk::SampleCountFlags supported = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts;
    const auto has = [supported](vk::SampleCountFlagBits flag) { return (supported & flag) != vk::SampleCountFlags{}; };
    if (requested >= 8 && has(vk::SampleCountFlagBits::e8)) {
        return vk::SampleCountFlagBits::e8;
    }
    if (requested >= 4 && has(vk::SampleCountFlagBits::e4)) {
        return vk::SampleCountFlagBits::e4;
    }
    if (requested >= 2 && has(vk::SampleCountFlagBits::e2)) {
        return vk::SampleCountFlagBits::e2;
    }
    return vk::SampleCountFlagBits::e1;
}

template <std::size_t N>
std::vector<uint32_t> toVector(const std::array<uint32_t, N> &spirv)
{
    return std::vector<uint32_t>(spirv.begin(), spirv.end());
}

} // namespace

// ---------------------------------------------------------------------------
// Framing
// ---------------------------------------------------------------------------
Framing computeFraming(const Model &model)
{
    return computeFraming(model.minBounds, model.maxBounds);
}

Framing computeFraming(const glm::vec3 &minBounds, const glm::vec3 &maxBounds)
{
    Framing framing;
    const glm::vec3 low = minBounds;
    const glm::vec3 high = maxBounds;
    framing.center = (low + high) * 0.5f;
    float radius = glm::length(high - framing.center);
    if (!(radius > 1.0e-6f)) {
        radius = 1.0f;
    }
    framing.radius = radius;

    // saba Camera::Initialize(center, radius)：eye = center + (0.5, 0.5, 1)*radius*5，
    // fovY = 30°，near/far = radius * {0.01, 100}。
    framing.eye = framing.center + glm::vec3(0.5f, 0.5f, 1.0f) * radius * 5.0f;
    const glm::vec3 front = glm::normalize(framing.center - framing.eye);
    framing.yawDegrees = glm::degrees(std::atan2(front.z, front.x));
    framing.pitchDegrees = glm::degrees(std::asin(std::clamp(front.y, -1.0f, 1.0f)));
    framing.fovYDegrees = 30.0f;
    framing.nearClip = radius * 0.01f;
    framing.farClip = radius * 100.0f;

    // saba Viewer::AdjustSceneUnitScale：让 unitScale <= radius <= unitScale * 10。
    float unitScale = 1.0f;
    if (radius < 1.0f) {
        while (!(unitScale <= radius && radius <= unitScale * 10.0f)) {
            unitScale /= 10.0f;
        }
    } else {
        while (!(unitScale <= radius && radius <= unitScale * 10.0f)) {
            unitScale *= 10.0f;
        }
    }
    framing.gridUnitScale = unitScale;
    return framing;
}

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------
struct MmdRenderer::Impl {
    struct MaterialGpu {
        int materialIndex = -1;
        bool bothFace = false;
        bool edgeEnabled = false;
        bool groundShadowEnabled = false;
        bool shadowCaster = false;
        MaterialBlock block{};
        std::shared_ptr<ShaderAssetGroup> asset;
        std::shared_ptr<CmdOpDrawFrame> mainDraw;
        std::shared_ptr<CmdOpDrawFrame> edgeDraw;
        std::shared_ptr<CmdOpDrawFrame> groundShadowDraw;
        std::shared_ptr<CmdOpDrawFrame> shadowDraw;
        std::shared_ptr<CmdSyncDevice> frameSync;
    };

    std::shared_ptr<RenderManager> manager;
    ViewConfig config;
    Framing framing;
    glm::mat4 groundShadowMatrix{1.0f};
    // GPU 蒙皮：skinJointCount = 模型 skin 的关节数（非蒙皮模型为 0），
    // jointCapacity = 关节 SSBO 的 mat4 槽位数（至少 1，静态模型放单位矩阵）。
    uint32_t skinJointCount = 0;
    uint32_t jointCapacity = 1;

    // 声明顺序即销毁顺序的反向：sampler / pass 先于使用它们的 asset 声明，
    // 保证 asset 里的 TextureSamplerCombine 释放前采样器和视图都还活着。
    std::shared_ptr<vk::Sampler> shadowSampler;
    std::shared_ptr<IRenderPass> shadowPass;
    std::shared_ptr<IRenderPass> mainPass;

    std::shared_ptr<IDeviceResource> whiteTexture;
    // Model::images 下标 -> 共享的 GPU 贴图。saba 的贴图缓存按文件名只建一个
    // GL 纹理对象：任一材质把它当独立 toon 采样时会对该对象设置
    // GL_CLAMP_TO_EDGE，且状态跨材质/跨帧保留。因此这里也是每图一份，凡被
    // 当作 toon 用过的贴图整体用 CLAMP_TO_EDGE（例如甘雨的 服.png 同时是
    // 服/腰饰/裙摆等材质的漫反射贴图和 二重 的独立 toon，saba 里它最终是
    // clamp，若按“漫反射 repeat / toon clamp”拆成两份会与 saba 差出整片色块）。
    std::map<int, std::shared_ptr<IDeviceResource>> textures;
    std::set<int> clampTextures;

    std::vector<MaterialGpu> materials;

    std::shared_ptr<ShaderAssetGroup> bgAsset;
    std::shared_ptr<CmdOpDrawFrame> bgDraw;
    std::shared_ptr<CmdSyncDevice> bgSync;
    std::shared_ptr<ShaderAssetGroup> gridAsset;
    std::shared_ptr<CmdOpDrawFrame> gridDraw;
    std::shared_ptr<CmdSyncDevice> gridSync;

    std::shared_ptr<IDeviceResource> textureFor(const Model &model, int imageIndex)
    {
        if (imageIndex < 0 || imageIndex >= static_cast<int>(model.images.size())) {
            return whiteTexture;
        }
        const auto cached = textures.find(imageIndex);
        if (cached != textures.end()) {
            return cached->second;
        }
        const ::TextureImage &image = model.images[static_cast<size_t>(imageIndex)];
        if (image.width <= 0 || image.height <= 0 || image.pixels.empty()) {
            return whiteTexture;
        }
        const size_t expected = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4;
        if (image.pixels.size() < expected) {
            return whiteTexture;
        }
        const bool clampToEdge = clampTextures.find(imageIndex) != clampTextures.end();
        std::shared_ptr<IDeviceResource> texture =
            createTextureResource(manager, image.pixels.data(), image.pixels.size(), static_cast<uint32_t>(image.width),
                                  static_cast<uint32_t>(image.height), std::max(1u, image.mipLevels), clampToEdge);
        textures.emplace(imageIndex, texture);
        return texture;
    }

    // 为一张 asset 注册 set 1 的阴影贴图描述符（逐 in-flight frame 一张视图）。
    void bindShadowMap(ShaderAssetGroup &asset) const
    {
        if (!shadowSampler || !shadowPass) {
            return;
        }
        const uint32_t frames = manager->maxFramesInFlight();
        const uint32_t slots = shadowPass->framebufferCount();
        for (uint32_t frame = 0; frame < frames; ++frame) {
            const uint32_t slot = slots > 0 ? (frame % slots) : frame;
            const vk::ImageView view = shadowPass->depthStencilView(slot);
            if (!view) {
                throw std::runtime_error("mmd: shadow pass exposes no depth view");
            }
            auto combine = std::make_shared<TextureSamplerCombine>(view, *shadowSampler,
                                                                   vk::ImageLayout::eDepthStencilReadOnlyOptimal);
            asset.addDescriptorResource(ResourceKey::make_key(ResourceId(1, 1), frame), combine);
        }
    }
};

// ---------------------------------------------------------------------------
// MmdRenderer
// ---------------------------------------------------------------------------
MmdRenderer::MmdRenderer(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{
}

MmdRenderer::~MmdRenderer() = default;

const Framing &MmdRenderer::framing() const
{
    return m_impl->framing;
}

std::shared_ptr<IRenderPass> MmdRenderer::mainPass() const
{
    return m_impl->mainPass;
}

std::shared_ptr<IRenderPass> MmdRenderer::shadowPass() const
{
    return m_impl->shadowPass;
}

std::shared_ptr<MmdRenderer> MmdRenderer::Create(const std::shared_ptr<RenderManager> &manager, const Model &model,
                                                 const ViewConfig &config)
{
    if (!manager) {
        throw std::runtime_error("mmd: MmdRenderer::Create needs a RenderManager");
    }
    if (config.enableSelfShadow && !manager->deviceRequirement().geometryShader) {
        throw std::runtime_error(
            "mmd: 自阴影需要几何阶段写 gl_Layer，请把 DeviceRequirement::geometryShader 置为 true");
    }

    auto impl = std::make_unique<Impl>();
    impl->manager = manager;
    impl->config = config;
    impl->framing = config.useFramingBounds ? computeFraming(config.framingMinBounds, config.framingMaxBounds)
                                            : computeFraming(model);
    impl->groundShadowMatrix = computeGroundShadowMatrix(config.lightDirection);

    const vk::Format depthFormat = manager->DefaultDepthFormat();
    const vk::Format colorFormat = *manager->getSwapChain()->getImageFormat();
    const uint32_t maxFrames = manager->maxFramesInFlight();

    // ----- 阴影 pass（即使关闭自阴影也建好，用于绑定一张合法的深度视图）-----
    auto shadowDetail = std::make_shared<ShadowPassDetail>(depthFormat, config.shadowMapResolution, kCascadeCount);
    impl->shadowPass = manager->CreateRenderPass(shadowDetail);
    impl->shadowPass->createFramebuffers({}, impl->shadowPass->extent());
    impl->shadowSampler = makeShadowSampler(manager, depthFormat);

    // ----- 主 pass ------------------------------------------------------------
    // 阴影 pass 每帧都会录制（关闭自阴影时是只清屏的空 pass，用于把阴影图
    // 转换到 DEPTH_STENCIL_READ_ONLY_OPTIMAL，描述符绑定的布局才合法），所以
    // acquire 依赖恒需要。
    const vk::SampleCountFlagBits sampleCount = chooseSampleCount(manager, config.msaaSamples);
    auto mainDetail = std::make_shared<MainPassDetail>(colorFormat, depthFormat, true, sampleCount);
    impl->mainPass = manager->CreateRenderPass(mainDetail);

    // ----- 共享贴图：1x1 白色兜底 ---------------------------------------------
    const uint8_t whitePixel[4] = {255, 255, 255, 255};
    impl->whiteTexture = createTextureResource(manager, whitePixel, sizeof(whitePixel), 1, 1, 1, false);

    // ----- 描述符布局 ---------------------------------------------------------
    const bool skinnedModel = model.isSkinned();
    impl->skinJointCount = skinnedModel ? static_cast<uint32_t>(model.skins[0].joints.size()) : 0u;
    impl->jointCapacity = std::max(1u, impl->skinJointCount);
    auto materialLayout = makeMaterialLayout(maxFrames, impl->jointCapacity);
    auto sceneLayout = makeSceneOnlyLayout(maxFrames);

    // ----- 顶点/索引数据（与模型顶点同序，按材质分桶成索引窗口）-------------
    std::vector<ModelVertex> vertices(model.vertices.size());
    for (size_t i = 0; i < model.vertices.size(); ++i) {
        const MeshVertex &src = model.vertices[i];
        vertices[i] = ModelVertex{src.position, src.normal, src.texCoord,
                                  skinnedModel ? model.boneIndices[i] : glm::uvec4(0u),
                                  skinnedModel ? model.boneWeights[i] : glm::vec4(0.0f)};
    }
    const std::vector<uint32_t> &indices = model.indices;

    std::map<int, std::vector<DrawRange>> batches;
    for (const Mesh &mesh : model.meshes) {
        for (const Primitive &primitive : mesh.primitives) {
            if (primitive.indexCount == 0 || primitive.firstIndex >= indices.size()) {
                continue;
            }
            const uint32_t begin = primitive.firstIndex;
            const uint32_t end = std::min<uint32_t>(begin + primitive.indexCount,
                                                    static_cast<uint32_t>(indices.size()));
            if (end <= begin) {
                continue;
            }
            DrawRange range;
            range.firstIndex = begin;
            range.indexCount = end - begin;
            batches[primitive.materialIndex].push_back(range);
        }
    }
    if (batches.empty() && !indices.empty()) {
        DrawRange range;
        range.firstIndex = 0;
        range.indexCount = static_cast<uint32_t>(indices.size());
        batches[-1].push_back(range);
    }
    if (batches.empty()) {
        throw std::runtime_error("mmd: model has no drawable primitives");
    }

    // saba 里 toon 贴图采样时会把共享 GL 纹理对象的 wrap 设成 CLAMP_TO_EDGE，
    // 先把所有被当作 toon 用过的图片记下来（见 Impl::textures 的说明）。
    for (const Material &material : model.materials) {
        const MmdMaterial &materialMmd = material.mmd;
        if (materialMmd.present && materialMmd.toonMode != 0 && materialMmd.toonTexture >= 0) {
            impl->clampTextures.insert(materialMmd.toonTexture);
        }
    }

    auto upload = manager->UploadSequence();
    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
    const uint32_t indexCount = static_cast<uint32_t>(indices.size());
    const auto mainVertexInput =
        makeModelVertexInput({ModelAttribute::ePosition, ModelAttribute::eNormal, ModelAttribute::eTexCoord,
                              ModelAttribute::eBoneIndices, ModelAttribute::eBoneWeights},
                             vertexCount, indexCount);
    const auto edgeVertexInput =
        makeModelVertexInput({ModelAttribute::ePosition, ModelAttribute::eNormal, ModelAttribute::eBoneIndices,
                              ModelAttribute::eBoneWeights},
                             vertexCount, indexCount);
    const auto positionOnlyVertexInput =
        makeModelVertexInput({ModelAttribute::ePosition, ModelAttribute::eBoneIndices, ModelAttribute::eBoneWeights},
                             vertexCount, indexCount);

    // ----- 逐材质 asset / 管线 -------------------------------------------------
    for (const auto &[materialIndex, ranges] : batches) {
        const Material *material = (materialIndex >= 0 && materialIndex < static_cast<int>(model.materials.size()))
                                       ? &model.materials[static_cast<size_t>(materialIndex)]
                                       : nullptr;
        const MmdMaterial &mmd = material ? material->mmd : MmdMaterial{};
        const bool isMmd = mmd.present;

        Impl::MaterialGpu gpu;
        gpu.materialIndex = materialIndex;
        gpu.bothFace = mmd.bothFace;

        // MaterialBlock：MMD 材质按 saba 语义填；非 MMD 材质退化为 Lambert。
        MaterialBlock &block = gpu.block;
        block = MaterialBlock{};
        if (material != nullptr) {
            block.diffuse = material->baseColorFactor;
        } else {
            block.diffuse = glm::vec4(1.0f);
        }
        const int diffuseIndex = material ? material->baseColorTexture : -1;
        if (isMmd) {
            block.ambient = glm::vec4(mmd.ambient, mmd.specularPower);
            block.specular = glm::vec4(mmd.specular, 0.0f);
            block.edgeColor = mmd.edgeColor;
            block.edgeParams = glm::vec4(mmd.edgeSize, 0.0f, 0.0f, 0.0f);
            const float toonMode = (mmd.toonMode != 0 && mmd.toonTexture >= 0) ? 1.0f : 0.0f;
            const float sphereMode = (mmd.sphereMode != 0 && mmd.sphereTexture >= 0)
                                         ? static_cast<float>(mmd.sphereMode) : 0.0f;
            block.modes = glm::vec4(diffuseIndex >= 0 ? 2.0f : 0.0f, toonMode, sphereMode, 1.0f);
            block.flags = glm::vec4(mmd.shadowReceiver ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        } else {
            block.ambient = glm::vec4(0.2f, 0.2f, 0.2f, 0.0f);
            block.specular = glm::vec4(0.0f);
            block.edgeColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            block.edgeParams = glm::vec4(0.0f);
            block.modes = glm::vec4(diffuseIndex >= 0 ? 2.0f : 0.0f, 0.0f, 0.0f, 0.0f);
            block.flags = glm::vec4(0.0f);
        }

        gpu.asset = manager->CreateShaderAssetGroup(materialLayout);
        ShaderAssetGroup &asset = *gpu.asset;

        // 贴图描述符：缺失时绑定共享的 1x1 白色贴图（shader 不会采样未启用的槽）。
        std::shared_ptr<IDeviceResource> diffuseTex = impl->textureFor(model, diffuseIndex);
        std::shared_ptr<IDeviceResource> sphereTex = isMmd ? impl->textureFor(model, mmd.sphereTexture) : impl->whiteTexture;
        std::shared_ptr<IDeviceResource> toonTex = isMmd ? impl->textureFor(model, mmd.toonTexture) : impl->whiteTexture;
        asset.addDescriptorResource(ResourceKey::make_key(ResourceId(0, 0), 0), diffuseTex);
        asset.addDescriptorResource(ResourceKey::make_key(ResourceId(0, 1), 0), sphereTex);
        asset.addDescriptorResource(ResourceKey::make_key(ResourceId(0, 2), 0), toonTex);
        impl->bindShadowMap(asset);

        // 着色器代码：一个 asset 承载该材质的全部 pass 管线。
        asset.addShaderSpirvCode("main_vert", toVector(mmd_shader::MMD_VERT_SPV));
        asset.addShaderSpirvCode("main_frag", toVector(mmd_shader::MMD_FRAG_SPV));
        asset.addShaderSpirvCode("edge_vert", toVector(mmd_shader::MMD_EDGE_VERT_SPV));
        asset.addShaderSpirvCode("edge_frag", toVector(mmd_shader::MMD_EDGE_FRAG_SPV));
        asset.addShaderSpirvCode("ground_vert", toVector(mmd_shader::MMD_GROUND_SHADOW_VERT_SPV));
        asset.addShaderSpirvCode("ground_frag", toVector(mmd_shader::MMD_GROUND_SHADOW_FRAG_SPV));
        asset.addShaderSpirvCode("shadow_vert", toVector(mmd_shader::MMD_SHADOW_VERT_SPV));
        asset.addShaderSpirvCode("shadow_geom", toVector(mmd_shader::MMD_SHADOW_GEOM_SPV));
        asset.addShaderSpirvCode("shadow_frag", toVector(mmd_shader::MMD_SHADOW_FRAG_SPV));

        const vk::CullModeFlags meshCull =
            mmd.bothFace ? vk::CullModeFlagBits::eNone : vk::CullModeFlagBits::eBack;

        // 主 pass：saba 所有材质都开混合（alpha = 1 时等价于覆盖）。
        GraphicsPipelineConfig mainConfig;
        mainConfig.stages = {{"main_vert", vk::ShaderStageFlagBits::eVertex},
                             {"main_frag", vk::ShaderStageFlagBits::eFragment}};
        mainConfig.cullMode = meshCull;
        mainConfig.depthCompareOp = vk::CompareOp::eLess;
        mainConfig.depthWriteEnable = true;
        mainConfig.blendEnable = true;
        auto mainPipeline = createPipeline(manager, mainVertexInput, materialLayout, gpu.asset, impl->mainPass,
                                           std::move(mainConfig));
        gpu.mainDraw = std::make_shared<CmdOpDrawFrame>(mainPipeline);
        gpu.mainDraw->setDrawRanges(ranges);

        // 描边：正面剔除 + 混合（saba mmd_edge）。
        if (config.enableEdge && isMmd && mmd.edgeEnabled) {
            gpu.edgeEnabled = true;
            GraphicsPipelineConfig edgeConfig;
            edgeConfig.stages = {{"edge_vert", vk::ShaderStageFlagBits::eVertex},
                                 {"edge_frag", vk::ShaderStageFlagBits::eFragment}};
            edgeConfig.cullMode = vk::CullModeFlagBits::eFront;
            edgeConfig.depthCompareOp = vk::CompareOp::eLess;
            edgeConfig.depthWriteEnable = true;
            edgeConfig.blendEnable = true;
            auto edgePipeline = createPipeline(manager, edgeVertexInput, materialLayout, gpu.asset, impl->mainPass,
                                               std::move(edgeConfig));
            gpu.edgeDraw = std::make_shared<CmdOpDrawFrame>(edgePipeline);
            gpu.edgeDraw->setDrawRanges(ranges);
        }

        // 地面投影影：默认 alpha = 1 不混合（saba 只在 alpha < 1 时开混合/模板）。
        if (config.enableGroundShadow && isMmd && mmd.groundShadow && block.diffuse.a != 0.0f) {
            gpu.groundShadowEnabled = true;
            GraphicsPipelineConfig groundConfig;
            groundConfig.stages = {{"ground_vert", vk::ShaderStageFlagBits::eVertex},
                                   {"ground_frag", vk::ShaderStageFlagBits::eFragment}};
            groundConfig.cullMode = vk::CullModeFlagBits::eNone;
            groundConfig.depthCompareOp = vk::CompareOp::eLess;
            groundConfig.depthWriteEnable = true;
            groundConfig.blendEnable = config.groundShadowColor.a < 1.0f;
            auto groundPipeline = createPipeline(manager, positionOnlyVertexInput, materialLayout, gpu.asset,
                                                 impl->mainPass, std::move(groundConfig));
            gpu.groundShadowDraw = std::make_shared<CmdOpDrawFrame>(groundPipeline);
            gpu.groundShadowDraw->setDrawRanges(ranges);
        }

        // 自阴影深度：只画 shadowCaster 材质。
        if (config.enableSelfShadow && isMmd && mmd.shadowCaster && block.diffuse.a != 0.0f) {
            gpu.shadowCaster = true;
            GraphicsPipelineConfig shadowConfig;
            shadowConfig.stages = {{"shadow_vert", vk::ShaderStageFlagBits::eVertex},
                                   {"shadow_geom", vk::ShaderStageFlagBits::eGeometry},
                                   {"shadow_frag", vk::ShaderStageFlagBits::eFragment}};
            shadowConfig.cullMode = meshCull;
            shadowConfig.depthCompareOp = vk::CompareOp::eLess;
            shadowConfig.depthWriteEnable = true;
            auto shadowPipeline = createPipeline(manager, positionOnlyVertexInput, materialLayout, gpu.asset,
                                                 impl->shadowPass, std::move(shadowConfig));
            gpu.shadowDraw = std::make_shared<CmdOpDrawFrame>(shadowPipeline);
            gpu.shadowDraw->setDrawRanges(ranges);
        }

        gpu.frameSync = std::make_shared<CmdSyncDevice>(gpu.asset);
        impl->materials.push_back(std::move(gpu));
    }

    // ----- 上传：几何 / 材质 UBO / 去重后的贴图（首次注册它的 asset 负责上传）----
    for (Impl::MaterialGpu &gpu : impl->materials) {
        auto sync = std::make_shared<CmdSyncDevice>(gpu.asset);
        sync->OnUpdateRawData(ResourceTypes::eVertex, vertices);
        sync->OnUpdateRawData(ResourceTypes::eIndex, indices);
        sync->OnUpdateRawData(ResourceId(0, 3), 0u, gpu.block);
        upload->submit(sync, gpu.asset);
    }

    // ----- 背景（全屏三角形，无顶点缓冲）--------------------------------------
    if (config.enableBackground) {
        impl->bgAsset = manager->CreateShaderAssetGroup(sceneLayout);
        impl->bgAsset->addShaderSpirvCode("bg_vert", toVector(mmd_shader::MMD_BG_VERT_SPV));
        impl->bgAsset->addShaderSpirvCode("bg_frag", toVector(mmd_shader::MMD_BG_FRAG_SPV));
        GraphicsPipelineConfig bgConfig;
        bgConfig.stages = {{"bg_vert", vk::ShaderStageFlagBits::eVertex},
                           {"bg_frag", vk::ShaderStageFlagBits::eFragment}};
        bgConfig.depthTestEnable = false;
        bgConfig.depthWriteEnable = false;
        bgConfig.cullMode = vk::CullModeFlagBits::eNone;
        bgConfig.blendEnable = false;
        auto bgPipeline = createPipeline(manager, makeEmptyVertexInput(3), sceneLayout, impl->bgAsset,
                                         impl->mainPass, std::move(bgConfig));
        impl->bgDraw = std::make_shared<CmdOpDrawFrame>(bgPipeline);
        impl->bgSync = std::make_shared<CmdSyncDevice>(impl->bgAsset);
        upload->submit(impl->bgSync, impl->bgAsset);
    }

    // ----- 地面网格（线列表，顶点色）------------------------------------------
    if (config.enableGrid) {
        const std::vector<GridVertex> gridVertices = buildGridVertices(impl->framing.gridUnitScale);
        impl->gridAsset = manager->CreateShaderAssetGroup(sceneLayout);
        impl->gridAsset->addShaderSpirvCode("grid_vert", toVector(mmd_shader::MMD_GRID_VERT_SPV));
        impl->gridAsset->addShaderSpirvCode("grid_frag", toVector(mmd_shader::MMD_GRID_FRAG_SPV));
        GraphicsPipelineConfig gridConfig;
        gridConfig.stages = {{"grid_vert", vk::ShaderStageFlagBits::eVertex},
                             {"grid_frag", vk::ShaderStageFlagBits::eFragment}};
        gridConfig.topology = vk::PrimitiveTopology::eLineList;
        gridConfig.cullMode = vk::CullModeFlagBits::eNone;
        gridConfig.depthCompareOp = vk::CompareOp::eLess;
        gridConfig.depthWriteEnable = true;
        gridConfig.blendEnable = false;
        auto gridPipeline = createPipeline(manager, makeGridVertexInput(static_cast<uint32_t>(gridVertices.size())),
                                           sceneLayout, impl->gridAsset, impl->mainPass, std::move(gridConfig));
        impl->gridDraw = std::make_shared<CmdOpDrawFrame>(gridPipeline);
        impl->gridSync = std::make_shared<CmdSyncDevice>(impl->gridAsset);
        impl->gridSync->OnUpdateRawData(ResourceTypes::eVertex, gridVertices);
        upload->submit(impl->gridSync, impl->gridAsset);
    }

    return std::shared_ptr<MmdRenderer>(new MmdRenderer(std::move(impl)));
}

void MmdRenderer::UpdateFrame(uint32_t frameInFlight, const glm::mat4 &view, float aspect,
                              const glm::mat4 &modelMatrix, std::span<const glm::mat4> jointMatrices)
{
    Impl &impl = *m_impl;
    const bool skinningEnabled = !jointMatrices.empty();
    if (skinningEnabled) {
        if (impl.skinJointCount == 0) {
            throw std::runtime_error("mmd: joint matrices supplied for a model without skinning data");
        }
        if (jointMatrices.size() != impl.skinJointCount) {
            throw std::runtime_error("mmd: expected " + std::to_string(impl.skinJointCount)
                                     + " joint matrix/matrices, got " + std::to_string(jointMatrices.size()));
        }
    }
    // 绑定姿态（或静态模型）时上传单位矩阵占位：skinParams.x=0 时着色器根本
    // 不读 SSBO，但描述符仍必须绑定一份合法缓冲。
    std::vector<glm::mat4> jointData(impl.jointCapacity, glm::mat4(1.0f));
    if (skinningEnabled) {
        std::copy(jointMatrices.begin(), jointMatrices.end(), jointData.begin());
    }

    const vk::Extent2D extent = *impl.manager->getSwapChain()->getExtent2D();
    const float width = static_cast<float>(std::max(1u, extent.width));
    const float height = static_cast<float>(std::max(1u, extent.height));
    const float safeAspect = aspect > 0.0f ? aspect : 1.0f;

    SceneBlock block{};
    block.view = view;
    block.proj = glm::perspective(glm::radians(impl.framing.fovYDegrees), safeAspect, impl.framing.nearClip,
                                  impl.framing.farClip);
    block.proj[1][1] *= -1.0f; // Vulkan Y 向下 NDC
    block.model = modelMatrix;

    PerspectiveCamera camera;
    camera.view = view;
    camera.fovYRadians = glm::radians(impl.framing.fovYDegrees);
    camera.aspect = safeAspect;
    camera.nearClip = impl.framing.nearClip;
    camera.farClip = impl.framing.farClip;
    const CascadeShadowMap shadow =
        computeCascadeShadowMap(camera, impl.config.lightDirection, shadowNearFromCamera(camera.nearClip),
                                shadowFarFromCamera(camera.farClip));
    for (uint32_t i = 0; i < kCascadeCount; ++i) {
        block.lightWVP[i] = shadow.cascades[i].lightViewProj;
    }
    block.groundShadowMatrix = impl.groundShadowMatrix;
    block.lightColor = glm::vec4(impl.config.lightColor, 0.0f);
    // saba：lightDir 先乘相机视图矩阵，再交给 shader（shader 里再取反、归一化）。
    block.lightDirView = glm::vec4(glm::mat3(view) * impl.config.lightDirection, 0.0f);
    block.splitPositions = glm::vec4(shadow.splits[0], shadow.splits[1], shadow.splits[2], shadow.splits[3]);
    block.splitFar = glm::vec4(shadow.splits[4], 0.0f, 0.0f, 0.0f);
    block.groundShadowColor = impl.config.groundShadowColor;
    block.screenSize = glm::vec4(width, height, 1.0f / width, 1.0f / height);
    block.shadowParams = glm::vec4(impl.config.enableSelfShadow ? 1.0f : 0.0f,
                                   impl.config.shadowBias * kVulkanDepthBiasScale, static_cast<float>(kCascadeCount),
                                   0.0f);
    block.bgColorTop = glm::vec4(impl.config.backgroundColorTop, 1.0f);
    block.bgColorBottom = glm::vec4(impl.config.backgroundColorBottom, 1.0f);
    block.skinParams = glm::vec4(skinningEnabled ? 1.0f : 0.0f, static_cast<float>(impl.skinJointCount),
                                 0.0f, 0.0f);

    for (Impl::MaterialGpu &gpu : impl.materials) {
        gpu.mainDraw->OnUpdateRawData(ResourceId(1, 0), frameInFlight, block);
        gpu.mainDraw->OnUpdateRawData(ResourceId(1, 2), frameInFlight, jointData);
    }
    if (impl.bgDraw) {
        impl.bgDraw->OnUpdateRawData(ResourceId(1, 0), frameInFlight, block);
    }
    if (impl.gridDraw) {
        impl.gridDraw->OnUpdateRawData(ResourceId(1, 0), frameInFlight, block);
    }
}

void MmdRenderer::RecordFrame(LoopSequence &sequence, uint32_t frameInFlight) const
{
    (void)frameInFlight;
    const Impl &impl = *m_impl;

    // 每帧把本帧 UBO 的 staging 数据拷到 device buffer；未脏的资源自动跳过。
    for (const Impl::MaterialGpu &gpu : impl.materials) {
        sequence.record(gpu.frameSync);
    }
    if (impl.bgSync) {
        sequence.record(impl.bgSync);
    }
    if (impl.gridSync) {
        sequence.record(impl.gridSync);
    }

    // 阴影 pass 恒录制：关闭自阴影时只做一次清屏 + 布局转换（没有 shadowDraw
    // 管线），主 pass 里采样器描述符绑定的深度图布局才是合法的。
    if (impl.shadowPass) {
        sequence.recordPass(impl.shadowPass, [&sequence, &impl]() {
            for (const Impl::MaterialGpu &gpu : impl.materials) {
                if (gpu.shadowDraw) {
                    sequence.record(gpu.shadowDraw);
                }
            }
        });
    }

    sequence.recordPass(impl.mainPass, [&sequence, &impl]() {
        if (impl.bgDraw) {
            sequence.record(impl.bgDraw);
        }
        if (impl.gridDraw) {
            sequence.record(impl.gridDraw);
        }
        for (const Impl::MaterialGpu &gpu : impl.materials) {
            sequence.record(gpu.mainDraw);
        }
        for (const Impl::MaterialGpu &gpu : impl.materials) {
            if (gpu.edgeDraw) {
                sequence.record(gpu.edgeDraw);
            }
        }
        for (const Impl::MaterialGpu &gpu : impl.materials) {
            if (gpu.groundShadowDraw) {
                sequence.record(gpu.groundShadowDraw);
            }
        }
    });
}

} // namespace mmd
