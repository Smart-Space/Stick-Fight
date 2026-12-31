#pragma once

// bot_advance2 可选意图参数（默认值保持原行为）。

#include <cstdint>

namespace sf {

constexpr uint8_t kHybridTargetNearest = 0;
constexpr uint8_t kHybridTargetLowestHp = 1;
constexpr uint8_t kHybridTargetHighestThreat = 2;

struct Adv2Intent {
    float rangeScale = 1.0f;   // 期望交战距离倍率：<1 贴近，>1 拉远
    float engageBias = 0.0f;   // [-1,1]：>0 更主动压近，<0 更保守
    uint8_t allowSkills = 3;   // bit0 允许小技能 M，bit1 允许大招 Space
    uint8_t evadeMode = 0;     // 1 = 后撤/规避：远离目标并强化危险规避
    uint8_t targetMode = kHybridTargetNearest; // 目标选择优先级
};

} // namespace sf
