// D11 默认 Bot 模块：编译为独立动态链接库 bots/default_bot.dll。
// 只依赖模拟头文件（POD 世界状态），不链接 raylib / 前端；第三方可复制本目录
// 作为模板替换为自定义 AI，只需导出 sim/bot_api.h 中的接口函数。

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/bot_api.h"
#include "sim/types.h"

namespace {

uint32_t BotNextRandom(uint32_t& state) {
    uint32_t x = state;
    if (x == 0u) {
        x = 0x9E3779B9u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

float BotRandom01(uint32_t& state) {
    return static_cast<float>(BotNextRandom(state) & 0xFFFFFFu) / 16777216.0f;
}

float WrapPi(float angle) {
    constexpr float kTwoPi = 6.28318530717958647692f;
    while (angle > 3.14159265358979323846f) {
        angle -= kTwoPi;
    }
    while (angle < -3.14159265358979323846f) {
        angle += kTwoPi;
    }
    return angle;
}

struct PendingCmd {
    int applyTick = -1;
    uint8_t buttons = 0;
};

struct DefaultBotState {
    int actorIndex = 0;
    uint32_t rng = 0x9E3779B9u;

    int nextDecisionTick = 0;
    int defaultReactionTicks = 10;

    PendingCmd queue[16];
    int queueHead = 0;
    int queueCount = 0;

    uint8_t activeBase = 0;
    uint8_t skillBits = 0;
    int skillReleaseTick = -1;

    int stuckTicks = 0;
    int jumpHoldUntilTick = -1;
    int retreatUntilTick = -1;
    int idleUntilTick = -1;
    float retreatDirX = 0.0f;
    int lastSkillCooldown = 0;
    int lastUltCooldown = 0;
};

void ResetState(DefaultBotState& s, uint32_t seed, int actorIndex) {
    const int index = actorIndex;
    s = DefaultBotState{};
    s.actorIndex = index;
    s.rng = (seed != 0u) ? seed : (0x9E3779B9u ^ (static_cast<uint32_t>(index) * 0x85EBCA6Bu));
    if (s.rng == 0u) {
        s.rng = 1u;
    }
    // 17~27 tick 反应延迟（低难度）；按角色槽位错峰开始第一次决策。
    s.defaultReactionTicks = 17 + static_cast<int>(BotNextRandom(s.rng) % 11u);
    s.nextDecisionTick = (index * 2) % 6;
}

float PreferredRange(const sf::Actor& actor) {
    switch (actor.weaponKind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
        return 120.0f;
    case sf::WeaponKind::Bow:
        return 140.0f;
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
        return 85.0f;
    case sf::WeaponKind::RuyiStaff:
        return 62.0f;
    case sf::WeaponKind::MagicWand:
        return 52.0f;
    case sf::WeaponKind::IceCone:
        return 46.0f;
    case sf::WeaponKind::Shield:
        return 42.0f;
    case sf::WeaponKind::Hammer:
        return 46.0f;
    case sf::WeaponKind::MeteorHammer:
        return 76.0f;
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    default:
        return 34.0f;
    }
}

uint8_t DecideButtons(const sf::World& world, DefaultBotState& s, int tick,
                      float aimNoiseRadians, int useSkills) {
    const sf::Actor& self = world.actors[s.actorIndex];
    if (self.active == 0 || self.dead != 0) {
        return 0;
    }

    // 感知：最近的不同阵营存活敌人。
    int targetIndex = -1;
    float bestDistSq = 1e30f;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& other = world.actors[j];
        if (j == s.actorIndex || other.active == 0 || other.dead != 0) {
            continue;
        }
        if (world.match.actorTeam[j] == world.match.actorTeam[s.actorIndex]) {
            continue;
        }
        const float dx = other.pos.x - self.pos.x;
        const float dy = other.pos.y - self.pos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            targetIndex = j;
        }
    }
    if (targetIndex < 0) {
        return 0;
    }

    if (tick < s.idleUntilTick) {
        return 0; // 犹豫/发呆：降低追敌压迫感
    }

    const sf::Actor& target = world.actors[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);

    // 索敌更保守：远距离经常停下观望；贴身时也偶尔犹豫，降低围殴压迫感。
    if (dist > 240.0f) {
        if ((BotNextRandom(s.rng) % 100u) < 45u) {
            s.idleUntilTick = tick + 20 + static_cast<int>(BotNextRandom(s.rng) % 25u);
            return 0;
        }
    } else if ((BotNextRandom(s.rng) % 100u) < 16u) {
        s.idleUntilTick = tick + 10 + static_cast<int>(BotNextRandom(s.rng) % 15u);
        return 0;
    }

    // 瞄准方向叠加噪声（噪声在决策时刻采样，10Hz 决策 + 反应延迟由队列模拟）。
    float aimAngle = std::atan2(dy, dx);
    if (aimNoiseRadians > 0.0001f) {
        const float noise = (BotRandom01(s.rng) * 2.0f - 1.0f) * aimNoiseRadians;
        aimAngle = WrapPi(aimAngle + noise);
    }
    const float aimY = std::sin(aimAngle);

    // 接近 / 偶尔拉开：WASD 同时是移动与八向瞄准，所以接近时朝敌人方向移动。
    const float preferred = PreferredRange(self);
    float moveX = (dx >= 0.0f) ? 1.0f : -1.0f;
    if (tick < s.retreatUntilTick) {
        moveX = s.retreatDirX;
    } else if (dist < preferred + 40.0f) {
        const uint32_t chance = (self.hp <= 40) ? 55u : 35u;
        if ((BotNextRandom(s.rng) % 100u) < chance) {
            s.retreatUntilTick = tick + 28 + static_cast<int>(BotNextRandom(s.rng) % 27u);
            s.retreatDirX = (dx >= 0.0f) ? -1.0f : 1.0f;
            moveX = s.retreatDirX;
        }
    }

    uint8_t buttons = 0;
    // 攻击/瞄准方向：水平主要跟随移动方向（接近/后撤），竖直由瞄准方向决定。
    // 贴身时仍然要按下朝向敌人的水平键，让手臂/武器朝敌人挥出。
    if (moveX < 0.0f) {
        buttons |= sf::BTN_LEFT;
    } else {
        buttons |= sf::BTN_RIGHT;
    }
    if (aimY > 0.38f) {
        buttons |= sf::BTN_UP;
    } else if (aimY < -0.38f) {
        buttons |= sf::BTN_DOWN;
    }

    // 技能：进一步降低释放频率与距离（技能方向同样使用 WASD 指向）。
    if (useSkills != 0) {
        if (self.skillCooldown == 0 && dist < 115.0f &&
            (BotNextRandom(s.rng) % 100u) < 25u) {
            buttons |= sf::BTN_DASH;
        }
        if (self.ultimateCooldown == 0 && dist < 150.0f && self.hp > 0 &&
            (BotNextRandom(s.rng) % 100u) < 12u) {
            buttons |= sf::BTN_ULT;
        }
    }

    return buttons;
}

void EnqueueDecision(DefaultBotState& s, int applyTick, uint8_t buttons) {
    if (s.queueCount >= 16) {
        // 丢弃最旧项，保持队列不超过固定容量。
        s.queueHead = (s.queueHead + 1) % 16;
        --s.queueCount;
    }
    const int tail = (s.queueHead + s.queueCount) % 16;
    s.queue[tail].applyTick = applyTick;
    s.queue[tail].buttons = buttons;
    ++s.queueCount;
}

uint8_t ThinkDefault(DefaultBotState& s, const sf::World& world, const SfBotParams* params) {
    const int tick = world.tick;
    const int reactionTicks = (params != nullptr && params->reactionTicks > 0)
                                  ? params->reactionTicks
                                  : s.defaultReactionTicks;
    const float aimNoise = (params != nullptr && params->aimNoiseRadians > 0.0f)
                               ? params->aimNoiseRadians
                               : 0.0f;
    const int decisionTicks = (params != nullptr && params->decisionTicks > 0)
                                  ? params->decisionTicks
                                  : 10;
    const int useSkills = (params != nullptr) ? (params->useSkills != 0 ? 1 : 0) : 1;

    const sf::Actor& self = world.actors[s.actorIndex];
    if (self.active == 0 || self.dead != 0) {
        s.queueCount = 0;
        s.activeBase = 0;
        s.skillBits = 0;
        return 0;
    }

    // 到期的延迟决策依次生效；保留最近一条。
    while (s.queueCount > 0 && s.queue[s.queueHead].applyTick <= tick) {
        const PendingCmd pending = s.queue[s.queueHead];
        s.queueHead = (s.queueHead + 1) % 16;
        --s.queueCount;
        s.activeBase = static_cast<uint8_t>(pending.buttons & ~(sf::BTN_DASH | sf::BTN_ULT));
        const uint8_t skills =
            static_cast<uint8_t>(pending.buttons & (sf::BTN_DASH | sf::BTN_ULT));
        if (skills != 0) {
            s.skillBits = skills;
            s.skillReleaseTick = tick + 2; // 边沿触发技能：按 2 tick 后松开
        }
    }
    if (tick >= s.skillReleaseTick) {
        s.skillBits = 0;
    }

    // 10Hz（默认 6 tick）错峰决策，结果延迟 reactionTicks 后进入队列。
    if (tick >= s.nextDecisionTick) {
        const uint8_t decided = DecideButtons(world, s, tick, aimNoise, useSkills);
        EnqueueDecision(s, tick + reactionTicks, decided);
        s.nextDecisionTick = tick + decisionTicks;
    }

    // 卡墙检测：贴墙原地推了十几帧就按住 W 蓄力跳（40 tick 后起跳）。
    const bool wantsHorizontal = (s.activeBase & (sf::BTN_LEFT | sf::BTN_RIGHT)) != 0;
    if (self.onGround != 0 && wantsHorizontal && std::fabs(self.vel.x) < 12.0f) {
        ++s.stuckTicks;
    } else {
        s.stuckTicks = 0;
    }
    if (s.stuckTicks > 16 && tick >= s.jumpHoldUntilTick) {
        s.jumpHoldUntilTick = tick + 44;
        s.stuckTicks = 0;
    }

    uint8_t out = static_cast<uint8_t>(s.activeBase | s.skillBits);
    if (tick < s.jumpHoldUntilTick) {
        out |= sf::BTN_UP;
    }
    return out;
}

} // namespace

