#include "SkeletonAnimator.h"

// 采样、语义（绝对 TRS / MMD 偏移）、世界矩阵与关节矩阵的计算都在
// AnimationPlayer 中；这里仅保留 SkeletonAnimator 的历史接口。

void SkeletonAnimator::bind(const Model &model, int clipIndex)
{
    m_player.bind(model, clipIndex);
}

void SkeletonAnimator::bindPose()
{
    // 与旧实现一致：只把当前姿态重置为绑定姿态，不清除已绑定的剪辑
    // （skeletal_animation --static 仍需剪辑包络取样）。
    m_player.resetPose();
}

void SkeletonAnimator::setTime(float seconds)
{
    m_player.setTime(seconds);
}

void SkeletonAnimator::update(float deltaSeconds)
{
    m_player.update(deltaSeconds);
}

void SkeletonAnimator::computeSkinnedBounds(glm::vec3 &outMin, glm::vec3 &outMax) const
{
    m_player.computeSkinnedBounds(outMin, outMax);
}
