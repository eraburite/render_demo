#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Shared command-line layer for all examples (see DESIGN.md 33 / the test
// framework design doc).  Examples register their own flags and options with
// onFlag()/onOption(), then call parse(); every example therefore understands
// the same test-related switches (--frames, --verify, --hidden, --strict-
// validation, --json, ...), gets consistent validation and --help output.
// ---------------------------------------------------------------------------

namespace examples {

class CommandLineError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Thrown by parse() after printing usage for --help; RunMain turns it into
// exit code 0.
class HelpRequested : public std::exception {};

struct RunOptions {
    uint32_t width = 800;
    uint32_t height = 600;
    bool widthSet = false;
    bool heightSet = false;
    uint32_t frames = 0; // 0 = interactive unless dump/capture imposes a bound
    bool hidden = false;
    bool fixedDtSet = false;
    float fixedDt = 0.0f;
    uint32_t seed = 0;
    bool seedSet = false;

    bool resizeAfterSet = false;
    uint32_t resizeAfter = 0;
    bool resizeSet = false;
    uint32_t resizeWidth = 0;
    uint32_t resizeHeight = 0;

    bool dump = false;
    uint32_t dumpAfter = 2;
    bool dumpAfterSet = false;
    std::filesystem::path dumpDir = "dump";

    bool capture = false;
    uint32_t captureAfter = 0;
    uint32_t view = 0;
    bool viewSpecified = false;

    bool verify = false;
    bool stats = false;

    bool golden = false;
    std::filesystem::path goldenDir;
    bool updateGolden = false;
    bool toleranceSet = false;
    double tolerance = 0.0;

    bool strictValidation = true;
    bool strictValidationSet = false;

    bool json = false;
    std::filesystem::path jsonPath;

    // True when any test-style switch is active.  Used to default
    // --strict-validation on in test mode.
    bool testMode() const
    {
        return verify || stats || dump || capture || frames > 0 || json || golden;
    }

    // Explicit --strict-validation wins; otherwise strict checking defaults
    // on whenever the run looks like a test (bounded / verifying / reporting).
    bool strictValidationEffective() const { return strictValidationSet ? strictValidation : testMode(); }

    // Number of presented frames after which the loop should stop; 0 means
    // unbounded (interactive).  The tightest of --frames / --dump-after /
    // --capture wins so a test invocation never waits for a closed window.
    uint32_t frameLimit() const
    {
        uint32_t limit = 0;
        const auto tighten = [&limit](uint32_t candidate) {
            if (candidate > 0 && (limit == 0 || candidate < limit)) {
                limit = candidate;
            }
        };
        tighten(frames);
        if (capture) {
            tighten(captureAfter == 0 ? 1u : captureAfter);
        }
        if (dump) {
            tighten(dumpAfter == 0 ? 1u : dumpAfter);
        }
        if (golden) {
            // --golden alone captures the first frame; with --frames N the
            // golden frame is the last of those N.
            tighten(frames == 0 ? 1u : frames);
        }
        return limit;
    }
};

uint32_t ParseU32(const std::string &flag, const std::string &text, uint32_t minValue = 0,
                  uint32_t maxValue = UINT32_MAX);
int32_t ParseI32(const std::string &flag, const std::string &text);
float ParseFloat(const std::string &flag, const std::string &text, float minValue = 0.0f,
                 float maxValue = 1.0e30f);
double ParseDouble(const std::string &flag, const std::string &text, double minValue = 0.0,
                   double maxValue = 1.0e30);

class CommandLine {
public:
    using FlagHandler = std::function<void()>;
    using ValueHandler = std::function<void(const std::string &)>;

    CommandLine(int argc, char **argv, std::string programName);

    void setDescription(std::string description) { m_description = std::move(description); }

    // Register an example-specific switch.  Names include the leading "--".
    CommandLine &onFlag(const std::string &name, FlagHandler handler, const std::string &help = {});
    CommandLine &onOption(const std::string &name, ValueHandler handler, const std::string &help = {},
                          const std::string &valueName = "VALUE");
    // Multi-token option (e.g. --color R G B): handler receives exactly
    // `count` values.
    CommandLine &onValues(const std::string &name, size_t count,
                          std::function<void(const std::vector<std::string> &)> handler,
                          const std::string &help = {}, const std::string &valueNames = "V1 ...");

    // Parses shared switches + registered custom switches.  Returns a
    // reference to the shared options owned by this object.  Throws
    // CommandLineError on bad / unknown arguments and HelpRequested on --help.
    const RunOptions &parse();
    bool parsed() const { return m_parsed; }
    const RunOptions &options() const { return m_options; }
    const std::string &programName() const { return m_programName; }

    void printUsage() const;

private:
    struct CustomSwitch {
        bool takesValue = false;
        size_t valueCount = 1;
        std::string valueName;
        std::string help;
        FlagHandler flagHandler;
        std::function<void(const std::vector<std::string> &)> valueHandler;
    };

    bool IsSharedName(const std::string &name) const;
    void printSharedUsage() const;

    int m_argc = 0;
    char **m_argv = nullptr;
    std::string m_programName;
    std::string m_description;
    RunOptions m_options;
    bool m_parsed = false;
    std::map<std::string, CustomSwitch> m_custom;
};

} // namespace examples
