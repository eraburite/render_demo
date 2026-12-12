// terraintessellation：完整迁移自 Vulkan-Samples/examples/terraintessellation。
//
// 参考实现的技术点全部保留：
//   * 64 x 64 的控制点栅格生成 63 x 63 = 3969 个四边形 patch，索引绘制；
//   * TCS 按屏幕空间边缘长度动态设置细分级别（1..64），并用 6 个视锥平面
//     剔除整块 patch（细分级别置 0）；
//   * TES 从 R16 高度图采样并沿 -Y 位移 32 个世界单位；
//   * 片元阶段按高度在 6 层地形纹理数组之间混合，再叠加方向光与距离雾；
//   * 天空球使用 sphere.gltf + 等距柱状天空贴图，投影矩阵剥离平移后始终
//     包住相机；
//   * pipeline-statistics 查询统计 VS / TES invocation；
//   * UIOverlay 复刻参考的 Tessellation / Wireframe / Factor 面板与统计区。
//
// 与参考的框架差异只在资源通路：KTX 由 extensions/texture/KtxLoader 读取，
// 描述符/管线/同步由 DescriptorLayoutAtlas + ShaderAssetGroup + LoopSequence
// 管理。键盘快捷键是 UI 之外的补充：L 线框、T 细分开关、[ ] 调因子、F1 UI。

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
#include "GLFWwindow.h"
#include "KtxLoader.h"
#include "ModelLoader.h"
#include "UIInputAdapter.h"
#include "UIOverlay.h"
#include "root_directory.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpDrawFrame.h"
#include "CmdOpQuery.h"
#include "CmdSyncDevice.h"
#include "ImageDump.h"
#include "ImageReadback.h"
#include "IRenderPass.h"
#include "LoopSequence.h"
#include "OnceSequence.h"
#include "QueryPool.h"
#include "RenderManager.h"

#include "shader/skysphere_frag.hpp"
#include "shader/skysphere_vert.hpp"
#include "shader/terrain_frag.hpp"
#include "shader/terrain_tesc.hpp"
#include "shader/terrain_tese.hpp"
#include "shader/terrain_vert.hpp"

namespace {

constexpr uint32_t kWindowWidth = 1280;
constexpr uint32_t kWindowHeight = 720;

// 与参考一致：64 个控制点跨 128 个世界单位（每格 2 单位），因此 patch 数为
// 63 x 63。控制点位置范围是 -63..63，参考的 generateTerrain 正是这样排布。
constexpr int kPatchSize = 64;
constexpr float kWorldCell = 2.0f;
constexpr float kDisplacementFactor = 32.0f;
constexpr float kDefaultTessellationFactor = 0.75f;
constexpr float kTessellatedEdgeSize = 20.0f;
constexpr float kMinTessellationFactor = 0.0f;
constexpr float kMaxTessellationFactor = 2.0f;
constexpr float kFactorStep = 0.05f;

// 参考相机使用 60° / 0.1 / 512；MakeCameraMatrix 的 45° / far=100 会把这片
// 126 单位宽的地形裁掉，所以这里自己构造投影。
constexpr float kFovDegrees = 60.0f;
constexpr float kNearPlane = 0.1f;
constexpr float kFarPlane = 512.0f;

struct Options {
    bool wireframe = false;
    bool noUi = false;
    bool noTessellation = false;
    bool dump = false;
    bool stats = false;
    uint32_t frames = 0;    // 0 = 一直运行到关窗
    uint32_t dumpAfter = 2; // 前两帧用于让交换链与 UBO 稳定
};

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--wireframe") {
            options.wireframe = true;
        } else if (arg == "--no-ui") {
            options.noUi = true;
        } else if (arg == "--no-tessellation") {
            options.noTessellation = true;
        } else if (arg == "--dump") {
            options.dump = true;
        } else if (arg == "--stats") {
            options.stats = true;
        } else if (arg == "--frames" && i + 1 < argc) {
            options.frames = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--dump-after" && i + 1 < argc) {
            options.dumpAfter = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else {
            throw std::runtime_error("terraintessellation: unknown argument " + arg);
        }
    }
    return options;
}

// std140 布局与参考 uboTess 完全一致：两个 mat4、lightPos、6 个视锥平面、
// 两个标量、viewport，最后是最大边缘尺寸。mat4 对齐 16，因此总长为 272 B。
struct TerrainUBO {
    alignas(16) glm::mat4 projection{1.0f};
    alignas(16) glm::mat4 modelview{1.0f};
    alignas(16) glm::vec4 lightPos{-48.0f, -40.0f, 46.0f, 0.0f};
    alignas(16) glm::vec4 frustumPlanes[6]{};
    float displacementFactor = kDisplacementFactor;
    float tessellationFactor = kDefaultTessellationFactor;
    glm::vec2 viewportDim{0.0f};
    float tessellatedEdgeSize = kTessellatedEdgeSize;
};
static_assert(sizeof(TerrainUBO) == 272, "TerrainUBO 必须匹配 std140 的 272 字节布局");

