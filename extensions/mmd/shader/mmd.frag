#version 450
// MMD 主渲染片元阶段：saba mmd.frag 的 Vulkan 移植，外加非 MMD 材质的
// 简单 Lambert 回退，让同一套渲染框架服务所有模型格式。
//
// 色彩空间：saba_viewer 的 GL 默认帧缓冲与贴图都不是 sRGB，所有运算都在
// 文件里的 raw 值上做。model_loading 因此使用 UNORM 交换链 + UNORM 贴图，
// 这里不做任何 gamma 转换，输出字节与 saba_viewer 同口径。
//
// 贴图 V 方向：saba 加载时 stb 翻转了行序，GL 的 v=0 是图像底部；Vulkan
// 采样原点在左上（v=0 是图像顶部，与 PMX 原始 UV 的顶左原点一致），所以
// saba 里按 ln / 法线算出的 V 坐标在这里取 1 - v。
layout(location = 0) in vec3 vs_Pos;
layout(location = 1) in vec3 vs_Nor;
layout(location = 2) in vec2 vs_UV;
layout(location = 3) in vec4 vs_ShadowMapCoord[4];

layout(set = 0, binding = 0) uniform sampler2D u_Tex;
layout(set = 0, binding = 1) uniform sampler2D u_SphereTex;
layout(set = 0, binding = 2) uniform sampler2D u_ToonTex;

layout(std140, set = 0, binding = 3) uniform MaterialBlock
{
    vec4 diffuse;    // rgb + 材质 alpha
    vec4 ambient;    // xyz = ambient，w = specularPower
    vec4 specular;   // xyz
    vec4 edgeColor;  // rgba（描边 pass 使用）
    vec4 edgeParams; // x = edgeSize（描边 pass 使用）
    vec4 modes;      // x = texMode(0/2)，y = toonMode，z = sphereMode(0/1/2)，w = 1 走 MMD toon 路径
    vec4 flags;      // x = shadowReceiver（仅 MMD 材质），其余保留
} mat;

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

layout(set = 1, binding = 1) uniform sampler2DArrayShadow u_ShadowMap;

layout(location = 0) out vec4 out_Color;

// 单个级联的深度比较采样。
// saba 的光空间投影是反向深度（近光 = 1），阴影贴图用 GL_LESS 深度测试
// 后存下的是“最远”的表面，再以 GL_LESS 比较 + bias 得到 visibility，
// 片元里做 ln *= (1 - visibility)。这里用同样的反向深度投影与 eLess 比较，
// 语义与 saba 逐项一致。
float shadowLookup(int layer, vec4 clip)
{
    const vec3 ndc = clip.xyz / clip.w;
    const vec2 uv = ndc.xy * 0.5 + 0.5;
    const float depth = ndc.z - scene.shadowParams.y;
    return texture(u_ShadowMap, vec4(uv, float(layer), depth));
}

// 按 saba mmd.frag 的方式选级联；落在所有级联范围外时 visibility 保持 1
// （与 saba 的初值一致）。
float lookupSelfShadow()
{
    const float z = -vs_Pos.z;
    if (scene.shadowParams.x < 0.5 || mat.flags.x < 0.5)
    {
        return 0.0;
    }
    if (scene.splitPositions.x <= z && z < scene.splitPositions.y)
    {
        return shadowLookup(0, vs_ShadowMapCoord[0]);
    }
    if (scene.splitPositions.y <= z && z < scene.splitPositions.z)
    {
        return shadowLookup(1, vs_ShadowMapCoord[1]);
    }
    if (scene.splitPositions.z <= z && z < scene.splitPositions.w)
    {
        return shadowLookup(2, vs_ShadowMapCoord[2]);
    }
    if (scene.splitPositions.w <= z && z < scene.splitFar.x)
    {
        return shadowLookup(3, vs_ShadowMapCoord[3]);
    }
    return 1.0;
}

vec3 shadeMmd(vec3 nor, vec3 lightDir, vec3 eyeDir, float ln, inout float alpha)
{
    vec3 color = mat.diffuse.rgb * scene.lightColor.rgb;
    color += mat.ambient.xyz;
    color = clamp(color, vec3(0.0), vec3(1.0));

    if (scene.shadowParams.x > 0.5 && mat.flags.x > 0.5)
    {
        const float visibility = lookupSelfShadow();
        ln *= (1.0 - visibility);
    }

    if (mat.modes.x > 0.5)
    {
        const vec4 texColor = texture(u_Tex, vs_UV);
        color *= texColor.rgb;
        alpha *= texColor.a;
    }
    // saba 的 discard 判断在贴图分支之外：没有贴图但材质 alpha 为 0 也会丢弃。
    if (alpha == 0.0)
    {
        discard;
    }

    if (mat.modes.z > 0.5)
    {
        // saba：spUV = (nor.x*0.5+0.5, 1 - (nor.y*0.5+0.5))，按 Vulkan 顶左
        // 纹理约定交换 V 后就是 (nor.x*0.5+0.5, nor.y*0.5+0.5)。
        const vec2 spUV = vec2(nor.x * 0.5 + 0.5, nor.y * 0.5 + 0.5);
        const vec3 spColor = texture(u_SphereTex, spUV).rgb;
        if (mat.modes.z < 1.5)
        {
            color *= spColor;
        }
        else
        {
            color += spColor;
        }
    }

    if (mat.modes.y > 0.5)
    {
        // toon 阶梯贴图按 (0, ln) 采样；V 方向按顶左原点取 1 - ln。
        const vec3 toonColor = texture(u_ToonTex, vec2(0.0, 1.0 - ln)).rgb;
        color *= toonColor;
    }

    if (mat.ambient.w > 0.0)
    {
        const vec3 halfVec = normalize(eyeDir + lightDir);
        const vec3 specularColor = mat.specular.xyz * scene.lightColor.rgb;
        color += pow(max(0.0, dot(halfVec, nor)), mat.ambient.w) * specularColor;
    }
    return color;
}

vec3 shadeGeneric(vec3 nor, vec3 lightDir, inout float alpha)
{
    vec3 albedo = mat.diffuse.rgb;
    if (mat.modes.x > 0.5)
    {
        const vec4 texColor = texture(u_Tex, vs_UV);
        albedo *= texColor.rgb;
        alpha *= texColor.a;
    }
    if (alpha == 0.0)
    {
        discard;
    }
    const float ndl = max(dot(nor, lightDir), 0.0);
    return albedo * (mat.ambient.xyz + ndl * scene.lightColor.rgb);
}

void main()
{
    const vec3 eyeDir = normalize(vs_Pos);
    const vec3 lightDir = normalize(-scene.lightDirView.xyz);
    const vec3 nor = normalize(vs_Nor);
    float ln = dot(nor, lightDir);
    ln = clamp(ln + 0.5, 0.0, 1.0);
    float alpha = mat.diffuse.a;

    vec3 color;
    if (mat.modes.w > 0.5)
    {
        color = shadeMmd(nor, lightDir, eyeDir, ln, alpha);
    }
    else
    {
        color = shadeGeneric(nor, lightDir, alpha);
    }
    out_Color = vec4(color, alpha);
}
