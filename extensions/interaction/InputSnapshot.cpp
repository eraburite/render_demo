#include "InputSnapshot.h"

bool InputSnapshot::keyDown(int key) const
{
    return isValidKey(key) && m_keys[static_cast<size_t>(key)].down;
}

bool InputSnapshot::keyPressed(int key) const
{
    return isValidKey(key) && m_keys[static_cast<size_t>(key)].pressed;
}

bool InputSnapshot::keyReleased(int key) const
{
    return isValidKey(key) && m_keys[static_cast<size_t>(key)].released;
}

bool InputSnapshot::anyPressed(std::initializer_list<int> keys) const
{
    return anyPressed(keys.begin(), keys.size());
}

bool InputSnapshot::anyPressed(const int *keys, size_t count) const
{
    bool anyDown = false;
    bool anyWasDown = false;
    for (size_t i = 0; i < count; ++i) {
        const int key = keys[i];
        if (!isValidKey(key)) {
            continue;
        }
        const size_t index = static_cast<size_t>(key);
        anyDown = anyDown || m_keys[index].down;
        anyWasDown = anyWasDown || m_previousDown[index];
    }
    return anyDown && !anyWasDown;
}

bool InputSnapshot::buttonDown(int button) const
{
    return isValidButton(button) && m_buttons[static_cast<size_t>(button)].down;
}

bool InputSnapshot::buttonPressed(int button) const
{
    return isValidButton(button) && m_buttons[static_cast<size_t>(button)].pressed;
}

bool InputSnapshot::buttonReleased(int button) const
{
    return isValidButton(button) && m_buttons[static_cast<size_t>(button)].released;
}
