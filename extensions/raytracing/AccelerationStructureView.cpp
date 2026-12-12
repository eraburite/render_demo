#include "AccelerationStructureView.h"

namespace rt {

vk::WriteDescriptorSet AccelerationStructureView::constructWriteDescriptorSet(vk::DescriptorSet set,
                                                                              vk::DescriptorType type,
                                                                              uint32_t binding)
{
    m_asWrite.accelerationStructureCount = 1;
    m_asWrite.pAccelerationStructures = &m_handle;

    vk::WriteDescriptorSet write{};
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorType = type;
    write.descriptorCount = 1;
    write.pNext = &m_asWrite;
    return write;
}

void AccelerationStructureView::accept(DeviceResourceVisitor &visitor)
{
    // No visitor hook exists for acceleration structures (they are never
    // framebuffer attachments or model textures), so nothing to dispatch.
    (void)visitor;
}

} // namespace rt