struct SkyUBO {
    alignas(16) glm::mat4 mvp{1.0f};
};
static_assert(sizeof(SkyUBO) == 64, "SkyUBO 只有 matrix");

// 参考相机是 firstperson、flipY=false：投影不翻转 Y，且深度是 Vulkan [0,1]。
// 本工程的 glm 没有定义 GLM_FORCE_DEPTH_ZERO_TO_ONE，直接构造等价投影，避免在
// 单个 TU 里改 glm 全局宏（与 pipeline_statistics 的 makeReferenceCameraMatrix
// 保持一致）。
glm::mat4 makeProjection(float width, float height)
{
    const float safeHeight = height > 0.0f ? height : 1.0f;
    const float aspect = width / safeHeight;
    const float f = 1.0f / std::tan(glm::radians(kFovDegrees) * 0.5f);
    glm::mat4 projection(0.0f);
    projection[0][0] = f / aspect;
    projection[1][1] = f;
    projection[2][2] = kFarPlane / (kNearPlane - kFarPlane);
    projection[2][3] = -1.0f;
    projection[3][2] = (kFarPlane * kNearPlane) / (kNearPlane - kFarPlane);
    return projection;
}

// 参考 vks::Frustum 的 Gribb-Hartmann 提取：从 viewProj 取 6 个已归一化平面。
// TCS 只做球-平面测试，平面的朝向必须与参考一致（dot + radius < 0 即剔除）。
struct Frustum {
    std::array<glm::vec4, 6> planes{};

    void update(const glm::mat4 &matrix)
    {
        planes[0] = glm::vec4(matrix[0][3] + matrix[0][0], matrix[1][3] + matrix[1][0],
                              matrix[2][3] + matrix[2][0], matrix[3][3] + matrix[3][0]);
        planes[1] = glm::vec4(matrix[0][3] - matrix[0][0], matrix[1][3] - matrix[1][0],
                              matrix[2][3] - matrix[2][0], matrix[3][3] - matrix[3][0]);
        planes[2] = glm::vec4(matrix[0][3] - matrix[0][1], matrix[1][3] - matrix[1][1],
                              matrix[2][3] - matrix[2][1], matrix[3][3] - matrix[3][1]);
        planes[3] = glm::vec4(matrix[0][3] + matrix[0][1], matrix[1][3] + matrix[1][1],
                              matrix[2][3] + matrix[2][1], matrix[3][3] + matrix[3][1]);
        planes[4] = glm::vec4(matrix[0][3] + matrix[0][2], matrix[1][3] + matrix[1][2],
                              matrix[2][3] + matrix[2][2], matrix[3][3] + matrix[3][2]);
        planes[5] = glm::vec4(matrix[0][3] - matrix[0][2], matrix[1][3] - matrix[1][2],
                              matrix[2][3] - matrix[2][2], matrix[3][3] - matrix[3][2]);
        for (glm::vec4 &plane : planes) {
            const float length = glm::length(glm::vec3(plane));
            if (length > 0.0f) {
                plane /= length;
            }
        }
    }
};

// ---- 资源布局 -------------------------------------------------------------
// set0 静态纹理（一次上传、所有帧共享）；set1 每帧 UBO（每帧一个槽位）。
enum class TerrainComponent { eHeightMap, eTerrainLayers, eCamera };
using TerrainConfig = DescriptorComponentSpec<TerrainComponent>;
inline constexpr auto TerrainComponentTable = std::make_tuple(
    TerrainConfig{TerrainComponent::eHeightMap, vk::DescriptorType::eCombinedImageSampler, 1,
                  vk::ShaderStageFlagBits::eTessellationControl | vk::ShaderStageFlagBits::eTessellationEvaluation
                      | vk::ShaderStageFlagBits::eFragment},
    TerrainConfig{TerrainComponent::eTerrainLayers, vk::DescriptorType::eCombinedImageSampler, 1,
                  vk::ShaderStageFlagBits::eFragment},
    TerrainConfig{TerrainComponent::eCamera, vk::DescriptorType::eUniformBuffer, 1,
                  vk::ShaderStageFlagBits::eTessellationControl | vk::ShaderStageFlagBits::eTessellationEvaluation});

enum class SkyComponent { eSkyTexture, eCamera };
using SkyConfig = DescriptorComponentSpec<SkyComponent>;
inline constexpr auto SkyComponentTable = std::make_tuple(
    SkyConfig{SkyComponent::eSkyTexture, vk::DescriptorType::eCombinedImageSampler, 1,
              vk::ShaderStageFlagBits::eFragment},
    SkyConfig{SkyComponent::eCamera, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eVertex});

