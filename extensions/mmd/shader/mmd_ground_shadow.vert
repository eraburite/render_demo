#version 450
// 地面投影影顶点阶段：沿光线把模型投影到 y = 0 平面（saba 的 wsvp 矩阵）。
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

    vec4 clip = scene.proj * scene.view * scene.groundShadowMatrix * scene.model * vec4(skinnedPos, 1.0);
    // saba 用 glPolygonOffset(-1, -1) 把投影影略微拉向相机，使其盖过同样位于
    // y = 0 的网格线。图形管线没有暴露 depth bias，这里在裁剪空间做等价的固定
    // 深度偏移：偏移量沿 w 缩放，透视下远近一致。
    // 偏移必须远小于模型自身高出地面的深度差（鞋底 ~0.5 原始单位），否则
    // 地面影会盖到鞋面上：0.00005 在 raw 尺度（半径 ~12）下约等于 2 个世界
    // 单位，实测把白鞋整片涂黑；1e-6 只略高于 D32 的舍入噪声，足够压过与
    // 网格线的等深比较（GL_LESS 下等深不通过）。
    clip.z -= 0.000001 * clip.w;
    gl_Position = clip;
}
