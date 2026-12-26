#include "AppHost.h"

#include <utility>

#include <glm/glm.hpp>

#include "Camera.h"
#include "GLFWwindow.h"
#include "ImageReadback.h"
#include "LoopSequence.h"
#include "RenderManager.h"
#include "SwapChain.h"

namespace examples {

AppHost::AppHost(const RunOptions &options, std::shared_ptr<Camera> camera, const DeviceRequirement &requirement) :
    m_options(options), m_camera(camera ? std::move(camera) : std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f))),
    m_window(std::make_unique<GLFWwindow>(options.width, options.height, m_camera, options.hidden)),
    m_manager(RenderManager::Create(*m_window, MAX_FRAMES_IN_FLIGHT, requirement)),
    m_sequence(m_manager->DrawFrameSequence())
{
}

AppHost::~AppHost() = default;

GLFWwindow &AppHost::window()
{
    return *m_window;
}

RenderManager &AppHost::manager()
{
    return *m_manager;
}

LoopSequence &AppHost::sequence()
{
    return *m_sequence;
}

ImageReadback &AppHost::readback()
{
    if (!m_readback) {
        m_readback = std::make_unique<ImageReadback>(m_manager->getLogicalDevice(), m_manager->memoryProperties(),
                                                     m_manager->getMemoryAllocator(), m_manager->getGraphicsQueue(),
                                                     m_manager->getQueueFamilyIndices().graphicsFamily.value());
    }
    return *m_readback;
}

vk::Extent2D AppHost::extent() const
{
    return *m_manager->getSwapChain()->getExtent2D();
}

void AppHost::waitIdle()
{
    if (m_manager) {
        m_manager->getLogicalDevice()->waitIdle();
    }
}

} // namespace examples
