#version 450
// MMD 描边外壳顶点阶段（移植自 saba mmd_edge.vert）：沿视图空间法线在屏幕
// 空间把顶点外扩 edgeSize，再正面剔除（cull front）画出轮廓。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNor;

layout(std140, set = 1, binding = 0) uniform SceneBlock
{
    mat4 view;
    mat4 proj;
    mat4 model;
    mat4 lightWVP[4];
    mat4 groundShadowMatrix;
    vec4 lightColor;
    vec4 lightDirView;
    vec4 splitPositions;
    vec4 splitFar;
    vec4 groundShadowColor;
    vec4 screenSize;
    vec4 shadowParams;
    vec4 bgColorTop;
    vec4 bgColorBottom;
} scene;

layout(std140, set = 0, binding = 3) uniform MaterialBlock
{
    vec4 diffuse;
    vec4 ambient;
    vec4 specular;
    vec4 edgeColor;
    vec4 edgeParams; // x = edgeSize
    vec4 modes;
    vec4 flags;
} mat;

void main()
{
    const mat3 viewModel = mat3(scene.view * scene.model);
    const vec3 nor = viewModel * inNor;
    vec4 pos = scene.proj * scene.view * scene.model * vec4(inPos, 1.0);
    const vec2 screenNor = normalize(nor.xy);
    // saba 在 GL 的 NDC（y 向上）里直接加 screenNor.xy；Vulkan 投影翻转了 Y，
    // 所以 y 分量取反才能让轮廓在屏幕上朝法线的外法向扩展。
    const vec2 ndcOffset = vec2(screenNor.x, -screenNor.y) * (2.0 / scene.screenSize.xy) * mat.edgeParams.x;
    pos.xy += ndcOffset * pos.w;
    gl_Position = pos;
}
