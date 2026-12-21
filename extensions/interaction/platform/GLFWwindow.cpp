#include "GLFWwindow.h"

#include <stdexcept>
#include <tuple>

void GLFWwindow::framebufferResizeCallback(GLFWwindow *window, int width, int height)
{
    (void)width;
    (void)height;
    auto *app = reinterpret_cast<GLFWwindow *>(glfwGetWindowUserPointer(window));
    if (app != nullptr) {
        app->m_framebufferResized.store(true, std::memory_order_relaxed);
    }
}

void GLFWwindow::mouseCallback(GLFWwindow *window, double xposIn, double yposIn)
{
    auto *app = reinterpret_cast<GLFWwindow *>(glfwGetWindowUserPointer(window));
    if (app != nullptr) {
        app->mouseMovement(xposIn, yposIn);
    }
}

void GLFWwindow::mouseButtonCallback(GLFWwindow *window, int button, int action, int mods)
{
    (void)mods;
    auto *app = reinterpret_cast<GLFWwindow *>(glfwGetWindowUserPointer(window));
    if (app == nullptr) {
        return;
    }
    const bool down = action == GLFW_PRESS;
    if (button == GLFW_MOUSE_BUTTON_LEFT) {
        app->m_mouseLeft = down;
    } else if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        app->m_mouseRight = down;
    } else if (button == GLFW_MOUSE_BUTTON_MIDDLE) {
        app->m_mouseMiddle = down;
    }
}

void GLFWwindow::scrollCallback(GLFWwindow *window, double xoffset, double yoffset)
{
    (void)xoffset;
    auto *app = reinterpret_cast<GLFWwindow *>(glfwGetWindowUserPointer(window));
    if (app != nullptr) {
        app->mouseScroll(xoffset, yoffset);
    }
}

GLFWwindow::GLFWwindow(uint32_t width, uint32_t height, std::shared_ptr<Camera> camera, bool hidden) :
    m_camera(std::move(camera)),
    m_interaction(m_camera, FirstPersonCameraController::Bindings{GLFW_KEY_W, GLFW_KEY_S, GLFW_KEY_A, GLFW_KEY_D})
{
    if (glfwInit() != GLFW_TRUE) {
        throw std::runtime_error("failed to initialize GLFW!");
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, hidden ? GLFW_FALSE : GLFW_TRUE);

    m_window = glfwCreateWindow(static_cast<int>(width), static_cast<int>(height), "Vulkan", nullptr, nullptr);
    if (m_window == nullptr) {
        glfwTerminate();
        throw std::runtime_error("failed to create GLFW window!");
    }

    glfwSetWindowUserPointer(m_window, this);
    glfwSetFramebufferSizeCallback(m_window, framebufferResizeCallback);
    glfwSetCursorPosCallback(m_window, mouseCallback);
    glfwSetMouseButtonCallback(m_window, mouseButtonCallback);
    glfwSetScrollCallback(m_window, scrollCallback);
    glfwSetInputMode(m_window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);

    m_lastX = static_cast<float>(width) / 2.0f;
    m_lastY = static_cast<float>(height) / 2.0f;
    m_mouseX = static_cast<double>(width) / 2.0;
    m_mouseY = static_cast<double>(height) / 2.0;
}

GLFWwindow::~GLFWwindow()
{
    if (m_window != nullptr) {
        glfwDestroyWindow(m_window);
        m_window = nullptr;
    }
    glfwTerminate();
}

std::vector<const char *> GLFWwindow::QueryRequiredExtensions()
{
    uint32_t count = 0;
    const char **extensions = glfwGetRequiredInstanceExtensions(&count);
    if (extensions == nullptr) {
        return {};
    }
    return std::vector<const char *>(extensions, extensions + count);
}

std::shared_ptr<vk::SurfaceKHR> GLFWwindow::createSurface(const std::shared_ptr<vk::Instance> &instance)
{
    if (m_window == nullptr) {
        throw std::runtime_error("cannot create a surface without a window!");
    }
    VkSurfaceKHR rawSurface = VK_NULL_HANDLE;
    const VkResult result = glfwCreateWindowSurface(static_cast<VkInstance>(*instance), m_window, nullptr, &rawSurface);
    if (result != VK_SUCCESS) {
        throw std::runtime_error("failed to create window surface!");
    }
    auto surface = std::shared_ptr<vk::SurfaceKHR>(new vk::SurfaceKHR(rawSurface),
        [instance](vk::SurfaceKHR *p) {
            if (p && *p) { instance->destroySurfaceKHR(*p); }
            delete p;
        });
    m_surface = surface;
    return surface;
}

std::tuple<int, int, int> GLFWwindow::getFramebufferSize() const
{
    int width = 0;
    int height = 0;
    if (m_window != nullptr) {
        glfwGetFramebufferSize(m_window, &width, &height);
    }
    return std::make_tuple(width, height, 1);
}

void GLFWwindow::waitEvents()
{
    glfwWaitEvents();
}

bool GLFWwindow::checkAndResetResize()
{
    return m_framebufferResized.exchange(false, std::memory_order_relaxed);
}

bool GLFWwindow::shouldClose() const
{
    return m_window != nullptr && glfwWindowShouldClose(m_window) != GLFW_FALSE;
}

void GLFWwindow::swapBuffers()
{
    glfwSwapBuffers(m_window);
    glfwPollEvents();
}

