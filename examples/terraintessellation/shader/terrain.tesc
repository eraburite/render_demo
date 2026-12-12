#version 450

// 动态地形细分：控制阶段（参考 Vulkan-Samples terraintessellation/terrain.tesc）。
//
// 每个 patch 边执行一次 invocation，按边在屏幕空间的投影长度选择细分级别：
// 近处 patch 细分得细，远处 patch 退化为少量三角形。invocation 0 还会对
// 6 个视锥平面做球测试，被剔除的 patch 把全部细分级别置 0，细分器就不会
// 产生任何输出几何。

layout(set = 1, binding = 0) uniform UBO
{
    mat4 projection;
    mat4 modelview;
    vec4 lightPos;
    vec4 frustumPlanes[6];
    float displacementFactor;
    float tessellationFactor;
    vec2 viewportDim;
    float tessellatedEdgeSize;
} ubo;

layout(set = 0, binding = 0) uniform sampler2D samplerHeight;

layout(vertices = 4) out;

layout(location = 0) in vec3 inNormal[];
layout(location = 1) in vec2 inUV[];

layout(location = 0) out vec3 outNormal[4];
layout(location = 1) out vec2 outUV[4];

// 按一条 patch 边的屏幕空间长度计算细分因子。
float screenSpaceTessFactor(vec4 p0, vec4 p1)
{
    vec4 midPoint = 0.5 * (p0 + p1);
    // 以两个控制点间距的一半作为包围球半径。
    float radius = distance(p0, p1) / 2.0;

    // 变换到视图空间。
    vec4 v0 = ubo.modelview * midPoint;

    // 投影到裁剪空间。
    vec4 clip0 = ubo.projection * (v0 - vec4(radius, vec3(0.0)));
    vec4 clip1 = ubo.projection * (v0 + vec4(radius, vec3(0.0)));

    // 归一化设备坐标。
    clip0 /= clip0.w;
    clip1 /= clip1.w;

    // 换算到视口坐标。
    clip0.xy *= ubo.viewportDim;
    clip1.xy *= ubo.viewportDim;

    return clamp(distance(clip0, clip1) / ubo.tessellatedEdgeSize * ubo.tessellationFactor, 1.0, 64.0);
}

// 对 6 个视锥平面做球测试。半径固定，覆盖 2 单位宽的 patch 边以及可能的
// 高度位移；球心取角点沿高度图下沉后的位置，避免山脊上的 patch 被其平坦
// 控制点误剔除。
bool frustumCheck()
{
    const float radius = 8.0;
    vec4 pos = gl_in[gl_InvocationID].gl_Position;
    pos.y -= textureLod(samplerHeight, inUV[0], 0.0).r * ubo.displacementFactor;

    for (int i = 0; i < 6; i++)
    {
        if (dot(pos, ubo.frustumPlanes[i]) + radius < 0.0)
        {
            return false;
        }
    }
    return true;
}

void main()
{
    if (gl_InvocationID == 0)
    {
        if (!frustumCheck())
        {
            gl_TessLevelInner[0] = 0.0;
            gl_TessLevelInner[1] = 0.0;
            gl_TessLevelOuter[0] = 0.0;
            gl_TessLevelOuter[1] = 0.0;
            gl_TessLevelOuter[2] = 0.0;
            gl_TessLevelOuter[3] = 0.0;
        }
        else if (ubo.tessellationFactor > 0.0)
        {
            gl_TessLevelOuter[0] = screenSpaceTessFactor(gl_in[3].gl_Position, gl_in[0].gl_Position);
            gl_TessLevelOuter[1] = screenSpaceTessFactor(gl_in[0].gl_Position, gl_in[1].gl_Position);
            gl_TessLevelOuter[2] = screenSpaceTessFactor(gl_in[1].gl_Position, gl_in[2].gl_Position);
            gl_TessLevelOuter[3] = screenSpaceTessFactor(gl_in[2].gl_Position, gl_in[3].gl_Position);
            gl_TessLevelInner[0] = mix(gl_TessLevelOuter[0], gl_TessLevelOuter[3], 0.5);
            gl_TessLevelInner[1] = mix(gl_TessLevelOuter[2], gl_TessLevelOuter[1], 0.5);
        }
        else
        {
            // UI 的 Tessellation 复选框把因子置 0；所有级别取 1.0 即是对
            // 控制四边形的直通。
            gl_TessLevelInner[0] = 1.0;
            gl_TessLevelInner[1] = 1.0;
            gl_TessLevelOuter[0] = 1.0;
            gl_TessLevelOuter[1] = 1.0;
            gl_TessLevelOuter[2] = 1.0;
            gl_TessLevelOuter[3] = 1.0;
        }
    }

    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    outNormal[gl_InvocationID] = inNormal[gl_InvocationID];
    outUV[gl_InvocationID] = inUV[gl_InvocationID];
}
