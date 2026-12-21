#include "FrameRunner.h"

#include "GLFWwindow.h"

namespace examples {

FrameRunner::FrameRunner(const RunOptions &options) :
    m_options(options),
    m_limit(options.frameLimit())
{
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
