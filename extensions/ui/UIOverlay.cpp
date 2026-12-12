#include "UIOverlay.h"

#include "TextureImage.h"
#include "shader/ui_frag.hpp"
#include "shader/ui_vert.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(vk::Result result, const char *what)
{
    if (result != vk::Result::eSuccess) {
        throw std::runtime_error(std::string("UIOverlay: ") + what + " failed: " + vk::to_string(result));
    }
}

ImGuiStyle &referenceStyle()
{
    ImGuiStyle &style = ImGui::GetStyle();
    style.Colors[ImGuiCol_TitleBg] = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);
    style.Colors[ImGuiCol_TitleBgCollapsed] = ImVec4(1.0f, 0.0f, 0.0f, 0.1f);
    style.Colors[ImGuiCol_MenuBarBg] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.8f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.8f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(1.0f, 0.0f, 0.0f, 0.8f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.0f, 0.0f, 0.8f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(1.0f, 1.0f, 1.0f, 0.1f);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(1.0f, 1.0f, 1.0f, 0.2f);
    style.Colors[ImGuiCol_Button] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(1.0f, 0.0f, 0.0f, 0.6f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(1.0f, 0.0f, 0.0f, 0.8f);
    return style;
}

} // namespace

UIOverlay::UIOverlay(const CreateInfo &info) :
    m_device(info.device), m_allocator(info.allocator), m_memoryProperties(info.memoryProperties),
    m_queue(info.queue), m_queueFamilyIndex(info.queueFamilyIndex),
    m_maxFrames(std::max(1u, info.maxFrames)), m_renderPass(info.renderPass),
    m_sampleCount(info.sampleCount), m_pipelineCache(info.pipelineCache), m_scale(info.scale >= 0.5f ? info.scale : 1.0f)
{
    if (!m_device || !m_allocator || !m_renderPass) {
        throw std::runtime_error("UIOverlay: device, allocator and render pass are required");
    }
    if (info.fontPath.empty()) {
        throw std::runtime_error("UIOverlay: a font path is required");
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    // 不写 imgui.ini；面板布局由代码固定。
    io.IniFilename = nullptr;
    io.FontGlobalScale = m_scale;
    ImGuiStyle &style = referenceStyle();
    style.ScaleAllSizes(m_scale);
    if (io.Fonts->AddFontFromFileTTF(info.fontPath.c_str(), 16.0f * m_scale) == nullptr) {
        ImGui::DestroyContext();
        throw std::runtime_error("UIOverlay: failed to load font " + info.fontPath);
    }

    createFontTexture();
    createDescriptor();
    createPipeline();
    m_vertexBuffers.resize(m_maxFrames);
    m_indexBuffers.resize(m_maxFrames);
}

UIOverlay::~UIOverlay()
{
    if (m_device) {
        m_device->waitIdle();
    }
    for (FrameBuffer &buffer : m_vertexBuffers) {
        destroyBuffer(buffer);
    }
    for (FrameBuffer &buffer : m_indexBuffers) {
        destroyBuffer(buffer);
    }
    if (m_pipeline) {
        m_device->destroyPipeline(m_pipeline);
        m_pipeline = vk::Pipeline{};
    }
    if (m_pipelineLayout) {
        m_device->destroyPipelineLayout(m_pipelineLayout);
        m_pipelineLayout = vk::PipelineLayout{};
    }
    if (m_descriptorPool) {
        m_device->destroyDescriptorPool(m_descriptorPool);
        m_descriptorPool = vk::DescriptorPool{};
    }
    if (m_descriptorSetLayout) {
        m_device->destroyDescriptorSetLayout(m_descriptorSetLayout);
        m_descriptorSetLayout = vk::DescriptorSetLayout{};
    }
    m_font.reset();
    if (ImGui::GetCurrentContext()) {
        ImGui::DestroyContext();
    }
}

void UIOverlay::submitImmediate(const std::function<void(const vk::CommandBuffer &)> &body)
{
    vk::CommandPoolCreateInfo poolInfo{};
    poolInfo.flags = vk::CommandPoolCreateFlagBits::eTransient;
    poolInfo.queueFamilyIndex = m_queueFamilyIndex;
    vk::CommandPool pool{};
    check(m_device->createCommandPool(&poolInfo, nullptr, &pool), "vkCreateCommandPool");

    vk::CommandBuffer commandBuffer{};
    vk::CommandBufferAllocateInfo allocInfo{};
    allocInfo.commandPool = pool;
    allocInfo.level = vk::CommandBufferLevel::ePrimary;
    allocInfo.commandBufferCount = 1;
    check(m_device->allocateCommandBuffers(&allocInfo, &commandBuffer), "vkAllocateCommandBuffers");

    vk::CommandBufferBeginInfo beginInfo{};
    beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    commandBuffer.begin(beginInfo);
    body(commandBuffer);
    commandBuffer.end();

    vk::FenceCreateInfo fenceInfo{};
    vk::Fence fence{};
    check(m_device->createFence(&fenceInfo, nullptr, &fence), "vkCreateFence");
    vk::SubmitInfo submitInfo{};
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    check(m_queue.submit(1, &submitInfo, fence), "vkQueueSubmit (UI upload)");
    check(m_device->waitForFences(1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    m_device->destroyFence(fence);
    m_device->destroyCommandPool(pool);
}

void UIOverlay::createFontTexture()
{
    ImGuiIO &io = ImGui::GetIO();
    unsigned char *fontData = nullptr;
    int texWidth = 0;
    int texHeight = 0;
    io.Fonts->GetTexDataAsRGBA32(&fontData, &texWidth, &texHeight);
    if (fontData == nullptr || texWidth <= 0 || texHeight <= 0) {
        throw std::runtime_error("UIOverlay: ImGui font atlas is empty");
    }

    TextureImageSpec spec{};
    spec.width = static_cast<uint32_t>(texWidth);
    spec.height = static_cast<uint32_t>(texHeight);
    spec.channels = 4;
    spec.miplevels = 1;
    spec.format = vk::Format::eR8G8B8A8Unorm;
    spec.mipsInData = true;
    spec.addressMode = vk::SamplerAddressMode::eClampToEdge;
    spec.anisotropy = false;

    m_font = std::make_shared<TextureImage>(m_device, m_memoryProperties, m_allocator, spec);
    const size_t uploadSize = static_cast<size_t>(texWidth) * texHeight * 4;
    m_font->updateRawData(fontData, uploadSize);
    submitImmediate([this](const vk::CommandBuffer &cmd) { m_font->recordCopyFromStagingToDevice(cmd); });
    m_font->OnUploaded();
    m_font->OnUploadCompleted();
}

void UIOverlay::createDescriptor()
{
    vk::DescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = vk::DescriptorType::eCombinedImageSampler;
    binding.descriptorCount = 1;
    binding.stageFlags = vk::ShaderStageFlagBits::eFragment;

    vk::DescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    check(m_device->createDescriptorSetLayout(&layoutInfo, nullptr, &m_descriptorSetLayout),
          "vkCreateDescriptorSetLayout");

    vk::DescriptorPoolSize poolSize{};
    poolSize.type = vk::DescriptorType::eCombinedImageSampler;
    poolSize.descriptorCount = 1;
    vk::DescriptorPoolCreateInfo poolInfo{};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    check(m_device->createDescriptorPool(&poolInfo, nullptr, &m_descriptorPool), "vkCreateDescriptorPool");

    vk::DescriptorSetAllocateInfo allocInfo{};
    allocInfo.descriptorPool = m_descriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &m_descriptorSetLayout;
    check(m_device->allocateDescriptorSets(&allocInfo, &m_descriptorSet), "vkAllocateDescriptorSets");

    vk::DescriptorImageInfo fontInfo{};
    fontInfo.sampler = m_font->sampler();
    fontInfo.imageView = m_font->imageView();
    fontInfo.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    vk::WriteDescriptorSet write{};
    write.dstSet = m_descriptorSet;
    write.dstBinding = 0;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
    write.pImageInfo = &fontInfo;
    m_device->updateDescriptorSets(1, &write, 0, nullptr);
}

void UIOverlay::createPipeline()
{
    const auto createModule = [this](const std::vector<uint32_t> &code) {
        vk::ShaderModuleCreateInfo createInfo{};
        createInfo.codeSize = code.size() * sizeof(uint32_t);
        createInfo.pCode = code.data();
        vk::ShaderModule module{};
        check(m_device->createShaderModule(&createInfo, nullptr, &module), "vkCreateShaderModule");
        return module;
    };
    const std::vector<uint32_t> vertCode(ui_shader::UI_VERT_SPV.begin(), ui_shader::UI_VERT_SPV.end());
    const std::vector<uint32_t> fragCode(ui_shader::UI_FRAG_SPV.begin(), ui_shader::UI_FRAG_SPV.end());
    const vk::ShaderModule vertModule = createModule(vertCode);
    const vk::ShaderModule fragModule = createModule(fragCode);

    vk::PipelineShaderStageCreateInfo stages[2]{};
    stages[0].stage = vk::ShaderStageFlagBits::eVertex;
    stages[0].module = vertModule;
    stages[0].pName = "main";
    stages[1].stage = vk::ShaderStageFlagBits::eFragment;
    stages[1].module = fragModule;
    stages[1].pName = "main";

    vk::VertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(ImDrawVert);
    binding.inputRate = vk::VertexInputRate::eVertex;
    vk::VertexInputAttributeDescription attributes[3]{};
    attributes[0] = {0, 0, vk::Format::eR32G32Sfloat, static_cast<uint32_t>(offsetof(ImDrawVert, pos))};
    attributes[1] = {1, 0, vk::Format::eR32G32Sfloat, static_cast<uint32_t>(offsetof(ImDrawVert, uv))};
    attributes[2] = {2, 0, vk::Format::eR8G8B8A8Unorm, static_cast<uint32_t>(offsetof(ImDrawVert, col))};
    vk::PipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = 3;
    vertexInput.pVertexAttributeDescriptions = attributes;

    vk::PipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.topology = vk::PrimitiveTopology::eTriangleList;

    vk::PipelineViewportStateCreateInfo viewportState{};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    vk::PipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.polygonMode = vk::PolygonMode::eFill;
    rasterizer.cullMode = vk::CullModeFlagBits::eNone;
    rasterizer.frontFace = vk::FrontFace::eCounterClockwise;
    rasterizer.lineWidth = 1.0f;

    vk::PipelineMultisampleStateCreateInfo multisampling{};
    multisampling.rasterizationSamples = m_sampleCount;

    vk::PipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.depthTestEnable = VK_FALSE;
    depthStencil.depthWriteEnable = VK_FALSE;
    depthStencil.depthCompareOp = vk::CompareOp::eAlways;

    vk::PipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_TRUE;
    blendAttachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG
                                     | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
    blendAttachment.srcColorBlendFactor = vk::BlendFactor::eSrcAlpha;
    blendAttachment.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
    blendAttachment.colorBlendOp = vk::BlendOp::eAdd;
    blendAttachment.srcAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
    blendAttachment.dstAlphaBlendFactor = vk::BlendFactor::eZero;
    blendAttachment.alphaBlendOp = vk::BlendOp::eAdd;
    vk::PipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    const vk::DynamicState dynamicStates[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    vk::PushConstantRange pushRange{};
    pushRange.stageFlags = vk::ShaderStageFlagBits::eVertex;
    pushRange.offset = 0;
    pushRange.size = sizeof(PushConstantBlock);

    vk::PipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    check(m_device->createPipelineLayout(&layoutInfo, nullptr, &m_pipelineLayout), "vkCreatePipelineLayout");

    vk::GraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_pipelineLayout;
    pipelineInfo.renderPass = m_renderPass;
    pipelineInfo.subpass = 0;
    check(m_device->createGraphicsPipelines(m_pipelineCache, 1, &pipelineInfo, nullptr, &m_pipeline),
          "vkCreateGraphicsPipelines");

    m_device->destroyShaderModule(vertModule);
    m_device->destroyShaderModule(fragModule);
}

void UIOverlay::destroyBuffer(FrameBuffer &buffer)
{
    if (!m_device) {
        return;
    }
    if (buffer.mapped) {
        m_device->unmapMemory(buffer.memory);
        buffer.mapped = nullptr;
    }
    if (buffer.buffer) {
        m_device->destroyBuffer(buffer.buffer);
        buffer.buffer = vk::Buffer{};
    }
    if (buffer.memory) {
        m_device->freeMemory(buffer.memory);
        buffer.memory = vk::DeviceMemory{};
    }
    buffer.capacity = 0;
}

void UIOverlay::ensureBuffer(FrameBuffer &buffer, vk::DeviceSize size, vk::BufferUsageFlags usage)
{
    if (size == 0) {
        return;
    }
    if (buffer.buffer && buffer.capacity >= size) {
        return;
    }
    destroyBuffer(buffer);

    vk::BufferCreateInfo createInfo{};
    createInfo.size = size;
    createInfo.usage = usage;
    createInfo.sharingMode = vk::SharingMode::eExclusive;
    vk::Buffer created{};
    check(m_device->createBuffer(&createInfo, nullptr, &created), "vkCreateBuffer");
    const vk::MemoryRequirements requirements = m_device->getBufferMemoryRequirements(created);
    const vk::MemoryPropertyFlags properties =
        vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
    const uint32_t memoryType = m_allocator->findMemoryType(requirements.memoryTypeBits, properties);
    vk::MemoryAllocateInfo allocateInfo{};
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = memoryType;
    vk::DeviceMemory memory{};
    check(m_device->allocateMemory(&allocateInfo, nullptr, &memory), "vkAllocateMemory");
    m_device->bindBufferMemory(created, memory, 0);
    void *mapped = m_device->mapMemory(memory, 0, size);

    buffer.buffer = created;
    buffer.memory = memory;
    buffer.mapped = mapped;
    buffer.capacity = size;
}

void UIOverlay::beginFrame(const UIInputState &input)
{
    if (!m_visible) {
        return;
    }
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(input.width), static_cast<float>(input.height));
    io.DeltaTime = input.deltaTime > 0.0f ? input.deltaTime : (1.0f / 60.0f);
    io.MousePos = ImVec2(input.mouseX, input.mouseY);
    for (int i = 0; i < 3; ++i) {
        io.MouseDown[i] = input.mouseDown[i];
    }
    io.MouseWheel = input.wheel;
    ImGui::NewFrame();
}

void UIOverlay::beginPanel(const char *title, const char *deviceName, float frameMs, float fps)
{
    if (!m_visible) {
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(10.0f * m_scale, 10.0f * m_scale));
    ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Vulkan Example", nullptr,
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
    ImGui::TextUnformatted(title);
    ImGui::TextUnformatted(deviceName);
    ImGui::Text("%.2f ms/frame (%.0f fps)", frameMs, fps);
    ImGui::PushItemWidth(110.0f * m_scale);
}

void UIOverlay::endPanel()
{
    if (!m_visible) {
        return;
    }
    ImGui::PopItemWidth();
    ImGui::End();
    ImGui::PopStyleVar();
}

void UIOverlay::endFrame(uint32_t frame)
{
    if (!m_visible) {
        return;
    }
    ImGui::Render();
    ImDrawData *drawData = ImGui::GetDrawData();
    if (drawData == nullptr || drawData->TotalVtxCount == 0 || drawData->TotalIdxCount == 0) {
        return;
    }

    FrameBuffer &vertexBuffer = m_vertexBuffers[frame % m_maxFrames];
    FrameBuffer &indexBuffer = m_indexBuffers[frame % m_maxFrames];
    ensureBuffer(vertexBuffer, static_cast<vk::DeviceSize>(drawData->TotalVtxCount) * sizeof(ImDrawVert),
                 vk::BufferUsageFlagBits::eVertexBuffer);
    ensureBuffer(indexBuffer, static_cast<vk::DeviceSize>(drawData->TotalIdxCount) * sizeof(ImDrawIdx),
                 vk::BufferUsageFlagBits::eIndexBuffer);

    auto *vertices = static_cast<ImDrawVert *>(vertexBuffer.mapped);
    auto *indices = static_cast<ImDrawIdx *>(indexBuffer.mapped);
    if (vertices == nullptr || indices == nullptr) {
        return;
    }
    for (int i = 0; i < drawData->CmdListsCount; ++i) {
        const ImDrawList *list = drawData->CmdLists[i];
        std::memcpy(vertices, list->VtxBuffer.Data, static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert));
        std::memcpy(indices, list->IdxBuffer.Data, static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
        vertices += list->VtxBuffer.Size;
        indices += list->IdxBuffer.Size;
    }
}

void UIOverlay::draw(const vk::CommandBuffer &cmd, uint32_t frame)
{
    if (!m_visible) {
        return;
    }
    ImDrawData *drawData = ImGui::GetDrawData();
    if (drawData == nullptr || drawData->CmdListsCount == 0) {
        return;
    }
    const FrameBuffer &vertexBuffer = m_vertexBuffers[frame % m_maxFrames];
    const FrameBuffer &indexBuffer = m_indexBuffers[frame % m_maxFrames];
    if (!vertexBuffer.buffer || !indexBuffer.buffer) {
        return;
    }

    const ImGuiIO &io = ImGui::GetIO();
    const vk::Extent2D extent{static_cast<uint32_t>(io.DisplaySize.x), static_cast<uint32_t>(io.DisplaySize.y)};
    if (extent.width == 0 || extent.height == 0) {
        return;
    }

    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, m_pipeline);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);

    PushConstantBlock push;
    push.scale[0] = 2.0f / io.DisplaySize.x;
    push.scale[1] = 2.0f / io.DisplaySize.y;
    push.translate[0] = -1.0f;
    push.translate[1] = -1.0f;
    cmd.pushConstants(m_pipelineLayout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(push), &push);

    vk::Viewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    cmd.setViewport(0, 1, &viewport);

    const vk::DeviceSize offsets[1] = {0};
    cmd.bindVertexBuffers(0, 1, &vertexBuffer.buffer, offsets);
    const vk::IndexType indexType = sizeof(ImDrawIdx) == 2 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    cmd.bindIndexBuffer(indexBuffer.buffer, 0, indexType);

    int32_t vertexOffset = 0;
    uint32_t indexOffset = 0;
    for (int i = 0; i < drawData->CmdListsCount; ++i) {
        const ImDrawList *list = drawData->CmdLists[i];
        for (int j = 0; j < list->CmdBuffer.Size; ++j) {
            const ImDrawCmd *drawCmd = &list->CmdBuffer[j];
            const int32_t x0 = std::clamp(static_cast<int32_t>(drawCmd->ClipRect.x), 0, static_cast<int32_t>(extent.width));
            const int32_t y0 = std::clamp(static_cast<int32_t>(drawCmd->ClipRect.y), 0, static_cast<int32_t>(extent.height));
            const int32_t x1 = std::clamp(static_cast<int32_t>(drawCmd->ClipRect.z), 0, static_cast<int32_t>(extent.width));
            const int32_t y1 = std::clamp(static_cast<int32_t>(drawCmd->ClipRect.w), 0, static_cast<int32_t>(extent.height));
            if (x1 > x0 && y1 > y0) {
                vk::Rect2D scissor{};
                scissor.offset = vk::Offset2D(x0, y0);
                scissor.extent = vk::Extent2D(static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0));
                cmd.setScissor(0, 1, &scissor);
                cmd.drawIndexed(drawCmd->ElemCount, 1, indexOffset, vertexOffset, 0);
            }
            indexOffset += drawCmd->ElemCount;
        }
        vertexOffset += list->VtxBuffer.Size;
    }
}

