#pragma once

#include <cstdint>

#include "CommandLine.h"

class GLFWwindow;

// ---------------------------------------------------------------------------
// Small frame-loop driver extracted from the examples (DESIGN.md test
// framework P1).  It owns the cross-cutting parts of "how many frames / what
// time is it / when does the scripted resize fire / when does the test stop"
// while examples keep full control over recording and presentation.
//
// Typical loop:
//     examples::FrameRunner runner(run);
//     while (!window.shouldClose() && runner.shouldContinue()) {
//         window.poolEvents();
//         runner.applyScriptedResize(window);
//         float currentTime = 0.0f;
//         window.processInputEvents(currentTime);
//         currentTime = runner.frameTime(currentTime);
//         if (!sequence->prepareFrame()) continue;
//         ...
//         if (!sequence->presentFrame()) continue;
//         runner.onFramePresented();
//     }
// ---------------------------------------------------------------------------
namespace examples {

class FrameRunner {
public:
    explicit FrameRunner(const RunOptions &options);

    const RunOptions &options() const { return m_options; }
    uint32_t rendered() const { return m_rendered; }
    uint32_t framesRendered() const { return m_rendered; }
    uint32_t limit() const { return m_limit; }
    bool bounded() const { return m_limit != 0; }
    bool shouldContinue() const { return m_limit == 0 || m_rendered < m_limit; }
    bool isLastFrame() const { return m_limit != 0 && m_rendered + 1 >= m_limit; }

    // Triggers --resize WxH once, after --resize-after N frames were presented.
    void applyScriptedResize(GLFWwindow &window);

    // Deterministic clock: frameIndex * fixedDt when --fixed-dt is active,
    // otherwise the wall-clock value passed through.
    float frameTime(float wallClock) const;

    // Call after a frame was actually presented.  Returns shouldContinue().
    bool onFramePresented();

    // One-shot dump trigger for --dump/--dump-after (framesRendered counts
    // frames presented so far, including the current one).
    bool dumpDue(uint32_t framesRendered);
    bool captureDue(uint32_t framesRendered);
    // True once on the last frame of a bounded --golden run (L4 capture).
    bool goldenDue(uint32_t framesRendered);

private:
    RunOptions m_options;
    uint32_t m_limit = 0;
    uint32_t m_rendered = 0;
    bool m_resizeApplied = false;
    bool m_dumpDone = false;
    bool m_captureDone = false;
    bool m_goldenDone = false;
};

} // namespace examples
