#include "AnimationPlayer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>

namespace {

// 关键帧轨道很短（几十到几百帧），直接二分查找段。
template <typename Key>
float segmentFactor(const std::vector<Key> &keys, size_t hi, float tick)
{
    const float span = keys[hi].time - keys[hi - 1].time;
    if (span <= 0.0f) {
        return 0.0f;
    }
    return (tick - keys[hi - 1].time) / span;
}

glm::vec3 sampleVector(const std::vector<VectorKey> &keys, float tick, const glm::vec3 &fallback)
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
    return glm::mix(keys[hi - 1].value, keys[hi].value, segmentFactor(keys, hi, tick));
}

glm::quat sampleRotation(const std::vector<QuaternionKey> &keys, float tick, const glm::quat &fallback)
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
    // 短弧 slerp：避免两关键帧朝向相差超过半圈时绕远路翻转。
    return glm::normalize(glm::slerp(keys[hi - 1].value, keys[hi].value, segmentFactor(keys, hi, tick)));
}

} // namespace

uint32_t AnimationBinding::boundCount() const
{
    uint32_t count = 0;
    for (const int node : channelNodes) {
        if (node >= 0) {
            ++count;
        }
    }
    return count;
}

bool AnimationBinding::isBound(size_t channelIndex) const
{
    return channelIndex < channelNodes.size() && channelNodes[channelIndex] >= 0;
}

AnimationBinding AnimationBinding::bind(const Model &model, const AnimationClip &clip)
{
    AnimationBinding binding;
    binding.channelNodes.assign(clip.channels.size(), -1);

    // 同名节点取第一个（MMD 骨骼名唯一；PMX 的“mesh”节点不参与动画）。
    std::unordered_map<std::string, int> nodeByName;
    nodeByName.reserve(model.nodes.size());
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        if (!model.nodes[i].name.empty()) {
            nodeByName.emplace(model.nodes[i].name, static_cast<int>(i));
        }
    }

    for (size_t c = 0; c < clip.channels.size(); ++c) {
        const AnimationChannel &channel = clip.channels[c];
        int node = -1;
        if (!channel.nodeName.empty()) {
            const auto found = nodeByName.find(channel.nodeName);
            if (found != nodeByName.end()) {
                node = found->second;
            }
        } else if (channel.nodeIndex >= 0 && static_cast<size_t>(channel.nodeIndex) < model.nodes.size()) {
            node = channel.nodeIndex;
        }
        binding.channelNodes[c] = node;
        if (node < 0) {
            binding.unboundChannels.push_back(channel.nodeName);
        }
    }
    return binding;
}

void AnimationPlayer::bind(const Model &model, const AnimationClip &clip)
{
    m_model = &model;
    m_clip = &clip;
    m_binding = AnimationBinding::bind(model, clip);

    m_locals.assign(model.nodes.size(), glm::mat4(1.0f));
    m_nodeWorld.assign(model.nodes.size(), glm::mat4(1.0f));
    m_jointMatrices.assign(model.skins.empty() ? 0u : model.skins[0].joints.size(), glm::mat4(1.0f));

    m_bindTranslation.assign(model.nodes.size(), glm::vec3(0.0f));
    m_bindRotation.assign(model.nodes.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    m_bindScale.assign(model.nodes.size(), glm::vec3(1.0f));
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        glm::vec3 skew(0.0f);
        glm::vec4 perspective(0.0f);
        // 只有被动画驱动的节点才会用分解结果重组矩阵（骨骼局部变换本来就是
        // TRS）；没被驱动的节点保留文件里的原始矩阵。
        (void)glm::decompose(model.nodes[i].transform, m_bindScale[i], m_bindRotation[i], m_bindTranslation[i], skew,
                             perspective);
    }

    m_timeSeconds = 0.0f;
    m_loop = true;
    m_playing = true;
    sampleFromTracks();
}

void AnimationPlayer::bind(const Model &model, int clipIndex)
{
    if (clipIndex >= 0 && clipIndex < static_cast<int>(model.clips.size())) {
        bind(model, model.clips[static_cast<size_t>(clipIndex)]);
        return;
    }
    bindPose(model);
}

