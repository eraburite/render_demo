// model_loading: 加载模型并复刻 saba_viewer 的显示效果。
//
// 参考实现有两层：
//   * 加载：LearnOpenGL/src/3.model_loading/1.model_loading（见 DESIGN.md §15）
//     与本仓库的格式无关加载器（extensions/model，含 Saba Model/ 迁移的 PMX /
//     PMD 等格式，见 §16）；
//   * 显示：D:/saba 的 saba_viewer（Viewer + GLMMDModelDrawer + ShadowMap）：
//     非 sRGB 的 raw 色彩通路、MMD toon 着色（diffuse/ambient/specular + diffuse
//     贴图 + toon 阶梯贴图 + 可选 sphere 贴图 + 材质/贴图 alpha）、描边外壳、
//     地面投影影、4 级联自阴影（默认关、--self-shadow 打开）、渐变背景与地面
//     网格，相机取景与光照也沿用 saba 的默认参数。
//
// 这些可复用的渲染逻辑（MmdShadow 的阴影数学与 MmdRenderer 的整套绘制能力）
// 已经收进 frameworkExtensions 的 extensions/mmd，示例本身只负责：
// 解析命令行 → 加载模型 → 建窗口/RenderManager → 调 MmdRenderer 的
// UpdateFrame / RecordFrame → dump/verify。
//
// 原 skeletal_animation 示例已合并到本示例（2026-12-28）：模型内嵌剪辑
// （assimp/glTF 的 Model::clips）用 --clip N 播放，外部动画文件用 --anim PATH；
// 两者都交给 extensions/model 的 AnimationPlayer 统一采样，再把关节矩阵传给
// MmdRenderer 做 GPU 蒙皮；--static 强制绑定姿态。
//
// 与 saba_viewer 一致，交换链必须是 UNORM（非 sRGB）：saba 的 GL 默认帧缓冲、
// 贴图都不做 sRGB 转换，用 UNORM 交换链 + UNORM 贴图才能让混合与输出字节同口径。
// 非 MMD 材质的模型（OBJ / glTF / …）共用同一套背景/网格/光照框架，材质退化为
// 简单 Lambert + 贴图（见 extensions/mmd/shader/mmd.frag）。
//
// 可选 --anim PATH 播放与模型解耦加载的骨架动画（如 VMD）：extensions/model 的
// AnimationBinding/AnimationPlayer 按骨名绑定并采样（模型与剪辑互不改写），
// 关节矩阵交给 MmdRenderer 做 GPU 蒙皮（主/描边/地面影/自阴影全部 pass）。
// --time SEC 冻结姿态用于可复现 dump；不给则按帧时间循环播放。不带动画时
// 静态画面与未加蒙皮前逐字节一致。
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "AnimationPlayer.h"
#include "Camera.h"
#include "GLFWwindow.h"
#include "MmdRenderer.h"
#include "ModelLoader.h"

#include "ImageDump.h"
#include "ImageReadback.h"
#include "LoopSequence.h"
#include "RenderManager.h"
#include "root_directory.h"

#include "CommandLine.h"
#include "ExampleHarness.h"
#include "FrameRunner.h"
#include "VerifyContext.h"

