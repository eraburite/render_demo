#version 450
// MMD 主渲染顶点阶段（移植自 saba mmd.vert）。
//
// saba 在视图空间做光照：vs_Pos = (view * model * pos).xyz，
// vs_Nor = mat3(view * model) * normal（不做逆转置，与 saba 一致）。
// 4 个级联的光空间坐标也在这里算好，片元阶段按视图深度 -vs_Pos.z 选层。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNor;
layout(location = 2) in vec2 inUV;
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
    vec4 splitPositions; // x..w = splits[0..3]
    vec4 splitFar;       // x = splits[4]
    vec4 groundShadowColor;
    vec4 screenSize;     // xy = 帧缓冲尺寸，zw = 1/尺寸
    vec4 shadowParams;   // x = 自阴影开关，y = 深度偏移（Vulkan [0,1] 单位）
    vec4 bgColorTop;
    vec4 bgColorBottom;
    vec4 skinParams; // x = 1 时启用 GPU 蒙皮（调用方提供关节矩阵）
} scene;

// 关节矩阵 SSBO（skins[0].joints 顺序 = world(node) * inverseBind），由
// AnimationPlayer 每帧经 MmdRenderer::UpdateFrame 传入；数组无 64 骨上限。
layout(std430, set = 1, binding = 2) readonly buffer JointBlock
{
    mat4 joints[];
} skin;

layout(location = 0) out vec3 vs_Pos;
layout(location = 1) out vec3 vs_Nor;
layout(location = 2) out vec2 vs_UV;
layout(location = 3) out vec4 vs_ShadowMapCoord[4];

void main()
{
    // GPU 线性混合蒙皮：与 saba PMXModel::Update 的 Weight1/2/4 同口径
    // （m = Σ w_i * joint_i，位置 m*p，法线 normalize(mat3(m)*n)）。
    // skinParams.x = 0 时完全走原始顶点，静态模型画面与未加蒙皮前逐字节一致。
    vec3 skinnedPos = inPos;
    vec3 skinnedNor = inNor;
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
            skinnedNor = normalize(mat3(blend) * inNor);
        }
    }

    const vec4 world = scene.model * vec4(skinnedPos, 1.0);
    const vec4 viewPos = scene.view * world;
    gl_Position = scene.proj * viewPos;
    vs_Pos = viewPos.xyz;
    vs_Nor = mat3(scene.view * scene.model) * skinnedNor;
    vs_UV = inUV;
    for (int i = 0; i < 4; ++i)
    {
        vs_ShadowMapCoord[i] = scene.lightWVP[i] * world;
    }
}