void GLFWwindow::poolEvents()
{
    glfwPollEvents();
}

void GLFWwindow::resize(uint32_t width, uint32_t height)
{
    if (m_window != nullptr && width > 0 && height > 0) {
        glfwSetWindowSize(m_window, static_cast<int>(width), static_cast<int>(height));
    }
}

bool GLFWwindow::isKeyDown(int key) const
{
    if (m_window == nullptr) {
        return false;
    }
    return glfwGetKey(m_window, key) == GLFW_PRESS;
}

void GLFWwindow::buildInputSnapshot()
{
    RawInputState raw;
    if (m_window != nullptr) {
        // glfwGetKey() 只接受 [GLFW_KEY_SPACE, GLFW_KEY_LAST]；越界会触发
        // GLFW_INVALID_ENUM，因此其余槽位保持 false。
        for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; ++key) {
            raw.keys[static_cast<size_t>(key)] = glfwGetKey(m_window, key) == GLFW_PRESS;
        }
        raw.buttons[GLFW_MOUSE_BUTTON_LEFT] = m_mouseLeft;
        raw.buttons[GLFW_MOUSE_BUTTON_RIGHT] = m_mouseRight;
        raw.buttons[GLFW_MOUSE_BUTTON_MIDDLE] = m_mouseMiddle;
        raw.cursor = glm::vec2(static_cast<float>(m_mouseX), static_cast<float>(m_mouseY));
        raw.cursorDelta = glm::vec2(m_frameMouseDeltaX, m_frameMouseDeltaY);
        raw.scroll = glm::vec2(0.0f, m_frameScrollY);
        raw.uiCursorMode = m_uiMode;
    }

    m_interaction.poll(m_deltaTime, raw);
    m_frameMouseDeltaX = 0.0f;
    m_frameMouseDeltaY = 0.0f;
    m_frameScrollY = 0.0f;
}

void GLFWwindow::processInputEvents()
{
    float currentTime = 0.0f;
    processInputEvents(currentTime);
}

void GLFWwindow::processInputEvents(float &currentTime)
{
    currentTime = static_cast<float>(glfwGetTime());
    m_deltaTime = currentTime - m_lastFrame;
    m_lastFrame = currentTime;

    if (m_window == nullptr) {
        return;
    }

    if (glfwGetKey(m_window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        glfwSetWindowShouldClose(m_window, GLFW_TRUE);
    }

    // 先采集本帧原始状态并生成快照，再让 InteractionSystem 驱动相机。
    // 相机策略默认自动更新；需要手动控制时调用 setAutoCameraUpdate(false)。
    buildInputSnapshot();
    if (m_interaction.autoCameraUpdate()) {
        m_interaction.updateCamera(m_deltaTime);
    }
}

void GLFWwindow::mouseMovement(double xposIn, double yposIn)
{
    m_mouseX = xposIn;
    m_mouseY = yposIn;
    if (m_uiMode) {
        return; // the cursor belongs to the UI overlay
    }

    const float xpos = static_cast<float>(xposIn);
    const float ypos = static_cast<float>(yposIn);

    if (m_firstMouse) {
        m_lastX = xpos;
        m_lastY = ypos;
        m_firstMouse = false;
    }

    const float xoffset = xpos - m_lastX;
    const float yoffset = m_lastY - ypos; // Y axis points down in window coordinates
    m_lastX = xpos;
    m_lastY = ypos;

    // 快照统一使用 +y 向下的窗口坐标；FirstPersonCameraController 在
    // update() 里把 y 取反后交给 Camera。
    m_frameMouseDeltaX += xoffset;
    m_frameMouseDeltaY -= yoffset;
}

void GLFWwindow::mouseScroll(double xoffset, double yoffset)
{
    (void)xoffset;
    m_frameScrollY += static_cast<float>(yoffset);
    if (m_uiMode) {
        m_scrollY += yoffset;
    }
    // 非 UI 模式下由 FirstPersonCameraController 从快照读取 scroll 并驱动 Zoom；
    // UI 模式下保留 m_scrollY 以兼容 consumeScrollY()。
}

void GLFWwindow::setUICursorMode(bool uiMode)
{
    if (m_window == nullptr || m_uiMode == uiMode) {
        return;
    }
    m_uiMode = uiMode;
    // 丢弃切换前尚未消费的本帧位移/滚轮，避免下一帧相机跳变。
    m_frameMouseDeltaX = 0.0f;
    m_frameMouseDeltaY = 0.0f;
    m_frameScrollY = 0.0f;
    glfwSetInputMode(m_window, GLFW_CURSOR, uiMode ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_DISABLED);
    if (uiMode) {
        double x = 0.0;
        double y = 0.0;
        glfwGetCursorPos(m_window, &x, &y);
        m_mouseX = x;
        m_mouseY = y;
        m_scrollY = 0.0;
    } else {
        // Avoid a jump by swallowing the next virtual cursor delta.
        m_firstMouse = true;
    }
}

GLFWwindow::MouseState GLFWwindow::mouseState() const
{
    MouseState state;
    state.x = m_mouseX;
    state.y = m_mouseY;
    state.left = m_mouseLeft;
    state.right = m_mouseRight;
    state.middle = m_mouseMiddle;
    return state;
}

double GLFWwindow::consumeScrollY()
{
    const double value = m_scrollY;
    m_scrollY = 0.0;
    return value;
}
