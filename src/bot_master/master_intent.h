#pragma once

// bot_master 专用驱动的高层意图参数（与 bot_advance2 的 Adv2Intent 解耦）。
//
// 新驱动位于 src/bot_master/master_driver.h，由 bot_master 实时搜索占用；
// bot_advance2 对手继续使用 src/bot_advance2/adv2_core.h，其难度与行为不受影响。
//
// 组合动作接口（layered=1）：机动/站位 5 类 × 战斗承诺 4 类，组合动作
// move*4+combat = 0..19。驱动只做导航/碰撞/跳跃/瞄准/队友安全等低层执行，
// 不再自动收尾或自动替模型交技能。

#include <cstdint>

namespace sf {

constexpr uint8_t kMasterTargetNearest = 0;
constexpr uint8_t kMasterTargetLowestHp = 1;
constexpr uint8_t kMasterTargetHighestThreat = 2;

// 组合动作：机动/站位（5 类） × 战斗承诺（4 类）。
constexpr int MASTER_COMBO_MOVE_COUNT = 5;
constexpr int MASTER_COMBO_COMBAT_COUNT = 4;
constexpr int MASTER_COMBO_ACTION_COUNT = MASTER_COMBO_MOVE_COUNT * MASTER_COMBO_COMBAT_COUNT;

enum MasterMoveMode : uint8_t {
    kMasterMoveApproach = 0, // 接近目标/压入攻击距离
    kMasterMoveHold = 1,     // 保持当前武器期望距离带
    kMasterMoveRetreat = 2,  // 后撤/拉开距离
    kMasterMoveVertical = 3, // 垂直/高台机动
    kMasterMoveStrafe = 4,   // 侧移/横向拉扯
};

enum MasterCombatMode : uint8_t {
    kMasterCombatPressure = 0,   // 普攻压制（不主动交技能）
    kMasterCombatSmallSkill = 1, // 承诺小技能（M）
    kMasterCombatUltimate = 2,   // 承诺大招（Space）
    kMasterCombatHold = 3,       // 保留/拉扯（不交技能）
};

constexpr int MASTER_COMBO_NEUTRAL_ACTION =
    static_cast<int>(kMasterMoveHold) * MASTER_COMBO_COMBAT_COUNT +
    static_cast<int>(kMasterCombatPressure);

struct MasterIntent {
    float rangeScale = 1.0f;
    float engageBias = 0.0f;
    uint8_t allowSkills = 3; // bit0 小技能 M，bit1 大招 Space
    uint8_t evadeMode = 0;   // 1 = 后撤/规避
    uint8_t targetMode = kMasterTargetNearest;

    // layered=0 表示 v4 宏动作/旧意图；layered=1 表示组合动作意图。
    // moveMode/combatMode 只在 layered=1 时由驱动解释；v4 路径行为保持不变。
    uint8_t layered = 0;
    uint8_t moveMode = 0;
    uint8_t combatMode = 0;
    uint8_t pad = 0;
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
    out.layered = 0;
    return out;
}

// 组合动作 action = moveMode * MASTER_COMBO_COMBAT_COUNT + combatMode。
inline MasterIntent DecodeMasterComboAction(uint8_t actionId) {
    int id = static_cast<int>(actionId) % MASTER_COMBO_ACTION_COUNT;
    if (id < 0) {
        id += MASTER_COMBO_ACTION_COUNT;
    }
    const uint8_t moveMode = static_cast<uint8_t>(id / MASTER_COMBO_COMBAT_COUNT);
    const uint8_t combatMode = static_cast<uint8_t>(id % MASTER_COMBO_COMBAT_COUNT);
    MasterIntent out;
    out.layered = 1;
    out.moveMode = moveMode;
    out.combatMode = combatMode;
    out.targetMode = kMasterTargetNearest;
    switch (moveMode) {
    case kMasterMoveApproach:
        out.rangeScale = 0.70f;
        out.engageBias = 0.60f;
        break;
    case kMasterMoveHold:
        out.rangeScale = 0.85f;
        out.engageBias = 0.0f;
        break;
    case kMasterMoveRetreat:
        out.rangeScale = 1.45f;
        out.engageBias = -0.40f;
        break;
    case kMasterMoveVertical:
        out.rangeScale = 0.80f;
        out.engageBias = 0.20f;
        break;
    case kMasterMoveStrafe:
    default:
        out.rangeScale = 0.90f;
        out.engageBias = 0.0f;
        break;
    }
    switch (combatMode) {
    case kMasterCombatSmallSkill:
        out.allowSkills = 1;
        break;
    case kMasterCombatUltimate:
        out.allowSkills = 2;
        break;
    case kMasterCombatPressure:
    case kMasterCombatHold:
    default:
        out.allowSkills = 0;
        break;
    }
    out.evadeMode = 0;
    return out;
}

} // namespace sf
