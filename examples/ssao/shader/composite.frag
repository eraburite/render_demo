#version 450

// 合成阶段（对应 Vulkan-Samples ssao/composition.frag）。
// 参考的场景光照只有“反照率 × max(0.5, N·L)”，环境光原点在视空间原点；
// SSAO 直接乘到整项上。ssaoOnly 把 AO 图当作最终颜色，ssaoBlur 选择原始
// 或模糊后的 AO。
layout(set = 0, binding = 0) uniform sampler2D samplerposition;
layout(set = 0, binding = 1) uniform sampler2D samplerNormal;
layout(set = 0, binding = 2) uniform sampler2D samplerAlbedo;
layout(set = 0, binding = 3) uniform sampler2D samplerSSAO;
layout(set = 0, binding = 4) uniform sampler2D samplerSSAOBlur;
layout(set = 0, binding = 5) uniform UBO
{
    mat4 _dummy;
    int ssao;
    int ssaoOnly;
    int ssaoBlur;
} uboParams;

layout(location = 0) in vec2 inUV;

layout(location = 0) out vec4 outFragColor;

void main()
{
    vec3 fragPos = texture(samplerposition, inUV).rgb;
    vec3 normal = normalize(texture(samplerNormal, inUV).rgb * 2.0 - 1.0);
    vec4 albedo = texture(samplerAlbedo, inUV);

    float ssao = (uboParams.ssaoBlur == 1) ? texture(samplerSSAOBlur, inUV).r : texture(samplerSSAO, inUV).r;

    vec3 lightPos = vec3(0.0);
    vec3 L = normalize(lightPos - fragPos);
    float NdotL = max(0.5, dot(normal, L));

    if (uboParams.ssaoOnly == 1)
    {
        outFragColor.rgb = ssao.rrr;
    }
    else
    {
        vec3 baseColor = albedo.rgb * NdotL;

        if (uboParams.ssao == 1)
        {
            outFragColor.rgb = ssao.rrr;

            if (uboParams.ssaoOnly != 1)
                outFragColor.rgb *= baseColor;
        }
        else
        {
            outFragColor.rgb = baseColor;
        }
    }
}
