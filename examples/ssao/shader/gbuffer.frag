#version 450

// G-Buffer 片元阶段（对应 Vulkan-Samples ssao/gbuffer.frag）。
// 三张 MRT：RGBA32F 视空间位置（w 存线性深度）、RGBA8 编码法线、RGBA8 反照率。
layout(location = 0) in vec3 inNormal;
layout(location = 1) in vec2 inUV;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec3 inPos;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;

layout(set = 0, binding = 0) uniform UBO
{
    mat4 projection;
    mat4 model;
    mat4 view;
    float nearPlane;
    float farPlane;
} ubo;

// 参考逐材质绑定 sampler2D；本工程用一张 sampler2DArray 承载 sponza 的 25 种
// baseColor 贴图，逐图元 push constant 选择层号。采样语义与参考一致。
layout(set = 1, binding = 0) uniform sampler2DArray samplerColormap;

layout(push_constant) uniform MaterialPush
{
    float materialIndex;
} push;

float linearDepth(float depth)
{
    // 与参考一致：即使投影是 Vulkan [0,1] 深度，这里仍按 [-1,1] 公式换算，
    // 保证 G-Buffer 的 w 与 SSAO 的采样深度处于同一量纲。
    float z = depth * 2.0 - 1.0;
    return (2.0 * ubo.nearPlane * ubo.farPlane) /
           (ubo.farPlane + ubo.nearPlane - z * (ubo.farPlane - ubo.nearPlane));
}

void main()
{
    outPosition = vec4(inPos, linearDepth(gl_FragCoord.z));
    outNormal = vec4(normalize(inNormal) * 0.5 + 0.5, 1.0);
    const int layer = int(floor(push.materialIndex + 0.5));
    outAlbedo = texture(samplerColormap, vec3(inUV, float(layer))) * vec4(inColor, 1.0);
}
