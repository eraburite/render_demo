#include "InteractionSystem.h"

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
