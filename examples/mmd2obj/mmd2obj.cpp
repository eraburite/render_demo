// mmd2obj: 把 PMX/PMD 模型导出为 OBJ + MTL（迁移自 D:/saba/mmd2obj.cpp）。
//
// 迁移要点：
//   * 模型读取改用 render_demo 的格式无关加载器（extensions/model 的 PMX/PMD
//     实现，已按 saba 做右手系转换，本工具按魔数解析后限定 pmx/pmd）；
//   * 顶点/法线/UV 与索引顺序与 saba 一致；vt 按 OBJ 约定写出 1-v（Model 里
//     存的是 Vulkan 顶左原点 UV，而 saba 的 Model 存的是已翻 V 的坐标，两者
//     写出的 OBJ 数值一致）；
//   * 材质数值取 Material + MmdMaterial；map_Kd 写模型内原始相对路径（如
//     tex/面.png），修复参考实现只写 basename 会把 tex/ 子目录丢掉的问题；
//   * 支持 --vmd / --time：按 MMD 的 VMD 语义（平移为相对骨骼的偏移、旋转与
//     绑定旋转相乘）重建骨骼局部矩阵，再用 CPU 线性混合蒙皮（权重矩阵加权
//     m = Σ w_i·joint[i]，位置 m·p，法线 normalize(mat3(m)·n)，与 saba
//     PMXModel::Update 的 Weight1/2/4 一致）导出指定时刻的姿态；
//   * 不迁移 -vpd 与 MMD 物理/IK/形变：render_demo 没有 VPD 解析与 MMD 物理；
//     VMD 的 Bezier 插值曲线也不读取（关键帧间按线性/slerp，与 VmdAnimationLoader
//     现有实现一致）。
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "ModelAsset.h"
#include "ModelFormatsCommon.h"
#include "ModelLoader.h"
#include "Utf8Path.h"
#include "root_directory.h"

#include "harness/Example.h"
#include "harness/Run.h"
#include "CommandLine.h"
#include "VerifyContext.h"

namespace {

struct Options {
    std::string modelPath = PROJECT_ROOT_PATH "/assets/models/formats/sample.pmx";
    std::string outputPath = "output.obj";
    std::string vmdPath;
    float timeSeconds = 0.0f;
};

struct ExportResult {
    std::string loaderName;
    size_t vertexCount = 0;
    size_t triangleCount = 0;
    size_t materialCount = 0;
    size_t imageCount = 0;
    size_t boundChannels = 0;
    float maxDisplacement = 0.0f;
    bool animated = false;
    bool objWritten = false;
    bool mtlWritten = false;
};

std::string utf8String(const std::filesystem::path &path)
{
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char *>(text.data()), text.size());
}

float segmentFactor(float previousTime, float nextTime, float tick)
{
    const float span = nextTime - previousTime;
    return span > 0.0f ? (tick - previousTime) / span : 0.0f;
}

// 关键帧采样：与 SkeletonAnimator 相同（线性 / slerp，端点上钳制）。
glm::vec3 samplePositions(const std::vector<VectorKey> &keys, float tick, const glm::vec3 &fallback)
{
    if (keys.empty()) {
        return fallback;
    }
    if (keys.size() == 1 || tick <= keys.front().time) {
        return keys.front().value;
    }
    if (tick >= keys.back().time) {
        return keys.back().value;
    }
    const auto it = std::upper_bound(keys.begin(), keys.end(), tick,
                                     [](float value, const VectorKey &key) { return value < key.time; });
    const size_t hi = static_cast<size_t>(it - keys.begin());
    if (hi == 0) {
        return keys.front().value;
    }
    return glm::mix(keys[hi - 1].value, keys[hi].value, segmentFactor(keys[hi - 1].time, keys[hi].time, tick));
}

