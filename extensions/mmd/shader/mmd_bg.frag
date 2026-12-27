#version 450
// 背景渐变色：复刻 saba bg.frag。
// saba 的 vs_Pos.y 以屏幕底部为 0、顶部为 1，颜色 = mix(u_Color2, u_Color1,
// (vs_Pos.y + 1) * 0.5)，即顶部 = Color1、底部 = mix(Color2, Color1, 0.5)。
// 这里 vs_Screen.y 顶部为 0、底部为 1，系数取 1 - 0.5 * vs_Screen.y 等价。
layout(location = 0) in vec2 vs_Screen;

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

layout(location = 0) out vec4 out_Color;

void main()
{
    const float factor = 1.0 - 0.5 * vs_Screen.y;
    out_Color = vec4(mix(scene.bgColorBottom.rgb, scene.bgColorTop.rgb, factor), 1.0);
}
