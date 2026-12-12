#version 450

// 地形控制点直通阶段。位置保持在 y = 0 的平面上，真正的位移由细分求值
// 阶段按高度图完成。控制着色器只需要法线与 UV：UV 还用于确定剔除球
// 抬升所采样的高度图纹素。

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec2 outUV;

void main()
{
    gl_Position = vec4(inPos.xyz, 1.0);
    outUV = inUV;
    outNormal = inNormal;
}