std::shared_ptr<DescriptorLayoutAtlas> makeTerrainLayout(const TextureImageSpec &heightMapSpec,
                                                         const TextureImageSpec &terrainArraySpec)
{
    auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);

    auto textures = DescriptorLayoutAtlas::makeSet<TerrainComponent, TerrainComponentTable>(
        0, {TerrainComponent::eHeightMap, TerrainComponent::eTerrainLayers}, UpdateFrequency::eStatic, true);
    textures.specs[0] = heightMapSpec;
    textures.specs[1] = terrainArraySpec;

    auto camera = DescriptorLayoutAtlas::makeSet<TerrainComponent, TerrainComponentTable>(
        1, {TerrainComponent::eCamera}, UpdateFrequency::eEachFrame, false);
    camera.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(TerrainUBO)), DataTypes::eCustom};

    layout->setDetails({textures, camera});
    return layout;
}

std::shared_ptr<DescriptorLayoutAtlas> makeSkyLayout(const TextureImageSpec &skySpec)
{
    auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);

    auto texture = DescriptorLayoutAtlas::makeSet<SkyComponent, SkyComponentTable>(
        0, {SkyComponent::eSkyTexture}, UpdateFrequency::eStatic, true);
    texture.specs[0] = skySpec;

    auto camera = DescriptorLayoutAtlas::makeSet<SkyComponent, SkyComponentTable>(
        1, {SkyComponent::eCamera}, UpdateFrequency::eEachFrame, false);
    camera.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SkyUBO)), DataTypes::eCustom};

    layout->setDetails({texture, camera});
    return layout;
}

// ---- CPU 地形生成 ---------------------------------------------------------
// 复刻参考 HeightMap::getHeight：控制点 (x, y) 采样高度图 (x*scale, y*scale)，
// 边界按 clamp 后的采样坐标再整除 scale 处理（参考的 clamp/除法顺序会停在
// 最后一个完整采样块，而不是最后一个 texel）。
class HeightMapSampler {
public:
    explicit HeightMapSampler(const KtxTexture &ktx) :
        m_dim(ktx.width), m_scale(static_cast<uint32_t>(kPatchSize) > 0 ? ktx.width / kPatchSize : 1),
        m_data(reinterpret_cast<const uint16_t *>(ktx.data.data()))
    {
        if (ktx.width != ktx.height || ktx.width == 0 || ktx.width % kPatchSize != 0) {
            throw std::runtime_error("terraintessellation: heightmap dimensions must be square and divisible by 64");
        }
    }

    float height(uint32_t x, uint32_t y) const
    {
        const int maxCoord = static_cast<int>(m_dim) - 1;
        const int scaledX = static_cast<int>(x * m_scale);
        const int scaledY = static_cast<int>(y * m_scale);
        const uint32_t px = static_cast<uint32_t>(std::clamp(scaledX, 0, maxCoord)) / m_scale;
        const uint32_t py = static_cast<uint32_t>(std::clamp(scaledY, 0, maxCoord)) / m_scale;
        return m_data[static_cast<size_t>(px * m_scale) + static_cast<size_t>(py * m_scale) * m_dim] / 65535.0f;
    }

private:
    uint32_t m_dim = 0;
    uint32_t m_scale = 1;
    const uint16_t *m_data = nullptr;
};

struct TerrainMesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t patches = 0;
};

