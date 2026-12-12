#pragma once

#include <algorithm>
#include <cstdint>

#include "InputSnapshot.h"
#include "UIOverlay.h"

// 把平台无关的 InputSnapshot 转换为 UIOverlay 的 UIInputState。
// 鼠标按键索引沿用 GLFW 约定：0=左、1=右、2=中。
inline UIInputState makeUIInputState(const InputSnapshot &input, uint32_t width, uint32_t height)
{
    UIInputState state;
    state.width = width;
    state.height = height;
    state.deltaTime = std::max(input.deltaTime(), 1.0f / 1000.0f);
    state.mouseX = input.cursor().x;
    state.mouseY = input.cursor().y;
    state.mouseDown[0] = input.buttonDown(0);
    state.mouseDown[1] = input.buttonDown(1);
    state.mouseDown[2] = input.buttonDown(2);
    state.wheel = input.scroll().y;
    return state;
}
