#include "PmxModelLoader.h"

#include "ModelBinaryReader.h"
#include "ModelBuilder.h"
#include "ModelFormatsCommon.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

struct PmxVertex {
    glm::vec3 position{};
    glm::vec3 normal{};
    glm::vec2 uv{};
    glm::uvec4 boneIndices{0u};
    glm::vec4 boneWeights{0.0f};
};

struct PmxMaterial {
    std::string name;
    glm::vec4 diffuse{};
    glm::vec3 specular{};
    float shininess = 0.0f;
    glm::vec3 ambient{};
    uint8_t drawMode = 0;
    int32_t textureIndex = -1;
    int32_t sphereTextureIndex = -1;
    uint8_t sphereMode = 0;
    uint8_t toonMode = 0;
    int32_t toonTextureIndex = -1;
    int32_t faceVertexCount = 0;
    glm::vec4 edgeColor{};
    float edgeSize = 0.0f;
};

// PMX drawMode 位（与 saba PMXDrawModeFlags 一致）。
enum : uint8_t {
    kDrawBothFace = 0x01,
    kDrawGroundShadow = 0x02,
    kDrawCastSelfShadow = 0x04,
    kDrawReceiveSelfShadow = 0x08,
    kDrawEdge = 0x10,
};

struct PmxBone {
    std::string name;
    glm::vec3 position{};
    int32_t parent = -1;
    uint16_t flags = 0;
};

enum : uint16_t {
    kBoneTargetShowMode = 0x0001,
    kBoneIK = 0x0020,
    kBoneAppendRotate = 0x0100,
    kBoneAppendTranslate = 0x0200,
    kBoneFixedAxis = 0x0400,
    kBoneLocalAxis = 0x0800,
    kBoneExternalParent = 0x2000,
};

// PMX 2.1 QDEF is identical in layout to BDEF4 but is kept distinct so the
// log can report which deformation types a real file actually used.
struct WeightStats {
    uint32_t bdef1 = 0, bdef2 = 0, bdef4 = 0, sdef = 0, qdef = 0;
};

WeightStats readVertexWeights(modelio::BinaryReader &r, uint8_t indexSize, PmxVertex &vertex)
{
    WeightStats stats;
    const uint8_t type = r.u8();
    auto readIndex = [&](uint8_t size) { return r.signedIndex(size); };
    switch (type) {
    case 0: { // BDEF1
        const int32_t b0 = readIndex(indexSize);
        vertex.boneIndices = glm::uvec4(static_cast<uint32_t>(std::max(b0, 0)), 0u, 0u, 0u);
        vertex.boneWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        stats.bdef1 = 1;
        break;
    }
    case 1: { // BDEF2
        const int32_t b0 = readIndex(indexSize);
        const int32_t b1 = readIndex(indexSize);
        const float w0 = r.f32();
        vertex.boneIndices = glm::uvec4(static_cast<uint32_t>(std::max(b0, 0)),
                                        static_cast<uint32_t>(std::max(b1, 0)), 0u, 0u);
        vertex.boneWeights = glm::vec4(w0, 1.0f - w0, 0.0f, 0.0f);
        stats.bdef2 = 1;
        break;
    }
    case 2: { // BDEF4
        std::array<uint32_t, 4> indices{};
        glm::vec4 weights{};
        for (int i = 0; i < 4; ++i) indices[i] = static_cast<uint32_t>(std::max(readIndex(indexSize), 0));
        for (int i = 0; i < 4; ++i) weights[i] = r.f32();
        vertex.boneIndices = glm::uvec4(indices[0], indices[1], indices[2], indices[3]);
        vertex.boneWeights = weights;
        stats.bdef4 = 1;
        break;
    }
    case 3: { // SDEF: use the BDEF2 part, skip C/R0/R1
        const int32_t b0 = readIndex(indexSize);
        const int32_t b1 = readIndex(indexSize);
        const float w0 = r.f32();
        r.vec3(); r.vec3(); r.vec3();
        vertex.boneIndices = glm::uvec4(static_cast<uint32_t>(std::max(b0, 0)),
                                        static_cast<uint32_t>(std::max(b1, 0)), 0u, 0u);
        vertex.boneWeights = glm::vec4(w0, 1.0f - w0, 0.0f, 0.0f);
        stats.sdef = 1;
        break;
    }
    case 4: { // QDEF (PMX 2.1)
        std::array<uint32_t, 4> indices{};
        glm::vec4 weights{};
        for (int i = 0; i < 4; ++i) indices[i] = static_cast<uint32_t>(std::max(readIndex(indexSize), 0));
        for (int i = 0; i < 4; ++i) weights[i] = r.f32();
        vertex.boneIndices = glm::uvec4(indices[0], indices[1], indices[2], indices[3]);
        vertex.boneWeights = weights;
        stats.qdef = 1;
        break;
    }
    default:
        throw std::runtime_error("PMX: unknown vertex weight type " + std::to_string(type));
    }
    return stats;
}

} // namespace

