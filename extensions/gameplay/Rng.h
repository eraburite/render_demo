#pragma once

#include <cstdint>
#include <random>

namespace gameplay {

// 确定性随机数（DESIGN.md 24.6）。
//
// 设计约束：
//   * 固定种子 + std::mt19937，不受 libc rand() 实现差异影响；同一个种子
//     在任意平台、任意次运行都给出同一序列；
//   * below() 的取模方式与调用顺序一起保证示例的 demo dump 可复现；
//   * 纯 CPU，不依赖 Vulkan / GLFW / 任何示例类型。
class Rng {
public:
    explicit Rng(uint32_t seed);

    // [0, bound)；bound == 0 时返回 0（避免除零）。
    uint32_t below(uint32_t bound);

    // 以 1 / chance 的概率命中。
    bool hit(uint32_t chance);

private:
    std::mt19937 m_engine;
};

} // namespace gameplay
