#include "InteractionSystem.h"

#include <utility>

InteractionSystem::InteractionSystem(std::shared_ptr<Camera> camera, FirstPersonCameraController::Bindings bindings,
                                     FirstPersonCameraController::Settings settings) :
    m_camera(std::move(camera))
{
    if (m_camera) {
        m_cameraController = std::make_unique<FirstPersonCameraController>(m_camera, bindings, settings);
    }
}

void InteractionSystem::updateCamera(float deltaTime)
{
    if (m_cameraController) {
        m_cameraController->update(deltaTime, m_input);
    }
}

Camera *InteractionSystem::camera() const
{
    return m_cameraController ? &m_cameraController->camera() : m_camera.get();
}

void InteractionSystem::setCameraController(std::unique_ptr<ICameraController> controller)
{
    m_cameraController = std::move(controller);
}

void InteractionSystem::poll(float deltaTime, const RawInputState &raw)
{
    m_input.m_deltaTime = deltaTime;
    m_input.m_cursor = raw.cursor;
    m_input.m_cursorDelta = raw.cursorDelta;
    m_input.m_scroll = raw.scroll;
    m_input.m_uiCursorMode = raw.uiCursorMode;

    for (int key = 0; key < InputSnapshot::kMaxKeys; ++key) {
        const size_t index = static_cast<size_t>(key);
        const bool down = raw.keys[index];
        const bool wasDown = m_previousRaw.keys[index];

        m_input.m_keys[index].down = down;
        m_input.m_keys[index].pressed = down && !wasDown;
        m_input.m_keys[index].released = !down && wasDown;
        m_input.m_previousDown[index] = wasDown;
    }

    for (int button = 0; button < InputSnapshot::kMaxButtons; ++button) {
        const size_t index = static_cast<size_t>(button);
        const bool down = raw.buttons[index];
        const bool wasDown = m_previousRaw.buttons[index];

        m_input.m_buttons[index].down = down;
        m_input.m_buttons[index].pressed = down && !wasDown;
        m_input.m_buttons[index].released = !down && wasDown;
    }

    m_previousRaw = raw;
}