glm::quat sampleRotations(const std::vector<QuaternionKey> &keys, float tick, const glm::quat &fallback)
{
    if (keys.empty()) {
        return fallback;
    }
    if (keys.size() == 1 || tick <= keys.front().time) {
        return glm::normalize(keys.front().value);
    }
    if (tick >= keys.back().time) {
        return glm::normalize(keys.back().value);
    }
    const auto it = std::upper_bound(keys.begin(), keys.end(), tick,
                                     [](float value, const QuaternionKey &key) { return value < key.time; });
    const size_t hi = static_cast<size_t>(it - keys.begin());
    if (hi == 0) {
        return glm::normalize(keys.front().value);
    }
    return glm::normalize(glm::slerp(keys[hi - 1].value, keys[hi].value,
                                     segmentFactor(keys[hi - 1].time, keys[hi].time, tick)));
}

// VMD 姿态蒙皮：返回顶点位置/法线，与 saba mmd2obj 的 Update 结果同口径。
// clip 为空时用绑定姿态（节点保持文件里的局部矩阵）：依然按骨骼权重做混合蒙皮，
// 与 saba mmd2obj 始终调用 mmdModel->Update() 的口径一致（权重和不为 1 时
// saba 同样不做归一化；权重和为 0 时保持原始顶点）。
void skinWithAnimationPose(const Model &model, const AnimationClip *clip, float timeSeconds,
                           std::vector<glm::vec3> &outPositions, std::vector<glm::vec3> &outNormals,
                           float &maxDisplacement)
{
    // 节点局部矩阵：初始为文件的绑定局部矩阵；VMD 轨道的平移是相对绑定平移
    // 的偏移、旋转与绑定旋转相乘（saba MMDNode::AnimateTranslate / AnimateRotate）。
    // PMX/PMD 加载器的骨骼节点 transform 只有平移，因此可以直接取平移与旋转部分。
    std::vector<glm::mat4> locals(model.nodes.size());
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        locals[i] = model.nodes[i].transform;
    }
    if (clip != nullptr) {
        const float tick = timeSeconds * clip->ticksPerSecond;
        for (const AnimationChannel &channel : clip->channels) {
            if (channel.nodeIndex < 0 || channel.nodeIndex >= static_cast<int>(model.nodes.size())) {
                continue;
            }
            const size_t node = static_cast<size_t>(channel.nodeIndex);
            const glm::mat4 &bindTransform = model.nodes[node].transform;
            const glm::vec3 bindTranslation(bindTransform[3]);
            const glm::quat bindRotation = glm::quat_cast(glm::mat3(bindTransform));
            const glm::vec3 offset = samplePositions(channel.positions, tick, glm::vec3(0.0f));
            const glm::quat animated =
                sampleRotations(channel.rotations, tick, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            locals[node] = glm::translate(glm::mat4(1.0f), bindTranslation + offset)
                           * glm::mat4_cast(animated * bindRotation);
        }
    }

    const std::vector<glm::mat4> world = computeNodeWorldMatrices(model, locals);
    static const std::vector<Joint> kNoJoints;
    const std::vector<Joint> &joints = model.skins.empty() ? kNoJoints : model.skins[0].joints;
    std::vector<glm::mat4> jointMatrices(joints.size(), glm::mat4(1.0f));
    for (size_t j = 0; j < joints.size(); ++j) {
        const Joint &joint = joints[j];
        if (joint.nodeIndex >= 0 && joint.nodeIndex < static_cast<int>(world.size())) {
            jointMatrices[j] = world[static_cast<size_t>(joint.nodeIndex)] * joint.inverseBindMatrix;
        }
    }

    outPositions.resize(model.vertices.size());
    outNormals.resize(model.vertices.size());
    maxDisplacement = 0.0f;
    const bool skinned = model.isSkinned() && !jointMatrices.empty();
    for (size_t i = 0; i < model.vertices.size(); ++i) {
        const MeshVertex &vertex = model.vertices[i];
        glm::mat4 blend(0.0f);
        float total = 0.0f;
        if (skinned) {
            const glm::uvec4 &boneIndices = model.boneIndices[i];
            const glm::vec4 &boneWeights = model.boneWeights[i];
            for (int k = 0; k < 4; ++k) {
                const float weight = boneWeights[k];
                if (weight <= 0.0f || boneIndices[k] >= jointMatrices.size()) {
                    continue;
                }
                blend += jointMatrices[boneIndices[k]] * weight;
                total += weight;
            }
        }
        if (total <= 0.0f) {
            outPositions[i] = vertex.position;
            const float length = glm::length(vertex.normal);
            outNormals[i] = length > 1.0e-8f ? vertex.normal / length : vertex.normal;
            continue;
        }
        const glm::vec3 position = glm::vec3(blend * glm::vec4(vertex.position, 1.0f));
        const glm::vec3 normal = glm::mat3(blend) * vertex.normal;
        const float normalLength = glm::length(normal);
        outPositions[i] = position;
        outNormals[i] = normalLength > 1.0e-8f ? normal / normalLength : vertex.normal;
        maxDisplacement = std::max(maxDisplacement, glm::length(position - vertex.position));
    }
}

