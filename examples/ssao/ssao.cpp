// ssao（test32）：完整迁移自 D:/Vulkan-samples/examples/ssao。
//
// 参考是一个四段式延迟管线：
//   1. G-Buffer：RGBA32F 视空间位置（w 存线性深度）、RGBA8 法线、RGBA8 反照率
//      + 深度，MRT 一次写出；
//   2. SSAO：全分辨率 R8，64 个半球样本走 UBO，4x4 噪声纹理旋转 TBN，
//      kernel 尺寸与半径用特化常量（64 / 0.3）；
//   3. 模糊：4x4 盒式滤波（参考循环 [-2,2)，共 16 抽头）；
//   4. 合成：视空间原点光源，NdotL = max(0.5, dot(n,l))，AO 直接乘到整项。
//
// 参考场景是 Crytek Sponza（assets/models/sponza，49 张 KTX，其中 48 张
// 1024^2、white.ktx 为 4x4）。GltfModelLoader 增加了外部 KTX 解码旁路；
// 模型贴图统一装进 sampler2DArray，逐图元 push constant 选层，避免为一个
// 示例引入 bindless。
//
// 与参考的刻意差异（均不改变算法）：
//   * 随机种子固定为 12345 / 98765，参考用 time(nullptr)，dump 不可复现；
//   * 噪声纹理用 RGBA8 UNORM（参考是 RGBA32F）；纹理对象由框架统一创建，
//     线性过滤会让旋转向量略有插值，AO 统计差异在噪声级别；
//   * 参考用“模型 FlipY + 投影不翻 Y”，本工程写成“模型不翻 + 投影翻 Y”；
//     初始相机取参考位置 (1, 0.75, 0)，yaw 180°。该视角与官方截图同向
//     （yaw 0 会直视近端墙），说明参考 firstperson 矩阵与本工程 lookAt 的
//     yaw 约定相差 180°；
//   * 离屏附件固定为启动时的 1280x720，窗口缩放不重建（参考会重建）；
//   * 参考的 ImGui 三个开关由 UIOverlay 复刻，另有等价 CLI 开关，
//     --dump 自动化路径用 --no-ui 保证逐字节可复现。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"
#include "GLFWwindow.h"
#include "ModelLoader.h"
#include "RenderCommon.h"
#include "UIInputAdapter.h"
#include "UIOverlay.h"
#include "root_directory.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "ImageDump.h"
#include "VertexInputStateConfig.h"

#include "CmdOpBase.h"
#include "CmdOpDrawFrame.h"
#include "CmdSyncDevice.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "RenderManager.h"
#include "ShaderAssetGroup.h"
#include "TextureSamplerCombine.h"

#include "shader/blur_frag.hpp"
#include "shader/composite_frag.hpp"
#include "shader/gbuffer_frag.hpp"
#include "shader/gbuffer_vert.hpp"
#include "shader/screen_vert.hpp"
#include "shader/ssao_frag.hpp"
#include "harness/AppHost.h"
#include "harness/Example.h"
#include "harness/Run.h"

#include "CommandLine.h"
#include "VerifyContext.h"

