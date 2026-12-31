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

class Agent {
public:
    Agent() = default;
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;
    ~Agent() = default;

    void Init(int actorIndex) {
        actorIndex_ = actorIndex;
        ResetInternal();
    }

    void Reset() {
        ResetInternal();
    }

    uint8_t Think(const sf::World& world, const SfBotParams* rawParams) {
        if (actorIndex_ < 0 || actorIndex_ >= sf::MAX_ACTORS) {
            return 0;
        }
        const int tick = world.tick;
        if ((lastTick_ >= 0 && tick < lastTick_) || (tick == 0 && lastTick_ >= 0)) {
            ResetInternal();
        }
        lastTick_ = tick;
        const sf::Actor& self = world.actors[actorIndex_];
        if (self.active == 0 || self.dead != 0) {
            return 0;
        }
        const SfBotParams* params =
            (rawParams != nullptr && rawParams->structSize == sizeof(SfBotParams)) ? rawParams
                                                                                   : nullptr;
        sf::MasterIntent intent;
        return bot_master_driver::ThinkMaster(exec_, world, params, &intent);
    }

private:
    void ResetInternal() {
        bot_master_driver::ResetState(exec_, actorIndex_);
        lastTick_ = -1;
    }

    bot_master_driver::BotState exec_{};
    int actorIndex_ = 0;
    int lastTick_ = -1;
};

} // namespace bot_master_realtime
} // namespace sf
