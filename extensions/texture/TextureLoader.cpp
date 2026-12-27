#include "TextureLoader.h"
#include "root_directory.h"
#include "Utf8Path.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <iostream>

// STB_IMAGE_IMPLEMENTATION is compiled once in extensions/model/GltfModelLoader.cpp
// (which also vendors tinygltf); this TU only needs the declarations.
#include "stb_image.h"

LoadedTexture loadTexture(const std::string &path)
{
    std::string resolved = path;
    if (!pathutf8::exists(resolved)) {
        std::string candidate = std::string(PROJECT_ROOT_PATH) + "/" + path;
        if (pathutf8::exists(candidate)) {
            resolved = candidate;
        }
    }
    if (!pathutf8::exists(resolved)) {
        throw std::runtime_error("texture not found: " + path);
    }

    // _wfopen on Windows: stbi_load's own fopen would re-encode the UTF-8 path
    // through the ANSI code page and fail on non-ASCII names.
    std::FILE *file = pathutf8::openBinary(resolved);
    if (file == nullptr) {
        throw std::runtime_error("failed to open texture: " + path);
    }
    int width = 0, height = 0, channels = 0;
    stbi_uc *pixels = stbi_load_from_file(file, &width, &height, &channels, STBI_rgb_alpha);
    std::fclose(file);
    if (pixels == nullptr || width <= 0 || height <= 0) {
        throw std::runtime_error("failed to load texture: " + path);
    }

    LoadedTexture result;
    result.width = width;
    result.height = height;
    result.channels = 4;
    result.mipLevels = static_cast<uint32_t>(std::floor(std::log2(std::max(width, height)))) + 1;
    result.pixels.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    return result;
}
