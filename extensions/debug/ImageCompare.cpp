#include "ImageCompare.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace {

bool ReadToken(const std::vector<unsigned char> &data, size_t &cursor, std::string &token)
{
    const size_t size = data.size();
    while (cursor < size) {
        const unsigned char ch = data[cursor];
        if (std::isspace(ch) != 0) {
            ++cursor;
            continue;
        }
        if (ch == '#') {
            while (cursor < size && data[cursor] != '\n' && data[cursor] != '\r') {
                ++cursor;
            }
            continue;
        }
        break;
    }
    if (cursor >= size) {
        return false;
    }
    const size_t start = cursor;
    while (cursor < size && std::isspace(data[cursor]) == 0 && data[cursor] != '#') {
        ++cursor;
    }
    token.assign(reinterpret_cast<const char *>(data.data() + start), cursor - start);
    return true;
}

bool ParseUnsigned(const std::string &token, uint32_t &value)
{
    if (token.empty()) {
        return false;
    }
    uint64_t result = 0;
    for (const char ch : token) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        result = result * 10 + static_cast<uint64_t>(ch - '0');
        if (result > std::numeric_limits<uint32_t>::max()) {
            return false;
        }
    }
    value = static_cast<uint32_t>(result);
    return true;
}

} // namespace

bool LoadPpmRgb8(const std::filesystem::path &path, RgbImage &image, std::string *error)
{
    const auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        image = {};
        return false;
    };

    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return fail("cannot open " + path.string());
    }
    const std::vector<unsigned char> data((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (data.empty()) {
        return fail("empty file " + path.string());
    }

    size_t cursor = 0;
    std::string magic;
    std::string widthToken;
    std::string heightToken;
    std::string maxValueToken;
    if (!ReadToken(data, cursor, magic) || !ReadToken(data, cursor, widthToken) ||
        !ReadToken(data, cursor, heightToken) || !ReadToken(data, cursor, maxValueToken)) {
        return fail("truncated PPM header in " + path.string());
    }
    if (magic != "P6") {
        return fail("unsupported PPM magic '" + magic + "' in " + path.string() + " (expected binary P6)");
    }
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t maxValue = 0;
    if (!ParseUnsigned(widthToken, width) || !ParseUnsigned(heightToken, height) ||
        !ParseUnsigned(maxValueToken, maxValue)) {
        return fail("invalid PPM dimensions in " + path.string());
    }
    if (width == 0 || height == 0) {
        return fail("zero-sized PPM in " + path.string());
    }
    if (maxValue != 255) {
        return fail("unsupported PPM maxval " + std::to_string(maxValue) + " in " + path.string());
    }
    // A single whitespace character separates maxval from the raster.
    if (cursor >= data.size() || std::isspace(data[cursor]) == 0) {
        return fail("missing raster separator in " + path.string());
    }
    ++cursor;

    const size_t pixelCount = static_cast<size_t>(width) * height;
    if (pixelCount / width != height) {
        return fail("PPM dimensions overflow in " + path.string());
    }
    const size_t expectedBytes = pixelCount * 3;
    if (data.size() - cursor < expectedBytes) {
        return fail("truncated PPM raster in " + path.string());
    }

    image.width = width;
    image.height = height;
    image.rgb8.assign(data.begin() + static_cast<std::ptrdiff_t>(cursor),
                      data.begin() + static_cast<std::ptrdiff_t>(cursor + expectedBytes));
    return true;
}

uint64_t HashRgb8(const RgbImage &image)
{
    // FNV-1a 64-bit: stable across platforms and independent of optimisation level.
    uint64_t hash = 1469598103934665603ULL;
    for (const uint8_t byte : image.rgb8) {
        hash ^= static_cast<uint64_t>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

ImageCompareResult CompareRgbImages(const RgbImage &a, const RgbImage &b, const ImageCompareOptions &options)
{
    ImageCompareResult result;
    result.width = a.width;
    result.height = a.height;
    if (!a.valid()) {
        result.error = "first image is invalid";
        return result;
    }
    if (!b.valid()) {
        result.error = "second image is invalid";
        return result;
    }
    if (a.width != b.width || a.height != b.height) {
        result.error = "dimension mismatch: " + std::to_string(a.width) + "x" + std::to_string(a.height) + " vs " +
                       std::to_string(b.width) + "x" + std::to_string(b.height);
        return result;
    }

    ImageRegion region{0, 0, a.width, a.height};
    if (options.useRegion) {
        region = options.region;
        if (region.width == 0 || region.height == 0 || region.x >= a.width || region.y >= a.height ||
            region.x + region.width > a.width || region.y + region.height > a.height) {
            result.error = "region is outside the image bounds";
            return result;
        }
    }

    uint64_t sumAbs = 0;
    uint64_t sumSq = 0;
    uint64_t mismatchedPixels = 0;
    uint32_t maxAbs = 0;
    result.comparedPixels = region.width * region.height;
    for (uint32_t y = region.y; y < region.y + region.height; ++y) {
        for (uint32_t x = region.x; x < region.x + region.width; ++x) {
            const size_t offset = (static_cast<size_t>(y) * a.width + x) * 3;
            bool pixelMismatch = false;
            for (size_t channel = 0; channel < 3; ++channel) {
                const int diff = std::abs(static_cast<int>(a.rgb8[offset + channel]) -
                                          static_cast<int>(b.rgb8[offset + channel]));
                sumAbs += static_cast<uint64_t>(diff);
                sumSq += static_cast<uint64_t>(diff) * static_cast<uint64_t>(diff);
                maxAbs = std::max(maxAbs, static_cast<uint32_t>(diff));
                if (diff > options.channelTolerance) {
                    pixelMismatch = true;
                }
            }
            if (pixelMismatch) {
                ++mismatchedPixels;
            }
        }
    }

    const uint64_t samples = result.comparedPixels * 3;
    result.mismatchedPixels = mismatchedPixels;
    result.maxAbsDiff = maxAbs;
    result.meanAbsDiff = samples == 0 ? 0.0 : static_cast<double>(sumAbs) / static_cast<double>(samples);
    result.rmsDiff = samples == 0 ? 0.0 : std::sqrt(static_cast<double>(sumSq) / static_cast<double>(samples));
    result.hashA = HashRgb8(a);
    result.hashB = HashRgb8(b);
    result.ok = true;
    return result;
}

ImageCompareResult ComparePpmFiles(const std::filesystem::path &a, const std::filesystem::path &b,
                                   const ImageCompareOptions &options)
{
    RgbImage first;
    RgbImage second;
    std::string error;
    if (!LoadPpmRgb8(a, first, &error)) {
        ImageCompareResult result;
        result.error = "first: " + error;
        return result;
    }
    if (!LoadPpmRgb8(b, second, &error)) {
        ImageCompareResult result;
        result.error = "second: " + error;
        return result;
    }
    return CompareRgbImages(first, second, options);
}