ExportResult convertModel(const Options &options, examples::VerifyContext &checks)
{
    ExportResult result;

    // ----- 加载：限定 PMX/PMD（与参考实现的扩展名限制对应，这里按魔数解析）--
    if (!pathutf8::exists(options.modelPath)) {
        throw std::runtime_error("mmd2obj: model not found: " + options.modelPath);
    }
    const ModelResolveInfo resolve = ModelLoaderRegistry::instance().resolve(options.modelPath);
    if (resolve.loader == nullptr) {
        throw std::runtime_error("mmd2obj: no loader for '" + options.modelPath + "'");
    }
    result.loaderName = resolve.loader->name();
    checks.check("PMX/PMD loader selected", result.loaderName == "pmx" || result.loaderName == "pmd",
                 "loader=" + result.loaderName);
    if (result.loaderName != "pmx" && result.loaderName != "pmd") {
        throw std::runtime_error("mmd2obj: only PMX/PMD models are supported (resolved to '" + result.loaderName
                                 + "')");
    }

    ModelLoadOptions loadOptions;
    loadOptions.log = false;
    const Model model = loadModel(options.modelPath, loadOptions);
    if (!model.valid() || model.indices.size() % 3 != 0) {
        throw std::runtime_error("mmd2obj: model has no triangle geometry: " + options.modelPath);
    }
    result.vertexCount = model.vertices.size();
    result.triangleCount = model.indices.size() / 3;
    result.materialCount = model.materials.size();
    result.imageCount = model.images.size();

    // ----- 姿态：无 VMD 时导出绑定姿态；有 VMD 时按 MMD 偏移语义采样并蒙皮 --
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    if (!options.vmdPath.empty()) {
        if (!pathutf8::exists(options.vmdPath)) {
            throw std::runtime_error("mmd2obj: VMD not found: " + options.vmdPath);
        }
        AnimationClip clip = loadModelAnimation(options.vmdPath);
        result.boundChannels = modelformats::bindAnimationChannelsToModel(clip, model);
        checks.check("VMD channels bound to nodes", result.boundChannels > 0,
                     std::to_string(result.boundChannels) + " channel(s) bound");
        skinWithAnimationPose(model, &clip, options.timeSeconds, positions, normals, result.maxDisplacement);
        result.animated = true;
        checks.check("VMD pose changes vertices", result.maxDisplacement > 1.0e-4f,
                     "maxDisplacement=" + std::to_string(result.maxDisplacement));
    } else {
        skinWithAnimationPose(model, nullptr, 0.0f, positions, normals, result.maxDisplacement);
    }

    // ----- 输出路径：OBJ + 同名 MTL ------------------------------------------
    const std::filesystem::path objPath = pathutf8::toPath(options.outputPath);
    std::filesystem::path mtlPath = objPath;
    mtlPath.replace_extension(".mtl");
    std::error_code ec;
    if (objPath.has_parent_path()) {
        std::filesystem::create_directories(objPath.parent_path(), ec);
    }

    // ----- OBJ：与 saba mmd2obj 相同格式（v/vn/vt 每顶点一套，按材质分 usemtl）--
    {
        std::ofstream obj(objPath);
        if (!obj.is_open()) {
            throw std::runtime_error("mmd2obj: failed to open OBJ for writing: " + options.outputPath);
        }
        obj << "# mmmd2obj\n";
        obj << "mtllib " << utf8String(mtlPath.filename()) << "\n";
        for (const glm::vec3 &position : positions) {
            obj << "v " << position.x << " " << position.y << " " << position.z << "\n";
        }
        for (const glm::vec3 &normal : normals) {
            obj << "vn " << normal.x << " " << normal.y << " " << normal.z << "\n";
        }
        for (const MeshVertex &vertex : model.vertices) {
            // Model 的 UV 以左上为原点（Vulkan 约定），OBJ 以左下为原点：写 1-v。
            obj << "vt " << vertex.texCoord.x << " " << (1.0f - vertex.texCoord.y) << "\n";
        }

        const auto writeTriangle = [&obj, &model](uint32_t i0, uint32_t i1, uint32_t i2) {
            const uint32_t a = model.indices[i0] + 1;
            const uint32_t b = model.indices[i1] + 1;
            const uint32_t c = model.indices[i2] + 1;
            obj << "f " << a << "/" << a << "/" << a << " " << b << "/" << b << "/" << b << " " << c << "/" << c
                << "/" << c << "\n";
        };
        bool wroteAnyGroup = false;
        for (const Mesh &mesh : model.meshes) {
            for (const Primitive &primitive : mesh.primitives) {
                if (primitive.indexCount == 0 || primitive.firstIndex >= model.indices.size()) {
                    continue;
                }
                const uint32_t begin = primitive.firstIndex;
                const uint32_t end = std::min<uint32_t>(begin + primitive.indexCount,
                                                        static_cast<uint32_t>(model.indices.size()));
                obj << "\n";
                obj << "usemtl " << (primitive.materialIndex >= 0 ? primitive.materialIndex : 0) << "\n";
                for (uint32_t i = begin; i + 2 < end; i += 3) {
                    writeTriangle(i, i + 1, i + 2);
                }
                wroteAnyGroup = true;
            }
        }
        if (!wroteAnyGroup) {
            // 兜底：没有任何 Primitive 时整体当作材质 0 输出。
            obj << "\nusemtl 0\n";
            for (uint32_t i = 0; i + 2 < static_cast<uint32_t>(model.indices.size()); i += 3) {
                writeTriangle(i, i + 1, i + 2);
            }
        }
        result.objWritten = obj.good();
    }

    // ----- MTL ----------------------------------------------------------------
    {
        std::ofstream mtl(mtlPath);
        if (!mtl.is_open()) {
            throw std::runtime_error("mmd2obj: failed to open MTL for writing: " + utf8String(mtlPath));
        }
        // 参考实现误把这段注释写到了已关闭的 objFile 上，这里写到 mtl。
        mtl << "# mmmd2obj\n";
        for (size_t i = 0; i < model.materials.size(); ++i) {
            const Material &material = model.materials[i];
            const MmdMaterial &mmd = material.mmd;
            const glm::vec3 ambient = mmd.present ? mmd.ambient : glm::vec3(0.0f);
            const glm::vec3 specular = mmd.present ? mmd.specular : glm::vec3(0.0f);
            mtl << "newmtl " << i << "\n";
            mtl << "Ka " << ambient.r << " " << ambient.g << " " << ambient.b << "\n";
            mtl << "Kd " << material.baseColorFactor.r << " " << material.baseColorFactor.g << " "
                << material.baseColorFactor.b << "\n";
            mtl << "Ks " << specular.r << " " << specular.g << " " << specular.b << "\n";
            mtl << "d " << material.baseColorFactor.a << "\n";
            if (!mmd.textureName.empty()) {
                mtl << "map_Kd " << mmd.textureName << "\n";
            } else if (material.baseColorTexture >= 0
                       && material.baseColorTexture < static_cast<int>(model.images.size())) {
                mtl << "map_Kd " << model.images[static_cast<size_t>(material.baseColorTexture)].name << "\n";
            }
            mtl << "\n";
        }
        if (model.materials.empty()) {
            mtl << "newmtl 0\nKa 0 0 0\nKd 1 1 1\nKs 0 0 0\nd 1\n\n";
        }
        result.mtlWritten = mtl.good();
    }

    std::cout << "[mmd2obj] " << options.modelPath << " (" << result.loaderName << "): " << result.vertexCount
              << " vertices, " << result.triangleCount << " triangles, " << result.materialCount
              << " material(s), " << result.imageCount << " image(s) -> " << utf8String(objPath) << " + "
              << utf8String(mtlPath) << std::endl;
    if (result.animated) {
        std::cout << "[mmd2obj] vmd " << options.vmdPath << ": " << result.boundChannels
                  << " channel(s) bound, t=" << options.timeSeconds << " s, max displacement "
                  << result.maxDisplacement << std::endl;
    }

    checks.check("model has geometry", result.vertexCount > 0 && result.triangleCount > 0,
                 std::to_string(result.vertexCount) + " vertices, " + std::to_string(result.triangleCount)
                     + " triangles");
    checks.check("obj written", result.objWritten && std::filesystem::exists(objPath, ec)
                                    && std::filesystem::file_size(objPath, ec) > 0,
                 utf8String(objPath));
    checks.check("mtl written", result.mtlWritten && std::filesystem::exists(mtlPath, ec)
                                    && std::filesystem::file_size(mtlPath, ec) > 0,
                 utf8String(mtlPath));
    return result;
}

