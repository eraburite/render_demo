#pragma once

#include <memory>

#include "ActionMap.h"
#include "Camera.h"
#include "InputSnapshot.h"

// 相机控制策略：只负责把一帧输入映射到 Camera 的公开状态。
// Camera 本身仍是示例共享的数据模型（Position/Front/Yaw/Pitch/Zoom 等字段
// 被 48 个示例直接读取），这里不改变它的形状。
class ICameraController {
public:
    virtual ~ICameraController() = default;
    virtual void update(float deltaTime, const InputSnapshot &input) = 0;
    virtual Camera &camera() = 0;
    virtual const Camera &camera() const = 0;
};

// 第一人称控制器：复刻阶段 2 之前 GLFWwindow 内的行为。
//   * WASD 前后左右移动；
//   * 鼠标位移映射到 Yaw/Pitch，pitch 钳制在 [-89, 89]；
//   * 滚轮映射到 Zoom，范围 [1, 45]；
//   * uiCursorMode() 为 true 时跳过鼠标视角与滚轮，WASD 仍生效。
class FirstPersonCameraController final : public ICameraController {
public:
    // 键码由平台适配器（GLFWwindow）填充，拓展层不直接 include GLFW。
    struct Bindings {
        int forward = 0;
        int backward = 0;
        int left = 0;
        int right = 0;
    };

    FirstPersonCameraController(std::shared_ptr<Camera> camera, Bindings bindings);
    // 直接注入语义动作表；用于改键、复合键或后续手柄输入。
    FirstPersonCameraController(std::shared_ptr<Camera> camera, ActionMap actions);

    void update(float deltaTime, const InputSnapshot &input) override;
    Camera &camera() override { return *m_camera; }
    const Camera &camera() const override { return *m_camera; }

    ActionMap &actionMap() { return m_actions; }
    const ActionMap &actionMap() const { return m_actions; }

private:
    std::shared_ptr<Camera> m_camera;
    ActionMap m_actions;
};
