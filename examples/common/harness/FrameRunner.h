#pragma once

#include <cstdint>

#include "CommandLine.h"

class GLFWwindow;

// ---------------------------------------------------------------------------
// FrameRunner: owns "how many frames / what time is it / when does the
// scripted resize fire / when does the test stop" plus the class-based frame
// loop (DESIGN.md 33 / doc/examples-class-based-migration-guide.md).
//
// Two modes share one class:
//
// 1) Class-based examples (examples::Run<E>):
//        FrameRunner runner(host, dumps, options);
//        runner.run(example);
//    The runner polls the window, builds the FrameContext, opens the frame,
//    calls example.record(), submits, lets DumpService capture, presents and
//    counts frames -- the example never touches beginRecording/submit/present.
//
// 2) Lambda-style examples (not migrated yet) keep driving the loop
//    themselves:
//        examples::FrameRunner runner(run);
//        while (!window.shouldClose() && runner.shouldContinue()) {
//            window.poolEvents();
//            runner.applyScriptedResize(window);
//            float currentTime = 0.0f;
//            window.processInputEvents(currentTime);
//            currentTime = runner.frameTime(currentTime);
//            if (!sequence->prepareFrame()) continue;
//            ...
//            if (!sequence->presentFrame()) continue;
//            runner.onFramePresented();
//        }
// ---------------------------------------------------------------------------
namespace examples {

class AppHost;
class DumpService;
class Example;

class FrameRunner {
public:
    // Lambda-style per-frame helper.
    explicit FrameRunner(const RunOptions &options);
    // Class-based loop driver.
    FrameRunner(AppHost &host, DumpService &dumps, const RunOptions &options);

    // Drives the whole frame loop for a class-based example.
    void run(Example &example);

    const RunOptions &options() const
    {
        return m_options;
    }
    uint32_t rendered() const
    {
        return m_rendered;
    }
    uint32_t framesRendered() const
    {
        return m_rendered;
    }
    uint32_t limit() const
    {
        return m_limit;
    }
    bool bounded() const
    {
        return m_limit != 0;
    }
    bool shouldContinue() const
    {
        return m_limit == 0 || m_rendered < m_limit;
    }
    bool isLastFrame() const
    {
        return m_limit != 0 && m_rendered + 1 >= m_limit;
    }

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

    // Class-based mode only (null in lambda-style mode).
    AppHost *m_host = nullptr;
    DumpService *m_dumps = nullptr;
    bool m_pendingDump = false;
};

} // namespace examples
