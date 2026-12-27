#include "ModelBinaryReader.h"

#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace modelio {

std::string decodeShiftJis(const uint8_t *data, size_t len)
{
    std::string out;
    out.reserve(len * 2);
    if (data == nullptr) {
        return out;
    }
#if defined(_WIN32)
    size_t i = 0;
    while (i < len) {
        const uint8_t b = data[i];
        if (b == 0) {
            break;
        }
        if (b < 0x80) {
            if (b >= 0x20) {
                out.push_back(static_cast<char>(b));
            }
            ++i;
            continue;
        }
        if (b >= 0xA1 && b <= 0xDF) {
            // 半角片假名在 CP932 里是单字节，直接映射到 U+FF61..U+FF9F。
            appendUtf8(out, 0xFF61u + (b - 0xA1u));
            ++i;
            continue;
        }
        if (((b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC)) && i + 1 < len) {
            wchar_t wide[2] = {0, 0};
            const int written = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS,
                                                    reinterpret_cast<const char *>(data + i), 2, wide, 2);
            if (written == 1) {
                appendUtf8(out, static_cast<uint32_t>(wide[0]));
            } else {
                appendUtf8(out, 0xFFFDu);
            }
            i += 2;
            continue;
        }
        appendUtf8(out, 0xFFFDu);
        ++i;
    }
#else
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = data[i];
        if (b == 0) break;
        if (b < 0x80) {
            if (b >= 0x20) out.push_back(static_cast<char>(b));
            continue;
        }
        if (b >= 0xA1 && b <= 0xDF) {
            appendUtf8(out, 0xFF61u + (b - 0xA1u));
            continue;
        }
        if (((b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC)) && i + 1 < len) {
            ++i;
            appendUtf8(out, 0xFFFDu);
        } else {
            appendUtf8(out, 0xFFFDu);
        }
    }
#endif
    return out;
}

} // namespace modelio
