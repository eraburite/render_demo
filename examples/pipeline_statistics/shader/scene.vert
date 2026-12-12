#version 450
// 改编自 Vulkan-Samples examples/pipelinestatistics（MIT）。
// 逐字保留参考的顶点变换，包括 pos = modelview * worldPos 的第二次
// modelview 乘法：光照向量与参考必须使用同一空间，2D 结果才能一致。
// 网格偏移由 CPU 逐 draw 的 push constant（vec3 objPos）提供。

layout(set = 0, binding = 0) uniform UBO
{
    mat4 projection;
    mat4 modelview;
    vec4 lightPos;
} ubo;

layout(push_constant) uniform PushConsts
{
    vec3 objPos;
} pushConsts;

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec3 outColor;
layout(location = 2) out vec3 outViewVec;
layout(location = 3) out vec3 outLightVec;

void main()
{
    outNormal = inNormal;
    outColor = inColor;

    vec3 locPos = vec3(ubo.modelview * vec4(inPos, 1.0));
    vec3 worldPos = vec3(ubo.modelview * vec4(inPos + pushConsts.objPos, 1.0));
    gl_Position = ubo.projection * vec4(worldPos, 1.0);

    vec4 pos = ubo.modelview * vec4(worldPos, 1.0);
    outNormal = mat3(ubo.modelview) * inNormal;
    outLightVec = ubo.lightPos.xyz - pos.xyz;
    outViewVec = -pos.xyz;
}
