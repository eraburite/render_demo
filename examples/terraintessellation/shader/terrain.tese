#version 450

// 动态地形细分：求值阶段。插值 patch 四个角点的属性，按细分后的 UV 采样
// 高度图并把顶点沿 -Y 位移 32 个世界单位。与参考一致，保留控制点法线的
// 插值结果（不重建梯度法线），由片元阶段归一化后再参与光照。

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

layout(set = 0, binding = 0) uniform sampler2D displacementMap;

layout(quads, equal_spacing, cw) in;

layout(location = 0) in vec3 inNormal[];
layout(location = 1) in vec2 inUV[];

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec2 outUV;
layout(location = 2) out vec3 outViewVec;
layout(location = 3) out vec3 outLightVec;
layout(location = 4) out vec3 outEyePos;
layout(location = 5) out vec3 outWorldPos;

void main()
{
    // 控制点按 patch 周长顺序排列：
    // 0 = (u0, v0)，1 = (u0, v1)，2 = (u1, v1)，3 = (u1, v0)。
    vec2 uv1 = mix(inUV[0], inUV[1], gl_TessCoord.x);
    vec2 uv2 = mix(inUV[3], inUV[2], gl_TessCoord.x);
    outUV = mix(uv1, uv2, gl_TessCoord.y);

    vec3 n1 = mix(inNormal[0], inNormal[1], gl_TessCoord.x);
    vec3 n2 = mix(inNormal[3], inNormal[2], gl_TessCoord.x);
    outNormal = mix(n1, n2, gl_TessCoord.y);

    vec4 pos1 = mix(gl_in[0].gl_Position, gl_in[1].gl_Position, gl_TessCoord.x);
    vec4 pos2 = mix(gl_in[3].gl_Position, gl_in[2].gl_Position, gl_TessCoord.x);
    vec4 pos = mix(pos1, pos2, gl_TessCoord.y);

    // 显式指定 0.0 级 LOD：细分着色器中的隐式 LOD 取决于细分域导数，
    // 会随细分级别变化，导致表面高度在拖动因子时跳动。
    pos.y -= textureLod(displacementMap, outUV, 0.0).r * ubo.displacementFactor;

    gl_Position = ubo.projection * ubo.modelview * pos;

    outViewVec = -pos.xyz;
    outLightVec = normalize(ubo.lightPos.xyz + outViewVec);
    outWorldPos = pos.xyz;
    outEyePos = vec3(ubo.modelview * pos);
}