int PmxModelLoader::probe(const uint8_t *data, size_t size) const
{
    return modelio::startsWith(data, size, "PMX ") ? 100 : 0;
}

PostProcessPlan PmxModelLoader::defaultPlan(const std::string &) const
{
    PostProcessPlan plan;
    plan.deduplicate = true;      // no-op for skinned models (see model_post)
    plan.flipTexCoordV = false;   // MMD UVs are already top-left, like Vulkan
    plan.generateNormals = true;  // no-op: PMX vertices carry normals
    plan.generateTangents = true;
    return plan;
}

void PmxModelLoader::postProcess(Model &model, const ModelLoadOptions &) const
{
    modelformats::finalizeMaterials(model);
}

Model PmxModelLoader::load(const std::string &path, const ModelLoadOptions &options) const
{
    const std::vector<uint8_t> bytes = modelio::readBinaryFile(path);
    modelio::BinaryReader r(bytes.data(), bytes.size());

    // --- header -------------------------------------------------------------
    r.require(4);
    if (std::memcmp(r.data(), "PMX ", 4) != 0) throw std::runtime_error("PMX: bad magic in '" + path + "'");
    r.skip(4);
    const float version = r.f32();
    if (version < 2.0f || version > 2.1f + 0.001f) {
        throw std::runtime_error("PMX: unsupported version " + std::to_string(version));
    }
    const uint8_t dataSize = r.u8();
    if (dataSize < 8) throw std::runtime_error("PMX: header data size < 8");
    const uint8_t encode = r.u8();
    const uint8_t addUVNum = r.u8();
    const uint8_t vertexIndexSize = r.u8();
    const uint8_t textureIndexSize = r.u8();
    /*materialIndexSize*/ r.u8();
    const uint8_t boneIndexSize = r.u8();
    /*morphIndexSize*/ r.u8();
    /*rigidBodyIndexSize*/ r.u8();
    if (dataSize > 8) r.skip(dataSize - 8); // forward-compatible header extension
    const bool utf16 = (encode == 0);
    auto string = [&]() { return r.lengthString(utf16); };

    // --- info ---------------------------------------------------------------
    const std::string modelName = string();
    string(); string(); string(); // English name / comments, unused

    // --- vertices -----------------------------------------------------------
    const int32_t vertexCount = r.i32();
    if (vertexCount < 0 || vertexCount > 10000000) throw std::runtime_error("PMX: implausible vertex count");
    std::vector<PmxVertex> vertices(static_cast<size_t>(vertexCount));
    WeightStats stats;
    for (PmxVertex &vertex : vertices) {
        vertex.position = r.vec3();
        vertex.normal = r.vec3();
        vertex.uv = r.vec2();
        for (uint8_t i = 0; i < addUVNum; ++i) r.vec4();
        const WeightStats one = readVertexWeights(r, boneIndexSize, vertex);
        stats.bdef1 += one.bdef1; stats.bdef2 += one.bdef2; stats.bdef4 += one.bdef4;
        stats.sdef += one.sdef; stats.qdef += one.qdef;
        r.f32(); // edge magnification
    }

    // --- faces --------------------------------------------------------------
    const int32_t faceVertexCount = r.i32();
    if (faceVertexCount < 0 || faceVertexCount % 3 != 0) throw std::runtime_error("PMX: bad face vertex count");
    std::vector<uint32_t> faces(static_cast<size_t>(faceVertexCount));
    for (uint32_t &index : faces) index = r.unsignedIndex(vertexIndexSize);

    // --- textures -----------------------------------------------------------
    const int32_t textureCount = r.i32();
    std::vector<std::string> textureNames;
    textureNames.reserve(static_cast<size_t>(std::max(textureCount, 0)));
    for (int32_t i = 0; i < textureCount; ++i) textureNames.push_back(string());

    // --- materials ----------------------------------------------------------
    const int32_t materialCount = r.i32();
    std::vector<PmxMaterial> materials(static_cast<size_t>(std::max(materialCount, 0)));
    for (PmxMaterial &material : materials) {
        material.name = string();
        string(); // English name
        material.diffuse = r.vec4();
        material.specular = r.vec3();
        material.shininess = r.f32();
        material.ambient = r.vec3();
        material.drawMode = r.u8();
        material.edgeColor = r.vec4(); // edge colour
        material.edgeSize = r.f32();  // edge size
        material.textureIndex = r.signedIndex(textureIndexSize);
        material.sphereTextureIndex = r.signedIndex(textureIndexSize);
        material.sphereMode = r.u8();
        material.toonMode = r.u8();
        if (material.toonMode == 0) material.toonTextureIndex = r.signedIndex(textureIndexSize);
        else material.toonTextureIndex = r.u8();
        string(); // memo
        material.faceVertexCount = r.i32();
    }

    // --- bones --------------------------------------------------------------
    const int32_t boneCount = r.i32();
    std::vector<PmxBone> bones(static_cast<size_t>(std::max(boneCount, 0)));
    for (PmxBone &bone : bones) {
        bone.name = string();
        string(); // English name
        bone.position = r.vec3();
        bone.parent = r.signedIndex(boneIndexSize);
        r.i32();  // deform depth
        bone.flags = r.u16();
        if ((bone.flags & kBoneTargetShowMode) == 0) r.vec3();
        else r.signedIndex(boneIndexSize);
        if (bone.flags & (kBoneAppendRotate | kBoneAppendTranslate)) {
            r.signedIndex(boneIndexSize);
            r.f32();
        }
        if (bone.flags & kBoneFixedAxis) r.vec3();
        if (bone.flags & kBoneLocalAxis) { r.vec3(); r.vec3(); }
        if (bone.flags & kBoneExternalParent) r.i32();
        if (bone.flags & kBoneIK) {
            r.signedIndex(boneIndexSize);
            r.i32();  // iteration count
            r.f32();  // limit angle
            const int32_t linkCount = r.i32();
            for (int32_t i = 0; i < linkCount; ++i) {
                r.signedIndex(boneIndexSize);
                const uint8_t enableLimit = r.u8();
                if (enableLimit != 0) { r.vec3(); r.vec3(); }
            }
        }
    }
    // Morph / display / rigid body / joint sections follow; geometry, materials
    // and the bone tree are complete, so the parser intentionally stops here.

    // --- build Model --------------------------------------------------------
    // saba 的 PMXModel 把 MMD 左手系转成右手系：位置/法线 Z 取反、三角形绕序
    // 反转。UV 保持文件原值——Vulkan 采样原点与 MMD 一样在左上，不需要再翻 V。
    // 不做这步时从 +Z 相机看模型是背面（原先 model_loading 的 yaw 0 现象），
    // 绕序也必须同步反转，否则背面剔除和描边的正面剔除全部反过来。
    ModelBuilder builder;
    const size_t meshIndex = builder.addMesh(modelName.empty() ? "PMXMesh" : modelName);
    for (const PmxVertex &vertex : vertices) {
        MeshVertex out;
        out.position = glm::vec3(vertex.position.x, vertex.position.y, -vertex.position.z);
        out.normal = glm::vec3(vertex.normal.x, vertex.normal.y, -vertex.normal.z);
        out.texCoord = vertex.uv;
        builder.addVertex(out);
    }

    const std::string baseDir = modelformats::baseDirectoryFor(path, options);
    std::map<std::string, int> textureCache;
    const auto textureNameAt = [&textureNames](int32_t index) -> const std::string * {
        if (index < 0 || index >= static_cast<int32_t>(textureNames.size())) return nullptr;
        return &textureNames[static_cast<size_t>(index)];
    };
    const auto toonFileName = [](int32_t index) {
        const int32_t number = index + 1;
        std::string name = "toon";
        if (number < 10) name += '0';
        name += std::to_string(number) + ".bmp";
        return name;
    };
    // 每个三角面按反向绕序写入索引（见上方右手系转换）。
    const auto addReversedTriangles = [&builder, &faces](uint32_t begin, uint32_t count) {
        for (uint32_t k = 0; k + 2 < count; k += 3) {
            builder.addIndex(faces[begin + k + 2]);
            builder.addIndex(faces[begin + k + 1]);
            builder.addIndex(faces[begin + k]);
        }
    };

    uint32_t cursor = 0;
    for (size_t i = 0; i < materials.size(); ++i) {
        const PmxMaterial &source = materials[i];
        const bool bothFace = (source.drawMode & kDrawBothFace) != 0;
        Material material = modelformats::makePhongMaterial(
            source.name.empty() ? "material" + std::to_string(i) : source.name,
            source.diffuse, source.specular, source.shininess, bothFace);
        const int materialIndex = builder.addMaterial(material);
        Material &dstMaterial = builder.model().materials[static_cast<size_t>(materialIndex)];

        MmdMaterial &mmd = dstMaterial.mmd;
        mmd.present = true;
        mmd.ambient = source.ambient;
        mmd.specular = source.specular;
        mmd.specularPower = source.shininess;
        mmd.bothFace = bothFace;
        mmd.edgeEnabled = (source.drawMode & kDrawEdge) != 0;
        mmd.edgeColor = source.edgeColor;
        mmd.edgeSize = source.edgeSize;
        mmd.groundShadow = (source.drawMode & kDrawGroundShadow) != 0;
        mmd.shadowCaster = (source.drawMode & kDrawCastSelfShadow) != 0;
        mmd.shadowReceiver = (source.drawMode & kDrawReceiveSelfShadow) != 0;

        if (const std::string *name = textureNameAt(source.textureIndex)) {
            mmd.textureName = *name; // 即使贴图文件缺失/解码失败也保留原始引用
            const int textureIndex = modelformats::loadSideCarTexture(builder.model(), baseDir, *name, &textureCache);
            if (textureIndex >= 0) dstMaterial.baseColorTexture = textureIndex;
        }
        // sphere 贴图：模式 1 = 乘算、2 = 加算，3（SubTexture）saba 也未实现。
        if (source.sphereMode == 1 || source.sphereMode == 2) {
            if (const std::string *name = textureNameAt(source.sphereTextureIndex)) {
                const int sphereIndex = modelformats::loadSideCarTexture(builder.model(), baseDir, *name, &textureCache);
                if (sphereIndex >= 0) {
                    mmd.sphereTexture = sphereIndex;
                    mmd.sphereMode = source.sphereMode;
                }
            }
        }
        // toon 贴图（PMX 规范与 saba PMXToonMode 一致）：
        //   toonMode == 0 (Separate)：toonTextureIndex 是本文件纹理表的下标，
        //                              对应独立 toon 文件；
        //   toonMode == 1 (Common)  ：toonTextureIndex 是 0..9 的公共序号，
        //                              对应 mmdDataDir 下的 toon{index+1}.bmp。
        if (source.toonMode == 0) {
            if (const std::string *name = textureNameAt(source.toonTextureIndex)) {
                const int toonIndex = modelformats::loadSideCarTexture(builder.model(), baseDir, *name, &textureCache);
                if (toonIndex >= 0) {
                    mmd.toonTexture = toonIndex;
                    mmd.toonMode = 1;
                }
            }
        } else if (source.toonMode == 1) {
            if (!options.mmdDataDir.empty() && source.toonTextureIndex >= 0) {
                const int toonIndex = modelformats::loadSideCarTexture(
                    builder.model(), options.mmdDataDir, toonFileName(source.toonTextureIndex), &textureCache);
                if (toonIndex >= 0) {
                    mmd.toonTexture = toonIndex;
                    mmd.toonMode = 1;
                }
            }
        }

        const uint32_t attributes = VertexAttribute::ePosition | VertexAttribute::eNormal |
                                    VertexAttribute::eTexCoord;
        builder.addPrimitive(meshIndex, materialIndex, attributes);
        uint32_t count = source.faceVertexCount > 0 ? static_cast<uint32_t>(source.faceVertexCount) : 0;
        if (i + 1 == materials.size()) count = static_cast<uint32_t>(faces.size()) - cursor; // 最后一个材质吸收剩余面
        count = std::min<uint32_t>(count, static_cast<uint32_t>(faces.size()) - cursor);
        addReversedTriangles(cursor, count);
        cursor += count;
    }
    if (materials.empty() && !faces.empty()) {
        builder.addPrimitive(meshIndex, -1, VertexAttribute::ePosition | VertexAttribute::eNormal |
                                                VertexAttribute::eTexCoord);
        addReversedTriangles(0, static_cast<uint32_t>(faces.size()));
    }

    // One node for the mesh, then one node per bone with the file's parent
    // links.  inverseBind = inverse(translate(bone position)) is exact for a
    // bind pose with no rotation, which is all PMX stores.
    const int meshNode = builder.addNode("mesh", glm::mat4(1.0f), static_cast<int>(meshIndex));
    std::vector<int> boneNodes(bones.size(), -1);
    std::vector<Joint> joints;
    for (size_t i = 0; i < bones.size(); ++i) {
        const bool hasParent = bones[i].parent >= 0 && static_cast<size_t>(bones[i].parent) < bones.size();
        const int parent = hasParent ? boneNodes[static_cast<size_t>(bones[i].parent)] : -1;
        // 骨骼位置与顶点同口径做 Z 取反，保证与蒙皮/动画数据同一坐标系。
        const glm::vec3 bonePos(bones[i].position.x, bones[i].position.y, -bones[i].position.z);
        // 节点局部平移 = 自身骨骼位置 - 父骨骼位置（与 saba PMXModel 的
        // bone.m_position - parentBone.m_position 一致）。inverseBind 用绝对
        // 位置，因此绑定姿态下 world(node) * inverseBind 严格为单位阵。
        glm::vec3 localPos = bonePos;
        if (hasParent) {
            const PmxBone &parentBone = bones[static_cast<size_t>(bones[i].parent)];
            localPos -= glm::vec3(parentBone.position.x, parentBone.position.y, -parentBone.position.z);
        }
        const glm::mat4 transform = glm::translate(glm::mat4(1.0f), localPos);
        boneNodes[i] = builder.addNode(bones[i].name, transform, -1, parent);
        Joint joint;
        joint.name = bones[i].name;
        joint.nodeIndex = boneNodes[i];
        joint.inverseBindMatrix = glm::translate(glm::mat4(1.0f), -bonePos);
        joints.push_back(std::move(joint));
    }
    if (!joints.empty()) {
        builder.setJoints(joints);
        for (const PmxVertex &vertex : vertices) builder.addBoneData(vertex.boneIndices, vertex.boneWeights);
    }
    (void)meshNode;
    (void)stats;

    return builder.build();
}
