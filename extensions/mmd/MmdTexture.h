#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "DeviceResource.h"

class RenderManager;

namespace mmd {

// 创建一张 R8G8B8A8_UNORM 采样贴图并上传 base level（其余 mip 由 GPU blit 生成）。
// 返回的 IDeviceResource 可直接 register 进 ShaderAssetGroup 的 combined image
// sampler 描述符。
//
// 单独放在一个 TU 里是因为核心 TextureImage 与 extensions/model 的
// ModelAsset::TextureImage 同名，同一个翻译单元不能同时包含两个头文件。
// mmd 渲染保留 saba_viewer 的非 sRGB 通路，所以这里固定 UNORM（raw 值）。
std::shared_ptr<IDeviceResource> createTextureResource(const std::shared_ptr<RenderManager> &manager,
                                                       const uint8_t *pixels, size_t byteCount, uint32_t width,
                                                       uint32_t height, uint32_t mipLevels, bool clampToEdge);

} // namespace mmd
