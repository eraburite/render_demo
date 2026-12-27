#version 450
// MMD 主渲染顶点阶段（移植自 saba mmd.vert）。
//
// saba 在视图空间做光照：vs_Pos = (view * model * pos).xyz，
// vs_Nor = mat3(view * model) * normal（不做逆转置，与 saba 一致）。
// 4 个级联的光空间坐标也在这里算好，片元阶段按视图深度 -vs_Pos.z 选层。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNor;
layout(location = 2) in vec2 inUV;

layout(std140, set = 1, binding = 0) uniform SceneBlock
{
    mat4 view;
    mat4 proj;
    mat4 model;
    mat4 lightWVP[4];
    mat4 groundShadowMatrix;
    vec4 lightColor;
    vec4 lightDirView;
    vec4 splitPositions; // x..w = splits[0..3]
    vec4 splitFar;       // x = splits[4]
    vec4 groundShadowColor;
    vec4 screenSize;     // xy = 帧缓冲尺寸，zw = 1/尺寸
    vec4 shadowParams;   // x = 自阴影开关，y = 深度偏移（Vulkan [0,1] 单位）
    vec4 bgColorTop;
    vec4 bgColorBottom;
} scene;

layout(location = 0) out vec3 vs_Pos;
layout(location = 1) out vec3 vs_Nor;
layout(location = 2) out vec2 vs_UV;
layout(location = 3) out vec4 vs_ShadowMapCoord[4];

void main()
{
    const vec4 world = scene.model * vec4(inPos, 1.0);
    const vec4 viewPos = scene.view * world;
    gl_Position = scene.proj * viewPos;
    vs_Pos = viewPos.xyz;
    vs_Nor = mat3(scene.view * scene.model) * inNor;
    vs_UV = inUV;
    for (int i = 0; i < 4; ++i)
    {
        vs_ShadowMapCoord[i] = scene.lightWVP[i] * world;
    }
}