namespace {

constexpr uint32_t kKernelSize = 64;
constexpr uint32_t kNoiseDim = 4;
constexpr float kSsaoRadius = 0.3f;
constexpr float kSsaoBias = 0.025f;
constexpr float kFovDegrees = 60.0f;
constexpr float kNearPlane = 0.1f;
constexpr float kFarPlane = 64.0f;
constexpr uint32_t kWindowWidth = 1280;
constexpr uint32_t kWindowHeight = 720;
constexpr uint32_t kSceneTextureFallback = 1;

// ---- std140 布局 -----------------------------------------------------------

// 参考 UBOSceneParams：projection / model / view / nearPlane / farPlane。
// 3 个 mat4 后跟 2 个 float，std140 的块大小上取整到 16，因此是 208 B。
struct SceneUBO {
    alignas(16) glm::mat4 projection{1.0f};
    alignas(16) glm::mat4 model{1.0f};
    alignas(16) glm::mat4 view{1.0f};
    float nearPlane = kNearPlane;
    float farPlane = kFarPlane;
    float padding[2] = {0.0f, 0.0f};
};
static_assert(sizeof(SceneUBO) == 208, "UBOSceneParams 必须与 std140 布局一致");

// 参考 UBOSSAOParams：mat4 projection + 3 个 int（SSAO 生成与合成共用）。
struct SsaoParams {
    alignas(16) glm::mat4 projection{1.0f};
    int32_t ssao = 1;
    int32_t ssaoOnly = 0;
    int32_t ssaoBlur = 1;
    int32_t padding = 0;
};
static_assert(sizeof(SsaoParams) == 80, "UBOSSAOParams 必须与 std140 布局一致");

struct SsaoSample {
    alignas(16) glm::vec4 value{0.0f};
};
static_assert(sizeof(SsaoSample) == 16, "std140 vec4 数组元素必须是 16 B");

// 逐图元材质层号。DrawRange 只支持 float3 推送，层号放在 x。
struct MaterialPush {
    float materialIndex = 0.0f;
    float padding[2] = {0.0f, 0.0f};
};
static_assert(sizeof(MaterialPush) == 12, "材质层号推送块必须是 12 B");

// ---- 描述符表 --------------------------------------------------------------

enum class GBufferComponent { eScene, eColormap };
using GBufferConfig = DescriptorComponentSpec<GBufferComponent>;
inline constexpr auto GBufferComponentTable =
    std::make_tuple(GBufferConfig{GBufferComponent::eScene, vk::DescriptorType::eUniformBuffer, 1,
                                  vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment},
                    GBufferConfig{GBufferComponent::eColormap, vk::DescriptorType::eCombinedImageSampler, 1,
                                  vk::ShaderStageFlagBits::eFragment});

enum class SsaoComponent { ePosition, eNormal, eNoise, eKernel, eParams };
using SsaoConfig = DescriptorComponentSpec<SsaoComponent>;
inline constexpr auto SsaoComponentTable = std::make_tuple(
    SsaoConfig{SsaoComponent::ePosition, vk::DescriptorType::eCombinedImageSampler, 1,
               vk::ShaderStageFlagBits::eFragment},
    SsaoConfig{SsaoComponent::eNormal, vk::DescriptorType::eCombinedImageSampler, 1,
               vk::ShaderStageFlagBits::eFragment},
    SsaoConfig{SsaoComponent::eNoise, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment},
    SsaoConfig{SsaoComponent::eKernel, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eFragment},
    SsaoConfig{SsaoComponent::eParams, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eFragment});

enum class BlurComponent { eSource };
using BlurConfig = DescriptorComponentSpec<BlurComponent>;
inline constexpr auto BlurComponentTable = std::make_tuple(BlurConfig{
    BlurComponent::eSource, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment});

enum class CompositeComponent { ePosition, eNormal, eAlbedo, eSsao, eSsaoBlur, eParams };
using CompositeConfig = DescriptorComponentSpec<CompositeComponent>;
inline constexpr auto CompositeComponentTable =
    std::make_tuple(CompositeConfig{CompositeComponent::ePosition, vk::DescriptorType::eCombinedImageSampler, 1,
                                    vk::ShaderStageFlagBits::eFragment},
                    CompositeConfig{CompositeComponent::eNormal, vk::DescriptorType::eCombinedImageSampler, 1,
                                    vk::ShaderStageFlagBits::eFragment},
                    CompositeConfig{CompositeComponent::eAlbedo, vk::DescriptorType::eCombinedImageSampler, 1,
                                    vk::ShaderStageFlagBits::eFragment},
                    CompositeConfig{CompositeComponent::eSsao, vk::DescriptorType::eCombinedImageSampler, 1,
                                    vk::ShaderStageFlagBits::eFragment},
                    CompositeConfig{CompositeComponent::eSsaoBlur, vk::DescriptorType::eCombinedImageSampler, 1,
                                    vk::ShaderStageFlagBits::eFragment},
                    CompositeConfig{CompositeComponent::eParams, vk::DescriptorType::eUniformBuffer, 1,
                                    vk::ShaderStageFlagBits::eFragment});

// ---- 命令行 ----------------------------------------------------------------

struct Options {
    bool noSsao = false;
    bool noBlur = false;
    bool ssaoOnly = false;
    bool noUi = false;
};

uint32_t parseUint(const std::string &text, const char *what)
{
    if (text.empty() || text.front() == '-') {
        throw std::runtime_error(std::string("ssao: ") + what + " expects a non-negative integer, got '" + text + "'");
    }
    try {
        size_t consumed = 0;
        const unsigned long value = std::stoul(text, &consumed);
        if (consumed != text.size()) {
            throw std::invalid_argument("trailing characters");
        }
        return static_cast<uint32_t>(value);
    } catch (const std::exception &) {
        throw std::runtime_error(std::string("ssao: ") + what + " expects an integer, got '" + text + "'");
    }
}

// ---- G-Buffer 附件 ---------------------------------------------------------

// 与参考的三张 MRT 格式逐项一致：位置 RGBA32F、法线 RGBA8、反照率 RGBA8。
// 现有 GBufferAttachmentDetail 的法线是 RGBA32F，为了对齐参考单独定义。
class SsaoAttachmentDetail : public IAttachmentDetail {
public:
    SsaoAttachmentDetail(vk::Format depthFormat, uint32_t width, uint32_t height) :
        m_depthFormat(depthFormat), m_width(width), m_height(height)
    {
    }

    bool isSwapChainSized() const override
    {
        return false;
    }

    RenderPassBlueprint build(uint32_t, uint32_t, vk::SampleCountFlagBits) const override
    {
        RenderPassBlueprint blueprint;
        blueprint.sampleCount = vk::SampleCountFlagBits::e1;
        blueprint.swapChainSized = false;
        blueprint.colorAttachmentCount = 3;
        blueprint.framebufferCount = 2; // 由 RenderManager 覆写为 in-flight 帧数

        const std::array<vk::Format, 3> formats = {
            vk::Format::eR32G32B32A32Sfloat, // 视空间位置 + 线性深度
            vk::Format::eR8G8B8A8Unorm,      // 法线（编码到 [0,1]）
            vk::Format::eR8G8B8A8Unorm,      // 反照率（已乘材质贴图）
        };
        for (uint32_t i = 0; i < static_cast<uint32_t>(formats.size()); ++i) {
            vk::AttachmentDescription attachment{};
            attachment.format = formats[i];
            attachment.samples = vk::SampleCountFlagBits::e1;
            attachment.loadOp = vk::AttachmentLoadOp::eClear;
            attachment.storeOp = vk::AttachmentStoreOp::eStore;
            attachment.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
            attachment.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
            attachment.initialLayout = vk::ImageLayout::eUndefined;
            attachment.finalLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            blueprint.attachments.push_back(attachment);

            OffscreenTargetSpec target;
            target.attachmentIndex = i;
            target.format = formats[i];
            target.fixedSize = true;
            target.width = m_width;
            target.height = m_height;
            blueprint.offscreenTargets.push_back(target);
        }

        vk::AttachmentDescription depth{};
        depth.format = m_depthFormat;
        depth.samples = vk::SampleCountFlagBits::e1;
        depth.loadOp = vk::AttachmentLoadOp::eClear;
        depth.storeOp = vk::AttachmentStoreOp::eDontCare;
        depth.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        depth.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        depth.initialLayout = vk::ImageLayout::eUndefined;
        depth.finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        blueprint.attachments.push_back(depth);

        SubpassBlueprint subpass;
        for (uint32_t i = 0; i < 3; ++i) {
            subpass.colorAttachments.push_back(vk::AttachmentReference(i, vk::ImageLayout::eColorAttachmentOptimal));
        }
        subpass.depthStencil = vk::AttachmentReference(3, vk::ImageLayout::eDepthStencilAttachmentOptimal);
        blueprint.subpasses.push_back(subpass);
        blueprint.dependencies = makeDependencies(DependencyPreset::eOffscreen);

        for (int i = 0; i < 3; ++i) {
            blueprint.clearValues.push_back(
                vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f})));
        }
        blueprint.clearValues.push_back(vk::ClearValue(vk::ClearDepthStencilValue(1.0f, 0)));
        return blueprint;
    }

