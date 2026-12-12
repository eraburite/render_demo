#version 450

// G-Buffer 几何阶段（对应 Vulkan-Samples ssao/gbuffer.vert）。
// 输出视空间位置与法线：SSAO kernel 在视空间构建，合成阶段把相机放在视空间
// 原点。model 在示例里是单位矩阵（顶点已按 PreTransformVertices 烘焙），
// 仍保留完整乘法以与参考逐行一致。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUV;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec3 inNormal;

layout(set = 0, binding = 0) uniform UBO
{
    mat4 projection;
    mat4 model;
    mat4 view;
} ubo;

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec2 outUV;
layout(location = 2) out vec3 outColor;
layout(location = 3) out vec3 outPos;

void main()
{
    gl_Position = ubo.projection * ubo.view * ubo.model * vec4(inPos, 1.0);

    outUV = inUV;

    // 视空间顶点位置。
    outPos = vec3(ubo.view * ubo.model * vec4(inPos, 1.0));

    // 视空间法线：model 可能带缩放，使用逆转置。
    mat3 normalMatrix = transpose(inverse(mat3(ubo.view * ubo.model)));
    outNormal = normalMatrix * inNormal;

    outColor = inColor;
}
