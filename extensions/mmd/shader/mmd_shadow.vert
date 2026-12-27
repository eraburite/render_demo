#version 450
// 自阴影贴图顶点阶段：只输出世界坐标，4 个级联在几何阶段一次写 4 层。
layout(location = 0) in vec3 inPos;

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

layout(location = 0) out vec3 outWorldPos;

void main()
{
    outWorldPos = (scene.model * vec4(inPos, 1.0)).xyz;
}
