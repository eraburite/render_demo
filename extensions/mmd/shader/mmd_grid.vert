#version 450
// 地面网格顶点阶段：线与顶点色直接来自 CPU 生成的顶点表（saba Grid 同款）。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inColor;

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
    vec4 skinParams; // x = 1 时启用 GPU 蒙皮（调用方提供关节矩阵）
} scene;

layout(location = 0) out vec3 vs_Color;

void main()
{
    gl_Position = scene.proj * scene.view * vec4(inPos, 1.0);
    vs_Color = inColor;
}
