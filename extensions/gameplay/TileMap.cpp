#include "TileMap.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace gameplay {

std::vector<TileCell> loadTileGrid(const std::string &path, float levelWidth, float levelHeight,
                                   const std::string &context)
{
    std::ifstream stream(path);
    if (!stream) {
        throw std::runtime_error(context + ": cannot open level file " + path);
    }

    std::vector<std::vector<uint32_t>> tileData;
    std::string line;
    while (std::getline(stream, line)) {
        std::istringstream row(line);
        std::vector<uint32_t> codes;
        uint32_t code = 0;
        while (row >> code) {
            codes.push_back(code);
        }
        tileData.push_back(codes);
    }
    if (tileData.empty() || tileData[0].empty()) {
        throw std::runtime_error(context + ": level file has no tiles: " + path);
    }

    const uint32_t height = static_cast<uint32_t>(tileData.size());
    const uint32_t width = static_cast<uint32_t>(tileData[0].size());
    const float unitWidth = levelWidth / static_cast<float>(width);
    const float unitHeight = levelHeight / static_cast<float>(height);

    std::vector<TileCell> tiles;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < std::min<uint32_t>(width, static_cast<uint32_t>(tileData[y].size())); ++x) {
            const uint32_t code = tileData[y][x];
            if (code == 0) {
                continue;
            }
            TileCell tile;
            tile.x = x;
            tile.y = y;
            tile.code = code;
            tile.position = glm::vec2(unitWidth * static_cast<float>(x), unitHeight * static_cast<float>(y));
            tile.size = glm::vec2(unitWidth, unitHeight);
            tiles.push_back(tile);
        }
    }
    return tiles;
}

} // namespace gameplay
