#include "CameraController.h"

#include <utility>

FirstPersonCameraController::FirstPersonCameraController(std::shared_ptr<Camera> camera, Bindings bindings,
                                                         Settings settings) :
    m_camera(std::move(camera)), m_settings(settings)
{
    if (bindings.forward != 0) {
        m_actions.bind(Action::MoveForward, bindings.forward);
    }
    if (bindings.backward != 0) {
        m_actions.bind(Action::MoveBackward, bindings.backward);
    }
    if (bindings.left != 0) {
        m_actions.bind(Action::MoveLeft, bindings.left);
    }
    if (bindings.right != 0) {
        m_actions.bind(Action::MoveRight, bindings.right);
    }
}

FirstPersonCameraController::FirstPersonCameraController(std::shared_ptr<Camera> camera, ActionMap actions,
                                                         Settings settings) :
    m_camera(std::move(camera)), m_actions(std::move(actions)), m_settings(settings)
{
}

void FirstPersonCameraController::update(float deltaTime, const InputSnapshot &input)
{
    if (!m_camera) {
        return;
    }

    // 先汇总本帧局部移动方向，再一次性平移；同一对相反动作自然抵消。
    glm::vec3 localDelta(0.0f);
    if (m_actions.isDown(input, Action::MoveForward)) {
        localDelta.z += 1.0f;
    }
    if (m_actions.isDown(input, Action::MoveBackward)) {
        localDelta.z -= 1.0f;
    }
    if (m_actions.isDown(input, Action::MoveLeft)) {
        localDelta.x -= 1.0f;
    }
    if (m_actions.isDown(input, Action::MoveRight)) {
        localDelta.x += 1.0f;
    }

    if (localDelta.x != 0.0f || localDelta.y != 0.0f || localDelta.z != 0.0f) {
        m_camera->moveLocal(localDelta * (m_camera->movementSpeed() * deltaTime));
    }

    if (input.uiCursorMode()) {
        return;
    }

    // 快照的 cursorDelta 使用窗口坐标（+y 向下），Camera 的 pitch 以 +y 向上。
    const glm::vec2 delta = input.cursorDelta();
    if (delta.x != 0.0f || delta.y != 0.0f) {
        m_camera->rotateBy(delta.x * m_settings.mouseSensitivity, -delta.y * m_settings.mouseSensitivity);
    }

    const float scroll = input.scroll().y;
    if (scroll != 0.0f) {
        m_camera->adjustFovBy(-scroll * m_settings.zoomStepDegrees);
    }
}