namespace {

struct Options {
    std::string modelPath = PROJECT_ROOT_PATH "/assets/models/backpack/backpack.obj";
    std::string loader; // "" = 按扩展名/魔数分派
    std::string animPath; // 可选：独立动画文件（如 VMD），与模型加载解耦
    int clipIndex = -1;   // >= 0 时播放模型内嵌剪辑 Model::clips[clipIndex]（如 assimp .dae）
    bool staticPose = false; // 强制绑定姿态（兼容原 skeletal_animation --static）
    bool animTimeSet = false;
    float animTime = 0.0f;
    float yawDegrees = 0.0f;
    bool selfShadow = false;
    bool noEdge = false;
    bool noGroundShadow = false;
    bool noGrid = false;
    bool noBackground = false;
    uint32_t msaaSamples = 4;
};

// 覆盖率与不同色数（诊断输出，不参与断言）。
//
// 新渲染路径的背景是竖直渐变：每一行是常数色、行与行不同，所以不能用
// “全局出现最多的颜色”当背景。这里取每行最左侧像素作为该行背景色，与它
// 相同的像素计为背景，其余计为前景；uniqueColors 仍是出现 >= 16 texel 的
// 颜色数，用来确认贴图真的被采样了。
void analyseFrame(const std::vector<uint8_t> &rgb, uint32_t width, uint32_t height, float &coverage,
                  size_t &uniqueColors)
{
    std::unordered_map<uint32_t, uint32_t> histogram;
    histogram.reserve(4096);
    size_t backgroundCount = 0;
    size_t texels = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const size_t rowStart = static_cast<size_t>(y) * width * 3;
        if (rowStart + static_cast<size_t>(width) * 3 > rgb.size()) {
            break;
        }
        const uint32_t backgroundKey = (static_cast<uint32_t>(rgb[rowStart]) << 16)
                                       | (static_cast<uint32_t>(rgb[rowStart + 1]) << 8)
                                       | static_cast<uint32_t>(rgb[rowStart + 2]);
        for (uint32_t x = 0; x < width; ++x) {
            const size_t i = rowStart + static_cast<size_t>(x) * 3;
            const uint32_t key = (static_cast<uint32_t>(rgb[i]) << 16)
                                 | (static_cast<uint32_t>(rgb[i + 1]) << 8)
                                 | static_cast<uint32_t>(rgb[i + 2]);
            ++histogram[key];
            ++texels;
            if (key == backgroundKey) {
                ++backgroundCount;
            }
        }
    }
    uniqueColors = 0;
    for (const auto &[key, count] : histogram) {
        (void)key;
        if (count >= 16) {
            ++uniqueColors;
        }
    }
    coverage = texels > 0 ? 1.0f - static_cast<float>(backgroundCount) / static_cast<float>(texels) : 0.0f;
}

} // namespace