class Mmd2Obj final : public examples::Example {
public:
    bool cpuOnly() const override { return true; }

    void defineOptions(examples::CommandLine &cli) override
    {
        cli.onOption("--model", [this](const std::string &value) {
            if (value.empty()) {
                throw std::runtime_error("--model needs a non-empty path");
            }
            m_options.modelPath = value;
        }, "要转换的 PMX/PMD 模型路径", "PATH");
        cli.onOption("--output", [this](const std::string &value) {
            if (value.empty()) {
                throw std::runtime_error("--output needs a non-empty path");
            }
            m_options.outputPath = value;
        }, "输出 OBJ 路径（MTL 写同名 .mtl），默认 output.obj", "PATH");
        cli.onOption("--vmd", [this](const std::string &value) {
            if (value.empty()) {
                throw std::runtime_error("--vmd needs a non-empty path");
            }
            m_options.vmdPath = value;
        }, "可选：VMD 动作文件（导出该时刻的姿态）", "PATH");
        cli.onOption("--time", [this](const std::string &value) {
            m_options.timeSeconds = examples::ParseFloat("--time", value, -1.0e6f, 1.0e6f);
        }, "VMD 采样时刻（秒，默认 0）", "SEC");
    }

    void record(examples::AppHost &, const examples::FrameContext &) override
    {
        // 纯 CPU 示例：cpuOnly() 为 true，harness 不会进入帧循环。
    }

    void verify(examples::AppHost *host, examples::VerifyContext &checks) override
    {
        (void)host;
        if (m_ran) {
            return;
        }
        m_ran = true;
        m_result = convertModel(m_options, checks);
    }

private:
    Options m_options;
    ExportResult m_result;
    bool m_ran = false;
};

} // namespace

int main(int argc, char **argv)
{
    return examples::Run<Mmd2Obj>(argc, argv, "mmd2obj");
}