void AnimationPlayer::bindPose(const Model &model)
{
    m_model = &model;
    m_clip = nullptr;
    m_binding = AnimationBinding{};
    m_locals.assign(model.nodes.size(), glm::mat4(1.0f));
    m_nodeWorld.assign(model.nodes.size(), glm::mat4(1.0f));
    m_jointMatrices.assign(model.skins.empty() ? 0u : model.skins[0].joints.size(), glm::mat4(1.0f));
    m_bindTranslation.assign(model.nodes.size(), glm::vec3(0.0f));
    m_bindRotation.assign(model.nodes.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    m_bindScale.assign(model.nodes.size(), glm::vec3(1.0f));
    m_timeSeconds = 0.0f;
    m_playing = true;
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        m_locals[i] = model.nodes[i].transform;
    }
    resolveWorldAndJoints();
}

float AnimationPlayer::duration() const
{
    return m_clip ? m_clip->durationSeconds() : 0.0f;
}

void AnimationPlayer::resetPose()
{
    if (m_model == nullptr) {
        return;
    }
    for (size_t i = 0; i < m_model->nodes.size(); ++i) {
        m_locals[i] = m_model->nodes[i].transform;
    }
    resolveWorldAndJoints();
}

float AnimationPlayer::normalizeTime(float seconds) const
{
    const float length = duration();
    if (length <= 0.0f) {
        return 0.0f;
    }
    if (m_loop) {
        float wrapped = std::fmod(seconds, length);
        if (wrapped < 0.0f) {
            wrapped += length;
        }
        return wrapped;
    }
    return std::clamp(seconds, 0.0f, length);
}

void AnimationPlayer::setLooping(bool looping)
{
    m_loop = looping;
    if (m_clip) {
        m_timeSeconds = normalizeTime(m_timeSeconds);
        sampleFromTracks();
    }
}

void AnimationPlayer::setTime(float seconds)
{
    m_timeSeconds = normalizeTime(seconds);
    if (m_clip) {
        sampleFromTracks();
    } else if (m_model) {
        for (size_t i = 0; i < m_model->nodes.size(); ++i) {
            m_locals[i] = m_model->nodes[i].transform;
        }
        resolveWorldAndJoints();
    }
}

void AnimationPlayer::update(float deltaSeconds)
{
    if (!m_clip || !m_playing) {
        return;
    }
    m_timeSeconds = normalizeTime(m_timeSeconds + deltaSeconds);
    sampleFromTracks();
}

void AnimationPlayer::sampleFromTracks()
{
    if (!m_model || !m_clip) {
        return;
    }

    // 先铺底：没被剪辑驱动的节点保持文件里的局部矩阵（例如带 0.01 缩放的
    // 骨架根节点），再让被驱动的通道覆盖。
    for (size_t i = 0; i < m_locals.size(); ++i) {
        m_locals[i] = m_model->nodes[i].transform;
    }

    const float tick = m_timeSeconds * m_clip->ticksPerSecond;
    for (size_t c = 0; c < m_clip->channels.size() && c < m_binding.channelNodes.size(); ++c) {
        const int node = m_binding.channelNodes[c];
        if (node < 0 || static_cast<size_t>(node) >= m_locals.size()) {
            continue;
        }
        const AnimationChannel &channel = m_clip->channels[c];
        const size_t index = static_cast<size_t>(node);
        if (m_clip->semantics == AnimationSemantics::eMmdOffset) {
            // VMD：平移是相对绑定局部平移的偏移，旋转与绑定旋转相乘。
            const glm::vec3 offset = sampleVector(channel.positions, tick, glm::vec3(0.0f));
            const glm::quat rotation =
                sampleRotation(channel.rotations, tick, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            m_locals[index] = glm::translate(glm::mat4(1.0f), m_bindTranslation[index] + offset)
                              * glm::mat4_cast(rotation * m_bindRotation[index])
                              * glm::scale(glm::mat4(1.0f), m_bindScale[index]);
        } else {
            const glm::vec3 translation = sampleVector(channel.positions, tick, m_bindTranslation[index]);
            const glm::quat rotation = sampleRotation(channel.rotations, tick, m_bindRotation[index]);
            const glm::vec3 scale = sampleVector(channel.scales, tick, m_bindScale[index]);
            m_locals[index] = glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation)
                              * glm::scale(glm::mat4(1.0f), scale);
        }
    }

    resolveWorldAndJoints();
}

