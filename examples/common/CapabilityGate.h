#pragma once

#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string>

// ---------------------------------------------------------------------------
// Capability / asset gating for tests: missing devices, extensions, optional
// libraries or assets turn into "skip" (exit code 77) instead of a hard
// failure, so CTest can distinguish "cannot run here" from "ran and broke".
// ---------------------------------------------------------------------------

namespace examples {

class SkipError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

[[noreturn]] void Skip(const std::string &reason);

class CapabilityGate {
public:
    // Throws SkipError(reason) when condition is false.
    static void require(bool condition, const std::string &reason);

    // Resolves relative paths against the working directory first and then
    // the repository root (PROJECT_ROOT_PATH), so tests work from any CWD.
    static bool assetExists(const std::filesystem::path &relativePath);
    static std::filesystem::path resolveAsset(const std::filesystem::path &relativePath);
    static void requireAsset(const std::filesystem::path &relativePath);
    static void requireAssets(std::initializer_list<const char *> relativePaths);
};

} // namespace examples