extern "C" {

SF_BOT_EXPORT uint32_t SF_BOT_CALL SfBotApiVersion(void) {
    return SF_BOT_API_VERSION;
}

SF_BOT_EXPORT const char* SF_BOT_CALL SfBotModuleName(void) {
    return "default_bot";
}

SF_BOT_EXPORT SfBotHandle SF_BOT_CALL SfBotCreate(const SfBotCreateInfo* info) {
    if (info == nullptr || info->structSize != sizeof(SfBotCreateInfo)) {
        return nullptr;
    }
    if (info->apiVersion != SF_BOT_API_VERSION || info->worldSize != sizeof(sf::World) ||
        info->actorSize != sizeof(sf::Actor) || info->tickRate != static_cast<uint32_t>(sf::TICK_RATE)) {
        return nullptr;
    }
    if (info->actorIndex < 0 || info->actorIndex >= sf::MAX_ACTORS) {
        return nullptr;
    }
    auto* state = new DefaultBotState();
    ResetState(*state, info->seed, info->actorIndex);
    return reinterpret_cast<SfBotHandle>(state);
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotDestroy(SfBotHandle handle) {
    if (handle == nullptr) {
        return;
    }
    auto* state = reinterpret_cast<DefaultBotState*>(handle);
    delete state;
}

SF_BOT_EXPORT void SF_BOT_CALL SfBotReset(SfBotHandle handle, uint32_t seed) {
    if (handle == nullptr) {
        return;
    }
    auto* state = reinterpret_cast<DefaultBotState*>(handle);
    const int index = state->actorIndex;
    ResetState(*state, seed, index);
}

SF_BOT_EXPORT uint8_t SF_BOT_CALL SfBotThink(SfBotHandle handle, const sf::World* world,
                                             const SfBotParams* params) {
    if (handle == nullptr || world == nullptr) {
        return 0;
    }
    auto* state = reinterpret_cast<DefaultBotState*>(handle);
    if (state->actorIndex < 0 || state->actorIndex >= sf::MAX_ACTORS) {
        return 0;
    }
    return ThinkDefault(*state, *world, params);
}

} // extern "C"
