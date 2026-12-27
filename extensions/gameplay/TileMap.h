#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace gameplay {

struct TileCell {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t code = 0;
    glm::vec2 position{0.0f};
    glm::vec2 size{0.0f};
};

// 读入一张整数网格文本（空白分隔，每行一行，0 表示空位），把 code != 0
// 的格子换算成 levelWidth x levelHeight 范围内的像素矩形（+y 向下）。
//
//   * 行与行宽度可以不等，短行只取已有的列；遍历顺序为 y 外层、x 内层；
//   * 缺文件、空文件或首行为空时抛 std::runtime_error，消息以
//     "<context>: " 开头（保持 breakout 原有报错文本）；
//   * 解析与坐标换算在这里，code 的语义（颜色、solid 等）留给示例。
std::vector<TileCell> loadTileGrid(const std::string &path, float levelWidth, float levelHeight,
                                   const std::string &context);

} // namespace gameplay
