// D14 bot_master：纯算法实时搜索 Bot。
//
// 每 6 tick（10Hz）决策，使用固定预算时间片搜索（每 tick 最多 96 工作单位，提前 4 tick
// 派发并预热旧动作，结果在原决策 tick 生效），不依赖墙钟时间，确定性可复现。
// rollout 与对手预测均为不加载权重的确定性启发式算法。

#include <cstdint>

#include "bot_master/master_realtime.h"
#include "sim/bot_api.h"

namespace {

namespace bmr = sf::bot_master_realtime;

struct MasterHandle {
    bmr::Agent agent;
};

} // namespace

extern "C" {

SF_BOT_EXPORT uint32_t SF_BOT_CALL SfBotApiVersion(void) {
    return SF_BOT_API_VERSION;
}

SF_BOT_EXPORT const char* SF_BOT_CALL SfBotModuleName(void) {
    return "bot_master";
}

SF_BOT_EXPORT SfBotHandle SF_BOT_CALL SfBotCreate(const SfBotCreateInfo* info) {
    if (info == nullptr || info->structSize != sizeof(SfBotCreateInfo)) {
        return nullptr;
    }
    if (info->apiVersion != SF_BOT_API_VERSION || info->worldSize != sizeof(sf::World) ||
        info->actorSize != sizeof(sf::Actor) ||
        info->tickRate != static_cast<uint32_t>(sf::TICK_RATE)) {
        return nullptr;
    }
    if (info->actorIndex < 0 || info->actorIndex >= sf::MAX_ACTORS) {
        return nullptr;
    }
    auto* handle = new MasterHandle();
    handle->agent.Init(info->seed, info->actorIndex);
    return reinterpret_cast<SfBotHandle>(handle);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotDestroy(SfBotHandle handle) {
    if (handle == nullptr) {
        return;
    }
    delete reinterpret_cast<MasterHandle*>(handle);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotReset(SfBotHandle handle, uint32_t seed) {
    if (handle == nullptr) {
        return;
    }
    reinterpret_cast<MasterHandle*>(handle)->agent.Reset(seed);
}

SF_BOT_EXPORT uint8_t SF_BOT_CALL SfBotThink(SfBotHandle handle, const sf::World* world,
                                             const SfBotParams* params) {
    if (handle == nullptr || world == nullptr) {
        return 0;
    }
    return reinterpret_cast<MasterHandle*>(handle)->agent.Think(*world, params);
}

} // extern "C"
