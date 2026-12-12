#version 450

// SSAO 生成阶段（对应 Vulkan-Samples ssao/ssao.frag）。
// kernel 尺寸与半径由特化常量注入，64 个半球样本经 4x4 噪声纹理旋转到每个
// 像素的切空间，再投影回屏幕与 G-Buffer 线性深度比较。
layout(set = 0, binding = 0) uniform sampler2D samplerPositionDepth;
layout(set = 0, binding = 1) uniform sampler2D samplerNormal;
layout(set = 0, binding = 2) uniform sampler2D ssaoNoise;

layout(constant_id = 0) const int SSAO_KERNEL_SIZE = 64;
layout(constant_id = 1) const float SSAO_RADIUS = 0.5;

layout(set = 0, binding = 3) uniform UBOSSAOKernel
{
    vec4 samples[SSAO_KERNEL_SIZE];
} uboSSAOKernel;

layout(set = 0, binding = 4) uniform UBO
{
    mat4 projection;
} ubo;

layout(location = 0) in vec2 inUV;

layout(location = 0) out float outFragColor;

void main()
{
    // 取 G-Buffer 值。
    vec3 fragPos = texture(samplerPositionDepth, inUV).rgb;
    vec3 normal = normalize(texture(samplerNormal, inUV).rgb * 2.0 - 1.0);

    // 用噪声查表得到随机向量。
    ivec2 texDim = textureSize(samplerPositionDepth, 0);
    ivec2 noiseDim = textureSize(ssaoNoise, 0);
    const vec2 noiseUV = vec2(float(texDim.x) / float(noiseDim.x), float(texDim.y) / float(noiseDim.y)) * inUV;
    vec3 randomVec = texture(ssaoNoise, noiseUV).xyz * 2.0 - 1.0;

    // 构建 TBN 矩阵。
    vec3 tangent = normalize(randomVec - normal * dot(randomVec, normal));
    vec3 bitangent = cross(tangent, normal);
    mat3 TBN = mat3(tangent, bitangent, normal);

    // 计算遮蔽值。
    float occlusion = 0.0f;
    // 抑制条带。
    const float bias = 0.025f;
    for (int i = 0; i < SSAO_KERNEL_SIZE; i++)
    {
        vec3 samplePos = TBN * uboSSAOKernel.samples[i].xyz;
        samplePos = fragPos + samplePos * SSAO_RADIUS;

        // 投影。
        vec4 offset = vec4(samplePos, 1.0f);
        offset = ubo.projection * offset;
        offset.xyz /= offset.w;
        offset.xyz = offset.xyz * 0.5f + 0.5f;

        float sampleDepth = -texture(samplerPositionDepth, offset.xy).w;

        float rangeCheck = smoothstep(0.0f, 1.0f, SSAO_RADIUS / abs(fragPos.z - sampleDepth));
        occlusion += (sampleDepth >= samplePos.z + bias ? 1.0f : 0.0f) * rangeCheck;
    }
    occlusion = 1.0 - (occlusion / float(SSAO_KERNEL_SIZE));

    outFragColor = occlusion;
}
