#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// ---------------------------------------------------------------------------
// Loader-neutral model data.
//
// Every loader (glTF today, OBJ below, FBX/PLY/自建 later) produces exactly
// this structure, and every example consumes exactly this structure.  Neither
// side therefore knows which file format the geometry came from.
//
// The representation is a single interleaved vertex buffer plus one index
// buffer: a primitive is just (firstIndex, indexCount, materialIndex), so a
// whole scene renders with per-primitive draws over one buffer binding.  Each
// loader guarantees the stronger property that a primitive's index window is
// self-contained -- dedup and attribute fix-up never reach across primitives,
// which keeps firstIndex/indexCount meaningful.
// ---------------------------------------------------------------------------

// One vertex of the single interleaved layout every example uploads.
// Missing attributes keep their neutral default; check Primitive::attributes
// to know whether a value was actually present in the file.
struct MeshVertex {
    glm::vec3 position{};
    glm::vec3 normal{};
    glm::vec2 texCoord{};
    glm::vec3 tangent{};
    glm::vec3 color{1.0f, 1.0f, 1.0f};
};

enum class AlphaMode {
    eOpaque,
    eMask,
    eBlend,
};

// MMD（PMX / PMD）材质的显示状态。
//
// Material 上的通用字段（baseColorFactor / shininess / …）给中性渲染器看；
// 这里保存 saba_viewer 的 MMD 着色器额外需要的输入：toon 阶梯贴图、sphere
// 贴图、描边参数与阴影开关。非 MMD 格式 present == false。
// 字段语义与 saba::MMDMaterial 一一对应，便于逐项对拍。
struct MmdMaterial {
    bool present = false;

    glm::vec3 ambient{0.5f, 0.5f, 0.5f};
    glm::vec3 specular{0.0f};
    float specularPower = 1.0f;

    // Diffuse 贴图在模型文件里的原始相对名（如 "tex/面.png"）。即使贴图文件
    // 缺失/解码失败也会保留，供 mmd2obj 这类只导出引用的工具使用。
    std::string textureName;

    // sphere 贴图模式：0 = 无，1 = 乘算（Mul），2 = 加算（Add）。
    uint8_t sphereMode = 0;
    int sphereTexture = -1; // Model::images 下标，-1 表示未使用
    // toon 模式：0 = 无，1 = 使用 toonTexture 作为阶梯贴图。
    uint8_t toonMode = 0;
    int toonTexture = -1; // Model::images 下标（公共 toonXX.bmp 或独立文件）

    bool bothFace = false;
    bool edgeEnabled = false;
    glm::vec4 edgeColor{0.0f, 0.0f, 0.0f, 1.0f};
    float edgeSize = 0.0f;

    bool groundShadow = true;
    bool shadowCaster = true;
    bool shadowReceiver = true;
};

struct Material {
    std::string name;
    glm::vec4 baseColorFactor{1.0f};
    glm::vec3 emissiveFactor{0.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    float alphaCutoff = 0.5f;
    AlphaMode alphaMode = AlphaMode::eOpaque;
    bool doubleSided = false;
    // Indices into Model::images, -1 when the slot is unused.
    int baseColorTexture = -1;
    int normalTexture = -1;
    int metallicRoughnessTexture = -1;
    int occlusionTexture = -1;
    int emissiveTexture = -1;
    // Legacy Phong slot.  glTF has no equivalent (it folds specular into
    // metallic/roughness), but MTL and most assimp formats do, and dropping the
    // map on the floor would lose information the file did carry.  PBR shaders
    // simply ignore it.
    int specularTexture = -1;
    // Phong specular exponent carried by MMD / DirectX X materials.  PBR
    // shaders ignore it; the MMD post-process hook derives a roughness from it.
    float shininess = 0.0f;
    // MMD 专属显示状态（仅 PMX / PMD 加载器填充）。
    MmdMaterial mmd;
};

// Attribute presence bits.  Loaders fill the ones the file really carried;
// the post-process chain uses them to decide what still needs generating.
namespace VertexAttribute {
inline constexpr uint32_t ePosition = 1u << 0;
inline constexpr uint32_t eNormal = 1u << 1;
inline constexpr uint32_t eTangent = 1u << 2;
inline constexpr uint32_t eTexCoord = 1u << 3;
inline constexpr uint32_t eColor = 1u << 4;
} // namespace VertexAttribute

struct Primitive {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    int materialIndex = -1;
    uint32_t attributes = VertexAttribute::ePosition;

