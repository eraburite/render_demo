#include "PmdModelLoader.h"

#include "ModelBinaryReader.h"
#include "ModelBuilder.h"
#include "ModelFormatsCommon.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

struct PmdVertex {
    glm::vec3 position{};
    glm::vec3 normal{};
    glm::vec2 uv{};
    uint16_t bone0 = 0;
    uint16_t bone1 = 0;
    float weight0 = 1.0f; // 0..1, bone1 gets 1 - weight0
};

struct PmdMaterial {
    glm::vec3 diffuse{};
    float alpha = 1.0f;
    float shininess = 0.0f;
    glm::vec3 specular{};
    glm::vec3 ambient{};
    uint8_t toonIndex = 255;
    uint8_t edgeFlag = 0;
    uint32_t faceVertexCount = 0;
    std::string textureName; // 原始字段，可能形如 "diffuse.png*sphere.spa"
};

struct PmdBone {
    std::string name;
    int32_t parent = -1;
    glm::vec3 position{};
};

std::string extensionOf(const std::string &name)
{
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? std::string() : name.substr(dot + 1);
}

// PMD 的材质贴图字段用 '*' 分隔漫反射贴图与 sphere 贴图；没有 '*' 时整个
// 字段可以是 .sph/.spa（只有 sphere，没有漫反射贴图）。语义与 saba PMDModel 一致。
void splitPmdTextureField(const std::string &field, std::string &diffuseName, std::string &sphereName,
                          uint8_t &sphereMode)
{
    diffuseName.clear();
    sphereName.clear();
    sphereMode = 0;
    const size_t star = field.find('*');
    if (star == std::string::npos) {
        const std::string ext = extensionOf(field);
        if (ext == "sph") {
            sphereName = field;
            sphereMode = 1;
        } else if (ext == "spa") {
            sphereName = field;
            sphereMode = 2;
        } else {
            diffuseName = field;
        }
        return;
    }
    diffuseName = field.substr(0, star);
    sphereName = field.substr(star + 1);
    const std::string ext = extensionOf(sphereName);
    if (ext == "sph") {
        sphereMode = 1;
    } else if (ext == "spa") {
        sphereMode = 2;
    }
}

} // namespace

int PmdModelLoader::probe(const uint8_t *data, size_t size) const
{
    return modelio::startsWith(data, size, "Pmd") ? 100 : 0;
}

PostProcessPlan PmdModelLoader::defaultPlan(const std::string &) const
{
    PostProcessPlan plan;
    plan.deduplicate = true;
    plan.flipTexCoordV = false; // MMD UVs are top-left, like Vulkan
    plan.generateNormals = true;
    plan.generateTangents = true;
    return plan;
}

void PmdModelLoader::postProcess(Model &model, const ModelLoadOptions &) const
{
    modelformats::finalizeMaterials(model);
}

