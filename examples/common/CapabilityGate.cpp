#include "CapabilityGate.h"

#include <vector>

#include "root_directory.h"

namespace examples {

void Skip(const std::string &reason)
{
    throw SkipError(reason);
}

void CapabilityGate::require(bool condition, const std::string &reason)
{
    if (!condition) {
        throw SkipError(reason);
    }
}

std::filesystem::path CapabilityGate::resolveAsset(const std::filesystem::path &relativePath)
{
    std::error_code ec;
    if (std::filesystem::exists(relativePath, ec)) {
        return relativePath;
    }
    const std::filesystem::path rooted = std::filesystem::path(PROJECT_ROOT_PATH) / relativePath;
    if (std::filesystem::exists(rooted, ec)) {
        return rooted;
    }
    return {};
}

bool CapabilityGate::assetExists(const std::filesystem::path &relativePath)
{
    return !resolveAsset(relativePath).empty();
}

void CapabilityGate::requireAsset(const std::filesystem::path &relativePath)
{
    if (!assetExists(relativePath)) {
        throw SkipError("missing asset '" + relativePath.generic_string() +
                        "' (copy it under assets/ per CLAUDE.md Stop & Ask before rerunning)");
    }
}

void CapabilityGate::requireAssets(std::initializer_list<const char *> relativePaths)
{
    std::vector<std::string> missing;
    for (const char *path : relativePaths) {
        if (!assetExists(path)) {
            missing.emplace_back(path);
        }
    }
    if (!missing.empty()) {
        std::string message = "missing asset(s):";
        for (const std::string &path : missing) {
            message += " " + path;
        }
        message += " (copy them under assets/ per CLAUDE.md Stop & Ask before rerunning)";
        throw SkipError(message);
    }
}

} // namespace examples