bool UIOverlay::wantsMouse() const
{
    return ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantCaptureMouse;
}

bool UIOverlay::header(const char *caption)
{
    return ImGui::CollapsingHeader(caption, ImGuiTreeNodeFlags_DefaultOpen);
}

bool UIOverlay::checkBox(const char *caption, bool *value)
{
    const bool changed = ImGui::Checkbox(caption, value);
    m_updated = m_updated || changed;
    return changed;
}

bool UIOverlay::sliderInt(const char *caption, int32_t *value, int32_t minValue, int32_t maxValue)
{
    const bool changed = ImGui::SliderInt(caption, value, minValue, maxValue);
    m_updated = m_updated || changed;
    return changed;
}

bool UIOverlay::comboBox(const char *caption, int32_t *itemIndex, const std::vector<std::string> &items)
{
    if (items.empty()) {
        return false;
    }
    std::vector<const char *> labels;
    labels.reserve(items.size());
    for (const std::string &item : items) {
        labels.push_back(item.c_str());
    }
    const int count = static_cast<int>(labels.size());
    const bool changed = ImGui::Combo(caption, itemIndex, labels.data(), count, count);
    m_updated = m_updated || changed;
    return changed;
}

void UIOverlay::text(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    ImGui::TextV(format, args);
    va_end(args);
}