void test(const Options &options, const examples::RunOptions &run)
{
    // ----- 参数组合校验 ------------------------------------------------------
    if (options.staticPose && (options.clipIndex >= 0 || !options.animPath.empty() || options.animTimeSet)) {
        throw std::runtime_error("model_loading: --static cannot be combined with --clip/--anim/--time");
    }
    if (options.clipIndex >= 0 && !options.animPath.empty()) {
        throw std::runtime_error("model_loading: --clip and --anim are mutually exclusive");
    }
    if (options.animTimeSet && options.clipIndex < 0 && options.animPath.empty()) {
        throw std::runtime_error("model_loading: --time requires --clip or --anim");
    }

    // ----- 加载 ------------------------------------------------------------
    // 与 saba_viewer 一致，这里**不**做 normalizeSize：模型保留文件原始单位，
    // 相机取景（eye = center + (0.5,0.5,1)*radius*5、near/far = radius*{0.01,100}）、
    // 网格单位（AdjustSceneUnitScale）与阴影裁剪（near*10 .. far*0.1）全部按
    // 原始尺度推导，画面比例与 saba_viewer 逐项一致（归一化会改变模型与网格
    // 的尺度比）。flattenScene 仍开启，节点矩阵烘进顶点后 saba 风格的取景对
    // 任意层级文件都成立；蒙皮模型（PMX/PMD）由加载器跳过 flatten。
    // mmdDataDir 指向公共 toon 阶梯贴图（assets/mmd/toonXX.bmp）。
    ModelLoadOptions loadOptions;
    loadOptions.preferredLoader = options.loader;
    loadOptions.flattenScene = true;
    loadOptions.mmdDataDir = std::string(PROJECT_ROOT_PATH) + "/assets/mmd";
    const Model model = loadModel(options.modelPath, loadOptions);
    if (!model.valid()) {
        throw std::runtime_error("model_loading: no triangle geometry in " + options.modelPath);
    }

    uint32_t primitiveCount = 0;
    std::set<int> materialBatches;
    for (const Mesh &mesh : model.meshes) {
        for (const Primitive &primitive : mesh.primitives) {
            ++primitiveCount;
            materialBatches.insert(primitive.materialIndex);
        }
    }
    if (model.meshes.empty() || primitiveCount == 0) {
        primitiveCount = 1;
        materialBatches.insert(-1);
    }
    size_t mmdMaterialCount = 0;
    for (const Material &material : model.materials) {
        if (material.mmd.present) {
            ++mmdMaterialCount;
        }
    }

    // ----- 可选：模型与动画解耦的蒙皮动画 ------------------------------------
    // 动画有两个来源，都产出/引用只读 AnimationClip，再按骨名绑定到模型骨骼
    // （AnimationBinding/AnimationPlayer）：
    //   * --anim PATH：外部动画文件（如 VMD），经独立的动画加载器解析，模型
    //     加载器不知道动画格式；
    //   * --clip N  ：模型内嵌剪辑 Model::clips[N]（glTF/assimp 路径，如
    //     vampire.dae）。原 skeletal_animation 示例已合并到本示例。
    // 剪辑/模型互不改写；帧循环里把关节矩阵交给 MmdRenderer 做 GPU 蒙皮。
    std::unique_ptr<AnimationClip> externalClip;
    std::unique_ptr<AnimationPlayer> animationPlayer;
    const AnimationClip *activeClip = nullptr;
    std::string animationSource;
    if (!options.animPath.empty()) {
        externalClip = std::make_unique<AnimationClip>(loadModelAnimation(options.animPath));
        activeClip = externalClip.get();
        animationSource = options.animPath;
    } else if (options.clipIndex >= 0) {
        if (model.clips.empty()) {
            throw std::runtime_error("model_loading: '" + options.modelPath + "' contains no embedded animation clip");
        }
        if (options.clipIndex >= static_cast<int>(model.clips.size())) {
            throw std::runtime_error("model_loading: --clip " + std::to_string(options.clipIndex)
                                     + " is out of range, '" + options.modelPath + "' has "
                                     + std::to_string(model.clips.size()) + " clip(s)");
        }
        activeClip = &model.clips[static_cast<size_t>(options.clipIndex)];
        animationSource = "embedded clip " + std::to_string(options.clipIndex);
    }
    if (activeClip != nullptr) {
        if (!model.isSkinned()) {
            throw std::runtime_error("model_loading: animation requires a skinned model: " + options.modelPath);
        }
        animationPlayer = std::make_unique<AnimationPlayer>();
        animationPlayer->bind(model, *activeClip);
        const uint32_t boundChannels = animationPlayer->binding().boundCount();
        const uint32_t totalChannels = static_cast<uint32_t>(activeClip->channels.size());
        if (boundChannels == 0) {
            throw std::runtime_error("model_loading: no channel in '" + animationSource
                                     + "' matches a bone of '" + options.modelPath + "'");
        }
        std::cout << "[model_loading] animation " << animationSource << ": clip '" << activeClip->name
                  << "', " << activeClip->durationSeconds() << " s at " << activeClip->ticksPerSecond
                  << " ticks/s, " << totalChannels << " channel(s), " << boundChannels << " bound, "
                  << (activeClip->semantics == AnimationSemantics::eMmdOffset ? "mmd-offset" : "absolute-local")
                  << ", " << animationPlayer->jointCount() << " joint(s), "
                  << (options.animTimeSet ? "frozen" : "playing") << std::endl;
        if (!animationPlayer->binding().unboundChannels.empty()) {
            std::cout << "[model_loading] unbound channel(s) (" << animationPlayer->binding().unboundChannels.size()
                      << "):";
            size_t shown = 0;
            for (const std::string &name : animationPlayer->binding().unboundChannels) {
                if (shown++ >= 8) {
                    std::cout << " ...";
                    break;
                }
                std::cout << " " << name;
            }
            std::cout << std::endl;
        }
    }

    // ----- 取景 --------------------------------------------------------------
    // 静态模型沿用 saba_viewer 的 Model 包围盒取景（eye = center +
    // (0.5,0.5,1)*radius*5、fovY = 30°、near/far = radius*{0.01,100}）。
    // 播放动画时按整段剪辑的 CPU 蒙皮包络取景：PMX/PMD 的网格空间与世界空间
    // 同尺度（包络只避免挥手出框），而 .dae 等文件的顶点在网格空间（如 0.01
    // 根缩放），必须用关节矩阵变换后的包围盒，否则相机会按 270 单位网格取景。
    glm::vec3 framingMin = model.minBounds;
    glm::vec3 framingMax = model.maxBounds;
    if (animationPlayer) {
        const float duration = animationPlayer->duration();
        constexpr int kEnvelopeSamples = 24;
        animationPlayer->setLooping(false);
        for (int sample = 0; sample <= kEnvelopeSamples; ++sample) {
            animationPlayer->setTime(duration * static_cast<float>(sample) / static_cast<float>(kEnvelopeSamples));
            glm::vec3 lo(0.0f);
            glm::vec3 hi(0.0f);
            animationPlayer->computeSkinnedBounds(lo, hi);
            if (sample == 0) {
                framingMin = lo;
                framingMax = hi;
            } else {
                framingMin = glm::min(framingMin, lo);
                framingMax = glm::max(framingMax, hi);
            }
        }
        // 恢复用户请求的初始姿态/播放状态（冻结到 --time，或从 0 开始循环）。
        if (options.animTimeSet) {
            animationPlayer->setPlaying(false);
            animationPlayer->setTime(options.animTime);
        } else {
            animationPlayer->setLooping(true);
            animationPlayer->setPlaying(true);
            animationPlayer->setTime(0.0f);
        }
    }
    const mmd::Framing framing = animationPlayer ? mmd::computeFraming(framingMin, framingMax)
                                                 : mmd::computeFraming(model);
    Camera::Config cameraConfig;
    cameraConfig.position = framing.eye;
    cameraConfig.yawDegrees = framing.yawDegrees;
    cameraConfig.pitchDegrees = framing.pitchDegrees;
    cameraConfig.fovDegrees = framing.fovYDegrees;
    auto camera = std::make_shared<Camera>(cameraConfig);
    GLFWwindow window(run.width, run.height, camera, run.hidden);

    // UNORM 交换链复刻 saba_viewer 的非 sRGB 帧缓冲；自阴影用几何阶段写 4 层
    // gl_Layer，需要设备开启 geometryShader。
    DeviceRequirement requirement;
    requirement.swapchainFormat = vk::Format::eB8G8R8A8Unorm;
    requirement.geometryShader = options.selfShadow;
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT, requirement);

    mmd::ViewConfig viewConfig;
    viewConfig.enableSelfShadow = options.selfShadow;
    viewConfig.enableEdge = !options.noEdge;
    viewConfig.enableGroundShadow = !options.noGroundShadow;
    viewConfig.enableGrid = !options.noGrid;
    viewConfig.enableBackground = !options.noBackground;
    viewConfig.msaaSamples = options.msaaSamples;
    if (animationPlayer) {
        // 渲染器内部（投影 near/far、网格尺度）与示例相机必须用同一套包围盒。
        viewConfig.useFramingBounds = true;
        viewConfig.framingMinBounds = framingMin;
        viewConfig.framingMaxBounds = framingMax;
    }
    auto renderer = mmd::MmdRenderer::Create(mgr, model, viewConfig);

    std::cout << "[model_loading] " << options.modelPath << ": " << model.vertices.size() << " vertices, "
              << model.indices.size() << " indices (" << model.indices.size() / 3 << " triangles), "
              << primitiveCount << " primitive(s) in " << materialBatches.size() << " material batch(es), "
              << model.nodes.size() << " node(s), " << model.images.size() << " image(s)" << std::endl;
    std::cout << "[model_loading] bounds " << model.minBounds.x << "," << model.minBounds.y << ","
              << model.minBounds.z << " .. " << model.maxBounds.x << "," << model.maxBounds.y << ","
              << model.maxBounds.z << std::endl;
    if (animationPlayer) {
        std::cout << "[model_loading] framing bounds (skinned clip envelope) " << framingMin.x << "," << framingMin.y
                  << "," << framingMin.z << " .. " << framingMax.x << "," << framingMax.y << "," << framingMax.z
                  << std::endl;
    }
    std::cout << "[model_loading] framed at eye (" << framing.eye.x << "," << framing.eye.y << ","
              << framing.eye.z << ") yaw " << framing.yawDegrees << " deg, pitch " << framing.pitchDegrees
              << " deg, fov " << framing.fovYDegrees << " deg, near " << framing.nearClip << ", far "
              << framing.farClip << std::endl;
    std::cout << "[model_loading] renderer: saba_viewer look, " << mmdMaterialCount << " MMD material(s), "
              << "self-shadow " << (viewConfig.enableSelfShadow ? "on" : "off") << ", edge "
              << (viewConfig.enableEdge ? "on" : "off") << ", ground-shadow "
              << (viewConfig.enableGroundShadow ? "on" : "off") << ", grid "
              << (viewConfig.enableGrid ? "on" : "off") << ", background "
              << (viewConfig.enableBackground ? "on" : "off") << ", MSAA " << options.msaaSamples << "x"
              << std::endl;

    // ----- 帧循环 ----------------------------------------------------------
    auto sequence = mgr->DrawFrameSequence();
    // 模型已由加载器居中并缩放；这里只有可选的检查用绕 Y 旋转。
    const glm::mat4 modelMatrix =
        glm::rotate(glm::mat4(1.0f), glm::radians(options.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));

    bool dumpPending = false;
    uint32_t dumpsWritten = 0;
    examples::FrameRunner runner(run);
    float previousAnimTime = 0.0f;
    bool firstAnimFrame = true;

    while (!window.shouldClose() && runner.shouldContinue()) {
        window.poolEvents();
        runner.applyScriptedResize(window);
        float currentTime = 0.0f;
        window.processInputEvents(currentTime);
        currentTime = runner.frameTime(currentTime);
        if (animationPlayer && !options.animTimeSet) {
            const float delta = firstAnimFrame ? 0.0f : std::max(0.0f, currentTime - previousAnimTime);
            animationPlayer->update(delta);
            previousAnimTime = currentTime;
            firstAnimFrame = false;
        }

        if (!sequence->prepareFrame()) {
            continue;
        }
        const uint32_t frame = sequence->getFrameInFlight();
        const vk::Extent2D extent = *mgr->getSwapChain()->getExtent2D();
        const float aspect = static_cast<float>(extent.width)
                             / static_cast<float>(extent.height > 0 ? extent.height : 1);

        if (runner.dumpDue(runner.rendered())) {
            dumpPending = true;
        }

        const std::span<const glm::mat4> jointMatrices =
            animationPlayer ? std::span<const glm::mat4>(animationPlayer->jointMatrices())
                            : std::span<const glm::mat4>();
        renderer->UpdateFrame(frame, camera->viewMatrix(), aspect, modelMatrix, jointMatrices);

        sequence->beginRecording();
        renderer->RecordFrame(*sequence, frame);
        sequence->endRecording();
        sequence->submitFrame();

        if (dumpPending) {
            ImageReadback readback(mgr->getLogicalDevice(), mgr->memoryProperties(), mgr->getMemoryAllocator(),
                                   mgr->getGraphicsQueue(), *mgr->getQueueFamilyIndices().graphicsFamily);

            const std::vector<vk::Image> &swapImages = mgr->getSwapChain()->getImages();
            const uint32_t imageIndex = sequence->getImageIndex();
            if (imageIndex >= swapImages.size()) {
                throw std::runtime_error("model_loading: swapchain image index out of range");
            }
            DumpRequest request;
            request.label = "model";
            request.image = swapImages[imageIndex];
            request.format = *mgr->getSwapChain()->getImageFormat();
            request.extent = extent;
            request.layout = vk::ImageLayout::ePresentSrcKHR;
            request.encoding = DumpEncoding::eColor;
            const auto results = DumpImages(readback, {request}, run.dumpDir, 0);

            float coverage = 0.0f;
            size_t uniqueColors = 0;
            analyseFrame(results[0].rgb8, extent.width, extent.height, coverage, uniqueColors);
            std::cout << "[dump] " << results[0].path.string() << " coverage=" << coverage
                      << " uniqueColors=" << uniqueColors << " mean=(" << results[0].meanColor.r << ","
                      << results[0].meanColor.g << "," << results[0].meanColor.b << ")" << std::endl;

            dumpPending = false;
            ++dumpsWritten;
        }

        if (!sequence->presentFrame()) {
            continue;
        }
        runner.onFramePresented();
    }

    auto &verify = examples::CurrentVerify();
    verify.check("model has triangle geometry", model.valid() && !model.indices.empty(),
                 std::to_string(model.vertices.size()) + " vertices, " +
                     std::to_string(materialBatches.size()) + " batch(es)");
    if (run.frameLimit() > 0) {
        verify.checkEqual("presented frames", runner.rendered(), run.frameLimit());
    } else {
        verify.check("presented frames", runner.rendered() > 0,
                     "rendered=" + std::to_string(runner.rendered()));
    }
    if (run.dump) {
        verify.check("capture written", dumpsWritten > 0, "batches=" + std::to_string(dumpsWritten));
    }
    if (animationPlayer) {
        verify.check("animation channels bound", animationPlayer->binding().boundCount() > 0,
                     std::to_string(animationPlayer->binding().boundCount()) + " / " +
                         std::to_string(activeClip->channels.size()) + " channel(s) bound");
        verify.check("skin joint matrices available",
                     model.isSkinned() && animationPlayer->jointCount() == model.skins[0].joints.size()
                         && animationPlayer->jointCount() > 0,
                     std::to_string(animationPlayer->jointCount()) + " joint(s)");
        bool finite = true;
        for (const glm::mat4 &matrix : animationPlayer->jointMatrices()) {
            for (int column = 0; column < 4; ++column) {
                for (int row = 0; row < 4; ++row) {
                    if (!std::isfinite(matrix[column][row])) {
                        finite = false;
                    }
                }
            }
        }
        verify.check("joint matrices are finite", finite);
    }
    if (run.stats) {
        std::cout << "[stats] frames=" << runner.rendered() << " vertices=" << model.vertices.size()
                  << " indices=" << model.indices.size() << " draws=" << materialBatches.size();
        if (animationPlayer) {
            std::cout << " animTime=" << animationPlayer->time() << " joints=" << animationPlayer->jointCount()
                      << " boundChannels=" << animationPlayer->binding().boundCount();
        }
        std::cout << "\n";
    }
}

