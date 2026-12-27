#version 450
// 自阴影贴图顶点阶段：只输出世界坐标，4 个级联在几何阶段一次写 4 层。
layout(location = 0) in vec3 inPos;
layout(location = 3) in uvec4 inBoneIds;
layout(location = 4) in vec4 inBoneWeights;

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

layout(std430, set = 1, binding = 2) readonly buffer JointBlock
{
    mat4 joints[];
} skin;

layout(location = 0) out vec3 outWorldPos;

void main()
{
    vec3 skinnedPos = inPos;
    if (scene.skinParams.x > 0.5)
    {
        const float total = inBoneWeights.x + inBoneWeights.y + inBoneWeights.z + inBoneWeights.w;
        if (total > 0.0)
        {
            mat4 blend = mat4(0.0);
            for (int i = 0; i < 4; ++i)
            {
                const float weight = inBoneWeights[i];
                if (weight > 0.0)
                {
                    blend += skin.joints[inBoneIds[i]] * weight;
                }
            }
            skinnedPos = (blend * vec4(inPos, 1.0)).xyz;
        }
    }
    outWorldPos = (scene.model * vec4(skinnedPos, 1.0)).xyz;
}