private:
    vk::Format m_depthFormat;
    uint32_t m_width;
    uint32_t m_height;
};

// ---- 相机 / 场景 -----------------------------------------------------------

// 参考投影：60° / 0.1 / 64，GLM_FORCE_DEPTH_ZERO_TO_ONE（Vulkan [0,1] 深度）。
// 参考同时把模型顶点 Y 取反且投影不翻 Y；本工程改成模型不翻、投影翻 Y，
// 两式对图像完全等价，等价相机的 eye Y 取反（见文件头）。
glm::mat4 makeReferenceProjection(float aspect)
{
    const float f = 1.0f / std::tan(glm::radians(kFovDegrees) * 0.5f);
    glm::mat4 projection(0.0f);
    projection[0][0] = f / aspect;
    projection[1][1] = f;
    projection[2][2] = kFarPlane / (kNearPlane - kFarPlane);
    projection[2][3] = -1.0f;
    projection[3][2] = (kFarPlane * kNearPlane) / (kNearPlane - kFarPlane);
    projection[1][1] *= -1.0f; // Vulkan Y-down
    return projection;
}

struct SceneData {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<DrawRange> ranges;
    std::vector<uint8_t> textureData;
    uint32_t textureSize = 1;
    uint32_t textureLayers = 0;
};

void writeTextureLayer(std::vector<uint8_t> &data, uint32_t layer, uint32_t size, const TextureImage *image)
{
    uint8_t *dst = data.data() + static_cast<size_t>(layer) * size * size * 4u;
    if (image == nullptr) {
        std::memset(dst, 255, static_cast<size_t>(size) * size * 4u);
        return;
    }
    const uint32_t width = static_cast<uint32_t>(image->width);
    const uint32_t height = static_cast<uint32_t>(image->height);
    if (width == 0 || height == 0 || image->pixels.size() < static_cast<size_t>(width) * height * 4u) {
        throw std::runtime_error("ssao: glTF material image data is incomplete");
    }
    if (width == size && height == size) {
        std::memcpy(dst, image->pixels.data(), static_cast<size_t>(size) * size * 4u);
        return;
    }
    // 4x4 的 white.ktx 等小图按最近邻放大到数组尺寸；所有 sponza 彩色贴图
    // 本身就是 1024^2，会走上面的快速路径。
    for (uint32_t y = 0; y < size; ++y) {
        const uint32_t srcY = std::min(height - 1, y * height / size);
        const uint8_t *srcRow = image->pixels.data() + static_cast<size_t>(srcY) * width * 4u;
        uint8_t *dstRow = dst + static_cast<size_t>(y) * size * 4u;
        for (uint32_t x = 0; x < size; ++x) {
            const uint32_t srcX = std::min(width - 1, x * width / size);
            std::memcpy(dstRow + static_cast<size_t>(x) * 4u, srcRow + static_cast<size_t>(srcX) * 4u, 4u);
        }
    }
}

SceneData loadScene(const std::string &path)
{
    ModelLoadOptions loadOptions;
    // 逐项对齐参考的 FileLoadingFlags::PreTransformVertices | FlipY：节点变换
    // 烘焙进顶点；不做去重、法线/切线生成、UV 翻转。模型不在这里翻 Y，
    // 改由投影翻 Y 承担（见 makeReferenceProjection）。
    loadOptions.flattenScene = true;
    loadOptions.deduplicate = Toggle::eOff;
    loadOptions.generateNormals = Toggle::eOff;
    loadOptions.generateTangents = Toggle::eOff;
    loadOptions.flipTexCoordV = Toggle::eOff;
    loadOptions.log = true;
    Model model = loadModel(path, loadOptions);
    if (!model.valid()) {
        throw std::runtime_error("ssao: failed to read triangle geometry from " + path + " ");
    }

    SceneData scene;
    scene.vertices.reserve(model.vertices.size());
    for (const MeshVertex &source : model.vertices) {
        Vertex vertex;
        vertex.position = source.position;
        vertex.normal = source.normal;
        vertex.texCoord = source.texCoord;
        vertex.color = source.color;
        vertex.tangent = source.tangent;
        scene.vertices.push_back(vertex);
    }
    scene.indices = model.indices;

    // 材质 baseColorTexture -> 纹理数组层。参考逐材质绑定 sampler2D；这里
    // 把全部被引用的图像去重后装进一张 2D array。
    std::vector<int> imageLayer(model.images.size(), -1);
    std::vector<const TextureImage *> layerImages;
    std::vector<int> materialLayer(model.materials.size(), -1);
    int whiteLayer = -1;
    for (size_t i = 0; i < model.materials.size(); ++i) {
        const int imageIndex = model.materials[i].baseColorTexture;
        if (imageIndex >= 0 && imageIndex < static_cast<int>(model.images.size()) && model.images[imageIndex].width > 0
            && !model.images[imageIndex].pixels.empty()) {
            if (imageLayer[imageIndex] < 0) {
                imageLayer[imageIndex] = static_cast<int>(layerImages.size());
                layerImages.push_back(&model.images[imageIndex]);
            }
            materialLayer[i] = imageLayer[imageIndex];
        } else {
            if (whiteLayer < 0) {
                whiteLayer = static_cast<int>(layerImages.size());
                layerImages.push_back(nullptr);
            }
            materialLayer[i] = whiteLayer;
        }
    }
    if (layerImages.empty()) {
        layerImages.push_back(nullptr);
    }

    uint32_t textureSize = kSceneTextureFallback;
    for (const TextureImage *image : layerImages) {
        if (image != nullptr) {
            textureSize =
                std::max({textureSize, static_cast<uint32_t>(image->width), static_cast<uint32_t>(image->height)});
        }
    }
    scene.textureSize = textureSize;
    scene.textureLayers = static_cast<uint32_t>(layerImages.size());
    scene.textureData.assign(static_cast<size_t>(textureSize) * textureSize * 4u * scene.textureLayers, 0);
    for (uint32_t layer = 0; layer < scene.textureLayers; ++layer) {
        writeTextureLayer(scene.textureData, layer, textureSize, layerImages[layer]);
    }

    // 每个 glTF primitive 一个 draw；参考对每个 primitive 绑定一次材质，这里
    // 换成 push constant 层号。
    uint32_t primitiveCount = 0;
    for (const Mesh &mesh : model.meshes) {
        for (const Primitive &primitive : mesh.primitives) {
            if (primitive.indexCount == 0) {
                continue;
            }
            const uint64_t end = static_cast<uint64_t>(primitive.firstIndex) + primitive.indexCount;
            if (end > scene.indices.size()) {
                throw std::runtime_error("ssao: a primitive index window exceeds the index buffer");
            }
            int layer = whiteLayer >= 0 ? whiteLayer : 0;
            if (primitive.materialIndex >= 0 && primitive.materialIndex < static_cast<int>(materialLayer.size())
                && materialLayer[primitive.materialIndex] >= 0) {
                layer = materialLayer[primitive.materialIndex];
            }
            DrawRange range;
            range.firstIndex = primitive.firstIndex;
            range.indexCount = primitive.indexCount;
            range.pushConstant = {static_cast<float>(layer), 0.0f, 0.0f};
            range.hasPushConstant = true;
            scene.ranges.push_back(range);
            ++primitiveCount;
        }
    }
    if (scene.ranges.empty()) {
        throw std::runtime_error("ssao: model has no drawable primitive");
    }

    std::cout << "[ssao] sponza: " << scene.vertices.size() << " vertices / " << scene.indices.size() << " indices / "
              << primitiveCount << " primitives / " << scene.textureLayers << " texture layers @ " << scene.textureSize
              << "^2\n";
    std::cout << "[ssao] bounds min=(" << model.minBounds.x << ", " << model.minBounds.y << ", " << model.minBounds.z
              << ") max=(" << model.maxBounds.x << ", " << model.maxBounds.y << ", " << model.maxBounds.z << ")"
              << std::endl;
    // 贴图已拷进数组，释放 glTF 加载器持有的 49 张基础图像（约 190 MB）。
    model.images.clear();
    model.images.shrink_to_fit();
    return scene;
}