int main(int argc, char **argv)
{
    return examples::RunMain(argc, argv, "model_loading", [](examples::CommandLine &cli) {
        Options options;
        cli.setDescription("加载模型并以 saba_viewer 的显示效果渲染（默认 backpack；支持 --anim/--clip 蒙皮动画）");
        cli.onOption("--model", [&](const std::string &value) {
            if (value.empty()) {
                throw std::runtime_error("--model needs a non-empty path");
            }
            options.modelPath = value;
        }, "模型文件路径", "PATH");
        cli.onOption("--loader", [&](const std::string &value) { options.loader = value; },
                     "指定加载器（默认按扩展名/魔数分派）", "NAME");
        cli.onOption("--anim", [&](const std::string &value) {
            if (value.empty()) {
                throw std::runtime_error("--anim needs a non-empty path");
            }
            options.animPath = value;
        }, "可选：独立动画文件（如 VMD），与模型解耦加载并按骨名绑定", "PATH");
        cli.onOption("--clip", [&](const std::string &value) {
            options.clipIndex = examples::ParseI32("--clip", value);
        }, "可选：播放模型内嵌剪辑 Model::clips[N]（如 assimp 的 .dae）；与 --anim 互斥", "N");
        cli.onFlag("--static", [&]() { options.staticPose = true; },
                   "强制绑定姿态（兼容原 skeletal_animation --static；不能与 --clip/--anim/--time 同用）");
        cli.onOption("--time", [&](const std::string &value) {
            options.animTime = examples::ParseFloat("--time", value, 0.0f, 1.0e6f);
            options.animTimeSet = true;
        }, "固定动画时间（秒，配合 --anim/--clip；不给则实时循环播放）", "SEC");
        cli.onOption("--yaw", [&](const std::string &value) {
            options.yawDegrees = examples::ParseFloat("--yaw", value, -3600.0f, 3600.0f);
        }, "绕 Y 轴旋转角度", "DEG");
        cli.onFlag("--self-shadow", [&]() { options.selfShadow = true; },
                   "启用 4 级联自阴影（默认关，与 saba_viewer 默认一致）");
        cli.onFlag("--no-edge", [&]() { options.noEdge = true; }, "关闭 MMD 描边外壳");
        cli.onFlag("--no-ground-shadow", [&]() { options.noGroundShadow = true; }, "关闭地面投影影");
        cli.onFlag("--no-grid", [&]() { options.noGrid = true; }, "关闭地面网格");
        cli.onFlag("--no-background", [&]() { options.noBackground = true; }, "关闭渐变背景（用清屏色）");
        cli.onOption("--msaa", [&](const std::string &value) {
            options.msaaSamples = examples::ParseU32("--msaa", value, 1, 64);
        }, "主 pass MSAA 采样数（1 关闭，默认 4，超出设备支持时自动降级）", "N");
        const examples::RunOptions &run = cli.parse();
        test(options, run);
        return 0;
    });
}
