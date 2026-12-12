#version 450 core

// 天空球顶点阶段。mvp = projection * mat3(view)：剥离平移后单位球始终以
// 相机为中心，作为内表面天空盒（与参考一致）。

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUV;

layout(location = 0) out vec2 outUV;

layout(set = 1, binding = 0) uniform UBO
{
    mat4 mvp;
} ubo;

void main()
{
    gl_Position = ubo.mvp * vec4(inPos, 1.0);
    outUV = inUV;
}