// ---- kernel / 噪声 ---------------------------------------------------------

std::vector<SsaoSample> makeKernel()
{
    // 参考用 time(nullptr) 播种；这里固定种子保证 dump 可复现。分布与
    // 半球缩放的写法与参考逐行一致（i/n 的平方 lerp 向原点收拢）。
    std::mt19937 generator(12345u);
    std::uniform_real_distribution<float> randomFloats(0.0f, 1.0f);
    std::vector<SsaoSample> kernel;
    kernel.reserve(kKernelSize);
    for (uint32_t i = 0; i < kKernelSize; ++i) {
        glm::vec3 sample(randomFloats(generator) * 2.0f - 1.0f, randomFloats(generator) * 2.0f - 1.0f,
                         randomFloats(generator));
        sample = glm::normalize(sample);
        sample *= randomFloats(generator);
        float scale = static_cast<float>(i) / static_cast<float>(kKernelSize);
        scale = 0.1f + 0.9f * scale * scale;
        kernel.push_back({glm::vec4(sample * scale, 0.0f)});
    }
    return kernel;
}

std::vector<uint8_t> makeNoise()
{
    std::mt19937 generator(98765u);
    std::uniform_real_distribution<float> randomFloats(0.0f, 1.0f);
    std::vector<uint8_t> noise(kNoiseDim * kNoiseDim * 4u);
    for (uint32_t i = 0; i < kNoiseDim * kNoiseDim; ++i) {
        const float x = randomFloats(generator) * 2.0f - 1.0f;
        const float y = randomFloats(generator) * 2.0f - 1.0f;
        // 编码到 [0,1]：采样器自动创建的视图是 UNORM，shader 里再 *2-1。
        noise[i * 4u + 0u] = static_cast<uint8_t>(std::lround((x * 0.5f + 0.5f) * 255.0f));
        noise[i * 4u + 1u] = static_cast<uint8_t>(std::lround((y * 0.5f + 0.5f) * 255.0f));
        noise[i * 4u + 2u] = 128u; // z = 0
        noise[i * 4u + 3u] = 255u;
    }
    return noise;
}

// ---- 采样器 / UI -----------------------------------------------------------

std::shared_ptr<vk::Sampler> makeNearestSampler(const std::shared_ptr<vk::Device> &device)
{
    // 参考的 colorSampler：mag/min NEAREST、mipmap LINEAR、CLAMP_TO_EDGE。
    vk::SamplerCreateInfo info{};
    info.magFilter = vk::Filter::eNearest;
    info.minFilter = vk::Filter::eNearest;
    info.mipmapMode = vk::SamplerMipmapMode::eLinear;
    info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
    info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
    info.minLod = 0.0f;
    info.maxLod = 0.0f;

    vk::Sampler sampler{};
    if (device->createSampler(&info, nullptr, &sampler) != vk::Result::eSuccess) {
        throw std::runtime_error("ssao: failed to create a sampler");
    }
    return std::shared_ptr<vk::Sampler>(new vk::Sampler(sampler), [device](vk::Sampler *pointer) {
        if (pointer) {
            device->destroySampler(*pointer);
        }
        delete pointer;
    });
}

class UIDrawOp : public CmdOpBase {
public:
    explicit UIDrawOp(std::shared_ptr<UIOverlay> ui) : m_ui(std::move(ui)) {}
    UpdateFrequency GetFrequency() const override
    {
        return UpdateFrequency::eStatic;
    }
    void Record(const vk::CommandBuffer &cmd, uint32_t frame, DescriptorBindingState &) override
    {
        m_ui->draw(cmd, frame);
    }

private:
    std::shared_ptr<UIOverlay> m_ui;
};

} // namespace