void AnimationPlayer::resolveWorldAndJoints()
{
    m_nodeWorld = computeNodeWorldMatrices(*m_model, m_locals);

    static const std::vector<Joint> kNoJoints;
    const std::vector<Joint> &joints = m_model->skins.empty() ? kNoJoints : m_model->skins[0].joints;
    m_jointMatrices.resize(joints.size());
    for (size_t j = 0; j < joints.size(); ++j) {
        const Joint &joint = joints[j];
        if (joint.nodeIndex < 0 || joint.nodeIndex >= static_cast<int>(m_nodeWorld.size())) {
            m_jointMatrices[j] = glm::mat4(1.0f);
            continue;
        }
        m_jointMatrices[j] = m_nodeWorld[static_cast<size_t>(joint.nodeIndex)] * joint.inverseBindMatrix;
    }
}

void AnimationPlayer::skinVertices(std::vector<glm::vec3> &outPositions, std::vector<glm::vec3> &outNormals) const
{
    if (m_model == nullptr) {
        outPositions.clear();
        outNormals.clear();
        return;
    }
    const Model &model = *m_model;
    outPositions.resize(model.vertices.size());
    outNormals.resize(model.vertices.size());
    const bool skinned = model.isSkinned() && !m_jointMatrices.empty();
    for (size_t i = 0; i < model.vertices.size(); ++i) {
        const MeshVertex &vertex = model.vertices[i];
        glm::mat4 blend(0.0f);
        float total = 0.0f;
        if (skinned) {
            const glm::uvec4 &indices = model.boneIndices[i];
            const glm::vec4 &weights = model.boneWeights[i];
            for (int k = 0; k < 4; ++k) {
                const float weight = weights[k];
                if (weight <= 0.0f || indices[k] >= m_jointMatrices.size()) {
                    continue;
                }
                blend += m_jointMatrices[indices[k]] * weight;
                total += weight;
            }
        }
        const float fallbackLength = glm::length(vertex.normal);
        const glm::vec3 fallbackNormal = fallbackLength > 1.0e-8f ? vertex.normal / fallbackLength : vertex.normal;
        if (total <= 0.0f) {
            outPositions[i] = vertex.position;
            outNormals[i] = fallbackNormal;
            continue;
        }
        outPositions[i] = glm::vec3(blend * glm::vec4(vertex.position, 1.0f));
        const glm::vec3 normal = glm::mat3(blend) * vertex.normal;
        const float length = glm::length(normal);
        outNormals[i] = length > 1.0e-8f ? normal / length : fallbackNormal;
    }
}

void AnimationPlayer::computeSkinnedBounds(glm::vec3 &outMin, glm::vec3 &outMax) const
{
    outMin = glm::vec3(0.0f);
    outMax = glm::vec3(0.0f);
    if (m_model == nullptr || !m_model->isSkinned() || m_jointMatrices.empty()) {
        return;
    }

    glm::vec3 lo(std::numeric_limits<float>::max());
    glm::vec3 hi(std::numeric_limits<float>::lowest());
    const size_t count = m_model->vertices.size();
    for (size_t i = 0; i < count; ++i) {
        const glm::uvec4 &indices = m_model->boneIndices[i];
        const glm::vec4 &weights = m_model->boneWeights[i];
        const glm::vec4 position(m_model->vertices[i].position, 1.0f);
        glm::vec4 skinned(0.0f);
        float total = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float weight = weights[k];
            if (weight <= 0.0f || indices[k] >= m_jointMatrices.size()) {
                continue;
            }
            skinned += (m_jointMatrices[indices[k]] * position) * weight;
            total += weight;
        }
        const glm::vec3 p = total > 0.0f ? glm::vec3(skinned) / total : m_model->vertices[i].position;
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    outMin = lo;
    outMax = hi;
}
