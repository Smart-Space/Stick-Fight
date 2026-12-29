#pragma once

// bot_advance2 执行器可选的内部意图参数。
//
// 默认 Adv2Intent = {rangeScale=1, engageBias=0, allowSkills=3, evadeMode=0,
// targetMode=0} 时，adv2 执行器行为与原 bot_advance2 完全一致。
// bot_master 与训练环境 hybrid 学习器已使用独立的 src/bot_master/master_intent.h。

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
