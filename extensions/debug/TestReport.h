#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Test report writer for the example test harness.
//
// VerifyContext (examples/common) fills a TestReport; this module serialises
// it with no third-party dependency (JSON by default, JUnit XML when the path
// ends in .xml).  Lives in extensions/debug because it has no Vulkan or GLFW
// dependency and is useful to any tool built on the debug helpers.
// ---------------------------------------------------------------------------

struct TestCheck {
    std::string name;
    bool passed = true;
    std::string detail;
};

struct TestReport {
    std::string example;
    bool passed = true;
    int exitCode = 0;
    std::vector<TestCheck> checks;
    uint32_t validationErrors = 0;
    uint32_t validationWarnings = 0;
    std::string note;
};

void WriteJsonReport(const std::filesystem::path &path, const TestReport &report);
void WriteJunitReport(const std::filesystem::path &path, const TestReport &report);
// Chooses JUnit for *.xml and JSON otherwise.
void WriteTestReport(const std::filesystem::path &path, const TestReport &report);
