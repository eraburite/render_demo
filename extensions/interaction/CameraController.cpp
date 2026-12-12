#include "CameraController.h"

#include <utility>

FirstPersonCameraController::FirstPersonCameraController(std::shared_ptr<Camera> camera, Bindings bindings) :
    m_camera(std::move(camera))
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

FirstPersonCameraController::FirstPersonCameraController(std::shared_ptr<Camera> camera, ActionMap actions) :
    m_camera(std::move(camera)), m_actions(std::move(actions))
{
}

void FirstPersonCameraController::update(float deltaTime, const InputSnapshot &input)
{
    if (!m_camera) {
        return;
    }

    if (m_actions.isDown(input, Action::MoveForward)) {
        m_camera->ProcessKeyboard(FORWARD, deltaTime);
    }
    if (m_actions.isDown(input, Action::MoveBackward)) {
        m_camera->ProcessKeyboard(BACKWARD, deltaTime);
    }
    if (m_actions.isDown(input, Action::MoveLeft)) {
        m_camera->ProcessKeyboard(LEFT, deltaTime);
    }
    if (m_actions.isDown(input, Action::MoveRight)) {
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
