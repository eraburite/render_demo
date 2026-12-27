#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "ModelAsset.h"

// ---------------------------------------------------------------------------
// 模型与动画的解耦层。
//
//   AnimationClip      模型无关的关键帧数据（通道按名字寻址，自带语义）
//   AnimationBinding   只读映射：clip 通道 -> Model 节点（按名字，不改剪辑）
//   AnimationPlayer    采样 + 节点层级 + 关节矩阵（可选 CPU 蒙皮/包围盒）
//
// 同一份 AnimationClip 可以分别绑定到不同模型（每个玩家各持一份绑定表），
// 模型也不需要把外部动画塞进 Model::clips；Model::clips 只是 glTF/assimp
// 这类“模型文件自带剪辑”的便捷路径，播放器两种来源都支持。
// ---------------------------------------------------------------------------

// 通道到节点的映射。channelNodes 与 clip.channels 平行，-1 表示未绑定。
struct AnimationBinding {
    std::vector<int> channelNodes;
    std::vector<std::string> unboundChannels;

    uint32_t boundCount() const;
    bool isBound(size_t channelIndex) const;

    // 按 channel.nodeName 匹配 model.nodes[].name；nodeName 为空的通道退回
    // 使用通道自带的 nodeIndex（同文件内嵌剪辑）。剪辑不被修改。
    static AnimationBinding bind(const Model &model, const AnimationClip &clip);
};

class AnimationPlayer {
public:
    AnimationPlayer() = default;
    AnimationPlayer(const Model &model, const AnimationClip &clip) { bind(model, clip); }

    // model / clip 的生命周期由调用方保证；播放器只持有只读指针。
    // clip 可以独立于 model 加载（例如 VMD），也不会被回写 nodeIndex。
    void bind(const Model &model, const AnimationClip &clip);
    // 绑定模型内嵌剪辑（Model::clips，glTF/assimp 路径）；越界时只输出绑定姿态。
    void bind(const Model &model, int clipIndex = 0);
    // 不驱动任何通道，只输出绑定姿态（关节矩阵在绑定姿态下为单位阵）。
    void bindPose(const Model &model);
    // 保留已绑定的剪辑，只把当前姿态重置为绑定姿态（下一次 setTime/update 会
    // 重新按剪辑采样）；SkeletonAnimator::bindPose() 的既有语义依赖它。
    void resetPose();

    bool hasClip() const { return m_clip != nullptr; }
    const AnimationBinding &binding() const { return m_binding; }
    const Model *model() const { return m_model; }
    const AnimationClip *clip() const { return m_clip; }

    // 时间单位为秒。循环模式下回绕到 [0, duration)，关闭循环后钳制到
    // [0, duration]（mmd2obj 等离线采样需要末帧保持而不是跳回第 0 帧）。
    void setTime(float seconds);
    void update(float deltaSeconds);
    void setPlaying(bool playing) { m_playing = playing; }
    bool playing() const { return m_playing; }
    void setLooping(bool looping);
    bool looping() const { return m_loop; }
    float time() const { return m_timeSeconds; }
    float duration() const;

    uint32_t jointCount() const { return static_cast<uint32_t>(m_jointMatrices.size()); }
    const std::vector<glm::mat4> &jointMatrices() const { return m_jointMatrices; }
    const std::vector<glm::mat4> &nodeWorldMatrices() const { return m_nodeWorld; }
    const std::vector<glm::mat4> &nodeLocalMatrices() const { return m_locals; }

    // 用当前关节矩阵做 CPU 线性混合蒙皮（位置/法线输出与 model.vertices 同序）。
    // 语义与 saba PMXModel::Update 一致：m = Σ w_i * joint_i，位置 m*p，
    // 法线 normalize(mat3(m)*n)；权重和为 0 时保持原顶点，不除以权重和。
    void skinVertices(std::vector<glm::vec3> &outPositions, std::vector<glm::vec3> &outNormals) const;

    // 当前姿态蒙皮后的几何包围盒（权重和 > 0 时按权重和归一化，供取景使用）。
    void computeSkinnedBounds(glm::vec3 &outMin, glm::vec3 &outMax) const;

private:
    void sampleFromTracks();
    void resolveWorldAndJoints();
    float normalizeTime(float seconds) const;

    const Model *m_model = nullptr;
    const AnimationClip *m_clip = nullptr;
    AnimationBinding m_binding;

    std::vector<glm::mat4> m_locals;
    std::vector<glm::mat4> m_nodeWorld;
    std::vector<glm::mat4> m_jointMatrices;

    // 绑定姿态的分解结果：通道缺哪条轨道就沿用绑定值（eAbsoluteLocal），
    // 或与动画值相加/相乘（eMmdOffset）。
    std::vector<glm::vec3> m_bindTranslation;
    std::vector<glm::quat> m_bindRotation;
    std::vector<glm::vec3> m_bindScale;

    float m_timeSeconds = 0.0f;
    bool m_playing = true;
    bool m_loop = true;
};
