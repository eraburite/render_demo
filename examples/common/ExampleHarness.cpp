#include "ExampleHarness.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "GraphicsDebugger.h"
#include "TestReport.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#endif

namespace examples {

namespace {

// Recover the command line as UTF-8 on Windows.
//
// MSVC parses argv into the ANSI code page, while every path inside the
// framework is UTF-8 (PMX/glTF side-car names are decoded to UTF-8, and the
// model/texture loaders open paths as UTF-8).  A CJK folder or file name on
// the command line would otherwise reach the loaders as GBK bytes and fail to
// open.  The wide command line is the lossless source, so re-encode it once
// at the entry point; the strings live for the whole RunMain call.
void NormalizeArgsToUtf8(int &argc, char **&argv)
{
#if defined(_WIN32) && defined(_MSC_VER)
    int wideCount = 0;
    LPWSTR *wideArgs = ::CommandLineToArgvW(::GetCommandLineW(), &wideCount);
    if (wideArgs == nullptr || wideCount <= 0) {
        if (wideArgs != nullptr) {
            ::LocalFree(wideArgs);
        }
        return;
    }
    static std::vector<std::string> storage;
    static std::vector<char *> pointers;
    storage.clear();
    pointers.clear();
    storage.reserve(static_cast<size_t>(wideCount));
    pointers.reserve(static_cast<size_t>(wideCount) + 1);
    for (int i = 0; i < wideCount; ++i) {
        const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, wideArgs[i], -1, nullptr, 0, nullptr, nullptr);
        std::string utf8;
        if (bytes > 1) {
            std::vector<char> buffer(static_cast<size_t>(bytes), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, wideArgs[i], -1, buffer.data(), bytes, nullptr, nullptr);
            utf8.assign(buffer.data(), static_cast<size_t>(bytes - 1));
        }
        storage.push_back(std::move(utf8));
    }
    ::LocalFree(wideArgs);
    for (std::string &value : storage) {
        pointers.push_back(value.data());
    }
    pointers.push_back(nullptr);
    argc = wideCount;
    argv = pointers.data();
#else
    (void)argc;
    (void)argv;
#endif
}

thread_local VerifyContext *g_currentVerify = nullptr;

class VerifyScope {
public:
    explicit VerifyScope(VerifyContext &context) : m_previous(g_currentVerify) { g_currentVerify = &context; }
    ~VerifyScope() { g_currentVerify = m_previous; }
    VerifyScope(const VerifyScope &) = delete;
    VerifyScope &operator=(const VerifyScope &) = delete;

private:
    VerifyContext *m_previous = nullptr;
};

bool HasArgument(int argc, char **argv, const std::string &flag)
{
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr && flag == argv[i]) {
            return true;
        }
    }
    return false;
}

// Fills the shared report fields and handles --json / strict validation.
// Used by both overloads; options may be null when argument parsing failed.
int FinishRun(const std::string &exampleName, VerifyContext &verify, const RunOptions *options, bool jsonRequested,
              const std::filesystem::path &jsonPath, int exitCode, std::string note)
{
    if (exitCode == 0 && verify.failures() > 0) {
        exitCode = 1;
    }

    const uint32_t validationErrors = GraphicsDebugger::validationErrorCount();
    const uint32_t validationWarnings = GraphicsDebugger::validationWarningCount();
    const bool strict = options != nullptr && options->strictValidationEffective();
    if (exitCode == 0 && strict && validationErrors > 0) {
        std::cerr << "[" << exampleName << "] strict-validation: " << validationErrors << " validation error(s)\n";
        exitCode = 1;
        note = "strict-validation failed";
    }

    verify.printSummary(exampleName);

    if (jsonRequested) {
        TestReport report;
        report.example = exampleName;
        report.passed = exitCode == 0;
        report.exitCode = exitCode;
        report.checks = verify.records();
        report.validationErrors = validationErrors;
        report.validationWarnings = validationWarnings;
        report.note = note;
        try {
            WriteTestReport(jsonPath, report);
        } catch (const std::exception &error) {
            std::cerr << error.what() << "\n";
            if (exitCode == 0) {
                exitCode = 1;
            }
        }
    }
    return exitCode;
}

} // namespace

VerifyContext &CurrentVerify()
{
    if (g_currentVerify == nullptr) {
        throw std::logic_error("examples::CurrentVerify() called outside of examples::RunMain()");
    }
    return *g_currentVerify;
}

