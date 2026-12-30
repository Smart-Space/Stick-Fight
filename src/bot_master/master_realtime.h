#pragma once

// bot_master 实时决策入口。
//
// v2 起主决策完全由 master_driver.h 的确定性控制器完成：每 tick 直接读取当前
// World 做路径规划、危险规避、队友协同围猎与技能精确瞄准/释放，不再复制整份
// World 做 20 候选 × 42 tick 的高开销 rollout 搜索。这样既大幅降低了每 tick
// 的 CPU 开销，也避免了粗粒度搜索在危险地形/跨平台/远距离时选出原地发呆动作。

#include <cstdint>

#include "bot_master/master_driver.h"
#include "bot_master/master_intent.h"
#include "sim/bot_api.h"
#include "sim/types.h"

namespace sf {
namespace bot_master_realtime {

inline SfBotParams EffectiveParams(const SfBotParams* params) {
    if (params != nullptr && params->structSize == sizeof(SfBotParams)) {
        return *params;
    }
    SfBotParams p{};
    p.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    p.reactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    p.aimNoiseRadians = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    p.decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    p.useSkills = SF_BOT_DEFAULT_USE_SKILLS;
    return p;
}

class Agent {
public:
    Agent() = default;
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;
    ~Agent() = default;

    void Init(uint32_t seed, int actorIndex) {
        seed_ = seed == 0u ? 0x9E3779B9u : seed;
        actorIndex_ = actorIndex;
        ResetInternal(seed_);
    }

    void Reset(uint32_t seed) {
        seed_ = seed == 0u ? 0x9E3779B9u : seed;
        ResetInternal(seed_);
    }

    uint8_t Think(const sf::World& world, const SfBotParams* rawParams) {
        if (actorIndex_ < 0 || actorIndex_ >= sf::MAX_ACTORS) {
            return 0;
        }
        const int tick = world.tick;
        if ((lastTick_ >= 0 && tick < lastTick_) || (tick == 0 && lastTick_ >= 0)) {
            ResetInternal(seed_);
        }
        lastTick_ = tick;
        const sf::Actor& self = world.actors[actorIndex_];
        if (self.active == 0 || self.dead != 0) {
            return 0;
        }
        const SfBotParams params = EffectiveParams(rawParams);
        sf::MasterIntent intent;
        intent.allowSkills = 3u;
        intent.targetMode = sf::kMasterTargetNearest;
        intent.layered = 0;
        ++thinkCount_;
        return bot_master_driver::ThinkMaster(exec_, world, &params, &intent);
    }

    int SearchCount() const { return thinkCount_; }
    int ActorIndex() const { return actorIndex_; }
    int CurrentAction() const { return 0; }

private:
    void ResetInternal(uint32_t seed) {
        bot_master_driver::ResetState(exec_, seed, actorIndex_);
        lastTick_ = -1;
        thinkCount_ = 0;
    }

    bot_master_driver::BotState exec_{};
    uint32_t seed_ = 1u;
    int actorIndex_ = 0;
    int lastTick_ = -1;
    int thinkCount_ = 0;
};

} // namespace bot_master_realtime
} // namespace sf
