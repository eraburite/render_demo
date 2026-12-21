#pragma once
#define GLFW_INCLUDE_VULKAN
#include "GLFW/glfw3.h"

#include "IUnifiedWindow.h"
#include "InteractionSystem.h"

#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <tuple>
#include <vector>

class Camera;

// GLFW-backed window.  The surface is owned exclusively by RenderManager;
// this class keeps only a weak reference so it is destroyed before the
// instance and before glfwTerminate().
class GLFWwindow : public IUnifiedWindow {
public:
    GLFWwindow(uint32_t width, uint32_t height, std::shared_ptr<Camera> camera, bool hidden = false);
    ~GLFWwindow() override;

    std::vector<const char *> QueryRequiredExtensions() override;
    std::shared_ptr<vk::SurfaceKHR> createSurface(const std::shared_ptr<vk::Instance> &instance) override;
    std::tuple<int, int, int> getFramebufferSize() const override;
    void waitEvents() override;
    bool checkAndResetResize() override;
    bool shouldClose() const override;
    void swapBuffers() override;

    void processInputEvents();
    void processInputEvents(float &currentTime);
    void poolEvents();

    // Requests a framebuffer resize.  GLFW then delivers the resize callback,
    // which is what drives the swapchain/framebuffer rebuild, so this is the
    // scriptable way to exercise the resize path (--resize-after in subpasses).
    void resize(uint32_t width, uint32_t height);

    // Key query used by the debug views.  key is a GLFW_KEY_* constant.  The
    // caller must have pumped events first (poolEvents()), otherwise this
    // reports the previous frame's cached state.
    bool isKeyDown(int key) const;

    // 本帧输入快照（含 down/pressed/released 与复合键 anyPressed）。
    // 快照在 processInputEvents() 内构建一次，因此调用顺序必须是
    // poolEvents() -> processInputEvents() -> input()/keyPressed()。
    const InputSnapshot &input() const { return m_interaction.input(); }
    bool keyPressed(int key) const { return input().keyPressed(key); }
    bool keyReleased(int key) const { return input().keyReleased(key); }
    bool anyPressed(std::initializer_list<int> keys) const { return input().anyPressed(keys); }

    // UI overlay input.  When enabled the cursor is visible and camera mouse
    // look is suspended, so ImGui can hover/click the panel.  WASD still moves
    // the camera.  The overlay reads MouseState/consumeScrollY()/deltaTime()
    // once per frame.
    struct MouseState {
        double x = 0.0;
        double y = 0.0;
        bool left = false;
        bool right = false;
        bool middle = false;
    };
    void setUICursorMode(bool uiMode);
    bool uiCursorMode() const { return m_uiMode; }
    MouseState mouseState() const;
    double consumeScrollY();
    float deltaTime() const { return m_deltaTime; }

    Camera *camera() const { return m_interaction.camera(); }
    const std::shared_ptr<Camera> &cameraShared() const { return m_camera; }

    // 交互门面：手动更新相机、替换相机策略或关闭默认自动更新时使用。
    InteractionSystem &interaction() { return m_interaction; }
    const InteractionSystem &interaction() const { return m_interaction; }
    void setAutoCameraUpdate(bool enabled) { m_interaction.setAutoCameraUpdate(enabled); }

private:
    void buildInputSnapshot();
    void mouseMovement(double xposIn, double yposIn);
    void mouseScroll(double xoffset, double yoffset);
    static void framebufferResizeCallback(GLFWwindow *window, int width, int height);
    static void mouseCallback(GLFWwindow *window, double xposIn, double yposIn);
    static void mouseButtonCallback(GLFWwindow *window, int button, int action, int mods);
    static void scrollCallback(GLFWwindow *window, double xoffset, double yoffset);

private:
    GLFWwindow *m_window = nullptr;
    std::atomic<bool> m_framebufferResized{false};
    std::weak_ptr<vk::SurfaceKHR> m_surface;
    std::shared_ptr<Camera> m_camera;
    InteractionSystem m_interaction;

    float m_deltaTime = 0.0f;
    float m_lastFrame = 0.0f;
    float m_lastX = 0.0f;
    float m_lastY = 0.0f;
    // 本帧鼠标位移（窗口坐标，+y 向下）与滚轮；processInputEvents 生成快照后清零。
    float m_frameMouseDeltaX = 0.0f;
    float m_frameMouseDeltaY = 0.0f;
    float m_frameScrollY = 0.0f;
    bool m_firstMouse = true;
    bool m_uiMode = false;
    double m_mouseX = 0.0;
    double m_mouseY = 0.0;
    bool m_mouseLeft = false;
    bool m_mouseRight = false;
    bool m_mouseMiddle = false;
    double m_scrollY = 0.0;
};
