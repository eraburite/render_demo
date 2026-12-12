#pragma once

#include <memory>

#include "CameraController.h"
#include "InputSnapshot.h"
#include "RawInputState.h"

// 交互门面：把平台原始状态转换为每帧不可变快照，并驱动当前相机策略。
//
// GLFWwindow 只负责采集 RawInputState；相机驱动下沉到 ICameraController，
// 示例仍通过 window.input()/window.camera() 读取快照与相机状态。
class InteractionSystem {
public:
    explicit InteractionSystem(std::shared_ptr<Camera> camera = nullptr,
                               FirstPersonCameraController::Bindings bindings = {},
                               FirstPersonCameraController::Settings settings = {});

    // 每帧调用一次，且必须在平台事件泵之后（GLFW 下是先 poolEvents() 再
    // processInputEvents()）。pressed/released 由与上一帧的比较得到。
    void poll(float deltaTime, const RawInputState &raw);

    // 用本帧快照更新当前相机策略；autoCameraUpdate()==false 时由示例显式调用。
    void updateCamera(float deltaTime);

    const InputSnapshot &input() const { return m_input; }

    Camera *camera() const;
    ICameraController *cameraController() const { return m_cameraController.get(); }
    void setCameraController(std::unique_ptr<ICameraController> controller);

    void setAutoCameraUpdate(bool enabled) { m_autoCameraUpdate = enabled; }
    bool autoCameraUpdate() const { return m_autoCameraUpdate; }

private:
    InputSnapshot m_input;
    RawInputState m_previousRaw;
    std::shared_ptr<Camera> m_camera;
    std::unique_ptr<ICameraController> m_cameraController;
    bool m_autoCameraUpdate = true;
};
