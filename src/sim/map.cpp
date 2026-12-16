#include <fstream>
#include <string>
#include <vector>

#include "sim/sim.h"
#include "sim/types.h"

namespace sf {

namespace {

const char* const kFallbackMap[] = {
    "........................................",
    "........................................",
    "........................................",
    "..........====..........................",
    "........................................",
    "........................................",
    "...........................====.........",
    "........................................",
    "........................................",
    "...====.................................",
    "........................................",
    "........................................",
    "........................................",
    "...............=====....................",
    "........................................",
    "........................................",
    "...........====...........====..........",
    "........................................",
    "........................................",
    ".....1......2......3......4.............",
    "########################################",
    "########################################",
};

bool ParseAsciiRows(TileMap& map, const std::vector<std::string>& lines) {
    if (lines.empty() || lines.size() > static_cast<size_t>(MAP_H)) {
        return false;
    }

    TileMap result{};
    const int height = static_cast<int>(lines.size());

    for (int lineIndex = 0; lineIndex < height; ++lineIndex) {
        const std::string& line = lines[static_cast<size_t>(lineIndex)];
        if (line.size() > static_cast<size_t>(MAP_W)) {
            return false;
        }
        // ASCII rows are top-down; sim rows are bottom-up (Y up).
        const int row = height - 1 - lineIndex;
        for (int col = 0; col < static_cast<int>(line.size()); ++col) {
            const char ch = line[static_cast<size_t>(col)];
            if (ch == '#') {
                result.solid[row][col] = 1;
            } else if (ch == '=') {
                result.oneWay[row][col] = 1;
            } else if (ch >= '1' && ch <= '4') {
                const int actorIndex = ch - '1';
                result.spawns[actorIndex].x = (static_cast<float>(col) + 0.5f) * static_cast<float>(TILE_SIZE);
                result.spawns[actorIndex].y = static_cast<float>(row * TILE_SIZE) + ACTOR_HALF_H;
                result.spawnValid[actorIndex] = 1;
            }
        }
    }

    map = result;
    return true;
}

} // namespace

bool LoadMapAscii(TileMap& map, const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }

    std::ifstream file(path);
    if (!file) {
        return false;
    }

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        lines.push_back(line);
        if (lines.size() > static_cast<size_t>(MAP_H)) {
            return false;
        }
    }

    return ParseAsciiRows(map, lines);
}

void BuildFallbackMap(TileMap& map) {
    std::vector<std::string> lines;
    lines.reserve(sizeof(kFallbackMap) / sizeof(kFallbackMap[0]));
    for (const char* row : kFallbackMap) {
        lines.emplace_back(row);
    }
    (void)ParseAsciiRows(map, lines);
}

// TODO(D10): load Tiled .tmj JSON (tile layers + object layer for spawns/entities).

} // namespace sf
