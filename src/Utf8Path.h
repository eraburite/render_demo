#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

// ---------------------------------------------------------------------------
// UTF-8 file-path helpers.
//
// Every path the framework stores is UTF-8: argv is normalised once in the
// example entry point, PMX/glTF side-car names are decoded to UTF-8, and the
// loaders hand those strings around unchanged.  Opening such a string with
// the narrow std::ifstream / fopen / std::filesystem overloads re-encodes it
// through the Windows ANSI code page, which breaks any non-ASCII directory or
// file name (e.g. a PMX model in a Chinese-named folder).  These helpers
// construct std::filesystem::path from the UTF-8 code units directly so the
// platform layer receives the right UTF-16 name.
// ---------------------------------------------------------------------------
namespace pathutf8 {

inline std::filesystem::path toPath(const std::string &utf8)
{
    // The char8_t constructor is the C++20 spelling of "these bytes are UTF-8";
    // the narrow (char) constructor would apply the native encoding instead.
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t *>(utf8.data()), utf8.size()));
}

inline bool exists(const std::string &utf8)
{
    std::error_code ec;
    return std::filesystem::exists(toPath(utf8), ec);
}

inline std::ifstream openInput(const std::string &utf8,
                               std::ios::openmode mode = std::ios::in | std::ios::binary)
{
    return std::ifstream(toPath(utf8), mode);
}

// C FILE* for libraries that only take a path or a stream (stb_image & co).
// The caller owns the returned handle.
inline std::FILE *openBinary(const std::string &utf8)
{
#ifdef _WIN32
    return ::_wfopen(toPath(utf8).c_str(), L"rb");
#else
    return std::fopen(utf8.c_str(), "rb");
#endif
}

} // namespace pathutf8
