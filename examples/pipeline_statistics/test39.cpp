// pipeline_statistics (test39) -- 迁移自 Vulkan-Samples/examples/pipelinestatistics
//
// 参考实现加载 sphere / teapot / torusknot / venus 四个 glTF 模型，把选中的
// 模型画成 gridSize x gridSize 的网格，并用一个 pipeline-statistics query 包住
// 这些 draw。参考的 ImGui 面板（Object / Grid / Cull / Blending / Wireframe /
// Tessellation / Discard + 8 行统计）由 extensions/ui/UIOverlay 复刻；窗口默认
// 一直运行到用户关闭，只有显式 --frames N 才按帧数退出。
//
// 渲染通路逐字复刻参考：
//   * 模型按 PreTransformVertices + FlipY 处理（节点变换烘焙后 y 取反）；
//   * 相机使用参考 firstperson 视图矩阵的等价 lookAt；
//   * 投影是 60° / 0.1 / 256、Vulkan [0,1] 深度、**不**翻转 Y；
//   * 交换链用 B8G8R8A8_UNORM（参考不是 sRGB 交换链）；
//   * 顶点/片元 shader、光照、alpha 0.5 与参考一致；
//   * 网格的 9 个单元是 9 个独立 draw，逐 draw 推 vec3 偏移；
//   * UIOverlay 在 vkCmdEndQuery 之后绘制，因此 UI 不进入统计计数器。
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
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
#include "ModelLoader.h"
#include "RenderCommon.h"
#include "UIOverlay.h"
#include "root_directory.h"

#include "AttachmentDetailConfig.h"
#include "DescriptorLayoutConfig.h"
#include "VertexInputStateConfig.h"

#include "CmdOpBase.h"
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

#include "shader/scene_frag.hpp"
#include "shader/scene_tesc.hpp"
#include "shader/scene_tese.hpp"
#include "shader/scene_vert.hpp"