// 生成参考布局的控制点栅格与索引。四个角点按周长顺序排列：
// 0:(x,y) 1:(x,y+1) 2:(x+1,y+1) 3:(x+1,y)，与 TES 的四边形 UV 插值一致。
TerrainMesh buildTerrain(const KtxTexture &heightMapKtx)
{
    const HeightMapSampler heightMap(heightMapKtx);
    const float halfSpan = static_cast<float>(kPatchSize) * kWorldCell * 0.5f;

    TerrainMesh terrain;
    terrain.vertices.resize(static_cast<size_t>(kPatchSize) * kPatchSize);
    for (int y = 0; y < kPatchSize; ++y) {
        for (int x = 0; x < kPatchSize; ++x) {
            Vertex &vertex = terrain.vertices[static_cast<size_t>(x + y * kPatchSize)];
            vertex.position = glm::vec3(static_cast<float>(x) * kWorldCell + kWorldCell * 0.5f - halfSpan, 0.0f,
                                        static_cast<float>(y) * kWorldCell + kWorldCell * 0.5f - halfSpan);
            vertex.texCoord = glm::vec2(static_cast<float>(x) / kPatchSize, static_cast<float>(y) / kPatchSize);

            // 参考的 3x3 Sobel 过滤，原样保留；高度的世界尺度由位移因子在 TES
            // 中处理，这里只关心坡度方向。
            float heights[3][3];
            for (int hx = -1; hx <= 1; ++hx) {
                for (int hy = -1; hy <= 1; ++hy) {
                    heights[hx + 1][hy + 1] = heightMap.height(static_cast<uint32_t>(x + hx),
                                                               static_cast<uint32_t>(y + hy));
                }
            }

            glm::vec3 normal;
            normal.x = heights[0][0] - heights[2][0] + 2.0f * heights[0][1] - 2.0f * heights[2][1]
                       + heights[0][2] - heights[2][2];
            normal.z = heights[0][0] + 2.0f * heights[1][0] + heights[2][0] - heights[0][2]
                       - 2.0f * heights[1][2] - heights[2][2];
            normal.y = 0.25f * std::sqrt(std::max(0.0f, 1.0f - normal.x * normal.x - normal.z * normal.z));
            vertex.normal = glm::normalize(normal * glm::vec3(2.0f, 1.0f, 2.0f));
        }
    }

    const int edge = kPatchSize - 1;
    terrain.patches = static_cast<uint32_t>(edge * edge);
    terrain.indices.reserve(static_cast<size_t>(terrain.patches) * 4);
    for (int x = 0; x < edge; ++x) {
        for (int y = 0; y < edge; ++y) {
            const uint32_t index = static_cast<uint32_t>(x + y * kPatchSize);
            terrain.indices.push_back(index);
            terrain.indices.push_back(index + kPatchSize);
            terrain.indices.push_back(index + kPatchSize + 1);
            terrain.indices.push_back(index + 1);
        }
    }
    return terrain;
}

// 参考加载 sphere.gltf 时使用 FlipY 标志：位置与法线的 Y 取反，让天空贴图的
// 上下方向与参考一致。UV 保持 glTF 的左上原点。
std::vector<Vertex> convertSkySphere(const Model &model)
{
    std::vector<Vertex> vertices;
    vertices.reserve(model.vertices.size());
    for (const MeshVertex &source : model.vertices) {
        Vertex vertex;
        vertex.position = glm::vec3(source.position.x, -source.position.y, source.position.z);
        vertex.normal = glm::vec3(source.normal.x, -source.normal.y, source.normal.z);
        vertex.texCoord = source.texCoord;
        vertex.color = source.color;
        vertex.tangent = source.tangent;
        vertices.push_back(vertex);
    }
    return vertices;
}

// UI 的绘制操作与 pipeline_statistics 相同：UIOverlay 自己管理管线与字体，
// 这里只把 draw 包成 CmdOpBase 以便 loop sequence 录制。
class UIDrawOp : public CmdOpBase {
public:
    explicit UIDrawOp(std::shared_ptr<UIOverlay> ui) : m_ui(std::move(ui)) {}

    UpdateFrequency GetFrequency() const override { return UpdateFrequency::eEachFrame; }
    void Record(const vk::CommandBuffer &cmd, uint32_t frame, DescriptorBindingState &) override
    {
        m_ui->draw(cmd, frame);
    }

private:
    std::shared_ptr<UIOverlay> m_ui;
};

} // namespace

