#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ModelAsset.h"

class RenderManager;
class IRenderPass;
class LoopSequence;

// ---------------------------------------------------------------------------
// MMD 渲染能力（框架拓展层）：复刻 saba_viewer 的模型显示效果。
//
// 渲染管线与 saba_viewer 一一对应，颜色全程按文件里的 raw 值运算（调用方需把
// 交换链设为非 sRGB 格式，例如 DeviceRequirement::swapchainFormat =
// eB8G8R8A8Unorm）：
//   * 背景渐变 + y = 0 平面网格（saba Viewer 的 bg / grid）；
//   * MMD 主着色：diffuse * lightColor + ambient 后乘 diffuse 贴图、按法线
//     光照 ln 查 toon 阶梯贴图、可选 sphere 贴图、可选高光、材质/贴图 alpha；
//     非 MMD 材质退化为同一管线上的简单 Lambert + 贴图；
//   * 描边外壳：屏幕空间法线外扩 + 正面剔除（mmd_edge）；
//   * 地面投影影：沿光线投影到 y = 0 平面（saba ground shadow）；
//   * 自阴影：4 级联深度贴图（2D 数组，几何阶段 gl_Layer 写 4 层），默认关闭
//     （与 saba_viewer 默认一致，--self-shadow 打开）。需要调用方在
//     DeviceRequirement 里 Request geometryShader = true。
//
// 所有渲染状态（每材质 asset/管线、共享去重后的贴图、阴影 pass、每帧 UBO）
// 都封装在 MmdRenderer 里，示例只需要在帧循环里调用 UpdateFrame + RecordFrame。
// ---------------------------------------------------------------------------
namespace mmd {

struct ViewConfig {
    // saba Light 的默认值。
    glm::vec3 lightColor{0.6f, 0.6f, 0.6f};
    glm::vec3 lightDirection{-0.5f, -1.0f, -0.5f};
    // saba ViewerContext 的 MMD 地面影颜色默认 (0, 0, 0, 1)（alpha = 1 不混合）。
    glm::vec4 groundShadowColor{0.0f, 0.0f, 0.0f, 1.0f};
    // saba Viewer 的 DefaultBGColor1 / DefaultBGColor2。
    glm::vec3 backgroundColorTop{0.2f, 0.2f, 0.2f};
    glm::vec3 backgroundColorBottom{0.4f, 0.4f, 0.4f};

    bool enableBackground = true;
    bool enableGrid = true;
    bool enableEdge = true;
    bool enableGroundShadow = true;
    // saba_viewer 默认关闭自阴影（ViewerContext::m_shadowEnabled = false）。
    bool enableSelfShadow = false;

    // saba ShadowMap 默认 bias（GL 裁剪空间 z 偏移 [-1, 1] 口径）。
    float shadowBias = 0.01f;
    uint32_t shadowMapResolution = 1024;

    // 主 pass 的 MSAA 采样数（1 = 关闭）。saba_viewer 由 init.lua 的 MSAA 段
    // 控制（默认关，常用 4x）；这里默认 4x 让边缘/网格/描边与开启 MSAA 的
    // saba_viewer 观感一致。设备不支持请求值时自动降级 8 -> 4 -> 2 -> 1。
    uint32_t msaaSamples = 4;

    // 可选取景包围盒：蒙皮模型的顶点位于网格空间（如 .dae 的 0.01 根缩放），
    // 像素实际落在关节矩阵变换后的世界空间，此时由调用方传入蒙皮后的包围盒
    // （当前姿态或整段剪辑包络），而不是让渲染器用 Model::minBounds/maxBounds
    // 推算相机与 near/far/grid。false 时沿用 computeFraming(model)。
    bool useFramingBounds = false;
    glm::vec3 framingMinBounds{0.0f};
    glm::vec3 framingMaxBounds{0.0f};
};

// saba Viewer::InitializeScene / Camera::Initialize 的取景参数。
struct Framing {
    glm::vec3 center{0.0f};
    glm::vec3 eye{0.0f};
    float radius = 1.0f;
    float yawDegrees = -90.0f;
    float pitchDegrees = 0.0f;
    float fovYDegrees = 30.0f; // saba Camera 默认 fovY = 30°
    float nearClip = 0.01f;
    float farClip = 100.0f;
    float gridUnitScale = 1.0f; // saba AdjustSceneUnitScale
};

// 按模型包围盒计算 saba 风格的取景（eye = center + (0.5, 0.5, 1) * radius * 5，
// radius 为半对角线长度；near/far = radius * {0.01, 100}）。
Framing computeFraming(const Model &model);
// 同上，但包围盒由调用方给出（用于蒙皮后几何的取景，见 ViewConfig 说明）。
Framing computeFraming(const glm::vec3 &minBounds, const glm::vec3 &maxBounds);

class MmdRenderer {
public:
    static std::shared_ptr<MmdRenderer> Create(const std::shared_ptr<RenderManager> &manager, const Model &model,
                                               const ViewConfig &config = {});
    ~MmdRenderer();

    MmdRenderer(const MmdRenderer &) = delete;
    MmdRenderer &operator=(const MmdRenderer &) = delete;

    const Framing &framing() const;

    // 每帧更新所有 UBO：
    //   view        = 相机视图矩阵（Camera::viewMatrix()）
    //   aspect      = 交换链宽高比
    //   modelMatrix = 模型矩阵（如 --yaw 的绕 Y 旋转）
    // 投影使用 computeFraming 得到的 fovY / near / far（Vulkan 深度 + Y 翻转）。
    //
    // jointMatrices（可选）：顺序与 model.skins[0].joints 一致的关节矩阵
    // （world(node) * inverseBind）。传入非空数组时启用 GPU 蒙皮（主/描边/
    // 地面影/自阴影四个顶点阶段都做加权蒙皮，关节矩阵走 SSBO，无 64 骨上限）；
    // 空数组表示不蒙皮（静态路径逐字节保持原样；蒙皮模型等同绑定姿态）。
    // 渲染器不认识 AnimationClip/Player：动画数据由调用方解耦地提供。
    void UpdateFrame(uint32_t frameInFlight, const glm::mat4 &view, float aspect, const glm::mat4 &modelMatrix,
                     std::span<const glm::mat4> jointMatrices = {});

    // 在 sequence->beginRecording() 与 endRecording() 之间调用：
    // 录制本帧 UBO 同步操作、阴影 pass（启用时）与主 pass。
    void RecordFrame(LoopSequence &sequence, uint32_t frameInFlight) const;

    std::shared_ptr<IRenderPass> mainPass() const;
    std::shared_ptr<IRenderPass> shadowPass() const;

    struct Impl;

private:
    explicit MmdRenderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace mmd
