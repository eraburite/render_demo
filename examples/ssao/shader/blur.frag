#version 450

// SSAO 模糊阶段（对应 Vulkan-Samples ssao/blur.frag）。
// 参考的循环是 x,y ∈ [-2,2)，实际为 4x4 盒式滤波并除以 16；没有双边深度
// 权重，只负责抹掉噪声纹理造成的条带。
layout(set = 0, binding = 0) uniform sampler2D samplerSSAO;

layout(location = 0) in vec2 inUV;

layout(location = 0) out float outFragColor;

void main()
{
    const int blurRange = 2;
    int n = 0;
    vec2 texelSize = 1.0 / vec2(textureSize(samplerSSAO, 0));
    float result = 0.0;
    for (int x = -blurRange; x < blurRange; x++)
    {
        for (int y = -blurRange; y < blurRange; y++)
        {
            vec2 offset = vec2(float(x), float(y)) * texelSize;
            result += texture(samplerSSAO, inUV + offset).r;
            n++;
        }
    }
    outFragColor = result / (float(n));
}