namespace {

constexpr uint32_t kWidth = 1280;
constexpr uint32_t kHeight = 720;
constexpr float kGridSpacing = 2.5f;
constexpr float kFovDegrees = 60.0f;
constexpr float kNearPlane = 0.1f;
constexpr float kFarPlane = 256.0f;
constexpr uint32_t kModelCount = 4;

const char *kModelNames[kModelCount] = {"sphere", "teapot", "torusknot", "venus"};
const char *kModelDisplayNames[kModelCount] = {"Sphere", "Teapot", "Torusknot", "Venus"};
const char *kModelPaths[kModelCount] = {
    PROJECT_ROOT_PATH "/assets/models/sphere.gltf",
    PROJECT_ROOT_PATH "/assets/models/teapot.gltf",
    PROJECT_ROOT_PATH "/assets/models/torusknot.gltf",
    PROJECT_ROOT_PATH "/assets/models/venus.gltf",
};

constexpr std::array<const char *, 8> kUiCounterNames = {
    "Input assembly vertex count        ",
    "Input assembly primitives count    ",
    "Vertex shader invocations          ",
    "Clipping stage primitives processed",
    "Clipping stage primitives output    ",
    "Fragment shader invocations        ",
    "Tess. control shader patches       ",
    "Tess. eval. shader invocations     ",
};

// 与参考 UBOVS 同布局（projection / modelview / lightPos），std140 144 B。
struct SceneUBO {
    alignas(16) glm::mat4 projection{1.0f};
    alignas(16) glm::mat4 modelview{1.0f};
    alignas(16) glm::vec4 lightPos{-10.0f, -10.0f, 10.0f, 1.0f};
};
static_assert(sizeof(SceneUBO) == 144, "SceneUBO must match the reference UBO layout");

struct Options {
    uint32_t object = 3; // 参考默认 Venus
    uint32_t grid = 3;
    uint32_t frames = 0; // 0 = 一直运行到关窗
    uint32_t dumpAfter = 0;
    bool dump = false;
    bool stats = false;
    bool verify = false;
    bool tessellation = false;
    bool wireframe = false;
    bool blend = false;
    bool discard = false;
    bool noUi = false;
    vk::CullModeFlags cullMode = vk::CullModeFlagBits::eBack;
};

uint32_t parseUint(const std::string &text, const char *what)
{
    if (text.empty() || text.front() == '-') {
        throw std::runtime_error(std::string("pipeline_statistics: ") + what + " expects a non-negative integer, got '" +
                                 text + "'");
    }
    try {
        size_t consumed = 0;
        const unsigned long value = std::stoul(text, &consumed);
        if (consumed != text.size()) {
            throw std::invalid_argument("trailing characters");
        }
        return static_cast<uint32_t>(value);
    } catch (const std::exception &) {
        throw std::runtime_error(std::string("pipeline_statistics: ") + what + " expects an integer, got '" + text +
                                 "'");
    }
}

uint32_t parseObject(const std::string &value)
{
    for (uint32_t i = 0; i < kModelCount; ++i) {
        if (value == kModelNames[i]) {
            return i;
        }
    }
    const uint32_t index = parseUint(value, "--object");
    if (index >= kModelCount) {
        throw std::runtime_error("pipeline_statistics: --object expects 0..3 or one of sphere/teapot/torusknot/venus");
    }
    return index;
}

vk::CullModeFlags parseCull(const std::string &value)
{
    if (value == "none") {
        return vk::CullModeFlagBits::eNone;
    }
    if (value == "front") {
        return vk::CullModeFlagBits::eFront;
    }
    if (value == "back") {
        return vk::CullModeFlagBits::eBack;
    }
    if (value == "both") {
        return vk::CullModeFlagBits::eFrontAndBack;
    }
    throw std::runtime_error("pipeline_statistics: --cull expects none|front|back|both, got '" + value + "'");
}

int32_t cullIndexFromMode(vk::CullModeFlags mode)
{
    if (mode == vk::CullModeFlagBits::eNone) {
        return 0;
    }
    if (mode == vk::CullModeFlagBits::eFront) {
        return 1;
    }
    if (mode == vk::CullModeFlagBits::eBack) {
        return 2;
    }
    return 3;
}

vk::CullModeFlags cullModeFromIndex(int32_t index)
{
    switch (index) {
        case 0: return vk::CullModeFlagBits::eNone;
        case 1: return vk::CullModeFlagBits::eFront;
        case 2: return vk::CullModeFlagBits::eBack;
        default: return vk::CullModeFlagBits::eFrontAndBack;
    }
}

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                throw std::runtime_error("pipeline_statistics: " + arg + " needs a value");
            }
            return argv[++i];
        };
        if (arg == "--object") {
            options.object = parseObject(next());
        } else if (arg == "--grid") {
            options.grid = parseUint(next(), "--grid");
            if (options.grid < 1 || options.grid > 10) {
                throw std::runtime_error("pipeline_statistics: --grid expects 1..10");
            }
        } else if (arg == "--cull") {
            options.cullMode = parseCull(next());
        } else if (arg == "--blend") {
            options.blend = true;
        } else if (arg == "--wireframe") {
            options.wireframe = true;
        } else if (arg == "--tessellation") {
            options.tessellation = true;
        } else if (arg == "--discard") {
            options.discard = true;
        } else if (arg == "--no-ui") {
            options.noUi = true;
        } else if (arg == "--frames") {
            options.frames = parseUint(next(), "--frames");
        } else if (arg == "--dump") {
            options.dump = true;
        } else if (arg == "--dump-after") {
            options.dumpAfter = parseUint(next(), "--dump-after");
        } else if (arg == "--stats") {
            options.stats = true;
        } else if (arg == "--verify") {
            options.verify = true;
        } else if (arg == "--help") {
            std::cout << "usage: pipeline_statistics [--object sphere|teapot|torusknot|venus]\n"
                         "                          [--grid 1..10] [--cull none|front|back|both]\n"
                         "                          [--blend] [--wireframe] [--tessellation] [--discard] [--no-ui]\n"
                         "                          [--frames N] [--dump [--dump-after N]] [--stats] [--verify]\n"
                         "                          F1 toggles the ImGui overlay; the panel changes settings at runtime.\n";
            std::exit(0);
        } else {
            throw std::runtime_error("pipeline_statistics: unknown argument " + arg);
        }
    }
    return options;
}

