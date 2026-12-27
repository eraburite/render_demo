#version 450
// 地面网格片元阶段：输出顶点色（saba grid.frag）。
layout(location = 0) in vec3 vs_Color;

layout(location = 0) out vec4 out_Color;

void main()
{
    out_Color = vec4(vs_Color, 1.0);
}