    bool has(uint32_t attribute) const { return (attributes & attribute) != 0; }
};

struct Mesh {
    std::string name;
    std::vector<Primitive> primitives;
};

// One node of the file's hierarchy.  `transform` is the local matrix with
// TRS already composed by the loader.
struct ModelNode {
    std::string name;
    glm::mat4 transform{1.0f};
    int meshIndex = -1;
    std::vector<int> children;
};

struct TextureImage {
    std::vector<uint8_t> pixels; // RGBA8
    int width = 0;
    int height = 0;
    uint32_t mipLevels = 1;
    std::string name;
};

// ---------------------------------------------------------------------------
// Skinning
//
// A skinned vertex is positioned by up to kMaxJointInfluences joint matrices
// instead of by its node's world matrix:
//
//     p' = sum_i w_i * (world(joint_i.node) * joint_i.inverseBind) * p
//
// The inverse bind matrix maps a vertex from bind-pose world space into that
// joint's local space, so `world * inverseBind` is the identity at bind pose and
// a pure deformation while animating.  Both halves live here so a loader does
// not have to invent its own representation: assimp fills this from
// aiBone::mOffsetMatrix plus the node hierarchy, glTF would fill it from
// POSITION_0/JOINTS_0/WEIGHTS_0 plus inverseBindMatrices.
// ---------------------------------------------------------------------------
inline constexpr uint32_t kMaxJointInfluences = 4;

struct Joint {
    std::string name;
    // Node this joint's world matrix comes from; -1 if the file named a joint
    // the node tree does not contain (the loader then keeps the bind matrix).
    int nodeIndex = -1;
    glm::mat4 inverseBindMatrix{1.0f};
};

struct Skin {
    std::string name;
    std::vector<Joint> joints; // vertex bone indices index this list
};

// One keyframe track.  Time is in ticks, matching the file; AnimationClip owns
// the tick rate that converts it to seconds.
struct VectorKey {
    float time = 0.0f;
    glm::vec3 value{0.0f};
};

struct QuaternionKey {
    float time = 0.0f;
    glm::quat value{1.0f, 0.0f, 0.0f, 0.0f}; // glm::quat is (w, x, y, z)
};

// The tracks that replace one node's static transform while a clip plays.  A
// channel may carry any subset of the three: files routinely animate rotation
// only, and a missing track means "keep the bind value", not "identity".
struct AnimationChannel {
    int nodeIndex = -1;
    // File-level node/bone name.  Formats such as VMD address bones by name and
    // carry no scene to resolve them against at load time; a caller binds the
    // name to nodeIndex once a Model is available (see
    // bindAnimationChannelsToModel in ModelFormatsCommon.h).
    std::string nodeName;
    std::vector<VectorKey> positions;
    std::vector<QuaternionKey> rotations;
    std::vector<VectorKey> scales;
};

// 动画通道数值的解释方式，决定播放器如何把采样值合成节点局部变换。
// 剪辑自带这一语义，模型不需要知道动画来自哪种格式。
enum class AnimationSemantics {
    // 通道值就是节点的局部 TRS（glTF / assimp 剪辑）。
    eAbsoluteLocal,
    // MMD/VMD 语义：平移是相对绑定局部平移的偏移，旋转与绑定旋转相乘
    // （saba MMDNode::AnimateTranslate / AnimateRotate），缩放不变。
    eMmdOffset,
};

struct AnimationClip {
    std::string name;
    float duration = 0.0f;         // ticks
    float ticksPerSecond = 25.0f;  // 0 in the file means "unspecified"
    std::vector<AnimationChannel> channels;
    AnimationSemantics semantics = AnimationSemantics::eAbsoluteLocal;

    float durationSeconds() const { return ticksPerSecond > 0.0f ? duration / ticksPerSecond : duration; }
};

struct Model {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Mesh> meshes;
    std::vector<ModelNode> nodes;
    std::vector<int> rootNodes;
    std::vector<Material> materials;
    std::vector<TextureImage> images;
    glm::vec3 minBounds{0.0f};
    glm::vec3 maxBounds{0.0f};

    // Skinning, empty for static geometry.  boneIndices/boneWeights are
    // parallel to `vertices`; a joint index is an index into skins[0].joints.
    // Unused influence slots carry index 0 with weight 0, which contributes
    // nothing, so a shader can sum all four unconditionally.
    //
    // One skin per model: assimp's aiMesh::mBones describes a single joint set,
    // and no file in this repo uses more.  Per-primitive skins (glTF's
    // `skin` on a mesh) would need Primitive::skinIndex and a loop here.
    std::vector<Skin> skins;
    std::vector<glm::uvec4> boneIndices;
    std::vector<glm::vec4> boneWeights;

    std::vector<AnimationClip> clips;

    bool valid() const { return !vertices.empty() && !indices.empty(); }

    // True when every vertex carries joint indices and weights.
    bool isSkinned() const
    {
        return !skins.empty() && !skins[0].joints.empty() && boneWeights.size() == vertices.size()
               && boneIndices.size() == vertices.size();
    }

    uint64_t triangleCount() const { return indices.size() / 3; }

    // Number of (node, mesh) pairs that actually draw something.
    uint32_t instanceCount() const;

    // Recomputes min/maxBounds from the current vertex positions.
    void recomputeBounds();
};

// World matrix per node, parallel to model.nodes.  Cycles and duplicate
// parents are handled (each node is visited once); orphans that no root
// reaches keep the identity.
std::vector<glm::mat4> computeNodeWorldMatrices(const Model &model);

// Same traversal, but with caller-supplied local matrices instead of each
// node's static ModelNode::transform.  An animator needs this: sampling a clip
// produces one local matrix per animated node, and the world matrices have to
// be rebuilt from those without touching the model.
std::vector<glm::mat4> computeNodeWorldMatrices(const Model &model, const std::vector<glm::mat4> &localTransforms);

// Bounds of the geometry in the space the renderer draws it in: every
// primitive's vertices are transformed by the world matrix of the node that
// references them.  Model::minBounds/maxBounds only cover mesh space, so they
// are wrong for any file whose nodes carry a scale or translation -- which
// includes most .dae/.fbx exports and is why a bind-pose skinned mesh needs
// this too (its vertices are in mesh space as well).
void computeWorldBounds(const Model &model, glm::vec3 &outMin, glm::vec3 &outMax);

// Visits every drawing (node, mesh, primitive) triple depth-first in scene
// order, so callers do not re-implement hierarchy traversal.  `world` is the
// node's world matrix, `nodeIndex` lets a caller apply per-node visibility.
using MeshInstanceCallback =
    std::function<void(const glm::mat4 &world, int nodeIndex, const Mesh &mesh, const Primitive &primitive)>;
void forEachMeshInstance(const Model &model, const MeshInstanceCallback &fn);
