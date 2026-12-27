#pragma once

#include <array>
#include <cstdint>

#include <glm/glm.hpp>

#include "Rng.h"

namespace gameplay {

struct Particle {
    glm::vec2 position{0.0f};
    glm::vec2 velocity{0.0f};
    glm::vec4 color{1.0f};
    float life = 0.0f;
};

// 固定容量粒子池（对象池模式）。
//
// 设计约束：
//   * 容量是模板参数，std::array 定长存储，运行期不做堆分配；
//   * 发射从 m_lastUsed 起找第一个 life <= 0 的槽位，绕回后复用；池满时
//     覆盖游标处的粒子（与参考 ParticleGenerator::firstUnused 一致）；
//   * respawn / update 明确接收发射源的 position / velocity，不依赖示例的
//     GameObject 类型，任何 2D 示例都能直接复用；
//   * 随机抖动全部走 gameplay::Rng，调用顺序决定序列，不要调换。
template <uint32_t Capacity>
class ParticlePool {
public:
    static constexpr uint32_t kCapacity = Capacity;

    std::array<Particle, Capacity> &particles()
    {
        return m_particles;
    }
    const std::array<Particle, Capacity> &particles() const
    {
        return m_particles;
    }
    uint32_t lastUsed() const
    {
        return m_lastUsed;
    }

    void respawn(Particle &particle, glm::vec2 sourcePosition, glm::vec2 sourceVelocity, glm::vec2 offset, Rng &rng)
    {
        const float randomOffset = (static_cast<float>(rng.below(100)) - 50.0f) / 10.0f;
        const float rColor = 0.5f + static_cast<float>(rng.below(100)) / 100.0f;
        particle.position = sourcePosition + randomOffset + offset;
        particle.color = glm::vec4(rColor, rColor, rColor, 1.0f);
        particle.life = 1.0f;
        particle.velocity = sourceVelocity * 0.1f;
    }

    uint32_t firstUnused()
    {
        for (uint32_t i = m_lastUsed; i < Capacity; ++i) {
            if (m_particles[i].life <= 0.0f) {
                m_lastUsed = i;
                return i;
            }
        }
        for (uint32_t i = 0; i < m_lastUsed; ++i) {
            if (m_particles[i].life <= 0.0f) {
                m_lastUsed = i;
                return i;
            }
        }
        m_lastUsed = 0;
        return 0;
    }

    void update(float dt, glm::vec2 sourcePosition, glm::vec2 sourceVelocity, uint32_t newParticles, glm::vec2 offset,
                Rng &rng)
    {
        for (uint32_t i = 0; i < newParticles; ++i) {
            respawn(m_particles[firstUnused()], sourcePosition, sourceVelocity, offset, rng);
        }
        for (Particle &particle : m_particles) {
            particle.life -= dt;
            if (particle.life > 0.0f) {
                // The reference *subtracts* the velocity: the trail streams
                // behind the ball instead of ahead of it.
                particle.position -= particle.velocity * dt;
                particle.color.a -= dt * 2.5f;
            }
        }
    }

    uint32_t aliveCount() const
    {
        uint32_t alive = 0;
        for (const Particle &particle : m_particles) {
            alive += particle.life > 0.0f ? 1u : 0u;
        }
        return alive;
    }

private:
    std::array<Particle, Capacity> m_particles{};
    uint32_t m_lastUsed = 0;
};

} // namespace gameplay
