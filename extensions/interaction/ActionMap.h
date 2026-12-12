#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <vector>

#include "InputSnapshot.h"

// 语义动作：把“按哪个键”与“干什么”解耦。
// 首版只定义相机动作；后续新增动作只需在枚举尾部追加，不影响已有绑定。
enum class Action {
    MoveForward,
    MoveBackward,
    MoveLeft,
    MoveRight,
    Count,
};

// 一个动作可以绑定多个键；isDown/wasPressed 对整组键取 OR/整体边沿。
// 例如把 MoveForward 同时绑到 W 与 Up，按住 W 再按 Up 不会重复触发。
class ActionMap {
public:
    static constexpr size_t kActionCount = static_cast<size_t>(Action::Count);

    void bind(Action action, int key)
    {
        auto &keys = m_bindings[indexOf(action)];
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(key);
        }
    }

    void bind(Action action, std::initializer_list<int> keys)
    {
        for (const int key : keys) {
            bind(action, key);
        }
    }

    void clear(Action action) { m_bindings[indexOf(action)].clear(); }

    void clearAll()
    {
        for (auto &keys : m_bindings) {
            keys.clear();
        }
    }

    bool isDown(const InputSnapshot &input, Action action) const
    {
        for (const int key : m_bindings[indexOf(action)]) {
            if (input.keyDown(key)) {
                return true;
            }
        }
        return false;
    }

    bool wasPressed(const InputSnapshot &input, Action action) const
    {
        const auto &keys = m_bindings[indexOf(action)];
        return input.anyPressed(keys.data(), keys.size());
    }

    const std::vector<int> &keys(Action action) const { return m_bindings[indexOf(action)]; }

private:
    static size_t indexOf(Action action) { return static_cast<size_t>(action); }

    std::array<std::vector<int>, kActionCount> m_bindings;
};
