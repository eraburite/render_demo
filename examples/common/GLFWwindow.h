#pragma once
#define GLFW_INCLUDE_VULKAN
#include "GLFW/glfw3.h"

#include "IUnifiedWindow.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <tuple>
#include <vector>

class Camera;

// GLFW-backed window.  The surface is owned exclusively by RenderManager;
// this class keeps only a weak reference so it is destroyed before the
// instance and before glfwTerminate().
class GLFWwindow : public IUnifiedWindow {
public:
    GLFWwindow(uint32_t width, uint32_t height, std::shared_ptr<Camera> camera);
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

    Camera *camera() const { return m_camera.get(); }
    const std::shared_ptr<Camera> &cameraShared() const { return m_camera; }

private:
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

    float m_deltaTime = 0.0f;
    float m_lastFrame = 0.0f;
    float m_lastX = 0.0f;
    float m_lastY = 0.0f;
    bool m_firstMouse = true;
    bool m_uiMode = false;
    double m_mouseX = 0.0;
    double m_mouseY = 0.0;
    bool m_mouseLeft = false;
    bool m_mouseRight = false;
    bool m_mouseMiddle = false;
    double m_scrollY = 0.0;
};