// 类式示例：SSAO 持有四级延迟管线的 pass / asset / 绘制与同步对象以及调试
// UI；AppHost / FrameRunner / DumpService / Run<SSAO> 负责帧循环、捕获与退出码。
class SSAO final : public examples::Example {
public:
    SSAO() : m_camera(std::make_shared<Camera>(glm::vec3(1.0f, 0.75f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 180.0f, 0.0f))
    {
        // 参考相机：position (1, 0.75, 0)、firstperson、rotation.y = 90°。
        // 模型 FlipY 已改由投影承担，等价 eye 的 Y 取反。
        m_camera->setMovementSpeed(2.5f);
    }

    std::shared_ptr<Camera> camera() const override
    {
        return m_camera;
    }

    DeviceRequirement deviceRequirement() const override
    {
        DeviceRequirement requirement;
        // 参考交换链是 B8G8R8A8_UNORM，不是 sRGB；sRGB 会让贴图与输出二次编码。
        requirement.swapchainFormat = vk::Format::eB8G8R8A8Unorm;
        return requirement;
    }

    void defineOptions(examples::CommandLine &cli) override
    {
        cli.onFlag("--no-ssao", [this]() { m_cli.noSsao = true; }, "关闭 SSAO 采样");
        cli.onFlag("--no-blur", [this]() { m_cli.noBlur = true; }, "关闭 SSAO 模糊");
        cli.onFlag("--ssao-only", [this]() { m_cli.ssaoOnly = true; }, "只输出 SSAO 结果");
        cli.onFlag("--no-ui", [this]() { m_cli.noUi = true; }, "隐藏调试 UI");
    }

    void configure(examples::RunOptions &opts) override
    {
        m_ssaoOn = !m_cli.noSsao;
        m_blurOn = !m_cli.noBlur;
        m_onlyOn = m_cli.ssaoOnly;
        m_uiOn = !m_cli.noUi;
        if (!opts.widthSet) {
            opts.width = kWindowWidth;
        }
        if (!opts.heightSet) {
            opts.height = kWindowHeight;
        }
    }

    void setup(examples::AppHost &host) override
    {
        RenderManager &mgr = host.manager();
        const examples::RunOptions &run = host.options();
        const vk::Extent2D extent = host.extent();
        const vk::Format depthFormat = mgr.DefaultDepthFormat();
        const vk::Format aoFormat = m_aoFormat;
        const auto kernel = makeKernel();
        const auto noise = makeNoise();
        const SceneData scene = loadScene(PROJECT_ROOT_PATH "/assets/models/sponza/sponza.gltf");

        const uint32_t vertexCount = static_cast<uint32_t>(scene.vertices.size());
        const uint32_t indexCount = static_cast<uint32_t>(scene.indices.size());

        // ----- 渲染通道 --------------------------------------------------------
        // G-Buffer（3 MRT + 深度）-> SSAO -> blur -> 交换链合成。
        m_gbufferPass =
            mgr.CreateRenderPass(std::make_shared<SsaoAttachmentDetail>(depthFormat, extent.width, extent.height));
        m_gbufferPass->createFramebuffers({}, m_gbufferPass->extent());
        if (m_gbufferPass->offscreenColorCountPerSet() != 3) {
            throw std::runtime_error("ssao: GBuffer pass did not expose three color targets");
        }
        m_ssaoPass = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eOffscreen, aoFormat, vk::Format::eUndefined,
            vk::ImageLayout::eShaderReadOnlyOptimal, DependencyPreset::eOffscreen));
        m_ssaoPass->createFramebuffers({}, m_ssaoPass->extent());
        m_blurPass = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eOffscreen, aoFormat, vk::Format::eUndefined,
            vk::ImageLayout::eShaderReadOnlyOptimal, DependencyPreset::eOffscreen));
        m_blurPass->createFramebuffers({}, m_blurPass->extent());
        m_screenPass = mgr.CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
            SimpleAttachmentDetail::Mode::eDirect, *mgr.getSwapChain()->getImageFormat(), depthFormat));

        // ----- G-Buffer 描述符 -------------------------------------------------
        // set0 场景 UBO，set1 材质纹理数组（静态共享）。逐图元层号走 push constant。
        auto gbufferLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto sceneSet = DescriptorLayoutAtlas::makeSet<GBufferComponent, GBufferComponentTable>(
            0, {GBufferComponent::eScene}, UpdateFrequency::eEachFrame, false);
        sceneSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SceneUBO)), DataTypes::eCustom};
        auto colormapSet = DescriptorLayoutAtlas::makeSet<GBufferComponent, GBufferComponentTable>(
            1, {GBufferComponent::eColormap}, UpdateFrequency::eStatic, true);
        TextureImageSpec colormapSpec;
        colormapSpec.width = scene.textureSize;
        colormapSpec.height = scene.textureSize;
        colormapSpec.channels = 4;
        colormapSpec.miplevels =
            static_cast<uint32_t>(std::floor(std::log2(static_cast<float>(scene.textureSize)))) + 1u;
        colormapSpec.layers = scene.textureLayers;
        colormapSpec.format = vk::Format::eR8G8B8A8Unorm;
        colormapSpec.mipsInData = false;
        // 参考 vkglTF 的模型采样器是 MIRRORED_REPEAT + 线性 + mip + 各向异性。
        colormapSpec.addressMode = vk::SamplerAddressMode::eMirroredRepeat;
        colormapSpec.anisotropy = true;
        colormapSet.specs[0] = colormapSpec;
        gbufferLayout->setDetails({sceneSet, colormapSet});
        gbufferLayout->setPushConstant(static_cast<uint32_t>(sizeof(MaterialPush)), vk::ShaderStageFlagBits::eFragment);

        // ----- SSAO 描述符 -----------------------------------------------------
        // 与参考的 binding 0..4 一一对应：position / normal / noise / kernel / params。
        auto ssaoLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto ssaoSet = DescriptorLayoutAtlas::makeSet<SsaoComponent, SsaoComponentTable>(
            0,
            {SsaoComponent::ePosition, SsaoComponent::eNormal, SsaoComponent::eNoise, SsaoComponent::eKernel,
             SsaoComponent::eParams},
            UpdateFrequency::eEachFrame, false);
        TextureImageSpec noiseSpec;
        noiseSpec.width = kNoiseDim;
        noiseSpec.height = kNoiseDim;
        noiseSpec.channels = 4;
        noiseSpec.miplevels = 1;
        noiseSpec.format = vk::Format::eR8G8B8A8Unorm;
        noiseSpec.addressMode = vk::SamplerAddressMode::eRepeat;
        noiseSpec.anisotropy = false;
        ssaoSet.specs[2] = noiseSpec;
        ssaoSet.specs[3] = GBufferSpec{kKernelSize, static_cast<uint32_t>(sizeof(SsaoSample)), DataTypes::eCustom};
        ssaoSet.specs[4] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SsaoParams)), DataTypes::eCustom};
        ssaoLayout->setDetails({ssaoSet});

        // ----- 模糊描述符 -------------------------------------------------------
        auto blurLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto blurSet = DescriptorLayoutAtlas::makeSet<BlurComponent, BlurComponentTable>(
            0, {BlurComponent::eSource}, UpdateFrequency::eEachFrame, false);
        blurLayout->setDetails({blurSet});

        // ----- 合成描述符 -------------------------------------------------------
        auto compositeLayout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
        auto compositeSet = DescriptorLayoutAtlas::makeSet<CompositeComponent, CompositeComponentTable>(
            0,
            {CompositeComponent::ePosition, CompositeComponent::eNormal, CompositeComponent::eAlbedo,
             CompositeComponent::eSsao, CompositeComponent::eSsaoBlur, CompositeComponent::eParams},
            UpdateFrequency::eEachFrame, false);
        compositeSet.specs[5] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SsaoParams)), DataTypes::eCustom};
        compositeLayout->setDetails({compositeSet});

        // ----- 资源与管线 -------------------------------------------------------
        m_gbufferAsset = mgr.CreateShaderAssetGroup(gbufferLayout);
        m_gbufferAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::GBUFFER_VERT_SPV.begin(), shader::GBUFFER_VERT_SPV.end()));
        m_gbufferAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::GBUFFER_FRAG_SPV.begin(), shader::GBUFFER_FRAG_SPV.end()));
        m_ssaoAsset = mgr.CreateShaderAssetGroup(ssaoLayout);
        m_ssaoAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCREEN_VERT_SPV.begin(), shader::SCREEN_VERT_SPV.end()));
        m_ssaoAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::SSAO_FRAG_SPV.begin(), shader::SSAO_FRAG_SPV.end()));
        m_blurAsset = mgr.CreateShaderAssetGroup(blurLayout);
        m_blurAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCREEN_VERT_SPV.begin(), shader::SCREEN_VERT_SPV.end()));
        m_blurAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::BLUR_FRAG_SPV.begin(), shader::BLUR_FRAG_SPV.end()));
        m_compositeAsset = mgr.CreateShaderAssetGroup(compositeLayout);
        m_compositeAsset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCREEN_VERT_SPV.begin(), shader::SCREEN_VERT_SPV.end()));
        m_compositeAsset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::COMPOSITE_FRAG_SPV.begin(), shader::COMPOSITE_FRAG_SPV.end()));

        // 跨 pass 采样视图必须在 CreatePipeline 之前挂到 asset 上。
        // 采样器挂在成员上：combine 只保存裸 VkSampler，必须活过整个帧循环。
        m_sampler = makeNearestSampler(mgr.getLogicalDevice());
        const auto bindView = [&](const std::shared_ptr<ShaderAssetGroup> &asset, uint32_t set, uint32_t binding,
                                  uint32_t frame, vk::ImageView view) {
            auto combine = std::shared_ptr<TextureSamplerCombine>(
                new TextureSamplerCombine(view, *m_sampler, vk::ImageLayout::eShaderReadOnlyOptimal),
                [](TextureSamplerCombine *pointer) { delete pointer; });
            asset->addDescriptorResource(ResourceKey::make_key(ResourceId(set, binding), frame), combine);
        };

        m_gbufferSets = static_cast<uint32_t>(m_gbufferPass->offscreenViews().size() / 3u);
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
            const uint32_t slot = frame % m_gbufferSets;
            const auto &gbufferViews = m_gbufferPass->offscreenViews();
            bindView(m_ssaoAsset, 0, 0, frame, gbufferViews[slot * 3u + 0u]);
            bindView(m_ssaoAsset, 0, 1, frame, gbufferViews[slot * 3u + 1u]);
            bindView(m_blurAsset, 0, 0, frame, m_ssaoPass->offscreenViews()[frame]);
            bindView(m_compositeAsset, 0, 0, frame, gbufferViews[slot * 3u + 0u]);
            bindView(m_compositeAsset, 0, 1, frame, gbufferViews[slot * 3u + 1u]);
            bindView(m_compositeAsset, 0, 2, frame, gbufferViews[slot * 3u + 2u]);
            bindView(m_compositeAsset, 0, 3, frame, m_ssaoPass->offscreenViews()[frame]);
            bindView(m_compositeAsset, 0, 4, frame, m_blurPass->offscreenViews()[frame]);
        }

        auto vertexInput = std::make_shared<VertexInputAtlas>(
            0,
            std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eUV, VertexComponent::eColor,
                                         VertexComponent::eNormal},
            vertexCount, indexCount, DataTypes::eUnsignedInt);
        GraphicsPipelineConfig gbufferConfig;
        // 参考：背面剔除、CCW、深度 LESS_OR_EQUAL。
        gbufferConfig.cullMode = vk::CullModeFlagBits::eBack;
        gbufferConfig.frontFace = vk::FrontFace::eCounterClockwise;
        gbufferConfig.depthCompareOp = vk::CompareOp::eLessOrEqual;
        auto gbufferPipeline =
            mgr.CreatePipeline(vertexInput, gbufferLayout, m_gbufferAsset, m_gbufferPass, 0, gbufferConfig);

        auto emptyVertexInput = std::make_shared<VertexInputAtlas>(0, std::vector<VertexComponent>{}, 0u, 0u,
                                                                   DataTypes::eUnsignedInt, true, 0u);
        GraphicsPipelineConfig postConfig;
        postConfig.depthTestEnable = false;
        postConfig.depthWriteEnable = false;
        postConfig.cullMode = vk::CullModeFlagBits::eNone;

        GraphicsPipelineConfig ssaoConfig = postConfig;
        // 参考把 kernel 大小与半径烘进 SSAO 管线，移动端噪声尺寸除外。
        ssaoConfig.addSpecialization("frag", {makeSpecializationConstant(0, static_cast<int32_t>(kKernelSize)),
                                              makeSpecializationConstant(1, kSsaoRadius)});
        auto ssaoPipeline = mgr.CreatePipeline(emptyVertexInput, ssaoLayout, m_ssaoAsset, m_ssaoPass, 0, ssaoConfig);
        auto blurPipeline = mgr.CreatePipeline(emptyVertexInput, blurLayout, m_blurAsset, m_blurPass, 0, postConfig);
        auto compositePipeline =
            mgr.CreatePipeline(emptyVertexInput, compositeLayout, m_compositeAsset, m_screenPass, 0, postConfig);

        // ----- 静态上传 ---------------------------------------------------------
        auto upload = mgr.UploadSequence();
        {
            auto sync = std::make_shared<CmdSyncDevice>(m_gbufferAsset);
            sync->OnUpdateRawData(ResourceTypes::eVertex, scene.vertices);
            sync->OnUpdateRawData(ResourceTypes::eIndex, scene.indices);
            sync->OnUpdateRawData(ResourceId(1, 0), 0u, scene.textureData);
            upload->submit(sync, m_gbufferAsset);
        }
        {
            // SSAO 集合按帧非共享：noise / kernel 的每个 in-flight 槽位都要上传，
            // 否则未上传的槽位仍处于 UNDEFINED，会触发 VUID-vkCmdDraw-None-09600。
            auto sync = std::make_shared<CmdSyncDevice>(m_ssaoAsset);
            for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
                sync->OnUpdateRawData(ResourceId(0, 2), frame, noise);
                sync->OnUpdateRawData(ResourceId(0, 3), frame, kernel);
            }
            upload->submit(sync, m_ssaoAsset);
        }

        // ----- 绘制 -------------------------------------------------------------
        m_gbufferDraw = std::make_shared<CmdOpDrawFrame>(gbufferPipeline);
        m_gbufferDraw->setDrawRanges(scene.ranges);
        m_ssaoDraw = std::make_shared<CmdOpDrawFrame>(ssaoPipeline);
        m_blurDraw = std::make_shared<CmdOpDrawFrame>(blurPipeline);
        m_compositeDraw = std::make_shared<CmdOpDrawFrame>(compositePipeline);
        m_gbufferFrameSync = std::make_shared<CmdSyncDevice>(m_gbufferAsset);
        m_ssaoFrameSync = std::make_shared<CmdSyncDevice>(m_ssaoAsset);
        m_compositeFrameSync = std::make_shared<CmdSyncDevice>(m_compositeAsset);

        // ----- UIOverlay --------------------------------------------------------
        UIOverlay::CreateInfo uiInfo{};
        uiInfo.device = mgr.getLogicalDevice();
        uiInfo.allocator = mgr.getMemoryAllocator();
        uiInfo.memoryProperties = mgr.memoryProperties();
        uiInfo.queue = *mgr.getGraphicsQueue();
        uiInfo.queueFamilyIndex = mgr.getQueueFamilyIndices().graphicsFamily.value();
        uiInfo.maxFrames = MAX_FRAMES_IN_FLIGHT;
        uiInfo.renderPass = m_screenPass->handle();
        uiInfo.sampleCount = m_screenPass->sampleCount();
        uiInfo.pipelineCache = mgr.pipelineCache();
        uiInfo.fontPath = PROJECT_ROOT_PATH "/assets/fonts/Roboto-Medium.ttf";
        uiInfo.scale = 1.0f;
        if (!m_cli.noUi) {
            m_ui = std::make_shared<UIOverlay>(uiInfo);
            m_uiDrawOp = std::make_shared<UIDrawOp>(m_ui);
        }
        m_deviceName = mgr.deviceProperties().deviceName.data();
        // --dump / --frames 等自动化路径启用 UI 光标模式，避免鼠标移动改变相机
        // 导致两次 dump 不一致。
        const bool automatedRun = run.dump || run.frames > 0 || run.verify;
        if (m_ui || automatedRun) {
            host.window().setUICursorMode(true);
        }
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        GLFWwindow &window = host.window();
        LoopSequence &sequence = host.sequence();
        const uint32_t slot = frame.frameInFlight;
        const vk::Extent2D swapExtent = frame.extent;
        const float aspect =
            static_cast<float>(swapExtent.width) / static_cast<float>(swapExtent.height > 0 ? swapExtent.height : 1);

        if (m_ui && window.keyPressed(GLFW_KEY_F1)) {
            m_uiOn = !m_uiOn;
            m_ui->setVisible(m_uiOn);
            window.setUICursorMode(m_uiOn);
        }

        const glm::mat4 view = m_camera->viewMatrix();
        const glm::mat4 projection = makeReferenceProjection(aspect);

        SceneUBO sceneUbo;
        sceneUbo.projection = projection;
        sceneUbo.view = view;
        sceneUbo.model = glm::mat4(1.0f);
        sceneUbo.nearPlane = kNearPlane;
        sceneUbo.farPlane = kFarPlane;

        SsaoParams params;
        params.projection = projection;
        params.ssao = m_ssaoOn ? 1 : 0;
        params.ssaoOnly = m_onlyOn ? 1 : 0;
        params.ssaoBlur = m_blurOn ? 1 : 0;

        // ---- UI 面板 ------------------------------------------------------
        if (m_ui && m_uiOn) {
            const UIInputState input = makeUIInputState(window.input(), swapExtent.width, swapExtent.height);
            const float deltaTime = input.deltaTime;
            m_ui->beginFrame(input);
            m_ui->beginPanel("Screen space ambient occlusion", m_deviceName.c_str(), deltaTime * 1000.0f,
                             1.0f / deltaTime);
            if (m_ui->header("Settings")) {
                m_ui->checkBox("Enable SSAO", &m_ssaoOn);
                m_ui->checkBox("SSAO blur", &m_blurOn);
                m_ui->checkBox("SSAO pass only", &m_onlyOn);
            }
            m_ui->endPanel();
            m_ui->endFrame(slot);
            // UI 改值后本帧立即生效。
            params.ssao = m_ssaoOn ? 1 : 0;
            params.ssaoOnly = m_onlyOn ? 1 : 0;
            params.ssaoBlur = m_blurOn ? 1 : 0;
        }

        m_gbufferDraw->OnUpdateRawData(ResourceId(0, 0), slot, sceneUbo);
        m_ssaoDraw->OnUpdateRawData(ResourceId(0, 4), slot, params);
        m_compositeDraw->OnUpdateRawData(ResourceId(0, 5), slot, params);

        sequence.record(m_gbufferFrameSync);
        sequence.record(m_ssaoFrameSync);
        sequence.record(m_compositeFrameSync);
        sequence.recordPass(m_gbufferPass, [&]() { sequence.record(m_gbufferDraw); });
        sequence.recordPass(m_ssaoPass, [&]() { sequence.record(m_ssaoDraw); });
        sequence.recordPass(m_blurPass, [&]() { sequence.record(m_blurDraw); });
        sequence.recordPass(m_screenPass, [&]() {
            sequence.record(m_compositeDraw);
            if (m_uiDrawOp && m_uiOn) {
                sequence.record(m_uiDrawOp);
            }
        });
    }

    // 交换链帧 + SSAO 原始/模糊 + G-Buffer 三通道；--dump / --capture / P 键
    // 与 --golden 共用这一份请求。
    std::vector<DumpRequest> captureRequests(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        RenderManager &mgr = host.manager();
        const uint32_t slot = frame.frameInFlight;
        const uint32_t gbufferSlot = slot % m_gbufferSets;
        const vk::Extent2D swapExtent = frame.extent;
        std::string frameLabel = "frame";
        if (m_cli.ssaoOnly) {
            frameLabel = "frame-ssao-only";
        } else if (m_cli.noSsao) {
            frameLabel = "frame-no-ssao";
        } else if (m_cli.noBlur) {
            frameLabel = "frame-no-blur";
        }

        DumpRequest frameRequest;
        frameRequest.label = frameLabel;
        frameRequest.image = mgr.getSwapChain()->getImages()[frame.imageIndex];
        frameRequest.format = *mgr.getSwapChain()->getImageFormat();
        frameRequest.extent = swapExtent;
        frameRequest.layout = vk::ImageLayout::ePresentSrcKHR;
        frameRequest.encoding = DumpEncoding::eColor;
        // 参考合成 shader 只写 rgb，交换链 alpha 未定义；不能按覆盖掩码
        // 判黑，否则 dump 的帧均值永远是 0。
        frameRequest.alphaIsCoverage = false;

        DumpRequest rawAo;
        rawAo.label = "ssao-raw";
        rawAo.image = m_ssaoPass->offscreenImages()[slot];
        rawAo.format = m_aoFormat;
        rawAo.extent = m_ssaoPass->extent();
        rawAo.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        rawAo.encoding = DumpEncoding::eCoverage;

        DumpRequest blurAo = rawAo;
        blurAo.label = "ssao-blur";
        blurAo.image = m_blurPass->offscreenImages()[slot];

        DumpRequest position = rawAo;
        position.label = "ssao-position";
        position.image = m_gbufferPass->offscreenImages()[gbufferSlot * 3u + 0u];
        position.format = vk::Format::eR32G32B32A32Sfloat;
        position.encoding = DumpEncoding::ePosition;
        position.referenceScale = 8.0f;
        // 参考把线性深度放在 w，不能当 alpha 覆盖掩码。
        position.alphaIsCoverage = false;

        DumpRequest normal = rawAo;
        normal.label = "ssao-normal";
        normal.image = m_gbufferPass->offscreenImages()[gbufferSlot * 3u + 1u];
        normal.format = vk::Format::eR8G8B8A8Unorm;
        normal.encoding = DumpEncoding::eColor; // G-Buffer 已编码为 n*0.5+0.5

        DumpRequest albedo = rawAo;
        albedo.label = "ssao-albedo";
        albedo.image = m_gbufferPass->offscreenImages()[gbufferSlot * 3u + 2u];
        albedo.format = vk::Format::eR8G8B8A8Unorm;
        albedo.encoding = DumpEncoding::eColor;

        return {frameRequest, rawAo, blurAo, position, normal, albedo};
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
    Options m_cli;
    std::shared_ptr<Camera> m_camera;
    vk::Format m_aoFormat = vk::Format::eR8Unorm;
    std::shared_ptr<ShaderAssetGroup> m_gbufferAsset;
    std::shared_ptr<ShaderAssetGroup> m_ssaoAsset;
    std::shared_ptr<ShaderAssetGroup> m_blurAsset;
    std::shared_ptr<ShaderAssetGroup> m_compositeAsset;
    std::shared_ptr<IRenderPass> m_gbufferPass;
    std::shared_ptr<IRenderPass> m_ssaoPass;
    std::shared_ptr<IRenderPass> m_blurPass;
    std::shared_ptr<IRenderPass> m_screenPass;
    std::shared_ptr<CmdOpDrawFrame> m_gbufferDraw;
    std::shared_ptr<CmdOpDrawFrame> m_ssaoDraw;
    std::shared_ptr<CmdOpDrawFrame> m_blurDraw;
    std::shared_ptr<CmdOpDrawFrame> m_compositeDraw;
    std::shared_ptr<CmdSyncDevice> m_gbufferFrameSync;
    std::shared_ptr<CmdSyncDevice> m_ssaoFrameSync;
    std::shared_ptr<CmdSyncDevice> m_compositeFrameSync;
    std::shared_ptr<UIOverlay> m_ui;
    std::shared_ptr<UIDrawOp> m_uiDrawOp;
    std::shared_ptr<vk::Sampler> m_sampler;
    std::string m_deviceName;
    uint32_t m_gbufferSets = 1;
    bool m_ssaoOn = true;
    bool m_blurOn = true;
    bool m_onlyOn = false;
    bool m_uiOn = true;
};

int main(int argc, char **argv)
{
    return examples::Run<SSAO>(argc, argv, "ssao");
}
