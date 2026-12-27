#version 450
// 背景渐变顶点阶段：无顶点缓冲的全屏三角形（gl_VertexIndex 生成）。
layout(location = 0) out vec2 vs_Screen;

void main()
{
    const vec2 p = vec2((gl_VertexIndex == 1) ? 3.0 : -1.0, (gl_VertexIndex == 2) ? 3.0 : -1.0);
    // Vulkan NDC：y = -1 是屏幕顶部。vs_Screen.y: 0 = 顶部，1 = 底部。
    vs_Screen = p * 0.5 + 0.5;
    gl_Position = vec4(p, 1.0, 1.0);
}
