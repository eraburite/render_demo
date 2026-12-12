#pragma once

#include <array>

#include <glm/glm.hpp>

#include "InputSnapshot.h"

// 平台适配器每帧填充的原始输入状态。
//
// GLFWwindow 在 glfwPollEvents() 之后把键、鼠标按键、光标、本帧位移与滚轮
// 写入这里，然后交给 InteractionSystem::poll() 与上一帧比较，生成边沿。
// 该结构刻意只含平台无关的 int / bool / glm 类型，GLFW 头不会泄漏到拓展层。
struct RawInputState {
    std::array<bool, InputSnapshot::kMaxKeys> keys{};
    std::array<bool, InputSnapshot::kMaxButtons> buttons{};
    glm::vec2 cursor{0.0f};
    glm::vec2 cursorDelta{0.0f};
    glm::vec2 scroll{0.0f};
    bool uiCursorMode = false;
};
