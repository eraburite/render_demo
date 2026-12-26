#pragma once

#include <cstdint>
#include <memory>

#include <vulkan/vulkan.hpp>

#include "CommandLine.h"
#include "typedefs.h"

class Camera;
class GLFWwindow;
class ImageReadback;
class LoopSequence;
class RenderManager;

// ---------------------------------------------------------------------------
// AppHost: window + device + swapchain + the single LoopSequence of a run.
//
// Owned by examples::Run<E>; handed to Example::setup/record and to the
// FrameRunner / DumpService.  Examples reach the host through these accessors
// instead of creating their own GLFWwindow / RenderManager / DrawFrameSequence.
//
// Member order is destruction order reversed: readback -> sequence -> manager
// -> window, so the device is torn down while the window (whose surface the
// device was created against) is still valid.
// ---------------------------------------------------------------------------

namespace examples {

class AppHost {
public:
    // requirement 来自 Example::deviceRequirement()（默认值 = 既有示例的设备）。
    AppHost(const RunOptions &options, std::shared_ptr<Camera> camera, const DeviceRequirement &requirement = {});
    ~AppHost();

    AppHost(const AppHost &) = delete;
    AppHost &operator=(const AppHost &) = delete;

    const RunOptions &options() const
    {
        return m_options;
    }
    GLFWwindow &window();
    const std::shared_ptr<Camera> &camera() const
    {
        return m_camera;
    }
    RenderManager &manager();
    std::shared_ptr<RenderManager> managerPtr() const
    {
        return m_manager;
    }
    LoopSequence &sequence();
    const std::shared_ptr<LoopSequence> &sequencePtr() const
    {
        return m_sequence;
    }
    ImageReadback &readback();
    vk::Extent2D extent() const;
    void waitIdle();

    // Filled by FrameRunner; read by Example::verify / stats.
    uint32_t framesPresented() const
    {
        return m_framesPresented;
    }
    uint32_t dumpsWritten() const
    {
        return m_dumpsWritten;
    }
    void noteFramePresented()
    {
        ++m_framesPresented;
    }
    void noteDumpsWritten(uint32_t count)
    {
        m_dumpsWritten += count;
    }

private:
    RunOptions m_options;
    std::shared_ptr<Camera> m_camera;
    std::unique_ptr<GLFWwindow> m_window;
    std::shared_ptr<RenderManager> m_manager;
    std::shared_ptr<LoopSequence> m_sequence;
    std::unique_ptr<ImageReadback> m_readback;
    uint32_t m_framesPresented = 0;
    uint32_t m_dumpsWritten = 0;
};

} // namespace examples
