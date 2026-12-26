#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "CommandLine.h"
#include "GoldenCheck.h"
#include "ImageDump.h"

namespace examples {

class AppHost;
class Example;
class VerifyContext;
struct FrameContext;
struct RunOptions;

// ---------------------------------------------------------------------------
// DumpService: turns Example::captureRequests() into PPM files after submit.
//
// One capture path serves three switches:
//   --dump / --capture / P key -> dumpDir/<index>_<label>.ppm (+ [dump] log)
//   --golden DIR               -> GoldenCheck evaluation on the last frame
// The default capture target is the current swapchain image (see
// swapChainTarget); offscreen examples override captureRequests().
// ---------------------------------------------------------------------------

class DumpService {
public:
    DumpService(AppHost &host, const RunOptions &options, std::string exampleName, VerifyContext &verify);
    ~DumpService();

    DumpService(const DumpService &) = delete;
    DumpService &operator=(const DumpService &) = delete;

    // Default capture target: the swapchain image that was just submitted.
    static DumpRequest swapChainTarget(AppHost &host, uint32_t imageIndex);

    // Called by FrameRunner after submitFrame(), before presentFrame().  The
    // transfer barrier inside DumpImages is ordered behind this frame on the
    // same queue, so the image holds exactly what this frame just rendered.
    void captureAfterSubmit(Example &example, const FrameContext &frame, bool dumpDue, bool goldenDue);

    uint32_t written() const
    {
        return m_written;
    }

private:
    AppHost *m_host = nullptr;
    RunOptions m_options;
    std::string m_exampleName;
    VerifyContext *m_verify = nullptr;
    GoldenCheck m_golden;
    uint32_t m_nextDumpIndex = 0;
    uint32_t m_written = 0;
};

} // namespace examples
