#pragma once

#include <cstdint>

namespace sf {

struct MasterIntent {
    uint8_t allowSkills = 3; // bit0 小技能，bit1 大招
};

} // namespace sf
