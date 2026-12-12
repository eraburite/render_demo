#include "CameraController.h"

#include <utility>

FirstPersonCameraController::FirstPersonCameraController(std::shared_ptr<Camera> camera, Bindings bindings) :
    m_camera(std::move(camera)), m_bindings(bindings)
{
}

void FirstPersonCameraController::update(float deltaTime, const InputSnapshot &input)
{
    if (!m_camera) {
        return;
    }

    if (input.keyDown(m_bindings.forward)) {
        m_camera->ProcessKeyboard(FORWARD, deltaTime);
    }
    if (input.keyDown(m_bindings.backward)) {
        m_camera->ProcessKeyboard(BACKWARD, deltaTime);
    }
    if (input.keyDown(m_bindings.left)) {
        m_camera->ProcessKeyboard(LEFT, deltaTime);
    }
    if (input.keyDown(m_bindings.right)) {
        m_camera->ProcessKeyboard(RIGHT, deltaTime);
    }

    if (input.uiCursorMode()) {
        return;
    }

    // 快照的 cursorDelta 使用窗口坐标（+y 向下），Camera 期望 +y 向上。
    const glm::vec2 delta = input.cursorDelta();
    if (delta.x != 0.0f || delta.y != 0.0f) {
        m_camera->ProcessMouseMovement(delta.x, -delta.y);
    }

    const float scroll = input.scroll().y;
    if (scroll != 0.0f) {
        m_camera->ProcessMouseScroll(scroll);
    }
}
