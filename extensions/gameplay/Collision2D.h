#pragma once

#include <glm/glm.hpp>

namespace gameplay {

// 2D 碰撞几何（纯 CPU，只依赖 GLM + 标准库，见 DESIGN.md 24.1）。
//
// 设计模式：
//   * 形状是值类型（Aabb / Circle），不建继承层级；每种形状对由自己的
//     重载实现判定规则（策略化），调用方只读统一的 CollisionInfo；
//   * Aabb::position 是左上角、+y 向下（屏幕坐标）；Circle::center 是圆心；
//   * Direction::eUp/eRight/eDown/eLeft 沿用 LearnOpenGL 的 GL 罗盘
//     （+y 向上）。移植到 +y 向下的屏幕坐标后，「上方」的命名含义见
//     DESIGN.md 24.5，不要按字面修正。

enum class Direction { eUp, eRight, eDown, eLeft };

struct Aabb {
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};

    glm::vec2 center() const
    {
        return position + size * 0.5f;
    }
};

struct Circle {
    glm::vec2 center{0.0f};
    float radius = 0.0f;
};

struct CollisionInfo {
    bool hit = false;
    Direction direction = Direction::eUp;
    glm::vec2 difference{0.0f};
};

// Which compass direction a vector points at, by maximum dot product.
Direction vectorDirection(glm::vec2 target);

// AABB vs AABB.  Touching edges count as overlap (>=, not >).
bool overlaps(const Aabb &one, const Aabb &two);

// Circle vs AABB.  Strictly less than the radius counts as a hit (<, not <=):
// the collision response leaves the pair at exactly one radius.
CollisionInfo intersect(const Circle &circle, const Aabb &box);

} // namespace gameplay
