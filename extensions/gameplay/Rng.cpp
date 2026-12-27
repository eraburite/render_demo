#include "Rng.h"

namespace gameplay {

Rng::Rng(uint32_t seed) : m_engine(seed) {}

uint32_t Rng::below(uint32_t bound)
{
    return bound == 0 ? 0u : static_cast<uint32_t>(m_engine() % bound);
}

bool Rng::hit(uint32_t chance)
{
    return below(chance) == 0;
}

} // namespace gameplay