struct SceneGeometry {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<DrawRange> ranges;
    uint64_t indexedVertexCount = 0; // 所有 primitive 的索引数之和
};

SceneGeometry loadSceneGeometry(const std::string &path)
{
    ModelLoadOptions loadOptions;
    // 参考用 PreTransformVertices + FlipY，且不做去重、法线/切线生成或
    // 归一化。这里逐项对齐，保证顶点顺序、索引顺序与包围尺寸都和参考一致。
    loadOptions.flattenScene = true;
    loadOptions.normalizeSize = false;
    loadOptions.deduplicate = Toggle::eOff;
    loadOptions.generateNormals = Toggle::eOff;
    loadOptions.generateTangents = Toggle::eOff;
    loadOptions.flipTexCoordV = Toggle::eOff;
    loadOptions.log = true;
    const Model model = loadModel(path, loadOptions);
    if (!model.valid()) {
        throw std::runtime_error("pipeline_statistics: no triangle geometry in " + path);
    }

    SceneGeometry geometry;
    geometry.vertices.reserve(model.vertices.size());
    for (const MeshVertex &src : model.vertices) {
        Vertex dst;
        // 参考的 FlipY 发生在 PreTransformVertices 之后：位置与法线的 y 取反。
        dst.position = glm::vec3(src.position.x, -src.position.y, src.position.z);
        dst.normal = glm::vec3(src.normal.x, -src.normal.y, src.normal.z);
        dst.texCoord = src.texCoord;
        dst.tangent = src.tangent;
        dst.color = src.color;
        geometry.vertices.push_back(dst);
    }
    geometry.indices = model.indices;

    for (const Mesh &mesh : model.meshes) {
        for (const Primitive &primitive : mesh.primitives) {
            if (primitive.indexCount == 0) {
                continue;
            }
            const uint64_t end = static_cast<uint64_t>(primitive.firstIndex) + primitive.indexCount;
            if (end > geometry.indices.size()) {
                throw std::runtime_error("pipeline_statistics: a primitive index window exceeds the index buffer");
            }
            DrawRange range;
            range.firstIndex = primitive.firstIndex;
            range.indexCount = primitive.indexCount;
            geometry.ranges.push_back(range);
            geometry.indexedVertexCount += primitive.indexCount;
        }
    }
    if (geometry.ranges.empty()) {
        throw std::runtime_error("pipeline_statistics: model has no drawable primitive");
    }
    return geometry;
}

// 参考的相机是 firstperson、flipY=false、投影不翻转 Y；模型加载时已 FlipY。
// 参考的 view = rotM * transM 等价于 lookAt(eye=(3,-1,2.75), yaw=-136.5°,
// pitch=+15.25°)——这是对参考配置 (-3,1,-2.75)/(-15.25°,-46.5°) 的等价表示。
CameraMatrix makeReferenceCameraMatrix(const Camera &camera, vk::Extent2D extent)
{
    CameraMatrix result;
    result.view = camera.GetViewMatrix();

    // glm::perspective 在本工程里是 OpenGL [-1,1] 深度；参考的 camera.hpp
    // 定义了 GLM_FORCE_DEPTH_ZERO_TO_ONE。这里直接构造等价的 Vulkan [0,1]
    // 投影，避免在单个 TU 里改 glm 的全局宏。
    const float aspect = extent.height > 0 ? static_cast<float>(extent.width) / static_cast<float>(extent.height)
                                           : 1.0f;
    const float f = 1.0f / std::tan(glm::radians(kFovDegrees) * 0.5f);
    glm::mat4 projection(0.0f);
    projection[0][0] = f / aspect;
    projection[1][1] = f;
    projection[2][2] = kFarPlane / (kNearPlane - kFarPlane);
    projection[2][3] = -1.0f;
    projection[3][2] = (kFarPlane * kNearPlane) / (kNearPlane - kFarPlane);
    result.proj = projection;
    return result;
}

// 参考的 defaultClearColor = (0.025, 0.025, 0.025, 1)。
class ReferenceAttachmentDetail : public SimpleAttachmentDetail {
public:
    ReferenceAttachmentDetail(vk::Format colorFormat, vk::Format depthFormat) :
        SimpleAttachmentDetail(Mode::eDirect, colorFormat, depthFormat)
    {
    }

