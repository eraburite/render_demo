#pragma once

#include <array>
#include <cstdint>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

// ---------------------------------------------------------------------------
// saba_viewer 阴影相关的纯数学：级联分割、光空间正交拟合、地面投影影矩阵。
//
// 行为与 saba Viewer/ShadowMap.cpp 与 GLMMDModelDrawer.cpp 逐项一致，只是把
// GL 的 [-1,1] 深度换成 Vulkan 的 [0,1]：
//   * 分割位置：log/uniform 混合（lambda = 0.5），共 kCascadeCount 层；
//   * 光空间视锥：光视图不带平移（lookAt(0, lightDir, v)），每层用相机视锥
//     切片在光视空间里的包围盒做正交投影；
//   * 深度方向沿用 saba 的“反向深度”（近光 = 1，远光 = 0）——saba 的
//     深度测试用 GL_LESS 且比较函数也是 LESS，整套比较语义与这一方向绑定；
//     换成正向深度后阴影可见性会整体反转，所以这里显式保留；
//   * 地面影矩阵：沿光线把点投影到 y = 0 平面（saba 的 shadow 矩阵原式）。
//
// 这些函数不依赖 Vulkan / RenderManager，可单独做数值单测。
// ---------------------------------------------------------------------------
namespace mmd {

inline constexpr uint32_t kCascadeCount = 4;
// saba ShadowMap 默认值（GL 裁剪空间 z 偏移，范围 [-1,1]）。
inline constexpr float kDefaultShadowBias = 0.01f;
// 光空间深度：saba 用反向深度，采样比较的偏移量是 Vulkan [0,1] 深度里的
// bias * 0.5。
inline constexpr float kVulkanDepthBiasScale = 0.5f;

// saba Camera 的投影参数（右乘视图矩阵后进入光视空间拟合）。
struct PerspectiveCamera {
    glm::mat4 view{1.0f};
    float fovYRadians = glm::radians(30.0f);
    float aspect = 1.0f;
    float nearClip = 0.01f;
    float farClip = 100.0f;
};

struct ShadowCascade {
    // 光空间投影：proj * lightView，Vulkan 深度 [0,1]、反向深度。
    glm::mat4 lightViewProj{1.0f};
    float nearClip = 0.0f;
    float farClip = 0.0f;
};

struct CascadeShadowMap {
    std::array<ShadowCascade, kCascadeCount> cascades{};
    // splits[0] = near，splits[kCascadeCount] = far。
    std::array<float, kCascadeCount + 1> splits{};
};

// saba ShadowMap::CalcSplitPositions：splits[i] = lambda*log + (1-lambda)*uniform，
// 首尾固定为 near / far。
std::array<float, kCascadeCount + 1> computeSplitPositions(float nearClip, float farClip, float lambda = 0.5f);

// saba ShadowMap::CalcShadowMap 的移植。`lightDirection` 是光线传播方向
// （saba Light 默认 (-0.5, -1, -0.5)，不要求归一化）。
CascadeShadowMap computeCascadeShadowMap(const PerspectiveCamera &camera, const glm::vec3 &lightDirection,
                                         float shadowNearClip, float shadowFarClip, float lambda = 0.5f);

// saba Viewer::InitializeScene：阴影裁剪范围 = 相机 near*10 .. far*0.1。
inline float shadowNearFromCamera(float cameraNearClip)
{
    return cameraNearClip * 10.0f;
}
inline float shadowFarFromCamera(float cameraFarClip)
{
    return cameraFarClip * 0.1f;
}

// saba GLMMDModelDrawer 的地面投影影矩阵：把点沿光线方向投影到平面
// plane = (a, b, c, d)（平面方程 ax + by + cz + d = 0）上。
// `lightTowardLight` 是 saba 里的 light = -lightDirection（朝向光源，未归一化）。
glm::mat4 computeGroundShadowMatrix(const glm::vec4 &plane, const glm::vec3 &lightTowardLight);

// 固定平面 y = 0，`lightDirection` 为光线传播方向（内部取反，与 saba 一致）。
glm::mat4 computeGroundShadowMatrix(const glm::vec3 &lightDirection);

} // namespace mmd
