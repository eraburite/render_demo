#pragma once
#include <vulkan/vulkan.hpp>
#include "DeviceResource.h"

namespace rt {

// Descriptor resource for a top-level acceleration structure.
//
// The core's descriptor layer (ShaderAssetGroup + GraphicsPipeline) writes every
// binding through IDeviceResource::constructWriteDescriptorSet, so the KHR
// acceleration-structure descriptor only needs a thin resource wrapper: this
// class owns nothing, it only remembers the handle and rebuilds the
// VkWriteDescriptorSetAccelerationStructureKHR pNext chain on demand.
//
// Why the pNext lives in a member instead of the returned write: GraphicsPipeline
// collects writes into a std::vector and calls vkUpdateDescriptorSets after the
// loop, so every pointer reachable from pNext must outlive that call.  A local
// would dangle as soon as the resource's function returns.
//
// A rebuilt top-level structure gets a new handle; use setHandle() and then
// GraphicsPipeline::RefreshDescriptors() (device idle) to re-point the set.
class AccelerationStructureView : public IDeviceResource {
public:
    AccelerationStructureView() = default;
    explicit AccelerationStructureView(vk::AccelerationStructureKHR handle) : m_handle(handle) {}
    ~AccelerationStructureView() override = default;

    void setHandle(vk::AccelerationStructureKHR handle) { m_handle = handle; }
    vk::AccelerationStructureKHR handle() const { return m_handle; }

    void updateRawData(const void *, size_t) override {}
    // Descriptor-only resource: the enum value is never consumed for descriptor
    // category resources (only bindToPipeline inspects input categories), and
    // eStorage is the closest existing descriptor slot.  Kept explicit instead
    // of growing the core ResourceTypes enum for one diagnostic-only value.
    ResourceTypes resourceType() const override { return ResourceTypes::eStorage; }
    bool NeedsUpload() const override { return false; }
    void OnUploaded() override {}
    void OnUploadCompleted() override {}
    void OnReadbackRequested() override {}
    void *MappedData() override { return nullptr; }
    size_t MappedByteSize() const override { return 0; }

    void recordCopyFromStagingToDevice(const vk::CommandBuffer &) override {}
    void recordCopyFromDeviceToStaging(const vk::CommandBuffer &) override {}
    void bindToPipeline(const vk::CommandBuffer &) override {}

    vk::WriteDescriptorSet constructWriteDescriptorSet(vk::DescriptorSet set, vk::DescriptorType type,
                                                       uint32_t binding) override;
    void accept(DeviceResourceVisitor &visitor) override;

private:
    vk::AccelerationStructureKHR m_handle{};
    vk::WriteDescriptorSetAccelerationStructureKHR m_asWrite{};
};

} // namespace rt
