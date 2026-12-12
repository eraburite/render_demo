#include "Camera.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

namespace {

constexpr float kMinVectorLengthSquared = 1.0e-8f;

float clampPitchDegrees(float pitchDegrees)
{
    return std::clamp(pitchDegrees, -Camera::kMaxAbsPitchDegrees, Camera::kMaxAbsPitchDegrees);
}

float clampFovDegrees(float fovDegrees)
{
    return std::clamp(fovDegrees, Camera::kMinFovDegrees, Camera::kMaxFovDegrees);
}

glm::vec3 normalizeOr(const glm::vec3 &value, const glm::vec3 &fallback)
{
    const float lengthSquared = glm::dot(value, value);
    if (lengthSquared <= kMinVectorLengthSquared) {
        return fallback;
    }
    return value / std::sqrt(lengthSquared);
}

} // namespace

Camera::Camera() : Camera(Config{})
{
}

Camera::Camera(const Config &config) :
    m_position(config.position), m_worldUp(normalizeOr(config.worldUp, glm::vec3(0.0f, 1.0f, 0.0f))),
    m_yawDegrees(config.yawDegrees), m_pitchDegrees(clampPitchDegrees(config.pitchDegrees)),
    m_movementSpeed(std::max(0.0f, config.movementSpeed)), m_fovDegrees(clampFovDegrees(config.fovDegrees))
{
    rebuildBasis();
}

Camera::Camera(glm::vec3 position, glm::vec3 worldUp, float yawDegrees, float pitchDegrees) :
    Camera(Config{position, worldUp, yawDegrees, pitchDegrees})
{
}

glm::mat4 Camera::viewMatrix() const
{
    return glm::lookAt(m_position, m_position + m_front, m_up);
}

void Camera::setMovementSpeed(float speed)
{
    m_movementSpeed = std::max(0.0f, speed);
}

void Camera::setWorldUp(const glm::vec3 &worldUp)
{
    m_worldUp = normalizeOr(worldUp, glm::vec3(0.0f, 1.0f, 0.0f));
    rebuildBasis();
}

void Camera::setYawPitchDegrees(float yawDegrees, float pitchDegrees)
{
    m_yawDegrees = yawDegrees;
    m_pitchDegrees = clampPitchDegrees(pitchDegrees);
    rebuildBasis();
}

void Camera::rotateBy(float deltaYawDegrees, float deltaPitchDegrees)
{
    setYawPitchDegrees(m_yawDegrees + deltaYawDegrees, m_pitchDegrees + deltaPitchDegrees);
}

void Camera::moveLocal(const glm::vec3 &localDelta)
{
    m_position += m_right * localDelta.x + m_up * localDelta.y + m_front * localDelta.z;
}

void Camera::setFovDegrees(float fovDegrees)
{
    m_fovDegrees = clampFovDegrees(fovDegrees);
}

void Camera::adjustFovBy(float deltaDegrees)
{
    setFovDegrees(m_fovDegrees + deltaDegrees);
}

void Camera::rebuildBasis()
{
    const float yawRadians = glm::radians(m_yawDegrees);
    const float pitchRadians = glm::radians(m_pitchDegrees);
    const float cosPitch = std::cos(pitchRadians);

    m_front = glm::normalize(glm::vec3(std::cos(yawRadians) * cosPitch, std::sin(pitchRadians),
                                       std::sin(yawRadians) * cosPitch));

    // 视线与 worldUp 共线时叉积退化：换一个不共线的参考轴，避免产生 NaN。
    glm::vec3 right = glm::cross(m_front, m_worldUp);
    if (glm::dot(right, right) <= kMinVectorLengthSquared) {
        const glm::vec3 fallbackUp =
            std::abs(m_front.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
        right = glm::cross(m_front, fallbackUp);
    }

    m_right = glm::normalize(right);
    m_up = glm::normalize(glm::cross(m_right, m_front));
}
