#pragma once

// bot_master 专用驱动的高层意图参数（与 bot_advance2 的 Adv2Intent 解耦）。
//
// 新驱动位于 src/bot_master/master_driver.h，仅由 bot_master 与训练环境的
// hybrid 学习器使用；bot_advance2 对手继续使用 src/bot_advance2/adv2_core.h，
// 其难度与行为不受这里的修改影响。
//
// 高层动作空间保持 5 个（中性动作 3 默认等价旧 adv2 意图参数）：
//   0 贴近压制 (0.70, +0.60)
//   1 稳定贴近 (0.70, 0.00)
//   2 标准距离强压近 (1.00, +0.60)
//   3 中性 (1.00, 0.00)
//   4 后撤/规避 (evadeMode=1)
// 驱动内部可基于自身状态（血量差、残局、敌人硬直等）自适应收尾，不扩展动作数。

#include <cstdint>

namespace sf {

constexpr uint8_t kMasterTargetNearest = 0;
constexpr uint8_t kMasterTargetLowestHp = 1;
constexpr uint8_t kMasterTargetHighestThreat = 2;

struct MasterIntent {
    float rangeScale = 1.0f;
    float engageBias = 0.0f;
    uint8_t allowSkills = 3;   // bit0 小技能 M，bit1 大招 Space
    uint8_t evadeMode = 0;     // 1 = 后撤/规避
    uint8_t targetMode = kMasterTargetNearest;
};

struct MasterActionSpec {
    float rangeScale;
    float engageBias;
    uint8_t allowSkills;
    uint8_t evadeMode;
    uint8_t targetMode;
};

constexpr int MASTER_ACTION_COUNT = 5;
constexpr int MASTER_NEUTRAL_ACTION = 3;

constexpr MasterActionSpec kMasterActions[MASTER_ACTION_COUNT] = {
    {0.70f, 0.60f, 3u, 0u, kMasterTargetNearest}, // 0 贴近压制
    {0.70f, 0.00f, 3u, 0u, kMasterTargetNearest}, // 1 稳定贴近
    {1.00f, 0.60f, 3u, 0u, kMasterTargetNearest}, // 2 标准距离 + 强压近
    {1.00f, 0.00f, 3u, 0u, kMasterTargetNearest}, // 3 中性
    {1.00f, 0.00f, 3u, 1u, kMasterTargetNearest}, // 4 后撤/规避
};

inline MasterIntent DecodeMasterAction(uint8_t actionId) {
    int id = static_cast<int>(actionId);
    if (id < 0 || id >= MASTER_ACTION_COUNT) {
        id = MASTER_NEUTRAL_ACTION;
    }
    const MasterActionSpec& spec = kMasterActions[id];
    MasterIntent out;
    out.rangeScale = spec.rangeScale;
    out.engageBias = spec.engageBias;
    out.allowSkills = spec.allowSkills;
    out.evadeMode = spec.evadeMode;
    out.targetMode = spec.targetMode;
    return out;
}

} // namespace sf