    RenderPassBlueprint build(uint32_t width, uint32_t height, vk::SampleCountFlagBits msaa) const override
    {
        RenderPassBlueprint blueprint = SimpleAttachmentDetail::build(width, height, msaa);
        if (!blueprint.clearValues.empty()) {
            blueprint.clearValues[0] =
                vk::ClearValue(vk::ClearColorValue(std::array<float, 4>{0.025f, 0.025f, 0.025f, 1.0f}));
        }
        return blueprint;
    }
};

// 参考的 query 在设备支持细分时总是请求 8 个统计位；本示例要求
// tessellationShader/fillModeNonSolid 特性，因此可以固定 8 位，UI 面板也
// 始终显示 8 行（与参考截图一致）。
constexpr vk::QueryPipelineStatisticFlags kStatistics =
    vk::QueryPipelineStatisticFlagBits::eInputAssemblyVertices |
    vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives |
    vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations |
    vk::QueryPipelineStatisticFlagBits::eClippingInvocations |
    vk::QueryPipelineStatisticFlagBits::eClippingPrimitives |
    vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations |
    vk::QueryPipelineStatisticFlagBits::eTessellationControlShaderPatches |
    vk::QueryPipelineStatisticFlagBits::eTessellationEvaluationShaderInvocations;

constexpr std::array<const char *, 8> kCounterNames = {
    "inputAssemblyVertices", "inputAssemblyPrimitives", "vertexShaderInvocations",
    "clippingInvocations", "clippingPrimitives", "fragmentShaderInvocations",
    "tessellationControlShaderPatches", "tessellationEvaluationShaderInvocations"};

void printCounters(const std::vector<uint64_t> &values)
{
    for (size_t i = 0; i < kCounterNames.size() && i < values.size(); ++i) {
        std::cout << "[stats] " << kCounterNames[i] << "=" << values[i] << "\n";
    }
}

class UIDrawOp : public CmdOpBase {
public:
    explicit UIDrawOp(std::shared_ptr<UIOverlay> ui) : m_ui(std::move(ui)) {}
    UpdateFrequency GetFrequency() const override { return UpdateFrequency::eStatic; }
    void Record(const vk::CommandBuffer &cmd, uint32_t frame, DescriptorBindingState &) override
    {
        m_ui->draw(cmd, frame);
    }

private:
    std::shared_ptr<UIOverlay> m_ui;
};

struct ModelGpu {
    SceneGeometry geometry;
    std::shared_ptr<VertexInputAtlas> vertexInput;
    std::shared_ptr<ShaderAssetGroup> asset;
};

} // namespace

