#version 450
// 自阴影贴图几何阶段：invocations = 4，一次绘制把同一批三角形分别投到
// 4 个级联的深度层（gl_Layer = gl_InvocationID），与 examples/csm 同一做法。
// invocations 常量必须与 MmdShadow.h 的 kCascadeCount 一致。
layout(triangles, invocations = 4) in;
layout(triangle_strip, max_vertices = 3) out;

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

layout(location = 0) in vec3 outWorldPos[];
layout(location = 0) out vec3 geomWorldPos;

void main()
{
    const int layer = gl_InvocationID;
    for (int i = 0; i < 3; ++i)
    {
        gl_Position = scene.lightWVP[layer] * vec4(outWorldPos[i], 1.0);
        gl_Layer = layer;
        geomWorldPos = outWorldPos[i];
        EmitVertex();
    }
    EndPrimitive();
}
