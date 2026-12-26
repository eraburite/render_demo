#include "FrameRunner.h"

#include "AppHost.h"
#include "DebugViewMode.h"
#include "DumpService.h"
#include "Example.h"
#include "GLFWwindow.h"
#include "LoopSequence.h"

namespace examples {

FrameRunner::FrameRunner(const RunOptions &options) : m_options(options), m_limit(options.frameLimit()) {}

FrameRunner::FrameRunner(AppHost &host, DumpService &dumps, const RunOptions &options) :
    m_options(options), m_limit(options.frameLimit()), m_host(&host), m_dumps(&dumps)
{
}

void FrameRunner::run(Example &example)
{
    if (m_host == nullptr || m_dumps == nullptr) {
        return;
    }
    AppHost &host = *m_host;
    GLFWwindow &window = host.window();
    LoopSequence &sequence = host.sequence();

    float previousWallClock = 0.0f;
    while (!window.shouldClose() && shouldContinue()) {
        // Pump the GLFW message queue first: processInputEvents() only reads the
        // cached key state, so without polling the resize callback never fires
        // (no swapchain rebuild) and the close button / ESC are ignored.
        window.poolEvents();
        applyScriptedResize(window);
        float wallClock = 0.0f;
        window.processInputEvents(wallClock);

        const float time = frameTime(wallClock);
        float deltaTime = m_options.fixedDtSet ? m_options.fixedDt : (wallClock - previousWallClock);
        if (m_rendered == 0 && !m_options.fixedDtSet) {
            deltaTime = 0.0f;
        }
        if (deltaTime < 0.0f) {
            deltaTime = 0.0f;
        }
        previousWallClock = wallClock;

        // A dump survives a skipped frame (resize / out-of-date swapchain), so
        // the P key / scripted trigger is never silently lost.
        const bool dumpRequested =
            debugKeyJustPressed(window.input(), GLFW_KEY_P) || captureDue(m_rendered) || dumpDue(m_rendered);
        m_pendingDump = m_pendingDump || dumpRequested;

        if (!sequence.prepareFrame()) {
            continue;
        }

        FrameContext frame;
        frame.frameIndex = m_rendered;
        frame.frameInFlight = sequence.getFrameInFlight();
        frame.imageIndex = sequence.getImageIndex();
        frame.time = time;
        frame.deltaTime = deltaTime;
        frame.extent = host.extent();
        frame.dumpRequested = m_pendingDump;

        sequence.beginRecording();
        example.record(host, frame);
        sequence.endRecording();
        sequence.submitFrame();

        example.afterSubmit(host, frame);

        const bool dumpNow = m_pendingDump;
        const bool goldenNow = goldenDue(m_rendered);
        m_pendingDump = false;
        m_dumps->captureAfterSubmit(example, frame, dumpNow, goldenNow);

        if (!sequence.presentFrame()) {
            continue;
        }
        host.noteFramePresented();
        onFramePresented();
    }
}

void FrameRunner::applyScriptedResize(GLFWwindow &window)
{
    if (!m_options.resizeAfterSet || m_resizeApplied) {
        return;
    }
    if (m_rendered >= m_options.resizeAfter) {
        window.resize(m_options.resizeWidth, m_options.resizeHeight);
        m_resizeApplied = true;
    }
}

float FrameRunner::frameTime(float wallClock) const
{
    if (m_options.fixedDtSet) {
        return static_cast<float>(m_rendered) * m_options.fixedDt;
    }
    return wallClock;
}

bool FrameRunner::onFramePresented()
{
    ++m_rendered;
    return shouldContinue();
}

bool FrameRunner::dumpDue(uint32_t framesRendered)
{
    if (!m_options.dump || m_dumpDone) {
        return false;
    }
    if (framesRendered + 1 >= m_options.dumpAfter) {
        m_dumpDone = true;
        return true;
    }
    return false;
}

bool FrameRunner::captureDue(uint32_t framesRendered)
{
    if (!m_options.capture || m_captureDone) {
        return false;
    }
    if (framesRendered + 1 >= m_options.captureAfter) {
        m_captureDone = true;
        return true;
    }
    return false;
}

bool FrameRunner::goldenDue(uint32_t framesRendered)
{
    if (!m_options.golden || m_goldenDone || m_limit == 0) {
        return false;
    }
    if (framesRendered + 1 >= m_limit) {
        m_goldenDone = true;
        return true;
    }
    return false;
}

} // namespace examples