void test(int argc, char **argv)
{
    Options options = parseOptions(argc, argv);

    // 参考相机配置与等价 lookAt（见 makeReferenceCameraMatrix 的说明）。
    auto camera = std::make_shared<Camera>(glm::vec3(3.0f, -1.0f, 2.75f), glm::vec3(0.0f, 1.0f, 0.0f), -136.5f,
                                           15.25f);
    camera->MovementSpeed = 4.0f;
    GLFWwindow window(kWidth, kHeight, camera);

    DeviceRequirement requirement;
    requirement.pipelineStatisticsQuery = true;
    requirement.tessellationShader = true; // UI/CLI 都可切换细分；query 固定 8 位
    requirement.fillModeNonSolid = true;   // UI/CLI 都可切换线框
    // 参考的交换链是 B8G8R8A8_UNORM，不是 sRGB。
    requirement.swapchainFormat = vk::Format::eB8G8R8A8Unorm;
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT, requirement);

    // ---- 描述符布局（所有模型共享） --------------------------------------
    auto layout = std::make_shared<DescriptorLayoutAtlas>(MAX_FRAMES_IN_FLIGHT);
    auto sceneSet = DescriptorLayoutAtlas::makeSet<EnvironmentComponent, EnvironmentComponentTable>(
        0, {EnvironmentComponent::eCameraMatrix}, UpdateFrequency::eEachFrame, false);
    sceneSet.specs[0] = GBufferSpec{1, static_cast<uint32_t>(sizeof(SceneUBO)), DataTypes::eCustom};
    layout->setDetails({sceneSet});
    layout->setPushConstant(static_cast<uint32_t>(sizeof(float) * 3), vk::ShaderStageFlagBits::eVertex);

    // ---- 四个模型：几何、顶点输入、asset ---------------------------------
    std::array<ModelGpu, kModelCount> models;
    auto upload = mgr->UploadSequence();
    for (uint32_t i = 0; i < kModelCount; ++i) {
        ModelGpu &model = models[i];
        model.geometry = loadSceneGeometry(kModelPaths[i]);
        model.vertexInput = std::make_shared<VertexInputAtlas>(
            0,
            std::vector<VertexComponent>{VertexComponent::ePosition, VertexComponent::eNormal,
                                         VertexComponent::eColor},
            static_cast<uint32_t>(model.geometry.vertices.size()),
            static_cast<uint32_t>(model.geometry.indices.size()), DataTypes::eUnsignedInt, false, 0u, 1u);
        model.asset = mgr->CreateShaderAssetGroup(model.vertexInput, layout);
        model.asset->addShaderSpirvCode(
            "vert", std::vector<uint32_t>(shader::SCENE_VERT_SPV.begin(), shader::SCENE_VERT_SPV.end()));
        model.asset->addShaderSpirvCode(
            "frag", std::vector<uint32_t>(shader::SCENE_FRAG_SPV.begin(), shader::SCENE_FRAG_SPV.end()));
        model.asset->addShaderSpirvCode(
            "tesc", std::vector<uint32_t>(shader::SCENE_TESC_SPV.begin(), shader::SCENE_TESC_SPV.end()));
        model.asset->addShaderSpirvCode(
            "tese", std::vector<uint32_t>(shader::SCENE_TESE_SPV.begin(), shader::SCENE_TESE_SPV.end()));
    }

    const vk::Format swapFormat = *mgr->getSwapChain()->getImageFormat();
    auto renderPass =
        mgr->CreateRenderPass(std::make_shared<ReferenceAttachmentDetail>(swapFormat, mgr->DefaultDepthFormat()));

    // ---- 运行时设置（UI 与 CLI 共用） ------------------------------------
    int32_t objectIndex = static_cast<int32_t>(options.object);
    int32_t gridSize = static_cast<int32_t>(options.grid);
    int32_t cullIndex = cullIndexFromMode(options.cullMode);
    bool blending = options.blend;
    bool wireframe = options.wireframe;
    bool tessellation = options.tessellation;
    bool discard = options.discard;

    auto makePipelineConfig = [&]() {
        GraphicsPipelineConfig config;
        config.cullMode = cullModeFromIndex(cullIndex);
        config.frontFace = vk::FrontFace::eCounterClockwise;
        config.polygonMode = wireframe ? vk::PolygonMode::eLine : vk::PolygonMode::eFill;
        config.rasterizerDiscardEnable = discard;
        config.depthCompareOp = vk::CompareOp::eLessOrEqual;
        if (blending) {
            ColorBlendAttachment blendState;
            blendState.enable = true;
            blendState.srcColor = vk::BlendFactor::eSrcAlpha;
            blendState.dstColor = vk::BlendFactor::eOneMinusSrcAlpha;
            blendState.colorOp = vk::BlendOp::eAdd;
            blendState.srcAlpha = vk::BlendFactor::eOneMinusSrcAlpha;
            blendState.dstAlpha = vk::BlendFactor::eZero;
            blendState.alphaOp = vk::BlendOp::eAdd;
            config.addBlendAttachment(blendState);
            config.depthWriteEnable = false;
        }
        if (tessellation) {
            config.addStage("vert", vk::ShaderStageFlagBits::eVertex)
                .addStage("tesc", vk::ShaderStageFlagBits::eTessellationControl)
                .addStage("tese", vk::ShaderStageFlagBits::eTessellationEvaluation);
            if (!discard) {
                config.addStage("frag", vk::ShaderStageFlagBits::eFragment);
            }
            config.topology = vk::PrimitiveTopology::ePatchList;
            config.patchControlPoints = 3;
        } else if (discard) {
            config.addStage("vert", vk::ShaderStageFlagBits::eVertex);
        }
        return config;
    };

    auto buildDrawRanges = [&](const SceneGeometry &geometry, int32_t grid) {
        std::vector<DrawRange> ranges;
        const float halfGrid = static_cast<float>(grid) * 0.5f;
        for (int32_t z = 0; z < grid; ++z) {
            for (int32_t x = 0; x < grid; ++x) {
                const float offsetX = (static_cast<float>(x) - halfGrid) * kGridSpacing;
                const float offsetZ = (static_cast<float>(z) - halfGrid) * kGridSpacing;
                for (const DrawRange &primitive : geometry.ranges) {
                    DrawRange range = primitive;
                    range.pushConstant = std::array<float, 3>{offsetX, 0.0f, offsetZ};
                    range.hasPushConstant = true;
                    ranges.push_back(range);
                }
            }
        }
        return ranges;
    };

    // 顶点/索引设备缓冲由 CreatePipeline() 创建，因此必须先建管线再上传几何；
    // 设置变化重建管线时输入缓冲会被替换成新的空缓冲，必须重新上传。
    std::array<std::shared_ptr<GraphicsPipeline>, kModelCount> pipelines{};

    auto uploadModel = [&](uint32_t modelIndex) {
        auto sync = std::make_shared<CmdSyncDevice>(models[modelIndex].asset);
        sync->OnUpdateRawData(ResourceTypes::eVertex, models[modelIndex].geometry.vertices);
        sync->OnUpdateRawData(ResourceTypes::eIndex, models[modelIndex].geometry.indices);
        upload->submit(sync, models[modelIndex].asset);
    };

    std::shared_ptr<CmdOpDrawFrame> draw;
    auto refreshDraw = [&]() {
        const uint32_t index = static_cast<uint32_t>(objectIndex);
        if (!pipelines[index]) {
            pipelines[index] = mgr->CreatePipeline(models[index].vertexInput, layout, models[index].asset, renderPass,
                                                   0, makePipelineConfig());
            uploadModel(index);
        }
        draw = std::make_shared<CmdOpDrawFrame>(pipelines[index]);
        draw->setDrawRanges(buildDrawRanges(models[index].geometry, gridSize));
    };

    refreshDraw();
    auto frameSync = std::make_shared<CmdSyncDevice>(models[objectIndex].asset);

    // UI 只在设置变化时重建管线/绘制范围，避免拖动 grid 滑块时每帧重编管线。
    int32_t appliedObject = objectIndex;
    int32_t appliedGrid = gridSize;
    int32_t appliedCull = cullIndex;
    bool appliedBlending = blending;
    bool appliedWireframe = wireframe;
    bool appliedTessellation = tessellation;
    bool appliedDiscard = discard;

    auto applySettings = [&]() {
        const bool objectChanged = objectIndex != appliedObject;
        const bool gridChanged = gridSize != appliedGrid;
        const bool pipelineChanged = cullIndex != appliedCull || blending != appliedBlending
                                     || wireframe != appliedWireframe || tessellation != appliedTessellation
                                     || discard != appliedDiscard;
        if (objectChanged || pipelineChanged) {
            mgr->getLogicalDevice()->waitIdle();
            if (pipelineChanged) {
                // 旧管线缓存的输入缓冲会被重建替换，refreshDraw() 会为新管线
                // 重新上传所选模型的几何。
                pipelines.fill(nullptr);
            }
            refreshDraw();
            if (objectChanged) {
                frameSync = std::make_shared<CmdSyncDevice>(models[objectIndex].asset);
            }
        } else if (gridChanged) {
            draw->setDrawRanges(buildDrawRanges(models[objectIndex].geometry, gridSize));
        }
        appliedObject = objectIndex;
        appliedGrid = gridSize;
        appliedCull = cullIndex;
        appliedBlending = blending;
        appliedWireframe = wireframe;
        appliedTessellation = tessellation;
        appliedDiscard = discard;
    };

    // ---- 查询池 ----------------------------------------------------------
    auto queryPool =
        QueryPool::Create(mgr->getLogicalDevice(), QueryPool::Kind::ePipelineStatistics, 1, kStatistics);
    auto resetQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eReset);
    auto beginQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eBegin, 0);
    auto endQuery = std::make_shared<CmdOpQuery>(queryPool, CmdOpQuery::Phase::eEnd, 0);

    // ---- UIOverlay -------------------------------------------------------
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
    bool f1Held = false;
    if (ui) {
        window.setUICursorMode(true);
    }

    auto sequence = mgr->DrawFrameSequence();
    std::vector<uint64_t> lastCounters;
    uint32_t framesRendered = 0;
    bool presentedAny = false;
    bool dumpPending = false;
    bool dumpDone = false;
    bool statsPrinted = false;

    while (!window.shouldClose()) {
        window.poolEvents();
        float currentTime = 0.0f;
        window.processInputEvents(currentTime);

        if (ui) {
            const bool f1 = window.isKeyDown(GLFW_KEY_F1);
            if (f1 && !f1Held) {
                uiVisible = !uiVisible;
                ui->setVisible(uiVisible);
                window.setUICursorMode(uiVisible);
            }
            f1Held = f1;
        }

        if (!sequence->prepareFrame()) {
            continue;
        }
        const uint32_t frame = sequence->getFrameInFlight();
        const vk::Extent2D extent = *mgr->getSwapChain()->getExtent2D();

        SceneUBO ubo;
        const CameraMatrix cameraMatrix = makeReferenceCameraMatrix(*camera, extent);
        ubo.projection = cameraMatrix.proj;
        ubo.modelview = cameraMatrix.view;

        // ---- ImGui 面板 --------------------------------------------------
        if (ui && uiVisible) {
            const GLFWwindow::MouseState mouse = window.mouseState();
            const float deltaTime = std::max(window.deltaTime(), 1.0f / 1000.0f);
            UIInputState input;
            input.width = extent.width;
            input.height = extent.height;
            input.deltaTime = deltaTime;
            input.mouseX = static_cast<float>(mouse.x);
            input.mouseY = static_cast<float>(mouse.y);
            input.mouseDown[0] = mouse.left;
            input.mouseDown[1] = mouse.right;
            input.mouseDown[2] = mouse.middle;
            input.wheel = static_cast<float>(window.consumeScrollY());

            ui->beginFrame(input);
            ui->beginPanel("Pipeline statistics", deviceName.c_str(), deltaTime * 1000.0f, 1.0f / deltaTime);
            if (ui->header("Settings")) {
                const std::vector<std::string> objectNames(kModelDisplayNames, kModelDisplayNames + kModelCount);
                ui->comboBox("Object type", &objectIndex, objectNames);
                ui->sliderInt("Grid size", &gridSize, 1, 10);
                const std::vector<std::string> cullNames = {"None", "Front", "Back", "Back and front"};
                ui->comboBox("Cull mode", &cullIndex, cullNames);
                ui->checkBox("Blending", &blending);
                ui->checkBox("Wireframe", &wireframe);
                ui->checkBox("Tessellation", &tessellation);
                ui->checkBox("Discard", &discard);
            }
            if (ui->header("Pipeline statistics")) {
                for (size_t i = 0; i < kUiCounterNames.size(); ++i) {
                    const uint64_t value = i < lastCounters.size() ? lastCounters[i] : 0;
                    ui->text("%s: %llu", kUiCounterNames[i], static_cast<unsigned long long>(value));
                }
            }
            ui->endPanel();
            ui->endFrame(frame);

            if (ui->updated()) {
                applySettings();
                ui->resetUpdated();
            }
        }

        // 设置变化后 draw 可能已替换；UBO 更新必须在 applySettings 之后。
        draw->OnUpdateRawData(ResourceId(0, 0), frame, ubo);

        if (options.dump && !dumpDone && !dumpPending && framesRendered >= options.dumpAfter) {
            dumpPending = true;
        }

        sequence->beginRecording();
        sequence->record(resetQuery);
        sequence->record(frameSync);
        sequence->recordPass(renderPass, [&]() {
            sequence->record(beginQuery);
            sequence->record(draw);
            sequence->record(endQuery);
            if (uiDrawOp && uiVisible) {
                // UI 在 endQuery 之后、同一 render pass 内绘制；不进入统计。
                sequence->record(uiDrawOp);
            }
        });
        sequence->endRecording();
        sequence->submitFrame();

        if (auto counters = queryPool->fetch(0, 1); counters) {
            lastCounters = std::move(*counters);
            if (options.stats && !statsPrinted) {
                printCounters(lastCounters);
                statsPrinted = true;
            }
        }

        if (dumpPending) {
            ImageReadback readback(mgr->getLogicalDevice(), mgr->memoryProperties(), mgr->getMemoryAllocator(),
                                   mgr->getGraphicsQueue(), *mgr->getQueueFamilyIndices().graphicsFamily);
            const std::vector<vk::Image> &swapImages = mgr->getSwapChain()->getImages();
            const uint32_t imageIndex = sequence->getImageIndex();
            if (imageIndex >= swapImages.size()) {
                throw std::runtime_error("pipeline_statistics: swapchain image index out of range");
            }
            DumpRequest request;
            request.label = "frame";
            request.image = swapImages[imageIndex];
            request.format = swapFormat;
            request.extent = extent;
            request.layout = vk::ImageLayout::ePresentSrcKHR;
            request.encoding = DumpEncoding::eColor;
            // 参考 shader 输出 alpha 0.5；关闭 alpha 覆盖判定才能抓到完整 RGB。
            request.alphaIsCoverage = false;
            for (const DumpResult &result : DumpImages(readback, {request}, "dump", 0)) {
                std::cout << "[dump] " << result.path.string() << " mean=(" << result.meanColor.r << ","
                          << result.meanColor.g << "," << result.meanColor.b << ")\n";
            }
            dumpPending = false;
            dumpDone = true;
        }

        const bool presented = sequence->presentFrame();
        if (presented) {
            ++framesRendered;
            presentedAny = true;
        }
        if (dumpDone) {
            break;
        }
        if (options.frames > 0 && framesRendered >= options.frames) {
            break;
        }
    }

    if ((options.stats || options.verify) && presentedAny) {
        lastCounters = queryPool->fetchBlocking(0, 1);
        if (options.stats) {
            if (!statsPrinted) {
                printCounters(lastCounters);
            }
            std::cout << "[stats] frames=" << framesRendered << " object=" << kModelNames[objectIndex]
                      << " grid=" << gridSize << " counters=" << lastCounters.size() << "\n";
        }
        if (options.verify) {
            const uint64_t instances = static_cast<uint64_t>(gridSize) * static_cast<uint64_t>(gridSize);
            const uint64_t expectedVertices = models[objectIndex].geometry.indexedVertexCount * instances;
            const uint64_t expectedPrimitives =
                (models[objectIndex].geometry.indexedVertexCount / 3) * instances;
            const bool ok = lastCounters.size() >= 3 && lastCounters[0] == expectedVertices
                            && lastCounters[1] == expectedPrimitives;
            std::cout << "[verify] object=" << kModelNames[objectIndex] << " grid=" << gridSize
                      << " expected(vertices=" << expectedVertices << ",primitives=" << expectedPrimitives
                      << ") got(" << (lastCounters.empty() ? 0 : lastCounters[0]) << ","
                      << (lastCounters.size() < 2 ? 0 : lastCounters[1]) << ","
                      << (lastCounters.size() < 3 ? 0 : lastCounters[2]) << ") -> " << (ok ? "yes" : "NO") << "\n";
            if (tessellation) {
                const uint64_t patches = lastCounters.size() > 6 ? lastCounters[6] : 0;
                const uint64_t evaluations = lastCounters.size() > 7 ? lastCounters[7] : 0;
                std::cout << "[verify] tessellation patches=" << patches << " evaluations=" << evaluations << "\n";
                if (patches == 0 || evaluations == 0) {
                    throw std::runtime_error("pipeline_statistics: tessellation counters are zero");
                }
            }
            if (!ok) {
                throw std::runtime_error("pipeline_statistics: query counters do not match the CPU draw list");
            }
        }
    } else if (options.verify && !presentedAny) {
        std::cout << "[verify] skipped: no frame was presented\n";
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
