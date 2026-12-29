// D12 bot_advance2 C ABI 壳层：实现在 adv2_core.h（仅 bot_advance2 对手使用；
// bot_master 与训练环境 hybrid 使用独立的 bot_master/master_driver.h）。

#include "bot_advance2/adv2_core.h"

extern "C" {

SF_BOT_EXPORT uint32_t SF_BOT_CALL SfBotApiVersion(void) {
    return SF_BOT_API_VERSION;
}

SF_BOT_EXPORT const char* SF_BOT_CALL SfBotModuleName(void) {
    return "bot_advance2";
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
    auto* state = new BotState();
    ResetState(*state, info->seed, info->actorIndex);
    return reinterpret_cast<SfBotHandle>(state);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotDestroy(SfBotHandle handle) {
    if (handle == nullptr) {
        return;
    }
    auto* state = reinterpret_cast<BotState*>(handle);
    delete state;
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotReset(SfBotHandle handle, uint32_t seed) {
    if (handle == nullptr) {
        return;
    }
    auto* state = reinterpret_cast<BotState*>(handle);
    const int index = state->actorIndex;
    ResetState(*state, seed, index);
}

SF_BOT_EXPORT uint8_t SF_BOT_CALL SfBotThink(SfBotHandle handle, const sf::World* world,
                                             const SfBotParams* params) {
    if (handle == nullptr || world == nullptr) {
        return 0;
    }
    auto* state = reinterpret_cast<BotState*>(handle);
    if (state->actorIndex < 0 || state->actorIndex >= sf::MAX_ACTORS) {
        return 0;
    }
    return ThinkAdvance2(*state, *world, params);
}

} // extern "C"
