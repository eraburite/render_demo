#version 450
// MMD 描边片元阶段：直接输出材质 edgeColor（saba mmd_edge.frag）。
layout(set = 0, binding = 3) uniform MaterialBlock
{
    vec4 diffuse;
    vec4 ambient;
    vec4 specular;
    vec4 edgeColor;
    vec4 edgeParams;
    vec4 modes;
    vec4 flags;
} mat;

layout(location = 0) out vec4 out_Color;

void main()
{
    out_Color = mat.edgeColor;
}
