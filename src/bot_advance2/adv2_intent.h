#pragma once

// bot_advance2 执行器的可选高层意图参数（D14 bot_master 混合方案）。
//
// 默认 Adv2Intent = {rangeScale=1, engageBias=0, allowSkills=3} 时，
// adv2 执行器行为与原 bot_advance2 完全一致。
// 小模型学习 9 个离散高层动作（3 档期望距离 × 3 档压近倾向；技能始终允许，
// 是否命中/对准仍由 adv2 执行器判断），由执行器负责寻路/跳跃/瞄准/技能对准。

#include <cstdint>

namespace sf {

struct Adv2Intent {
    float rangeScale = 1.0f;   // 期望交战距离倍率：<1 贴近，>1 拉远
    float engageBias = 0.0f;   // [-1,1]：>0 更主动压近，<0 更保守
    uint8_t allowSkills = 3;   // bit0 允许小技能 M，bit1 允许大招 Space
};

constexpr int HYBRID_RANGE_COUNT = 3;
constexpr int HYBRID_ENGAGE_COUNT = 3;
constexpr int HYBRID_ACTION_COUNT = HYBRID_RANGE_COUNT * HYBRID_ENGAGE_COUNT; // 9

constexpr float kHybridRangeScales[HYBRID_RANGE_COUNT] = {0.70f, 1.00f, 1.35f};
constexpr float kHybridEngageBiases[HYBRID_ENGAGE_COUNT] = {-0.60f, 0.0f, 0.60f};

// 动作 id = range*3 + engage。
// 中性动作（与原 adv2 一致）= 1*3 + 1 = 4；激进贴近 = 0*3 + 2 = 2。
constexpr int HYBRID_NEUTRAL_ACTION = 1 * HYBRID_ENGAGE_COUNT + 1;

inline int HybridEncodeAction(int rangeIdx, int engageIdx) {
    return rangeIdx * HYBRID_ENGAGE_COUNT + engageIdx;
}

inline Adv2Intent DecodeHybridAction(uint8_t actionId) {
    int id = static_cast<int>(actionId);
    if (id < 0 || id >= HYBRID_ACTION_COUNT) {
        id = HYBRID_NEUTRAL_ACTION;
    }
    const int rangeIdx = id / HYBRID_ENGAGE_COUNT;
    const int engageIdx = id % HYBRID_ENGAGE_COUNT;
    Adv2Intent out;
    out.rangeScale = kHybridRangeScales[rangeIdx];
    out.engageBias = kHybridEngageBiases[engageIdx];
    out.allowSkills = 3u;
    return out;
}

} // namespace sf
