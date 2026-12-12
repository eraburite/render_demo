#version 450
// 改编自 Vulkan-Samples data/shaders/glsl/imgui/ui.frag（MIT）。
// 字体图集是白字 + 覆盖率 alpha；颜色来自 ImGui 顶点色。

layout(binding = 0) uniform sampler2D fontSampler;

layout(location = 0) in vec2 inUV;
layout(location = 1) in vec4 inColor;

layout(location = 0) out vec4 outColor;

void main()
{
    outColor = inColor * texture(fontSampler, inUV);
}
