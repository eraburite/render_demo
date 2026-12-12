#pragma once

#include "InputSnapshot.h"
#include "RawInputState.h"

// 交互门面：当前负责把平台原始状态转换为每帧不可变快照。
//
// 阶段 2 会在这里接入 ICameraController：GLFWwindow 只负责采集 RawInputState，
// 相机驱动下沉到策略对象，示例仍通过 window.input() 读取快照。
class InteractionSystem {
public:
    InteractionSystem() = default;

    // 每帧调用一次，且必须在平台事件泵之后（GLFW 下是先 poolEvents() 再
    // processInputEvents()）。pressed/released 由与上一帧的比较得到。
    void poll(float deltaTime, const RawInputState &raw);

    const InputSnapshot &input() const { return m_input; }

private:
    InputSnapshot m_input;
    RawInputState m_previousRaw;
};
