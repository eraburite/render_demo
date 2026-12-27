#include "MmdTexture.h"

#include "RenderManager.h"
#include "TextureImage.h"

#include <algorithm>
#include <stdexcept>

namespace mmd {

std::shared_ptr<IDeviceResource> createTextureResource(const std::shared_ptr<RenderManager> &manager,
                                                       const uint8_t *pixels, size_t byteCount, uint32_t width,
                                                       uint32_t height, uint32_t mipLevels, bool clampToEdge)
{
    if (!manager) {
        throw std::runtime_error("mmd: createTextureResource needs a RenderManager");
    }
    if (pixels == nullptr || width == 0 || height == 0) {
        throw std::runtime_error("mmd: invalid texture data");
    }
    const size_t expected = static_cast<size_t>(width) * height * 4;
    if (byteCount < expected) {
        throw std::runtime_error("mmd: texture byte count smaller than width*height*4");
    }

    TextureImageSpec spec;
    spec.width = width;
    spec.height = height;
    spec.channels = 4;
    spec.miplevels = std::max(1u, mipLevels);
    spec.format = vk::Format::eR8G8B8A8Unorm;
    spec.mipsInData = false;
    spec.addressMode = clampToEdge ? vk::SamplerAddressMode::eClampToEdge : vk::SamplerAddressMode::eRepeat;
    // saba_viewer 的 GL 纹理只开 LINEAR / LINEAR_MIPMAP_LINEAR，没有各向异性过滤。
    spec.anisotropy = false;

    auto texture = std::make_shared<TextureImage>(manager->getLogicalDevice(), manager->memoryProperties(),
                                                  manager->getMemoryAllocator(), spec);
    texture->updateRawData(pixels, expected);
    return texture;
}

} // namespace mmd
