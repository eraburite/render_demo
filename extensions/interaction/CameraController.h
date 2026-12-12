#pragma once

#include <memory>

#include "ActionMap.h"
#include "Camera.h"
#include "InputSnapshot.h"

// 相机控制策略：只负责把一帧输入解释为 Camera 的语义操作。
// Camera 本身只维护状态与不变量，不感知键位、鼠标灵敏度或滚轮步进。
class ICameraController {
public:
    virtual ~ICameraController() = default;
    virtual void update(float deltaTime, const InputSnapshot &input) = 0;
    virtual Camera &camera() = 0;
    virtual const Camera &camera() const = 0;
};

// 第一人称控制器：把语义动作与鼠标/滚轮输入解释为 Camera 的状态修改。
//   * WASD 前后左右移动；
//   * 鼠标位移按 mouseSensitivity 映射到 yaw/pitch，pitch 由 Camera 钳制；
//   * 每个滚轮刻度按 zoomStepDegrees 改变 FOV，FOV 由 Camera 钳制在 [1, 45]；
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

    // 输入到相机状态的映射参数；与 Camera 的物理约束（pitch/FOV 范围）分离。
    struct Settings {
        float mouseSensitivity = 0.1f;
        float zoomStepDegrees = 1.0f;
    };

    FirstPersonCameraController(std::shared_ptr<Camera> camera, Bindings bindings, Settings settings = {});
    // 直接注入语义动作表；用于改键、复合键或后续手柄输入。
    FirstPersonCameraController(std::shared_ptr<Camera> camera, ActionMap actions, Settings settings = {});

    void update(float deltaTime, const InputSnapshot &input) override;
    Camera &camera() override { return *m_camera; }
    const Camera &camera() const override { return *m_camera; }

    ActionMap &actionMap() { return m_actions; }
    const ActionMap &actionMap() const { return m_actions; }

    Settings &settings() { return m_settings; }
    const Settings &settings() const { return m_settings; }

private:
    std::shared_ptr<Camera> m_camera;
    ActionMap m_actions;
    Settings m_settings;
};
