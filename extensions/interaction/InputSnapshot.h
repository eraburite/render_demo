#pragma once

#include <array>
#include <cstddef>
#include <initializer_list>

#include <glm/glm.hpp>

// 一帧的不可变输入快照。
//
// 设计约束：
//   * 不 include GLFW / FreeType / Vulkan，只依赖 GLM 与标准库，便于扩展层复用；
//   * 键码沿用平台原生 int（当前即 GLFW_KEY_*），由平台适配器填充 RawInputState；
//   * 每帧由 InteractionSystem::poll() 构建一次，消费者只读，不修改。
class InputSnapshot {
public:
    // GLFW_KEY_LAST = 348；留到 512 兼容后续键码扩展。
    static constexpr int kMaxKeys = 512;
    // GLFW_MOUSE_BUTTON_LAST = 7；留 8 个槽位。
    static constexpr int kMaxButtons = 8;

    struct KeyState {
        bool down = false;
        bool pressed = false;
        bool released = false;
    };

    struct ButtonState {
        bool down = false;
        bool pressed = false;
        bool released = false;
    };

    static bool isValidKey(int key) { return key >= 0 && key < kMaxKeys; }
    static bool isValidButton(int button) { return button >= 0 && button < kMaxButtons; }

    bool keyDown(int key) const;
    bool keyPressed(int key) const;
    bool keyReleased(int key) const;

    // 复合键的“整体边沿”：只要任一键从未按下变为按下就返回 true。
    // 用于 EQUAL || KP_ADD 这类场景；不能拆成两个 keyPressed 的 OR，
    // 否则“按住一个再按另一个”会重复触发。
    bool anyPressed(std::initializer_list<int> keys) const;
    // 供 ActionMap 等动态键集合使用；语义与 initializer_list 版本一致。
    bool anyPressed(const int *keys, size_t count) const;

    bool buttonDown(int button) const;
    bool buttonPressed(int button) const;
    bool buttonReleased(int button) const;

    glm::vec2 cursor() const { return m_cursor; }
    // 本帧鼠标位移，窗口坐标：+x 向右，+y 向下。
    glm::vec2 cursorDelta() const { return m_cursorDelta; }
    // 本帧累计滚轮，x 一般不用。
    glm::vec2 scroll() const { return m_scroll; }
    float deltaTime() const { return m_deltaTime; }
    bool uiCursorMode() const { return m_uiCursorMode; }

private:
    friend class InteractionSystem;

    std::array<KeyState, kMaxKeys> m_keys{};
    // 上一帧的按下状态，anyPressed() 需要它做复合边沿。
    std::array<bool, kMaxKeys> m_previousDown{};
    std::array<ButtonState, kMaxButtons> m_buttons{};

    glm::vec2 m_cursor{0.0f};
    glm::vec2 m_cursorDelta{0.0f};
    glm::vec2 m_scroll{0.0f};
    float m_deltaTime = 0.0f;
    bool m_uiCursorMode = false;
};