void test(int argc, char **argv)
{
    const Options options = parseOptions(argc, argv);

    // 参考相机：translation (18, 22.5, 57.5)、rotation(pitch=-12°, yaw=159°)、
    // flipY=false。按 pipeline_statistics 已验证过的等价关系换算到本框架：
    //   eye = -translation，yaw = yaw_ref - 90°，pitch = -pitch_ref
    auto camera = std::make_shared<Camera>(glm::vec3(-18.0f, -22.5f, -57.5f), glm::vec3(0.0f, 1.0f, 0.0f), 69.0f,
                                           12.0f);
    camera->setMovementSpeed(7.5f);
    GLFWwindow window(kWindowWidth, kWindowHeight, camera);

    DeviceRequirement requirement;
    requirement.tessellationShader = true;
    requirement.fillModeNonSolid = true;
    requirement.pipelineStatisticsQuery = true;
    // 参考的交换链是 B8G8R8A8_UNORM，不是 sRGB；sRGB 交换链会二次编码，
    // 把地形/天空整体提亮（pipeline_statistics 同理）。
    requirement.swapchainFormat = vk::Format::eB8G8R8A8Unorm;
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT, requirement);

    // ---- 资源加载 ---------------------------------------------------------
    const KtxTexture heightMapKtx =
        loadKtx(PROJECT_ROOT_PATH "/assets/textures/terrain_heightmap_r16.ktx", /*preferSrgb=*/false);
    const KtxTexture terrainArrayKtx =
        loadKtx(PROJECT_ROOT_PATH "/assets/textures/terrain_texturearray_rgba.ktx", /*preferSrgb=*/false);
    const KtxTexture skyKtx =
        loadKtx(PROJECT_ROOT_PATH "/assets/textures/skysphere_rgba.ktx", /*preferSrgb=*/false);

    if (heightMapKtx.format != vk::Format::eR16Unorm || heightMapKtx.layers != 1) {
        throw std::runtime_error("terraintessellation: heightmap must be a single-layer R16 UNORM texture");
    }
    if (terrainArrayKtx.format != vk::Format::eR8G8B8A8Unorm || terrainArrayKtx.layers < 6) {
        throw std::runtime_error("terraintessellation: terrain material texture must have at least 6 RGBA8 layers");
    }
    if (skyKtx.format != vk::Format::eR8G8B8A8Unorm) {
        throw std::runtime_error("terraintessellation: sky texture must be RGBA8");
    }

    TextureImageSpec heightMapSpec = heightMapKtx.imageSpec();
    // 参考的高度图采样器使用镜像重复；R16 数据不需要各向异性。
    heightMapSpec.addressMode = vk::SamplerAddressMode::eMirroredRepeat;
    heightMapSpec.anisotropy = false;

    TextureImageSpec terrainArraySpec = terrainArrayKtx.imageSpec();
    terrainArraySpec.addressMode = vk::SamplerAddressMode::eRepeat;

    TextureImageSpec skySpec = skyKtx.imageSpec();
    skySpec.addressMode = vk::SamplerAddressMode::eClampToEdge;

    ModelLoadOptions skyLoadOptions;
    skyLoadOptions.flattenScene = true;
    skyLoadOptions.log = true;
    const Model skyModel = loadModel(PROJECT_ROOT_PATH "/assets/models/sphere.gltf", skyLoadOptions);
    if (!skyModel.valid()) {
        throw std::runtime_error("terraintessellation: sphere.gltf has no triangle geometry");
    }
    const std::vector<Vertex> skyVertices = convertSkySphere(skyModel);
    // 参考对球体使用 FlipY 后仍保持原索引绕序：投影不翻转 Y 时，正面剔除
    // 留下的正是视线穿过的远侧半球，天空球因此不需要写深度。
    const std::vector<uint32_t> &skyIndices = skyModel.indices;

    const TerrainMesh terrain = buildTerrain(heightMapKtx);

    std::cout << "[terraintessellation] heightmap " << heightMapKtx.width << "x" << heightMapKtx.height
              << ", material array " << terrainArrayKtx.width << "x" << terrainArrayKtx.height << " x "
              << terrainArrayKtx.layers << " layers, sky " << skyKtx.width << "x" << skyKtx.height << " "
              << skyKtx.mipLevels << " mip" << std::endl;
    std::cout << "[terraintessellation] " << terrain.patches << " quad patches, " << terrain.vertices.size()
              << " control points, " << terrain.indices.size() << " indices" << std::endl;
    std::cout << "[terraintessellation] skysphere " << skyVertices.size() << " vertices, " << skyIndices.size()
              << " indices" << std::endl;
    std::cout.flush();

    // ---- 渲染通道与描述符 -------------------------------------------------
    auto renderPass = mgr->CreateRenderPass(std::make_shared<SimpleAttachmentDetail>(
        SimpleAttachmentDetail::Mode::eDirect, *mgr->getSwapChain()->getImageFormat(), mgr->DefaultDepthFormat()));

    auto terrainLayout = makeTerrainLayout(heightMapSpec, terrainArraySpec);
    auto terrainAsset = mgr->CreateShaderAssetGroup(terrainLayout);
    terrainAsset->addShaderSpirvCode("vert",
                                     std::vector<uint32_t>(shader::TERRAIN_VERT_SPV.begin(),
                                                           shader::TERRAIN_VERT_SPV.end()));
    terrainAsset->addShaderSpirvCode("tesc",
                                     std::vector<uint32_t>(shader::TERRAIN_TESC_SPV.begin(),
                                                           shader::TERRAIN_TESC_SPV.end()));
    terrainAsset->addShaderSpirvCode("tese",
                                     std::vector<uint32_t>(shader::TERRAIN_TESE_SPV.begin(),
                                                           shader::TERRAIN_TESE_SPV.end()));
    terrainAsset->addShaderSpirvCode("frag",
                                     std::vector<uint32_t>(shader::TERRAIN_FRAG_SPV.begin(),
                                                           shader::TERRAIN_FRAG_SPV.end()));

    auto skyLayout = makeSkyLayout(skySpec);
    auto skyAsset = mgr->CreateShaderAssetGroup(skyLayout);
    skyAsset->addShaderSpirvCode("sky_vert", std::vector<uint32_t>(shader::SKYSPHERE_VERT_SPV.begin(),
                                                                   shader::SKYSPHERE_VERT_SPV.end()));
    skyAsset->addShaderSpirvCode("sky_frag", std::vector<uint32_t>(shader::SKYSPHERE_FRAG_SPV.begin(),
                                                                   shader::SKYSPHERE_FRAG_SPV.end()));

    auto terrainVertexInput = std::make_shared<VertexInputAtlas>(
        0, std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eNormal, VertexComponent::eUV},
        static_cast<uint32_t>(terrain.vertices.size()), static_cast<uint32_t>(terrain.indices.size()),
        DataTypes::eUnsignedInt);

    auto skyVertexInput = std::make_shared<VertexInputAtlas>(
        0, std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eUV},
        static_cast<uint32_t>(skyVertices.size()), static_cast<uint32_t>(skyIndices.size()),
        DataTypes::eUnsignedInt);

    const auto makeTerrainConfig = [](vk::PolygonMode polygonMode) {
        GraphicsPipelineConfig config;
        config.addStage("vert", vk::ShaderStageFlagBits::eVertex)
            .addStage("tesc", vk::ShaderStageFlagBits::eTessellationControl)
            .addStage("tese", vk::ShaderStageFlagBits::eTessellationEvaluation)
            .addStage("frag", vk::ShaderStageFlagBits::eFragment);
        config.topology = vk::PrimitiveTopology::ePatchList;
        config.patchControlPoints = 4;
        config.cullMode = vk::CullModeFlagBits::eBack;
        config.polygonMode = polygonMode;
        config.depthCompareOp = vk::CompareOp::eLessOrEqual;
        return config;
    };

    auto fillPipeline = mgr->CreatePipeline(terrainVertexInput, terrainLayout, terrainAsset, renderPass, 0,
                                            makeTerrainConfig(vk::PolygonMode::eFill));
    auto linePipeline = mgr->CreatePipeline(terrainVertexInput, terrainLayout, terrainAsset, renderPass, 0,
                                            makeTerrainConfig(vk::PolygonMode::eLine));

    GraphicsPipelineConfig skyConfig;
    skyConfig.addStage("sky_vert", vk::ShaderStageFlagBits::eVertex)
        .addStage("sky_frag", vk::ShaderStageFlagBits::eFragment);
    // 参考：正面剔除（相机在球内）、不写深度，所以地形总在天空之上。
    skyConfig.cullMode = vk::CullModeFlagBits::eFront;
    skyConfig.depthWriteEnable = false;
    skyConfig.depthCompareOp = vk::CompareOp::eLessOrEqual;
    auto skyPipeline = mgr->CreatePipeline(skyVertexInput, skyLayout, skyAsset, renderPass, 0, skyConfig);

    // ---- 静态上传 ---------------------------------------------------------
    auto upload = mgr->UploadSequence();
    auto terrainSync = std::make_shared<CmdSyncDevice>(terrainAsset);
    terrainSync->OnUpdateRawData(ResourceTypes::eVertex, terrain.vertices);
    terrainSync->OnUpdateRawData(ResourceTypes::eIndex, terrain.indices);
    terrainSync->OnUpdateRawData(ResourceId(0, 0), 0u, heightMapKtx.data);
    terrainSync->OnUpdateRawData(ResourceId(0, 1), 0u, terrainArrayKtx.data);
    upload->submit(terrainSync, terrainAsset);

    auto skySync = std::make_shared<CmdSyncDevice>(skyAsset);
    skySync->OnUpdateRawData(ResourceTypes::eVertex, skyVertices);
    skySync->OnUpdateRawData(ResourceTypes::eIndex, skyIndices);
    skySync->OnUpdateRawData(ResourceId(0, 0), 0u, skyKtx.data);
    upload->submit(skySync, skyAsset);

    // ---- 绘制与查询 -------------------------------------------------------
    auto skyDraw = std::make_shared<CmdOpDrawFrame>(skyPipeline);
    auto fillDraw = std::make_shared<CmdOpDrawFrame>(fillPipeline);
    auto lineDraw = std::make_shared<CmdOpDrawFrame>(linePipeline);

    const auto statistics = vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations
                            | vk::QueryPipelineStatisticFlagBits::eTessellationEvaluationShaderInvocations;
    auto queryPool = QueryPool::Create(mgr->getLogicalDevice(), QueryPool::Kind::ePipelineStatistics, 1, statistics);
    auto resetQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eReset);
    auto beginQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eBegin, 0);
    auto endQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eEnd, 0);

    // ---- UI ---------------------------------------------------------------
    UIOverlay::CreateInfo uiInfo{};
    uiInfo.device = mgr->getLogicalDevice();
    uiInfo.allocator = mgr->getMemoryAllocator();
    uiInfo.memoryProperties = mgr->memoryProperties();
    uiInfo.queue = *mgr->getGraphicsQueue();
    uiInfo.queueFamilyIndex = mgr->getQueueFamilyIndices().graphicsFamily.value();
    uiInfo.maxFrames = MAX_FRAMES_IN_FLIGHT;
    uiInfo.renderPass = renderPass->handle();
    uiInfo.sampleCount = renderPass->sampleCount();
    uiInfo.pipelineCache = mgr->pipelineCache();
    uiInfo.fontPath = PROJECT_ROOT_PATH "/assets/fonts/Roboto-Medium.ttf";
    uiInfo.scale = 1.0f;

    std::shared_ptr<UIOverlay> ui;
    std::shared_ptr<UIDrawOp> uiDrawOp;
    if (!options.noUi) {
        ui = std::make_shared<UIOverlay>(uiInfo);
        uiDrawOp = std::make_shared<UIDrawOp>(ui);
    }

    const std::string deviceName = mgr->deviceProperties().deviceName.data();
    bool uiVisible = !options.noUi;
    // --dump / --frames 用于可复现的冒烟与对拍：打开 UI 光标模式以暂停鼠标
    // 视角，避免窗口获得焦点时的鼠标位移改变相机，导致画面/统计不可复现。
    const bool automatedRun = options.dump || options.frames > 0;
    if (ui || automatedRun) {
        window.setUICursorMode(true);
    }

    auto sequence = mgr->DrawFrameSequence();
    bool wireframe = options.wireframe;
    bool tessellationEnabled = !options.noTessellation;
    float tessellationFactor = kDefaultTessellationFactor;
    Frustum frustum;
    std::vector<uint64_t> lastCounters;
    bool statsPrinted = false;
    bool dumpPending = false;
    bool dumpDone = false;
    uint32_t framesRendered = 0;

    std::cout << "[terraintessellation] UI: Tessellation / Factor / Wireframe / statistics; "
                 "keys L(line), T(tess), [/](factor), F1(UI)" << std::endl;
    std::cout.flush();

    while (!window.shouldClose()) {
        window.poolEvents();
        float currentTime = 0.0f;
        window.processInputEvents(currentTime);

        if (ui && window.keyPressed(GLFW_KEY_F1)) {
            uiVisible = !uiVisible;
            ui->setVisible(uiVisible);
            window.setUICursorMode(uiVisible);
        }
        if (window.keyPressed(GLFW_KEY_L)) {
            wireframe = !wireframe;
            std::cout << "[terraintessellation] wireframe " << (wireframe ? "ON" : "OFF") << "\n";
        }
        if (window.keyPressed(GLFW_KEY_T)) {
            tessellationEnabled = !tessellationEnabled;
            std::cout << "[terraintessellation] tessellation " << (tessellationEnabled ? "ON" : "OFF") << "\n";
        }
        if (window.anyPressed({GLFW_KEY_EQUAL, GLFW_KEY_KP_ADD})) {
            tessellationFactor = std::min(kMaxTessellationFactor, tessellationFactor + kFactorStep);
        }
        if (window.anyPressed({GLFW_KEY_MINUS, GLFW_KEY_KP_SUBTRACT})) {
            tessellationFactor = std::max(kMinTessellationFactor, tessellationFactor - kFactorStep);
        }

        if (!sequence->prepareFrame()) {
            continue;
        }
        const uint32_t frame = sequence->getFrameInFlight();
        const vk::Extent2D extent = *mgr->getSwapChain()->getExtent2D();

        // ---- 每帧 UBO -----------------------------------------------------
        const glm::mat4 view = camera->viewMatrix();
        const glm::mat4 projection = makeProjection(static_cast<float>(extent.width),
                                                    static_cast<float>(extent.height));

        TerrainUBO terrainUbo;
        terrainUbo.projection = projection;
        terrainUbo.modelview = view;
        // 参考在 updateUniformBuffers 里覆盖了 lightPos.y（注释也说明该值未使用）。
        terrainUbo.lightPos.y = -0.5f - terrainUbo.displacementFactor;
        terrainUbo.viewportDim = glm::vec2(static_cast<float>(extent.width), static_cast<float>(extent.height));
        terrainUbo.tessellationFactor = tessellationEnabled ? tessellationFactor : 0.0f;
        frustum.update(projection * view);
        for (size_t i = 0; i < frustum.planes.size(); ++i) {
            terrainUbo.frustumPlanes[i] = frustum.planes[i];
        }

        SkyUBO skyUbo;
        // 剥离平移：单位球始终以相机为中心，作为内表面天空盒。
        skyUbo.mvp = projection * glm::mat4(glm::mat3(view));

        // 两个 draw 共享地形 asset，只写一次即可让 SyncDataToDevice 拷到当前帧。
        fillDraw->OnUpdateRawData(ResourceId(1, 0), frame, terrainUbo);
        skyDraw->OnUpdateRawData(ResourceId(1, 0), frame, skyUbo);

        if (ui && uiVisible) {
            const UIInputState input = makeUIInputState(window.input(), extent.width, extent.height);
            ui->beginFrame(input);
            ui->beginPanel("Terrain tessellation", deviceName.c_str(), input.deltaTime * 1000.0f,
                           1.0f / input.deltaTime);
            if (ui->header("Settings")) {
                ui->checkBox("Tessellation", &tessellationEnabled);
                int32_t factorPercent = static_cast<int32_t>(std::lround(tessellationFactor * 100.0f));
                // UIOverlay 只提供整数滑条，这里用百分比承载参考的 0.05 步长，
                // 下方文本仍按参考显示 0.75 形式的小数。
                if (ui->sliderInt("Factor (x0.01)", &factorPercent, 0, 200)) {
                    tessellationFactor = static_cast<float>(factorPercent) * 0.01f;
                }
                ui->text("Tessellation factor: %.2f", static_cast<double>(tessellationFactor));
                ui->checkBox("Wireframe", &wireframe);
            }
            if (ui->header("Pipeline statistics")) {
                const uint64_t vs = lastCounters.size() > 0 ? lastCounters[0] : 0;
                const uint64_t te = lastCounters.size() > 1 ? lastCounters[1] : 0;
                ui->text("VS invocations: %llu", static_cast<unsigned long long>(vs));
                ui->text("TE invocations: %llu", static_cast<unsigned long long>(te));
            }
            ui->endPanel();
            ui->endFrame(frame);
        }

        if (options.dump && !dumpDone) {
            dumpPending = framesRendered >= options.dumpAfter;
        }

        // ---- 录制 ---------------------------------------------------------
        sequence->beginRecording();
        sequence->record(resetQuery);
        sequence->record(terrainSync);
        sequence->record(skySync);
        sequence->recordPass(renderPass, [&]() {
            sequence->record(skyDraw);
            // 查询只包住地形 draw：天空球不计入 VS/TE 统计。
            sequence->record(beginQuery);
            sequence->record(wireframe ? lineDraw : fillDraw);
            sequence->record(endQuery);
            if (uiDrawOp && uiVisible) {
                sequence->record(uiDrawOp);
            }
        });
        sequence->endRecording();
        sequence->submitFrame();

        if (const auto counters = queryPool->fetch(0, 1); counters) {
            lastCounters = *counters;
            if (options.stats && !statsPrinted) {
                std::cout << "[terraintessellation] statistics VS=" << lastCounters[0]
                          << " TE=" << lastCounters[1] << std::endl;
                statsPrinted = true;
            }
        }

        if (dumpPending) {
            ImageReadback readback(mgr->getLogicalDevice(), mgr->memoryProperties(), mgr->getMemoryAllocator(),
                                   mgr->getGraphicsQueue(), *mgr->getQueueFamilyIndices().graphicsFamily);
            const std::vector<vk::Image> &swapImages = mgr->getSwapChain()->getImages();
            const uint32_t imageIndex = sequence->getImageIndex();
            if (imageIndex >= swapImages.size()) {
                throw std::runtime_error("terraintessellation: swapchain image index out of range");
            }
            DumpRequest request;
            request.label = "terraintessellation";
            request.image = swapImages[imageIndex];
            request.format = *mgr->getSwapChain()->getImageFormat();
            request.extent = extent;
            request.layout = vk::ImageLayout::ePresentSrcKHR;
            request.encoding = DumpEncoding::eColor;
            // 参考的雾输出 alpha = 0；PPM 默认把 alpha 当覆盖率，会把远处地形
            // 写成黑色。这里按纯颜色回读，保留完整的 RGB。
            request.alphaIsCoverage = false;
            const auto results = DumpImages(readback, {request}, "dump", 0);
            std::cout << "[dump] " << results[0].path.string() << " wireframe=" << (wireframe ? 1 : 0)
                      << " tessellation=" << (tessellationEnabled ? 1 : 0) << std::endl;
            dumpPending = false;
            dumpDone = true;
        }

        if (!sequence->presentFrame()) {
            continue;
        }
        ++framesRendered;
        if (options.frames > 0 && framesRendered >= options.frames) {
            break;
        }
        if (options.dump && dumpDone) {
            break;
        }
    }
}

int main(int argc, char **argv)
{
    try {
        test(argc, argv);
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
