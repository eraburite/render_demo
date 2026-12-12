#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <vulkan/vulkan.hpp>
#include "DeviceMemoryAllocator.h"

class TextureImage;

// 一帧的 UI 输入快照（由窗口层填充，UIOverlay 不依赖 GLFW）。
struct UIInputState {
    uint32_t width = 0;
    uint32_t height = 0;
    float deltaTime = 1.0f / 60.0f;
    float mouseX = 0.0f;
    float mouseY = 0.0f;
    bool mouseDown[3] = {false, false, false};
    float wheel = 0.0f;
};

// ImGui 的 Vulkan 渲染器（改编自 Vulkan-Samples base/VulkanUIOverlay，MIT）。
// 只依赖核心的 TextureImage/DeviceMemoryAllocator 与目标 render pass；每次
// beginFrame/endPanel/endFrame 构建面板，draw() 必须在场景 draw 之后、且在
// vkCmdEndQuery 之外调用，这样 UI 不进入 pipeline statistics。
class UIOverlay {
public:
    struct CreateInfo {
        std::shared_ptr<vk::Device> device;
        std::shared_ptr<DeviceMemoryAllocator> allocator;
        vk::PhysicalDeviceMemoryProperties memoryProperties;
        vk::Queue queue{};
        uint32_t queueFamilyIndex = 0;
        uint32_t maxFrames = 2;
        vk::RenderPass renderPass{};
        vk::SampleCountFlagBits sampleCount = vk::SampleCountFlagBits::e1;
        vk::PipelineCache pipelineCache{};
        std::string fontPath;
        float scale = 1.0f;
    };

    explicit UIOverlay(const CreateInfo &info);
    ~UIOverlay();
    UIOverlay(const UIOverlay &) = delete;
    UIOverlay &operator=(const UIOverlay &) = delete;

    void beginFrame(const UIInputState &input);
    void beginPanel(const char *title, const char *deviceName, float frameMs, float fps);
    void endPanel();
    void endFrame(uint32_t frame);
    void draw(const vk::CommandBuffer &cmd, uint32_t frame);

    bool visible() const { return m_visible; }
    void setVisible(bool visible) { m_visible = visible; }
    bool wantsMouse() const;
    float scale() const { return m_scale; }
    bool updated() const { return m_updated; }
    void resetUpdated() { m_updated = false; }

    bool header(const char *caption);
    bool checkBox(const char *caption, bool *value);
    bool sliderInt(const char *caption, int32_t *value, int32_t minValue, int32_t maxValue);
    bool comboBox(const char *caption, int32_t *itemIndex, const std::vector<std::string> &items);
    void text(const char *format, ...);

private:
    struct FrameBuffer {
        vk::Buffer buffer{};
        // UI buffers are mapped persistently for the frame, and a VkDeviceMemory
        // may only be mapped once.  A dedicated allocation per buffer therefore
        // avoids the sub-allocator sharing one block between vertex/index
        // buffers (VUID-vkMapMemory-memory-00678).
        vk::DeviceMemory memory{};
        void *mapped = nullptr;
        vk::DeviceSize capacity = 0;
    };
    struct PushConstantBlock {
        float scale[2] = {0.0f, 0.0f};
        float translate[2] = {-1.0f, -1.0f};
    };

    void createFontTexture();
    void createDescriptor();
    void createPipeline();
    void ensureBuffer(FrameBuffer &buffer, vk::DeviceSize size, vk::BufferUsageFlags usage);
    void destroyBuffer(FrameBuffer &buffer);
    void submitImmediate(const std::function<void(const vk::CommandBuffer &)> &body);

private:
    std::shared_ptr<vk::Device> m_device;
    std::shared_ptr<DeviceMemoryAllocator> m_allocator;
    vk::PhysicalDeviceMemoryProperties m_memoryProperties;
    vk::Queue m_queue{};
    uint32_t m_queueFamilyIndex = 0;
    uint32_t m_maxFrames = 2;
    vk::RenderPass m_renderPass{};
    vk::SampleCountFlagBits m_sampleCount = vk::SampleCountFlagBits::e1;
    vk::PipelineCache m_pipelineCache{};
    float m_scale = 1.0f;
    bool m_visible = true;
    bool m_updated = false;

    std::shared_ptr<TextureImage> m_font;
    vk::DescriptorSetLayout m_descriptorSetLayout{};
    vk::DescriptorPool m_descriptorPool{};
    vk::DescriptorSet m_descriptorSet{};
    vk::PipelineLayout m_pipelineLayout{};
    vk::Pipeline m_pipeline{};

    std::vector<FrameBuffer> m_vertexBuffers;
    std::vector<FrameBuffer> m_indexBuffers;
};