Model PmdModelLoader::load(const std::string &path, const ModelLoadOptions &options) const
{
    const std::vector<uint8_t> bytes = modelio::readBinaryFile(path);
    modelio::BinaryReader r(bytes.data(), bytes.size());

    r.require(3);
    if (std::memcmp(r.data(), "Pmd", 3) != 0) throw std::runtime_error("PMD: bad magic in '" + path + "'");
    r.skip(3);
    const float version = r.f32();
    if (version != 1.0f) throw std::runtime_error("PMD: unsupported version " + std::to_string(version));
    const std::string modelName = r.fixedString(20);
    r.fixedString(256); // comment

    const uint32_t vertexCount = r.u32();
    if (vertexCount > 10000000) throw std::runtime_error("PMD: implausible vertex count");
    std::vector<PmdVertex> vertices(vertexCount);
    for (PmdVertex &vertex : vertices) {
        vertex.position = r.vec3();
        vertex.normal = r.vec3();
        vertex.uv = r.vec2();
        vertex.bone0 = r.u16();
        vertex.bone1 = r.u16();
        vertex.weight0 = static_cast<float>(r.u8()) / 100.0f;
        r.u8(); // edge flag
    }

    const uint32_t faceVertexCount = r.u32();
    if (faceVertexCount % 3 != 0) throw std::runtime_error("PMD: bad face vertex count");
    std::vector<uint32_t> faces(faceVertexCount);
    for (uint32_t &index : faces) index = r.u16();

    const uint32_t materialCount = r.u32();
    std::vector<PmdMaterial> materials(materialCount);
    for (PmdMaterial &material : materials) {
        material.diffuse = r.vec3();
        material.alpha = r.f32();
        material.shininess = r.f32();
        material.specular = r.vec3();
        material.ambient = r.vec3();
        material.toonIndex = r.u8(); // toon index
        material.edgeFlag = r.u8(); // edge flag
        material.faceVertexCount = r.u32();
        material.textureName = r.fixedString(20);
    }

    const uint16_t boneCount = r.u16();
    std::vector<PmdBone> bones(boneCount);
    for (PmdBone &bone : bones) {
        bone.name = r.fixedString(20);
        const uint16_t parent = r.u16();
        bone.parent = parent == 0xFFFF ? -1 : static_cast<int32_t>(parent);
        r.u16(); // tail bone
        r.u8();  // bone type
        r.u16(); // IK parent
        bone.position = r.vec3();
    }
    // IK / morph / display-list / physics extensions are deliberately not read:
    // geometry, materials and the bone tree are complete at this point.

    ModelBuilder builder;
    const size_t meshIndex = builder.addMesh(modelName.empty() ? "PMDMesh" : modelName);
    for (const PmdVertex &vertex : vertices) {
        MeshVertex out;
        // 与 saba PMDModel 一致：MMD 左手系转右手系，Z 取反（UV 保持原值）。
        out.position = glm::vec3(vertex.position.x, vertex.position.y, -vertex.position.z);
        out.normal = glm::vec3(vertex.normal.x, vertex.normal.y, -vertex.normal.z);
        out.texCoord = vertex.uv;
        builder.addVertex(out);
    }

    const std::string baseDir = modelformats::baseDirectoryFor(path, options);
    std::map<std::string, int> textureCache;
    const auto addReversedTriangles = [&builder, &faces](uint32_t begin, uint32_t count) {
        for (uint32_t k = 0; k + 2 < count; k += 3) {
            builder.addIndex(faces[begin + k + 2]);
            builder.addIndex(faces[begin + k + 1]);
            builder.addIndex(faces[begin + k]);
        }
    };
    const auto toonFileName = [](uint8_t index) {
        const int number = static_cast<int>(index) + 1;
        std::string name = "toon";
        if (number < 10) name += '0';
        name += std::to_string(number) + ".bmp";
        return name;
    };

    uint32_t cursor = 0;
    for (size_t i = 0; i < materials.size(); ++i) {
        const PmdMaterial &source = materials[i];
        Material material = modelformats::makePhongMaterial(
            "material" + std::to_string(i), glm::vec4(source.diffuse, source.alpha),
            source.specular, source.shininess, false);
        const int materialIndex = builder.addMaterial(material);
        Material &dstMaterial = builder.model().materials[static_cast<size_t>(materialIndex)];

        std::string diffuseName;
        std::string sphereName;
        uint8_t sphereMode = 0;
        splitPmdTextureField(source.textureName, diffuseName, sphereName, sphereMode);
        if (!diffuseName.empty()) {
            dstMaterial.mmd.textureName = diffuseName; // 缺失/解码失败也保留原始引用
            const int textureIndex =
                modelformats::loadSideCarTexture(builder.model(), baseDir, diffuseName, &textureCache);
            if (textureIndex >= 0) dstMaterial.baseColorTexture = textureIndex;
        }

        MmdMaterial &mmd = dstMaterial.mmd;
        mmd.present = true;
        mmd.ambient = source.ambient;
        mmd.specular = source.specular;
        mmd.specularPower = source.shininess;
        mmd.bothFace = false; // PMD 没有双面标志（saba 亦然）
        mmd.edgeEnabled = source.edgeFlag != 0;
        mmd.edgeSize = source.edgeFlag != 0 ? 1.0f : 0.0f; // saba：有 edge 标志即固定 1.0
        if (!sphereName.empty() && sphereMode != 0) {
            const int sphereIndex =
                modelformats::loadSideCarTexture(builder.model(), baseDir, sphereName, &textureCache);
            if (sphereIndex >= 0) {
                mmd.sphereTexture = sphereIndex;
                mmd.sphereMode = sphereMode;
            }
        }
        // PMD 的 toon 索引指向 10 张标准 toon 名（toon01.bmp ~ toon10.bmp）；
        // saba 先查模型所在目录，再查公共 MMD 资源目录。
        if (source.toonIndex != 255) {
            const std::string toonName = toonFileName(source.toonIndex);
            int toonIndex = modelformats::loadSideCarTexture(builder.model(), baseDir, toonName, &textureCache);
            if (toonIndex < 0 && !options.mmdDataDir.empty()) {
                toonIndex = modelformats::loadSideCarTexture(builder.model(), options.mmdDataDir, toonName,
                                                             &textureCache);
            }
            if (toonIndex >= 0) {
                mmd.toonTexture = toonIndex;
                mmd.toonMode = 1;
            }
        }

        builder.addPrimitive(meshIndex, materialIndex,
                             VertexAttribute::ePosition | VertexAttribute::eNormal | VertexAttribute::eTexCoord);
        uint32_t count = source.faceVertexCount;
        if (i + 1 == materials.size()) count = static_cast<uint32_t>(faces.size()) - cursor;
        count = std::min<uint32_t>(count, static_cast<uint32_t>(faces.size()) - cursor);
        addReversedTriangles(cursor, count);
        cursor += count;
    }
    if (materials.empty() && !faces.empty()) {
        builder.addPrimitive(meshIndex, -1,
                             VertexAttribute::ePosition | VertexAttribute::eNormal | VertexAttribute::eTexCoord);
        addReversedTriangles(0, static_cast<uint32_t>(faces.size()));
    }

    builder.addNode("mesh", glm::mat4(1.0f), static_cast<int>(meshIndex));
    std::vector<int> boneNodes(bones.size(), -1);
    std::vector<Joint> joints;
    for (size_t i = 0; i < bones.size(); ++i) {
        const bool hasParent = bones[i].parent >= 0 && static_cast<size_t>(bones[i].parent) < bones.size();
        const int parent = hasParent ? boneNodes[static_cast<size_t>(bones[i].parent)] : -1;
        const glm::vec3 bonePos(bones[i].position.x, bones[i].position.y, -bones[i].position.z);
        // 与 saba PMDModel 一致：节点局部平移是相对父骨骼的差值，inverseBind
        // 仍是绝对位置的逆，绑定姿态下世界矩阵乘 inverseBind 为单位阵。
        glm::vec3 localPos = bonePos;
        if (hasParent) {
            const PmdBone &parentBone = bones[static_cast<size_t>(bones[i].parent)];
            localPos -= glm::vec3(parentBone.position.x, parentBone.position.y, -parentBone.position.z);
        }
        const glm::mat4 local = glm::translate(glm::mat4(1.0f), localPos);
        boneNodes[i] = builder.addNode(bones[i].name, local, -1, parent);
        Joint joint;
        joint.name = bones[i].name;
        joint.nodeIndex = boneNodes[i];
        joint.inverseBindMatrix = glm::translate(glm::mat4(1.0f), -bonePos);
        joints.push_back(std::move(joint));
    }
    if (!joints.empty()) {
        builder.setJoints(joints);
        for (const PmdVertex &vertex : vertices) {
            builder.addBoneData(glm::uvec4(vertex.bone0, vertex.bone1, 0u, 0u),
                                glm::vec4(vertex.weight0, 1.0f - vertex.weight0, 0.0f, 0.0f));
        }
    }

    return builder.build();
}