int RunMain(int argc, char **argv, const char *exampleName, ExampleMain body)
{
    NormalizeArgsToUtf8(argc, argv);
    GraphicsDebugger::resetValidationCounts();
    const std::string name = exampleName != nullptr ? exampleName : "example";
    CommandLine cli(argc, argv, name);
    VerifyContext verify;
    verify.setEnabled(HasArgument(argc, argv, "--verify") || HasArgument(argc, argv, "--golden"));
    VerifyScope scope(verify);

    int exitCode = 0;
    std::string note;
    try {
        exitCode = body(cli);
    } catch (const HelpRequested &) {
        return 0;
    } catch (const SkipError &error) {
        std::cerr << "[" << name << "] skip: " << error.what() << "\n";
        exitCode = 77;
        note = std::string("skip: ") + error.what();
    } catch (const UsageError &error) {
        std::cerr << "[" << name << "] usage: " << error.what() << "\n";
        exitCode = 2;
        note = std::string("usage: ") + error.what();
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        exitCode = 1;
        note = error.what();
    }

    const bool parsed = cli.parsed();
    const RunOptions *options = parsed ? &cli.options() : nullptr;
    const bool jsonRequested = parsed && cli.options().json;
    const std::filesystem::path jsonPath = parsed ? cli.options().jsonPath : std::filesystem::path{};
    return FinishRun(name, verify, options, jsonRequested, jsonPath, exitCode, note);
}

int RunMain(int argc, char **argv, const char *exampleName, LegacyExampleMain body)
{
    NormalizeArgsToUtf8(argc, argv);
    GraphicsDebugger::resetValidationCounts();
    const std::string name = exampleName != nullptr ? exampleName : "example";

    // Strip harness-only switches the legacy parsers do not know about; the
    // rest (including --frames/--verify that a legacy example already
    // implements itself) is forwarded unchanged.
    std::vector<std::string> owned;
    std::vector<char *> forwarded;
    owned.reserve(static_cast<size_t>(argc) + 1);
    if (argc > 0 && argv[0] != nullptr) {
        owned.emplace_back(argv[0]);
    }
    bool strictExplicit = false;
    bool strictRequested = false;
    bool jsonRequested = false;
    std::filesystem::path jsonPath;
    RunOptions preScan;
    preScan.strictValidation = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i] != nullptr ? argv[i] : "";
        if (arg == "--strict-validation") {
            strictExplicit = true;
            strictRequested = true;
            continue;
        }
        if (arg == "--no-strict-validation") {
            strictExplicit = true;
            strictRequested = false;
            continue;
        }
        if (arg == "--json") {
            if (i + 1 >= argc) {
                std::cerr << "[" << name << "] --json needs a path\n";
                return 1;
            }
            jsonRequested = true;
            jsonPath = argv[++i];
            continue;
        }
        if (arg.rfind("--json=", 0) == 0) {
            jsonRequested = true;
            jsonPath = arg.substr(7);
            continue;
        }
        owned.push_back(arg);
    }
    forwarded.reserve(owned.size());
    for (std::string &item : owned) {
        forwarded.push_back(item.data());
    }

    // Default strict validation on in test mode (legacy examples report the
    // usual --verify / --frames switches on their own command line).
    const bool testMode = strictExplicit ? strictRequested
                                         : (HasArgument(argc, argv, "--verify") || HasArgument(argc, argv, "--frames") ||
                                            HasArgument(argc, argv, "--dump") || HasArgument(argc, argv, "--stats"));
    preScan.strictValidation = testMode;
    preScan.strictValidationSet = true;
    preScan.json = jsonRequested;
    preScan.jsonPath = jsonPath;

    VerifyContext verify;
    verify.setEnabled(HasArgument(argc, argv, "--verify") || HasArgument(argc, argv, "--golden"));
    VerifyScope scope(verify);

    int exitCode = 0;
    std::string note;
    try {
        body(static_cast<int>(forwarded.size()), forwarded.data());
    } catch (const HelpRequested &) {
        return 0;
    } catch (const SkipError &error) {
        std::cerr << "[" << name << "] skip: " << error.what() << "\n";
        exitCode = 77;
        note = std::string("skip: ") + error.what();
    } catch (const UsageError &error) {
        std::cerr << "[" << name << "] usage: " << error.what() << "\n";
        exitCode = 2;
        note = std::string("usage: ") + error.what();
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        exitCode = 1;
        note = error.what();
    }
    return FinishRun(name, verify, &preScan, jsonRequested, jsonPath, exitCode, note);
}

} // namespace examples
