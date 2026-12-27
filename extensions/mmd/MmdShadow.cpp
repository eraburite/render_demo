#include "MmdShadow.h"

#include <algorithm>
#include <limits>

namespace mmd {

std::array<float, kCascadeCount + 1> computeSplitPositions(float nearClip, float farClip, float lambda)
{
    std::array<float, kCascadeCount + 1> splits{};
    if (kCascadeCount == 1) {
        splits[0] = nearClip;
        splits[1] = farClip;
        return splits;
    }
    for (uint32_t i = 1; i <= kCascadeCount; ++i) {
        const float ratio = static_cast<float>(i) / static_cast<float>(kCascadeCount);
        const float ciLog = nearClip * std::pow(farClip / nearClip, ratio);
        const float ciUni = nearClip + (farClip - nearClip) * ratio;
        splits[i] = lambda * ciLog + ciUni * (1.0f - lambda);
    }
    splits[0] = nearClip;
    // saba 在循环之后又把最后一项覆盖回 farClip，模板里照抄。
    splits[kCascadeCount] = farClip;
    return splits;
}

CascadeShadowMap computeCascadeShadowMap(const PerspectiveCamera &camera, const glm::vec3 &lightDirection,
                                         float shadowNearClip, float shadowFarClip, float lambda)
{
    CascadeShadowMap result;
    result.splits = computeSplitPositions(shadowNearClip, shadowFarClip, lambda);

    // 光视图与 saba 相同：eye = 原点，目标 = 光线方向，up = cross(u, w)。
    const glm::mat4 invView = glm::inverse(camera.view);
    glm::mat4 lightView;
    {
        const glm::vec3 n(1.0f, 0.0f, 0.0f);
        const glm::vec3 m(0.0f, 1.0f, 0.0f);
        glm::vec3 w = lightDirection;
        glm::vec3 u = glm::cross(w, n);
        if (glm::length(u) < 1.0e-5f) {
            u = glm::cross(w, m);
        }
        u = glm::normalize(u);
        const glm::vec3 v = glm::cross(u, w);
        lightView = glm::lookAt(glm::vec3(0.0f), w, v);
    }
    const glm::mat4 toLightView = lightView * invView;

    const float tanHalfFovY = glm::tan(camera.fovYRadians * 0.5f);
    const float tanHalfFovX = tanHalfFovY * camera.aspect;

    for (uint32_t i = 0; i < kCascadeCount; ++i) {
        const float nearClip = result.splits[i];
        const float farClip = result.splits[i + 1];

        const float xn = nearClip * tanHalfFovX;
        const float xf = farClip * tanHalfFovX;
        const float yn = nearClip * tanHalfFovY;
        const float yf = farClip * tanHalfFovY;

        // 相机视图空间里的视锥切片 8 个角点（右手系，前方为 -z）。
        const glm::vec3 corners[8] = {
            glm::vec3(xn, yn, -nearClip),   glm::vec3(-xn, yn, -nearClip),
            glm::vec3(xn, -yn, -nearClip),  glm::vec3(-xn, -yn, -nearClip),
            glm::vec3(xf, yf, -farClip),    glm::vec3(-xf, yf, -farClip),
            glm::vec3(xf, -yf, -farClip),   glm::vec3(-xf, -yf, -farClip),
        };
        glm::vec3 bboxMin(std::numeric_limits<float>::max());
        glm::vec3 bboxMax(-std::numeric_limits<float>::max());
        for (const glm::vec3 &corner : corners) {
            const glm::vec3 p = glm::vec3(toLightView * glm::vec4(corner, 1.0f));
            bboxMin = glm::min(bboxMin, p);
            bboxMax = glm::max(bboxMax, p);
        }

        // saba 的 GL 正交矩阵在 xy 上把 [min,max] 映到 [-1,1]，z 映到 [-1,1]
        // 且方向是反向的（min.z → -1，max.z → +1）。这里把 z 折算成 Vulkan
        // 深度 [0,1]：window = (ndc_gl + 1) / 2，于是
        //   m22 = 1 / (max.z - min.z), m32 = -min.z / (max.z - min.z)。
        // 近光面在光视空间里 z_view 更接近 0（即 max.z），因此映射到 1，
        // 与 saba 的反向深度语义一致。
        const float xExtent = std::max(bboxMax.x - bboxMin.x, 1.0e-6f);
        const float yExtent = std::max(bboxMax.y - bboxMin.y, 1.0e-6f);
        const float zExtent = std::max(bboxMax.z - bboxMin.z, 1.0e-6f);
        glm::mat4 projection(1.0f);
        projection[0][0] = 2.0f / xExtent;
        projection[3][0] = -(bboxMax.x + bboxMin.x) / xExtent;
        projection[1][1] = 2.0f / yExtent;
        projection[3][1] = -(bboxMax.y + bboxMin.y) / yExtent;
        projection[2][2] = 1.0f / zExtent;
        projection[3][2] = -bboxMin.z / zExtent;

        result.cascades[i].lightViewProj = projection * lightView;
        result.cascades[i].nearClip = nearClip;
        result.cascades[i].farClip = farClip;
    }
    return result;
}

glm::mat4 computeGroundShadowMatrix(const glm::vec4 &plane, const glm::vec3 &lightTowardLight)
{
    // 与 saba GLMMDModelDrawer::Draw 中的 shadow 矩阵逐项一致（列主序）。
    const glm::vec3 &l = lightTowardLight;
    glm::mat4 shadow(1.0f);
    shadow[0][0] = plane.y * l.y + plane.z * l.z;
    shadow[0][1] = -plane.x * l.y;
    shadow[0][2] = -plane.x * l.z;
    shadow[0][3] = 0.0f;

    shadow[1][0] = -plane.y * l.x;
    shadow[1][1] = plane.x * l.x + plane.z * l.z;
    shadow[1][2] = -plane.y * l.z;
    shadow[1][3] = 0.0f;

    shadow[2][0] = -plane.z * l.x;
    shadow[2][1] = -plane.z * l.y;
    shadow[2][2] = plane.x * l.x + plane.y * l.y;
    shadow[2][3] = 0.0f;

    shadow[3][0] = -plane.w * l.x;
    shadow[3][1] = -plane.w * l.y;
    shadow[3][2] = -plane.w * l.z;
    shadow[3][3] = plane.x * l.x + plane.y * l.y + plane.z * l.z;
    return shadow;
}

glm::mat4 computeGroundShadowMatrix(const glm::vec3 &lightDirection)
{
    // saba：plane 固定 y = 0，light = -lightDir（不归一化）。
    return computeGroundShadowMatrix(glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), -lightDirection);
}

} // namespace mmd
