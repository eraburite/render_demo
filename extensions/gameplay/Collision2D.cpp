#include "Collision2D.h"

#include <array>

namespace gameplay {

Direction vectorDirection(glm::vec2 target)
{
    static const std::array<glm::vec2, 4> compass = {glm::vec2(0.0f, 1.0f), glm::vec2(1.0f, 0.0f),
                                                     glm::vec2(0.0f, -1.0f), glm::vec2(-1.0f, 0.0f)};
    float best = 0.0f;
    Direction bestMatch = Direction::eUp;
    for (int i = 0; i < 4; ++i) {
        const float dotProduct = glm::dot(glm::normalize(target), compass[i]);
        if (dotProduct > best) {
            best = dotProduct;
            bestMatch = static_cast<Direction>(i);
        }
    }
    return bestMatch;
}

bool overlaps(const Aabb &one, const Aabb &two)
{
    const bool collisionX =
        one.position.x + one.size.x >= two.position.x && two.position.x + two.size.x >= one.position.x;
    const bool collisionY =
        one.position.y + one.size.y >= two.position.y && two.position.y + two.size.y >= one.position.y;
    return collisionX && collisionY;
}

CollisionInfo intersect(const Circle &circle, const Aabb &box)
{
    const glm::vec2 halfExtents = box.size * 0.5f;
    const glm::vec2 boxCenter = box.position + halfExtents;
    const glm::vec2 difference = circle.center - boxCenter;
    const glm::vec2 clamped = glm::clamp(difference, -halfExtents, halfExtents);
    const glm::vec2 closest = boxCenter + clamped;
    const glm::vec2 delta = closest - circle.center;

    CollisionInfo info;
    if (glm::length(delta) < circle.radius) {
        info.hit = true;
        info.direction = vectorDirection(delta);
        info.difference = delta;
    }
    return info;
}

} // namespace gameplay
