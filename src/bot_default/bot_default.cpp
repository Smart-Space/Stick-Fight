// D11 默认 Bot 模块：编译为独立动态链接库 bots/default_bot.dll。
// 只依赖模拟头文件（POD 世界状态），不链接 raylib / 前端；第三方可复制本目录
// 作为模板替换为自定义 AI，只需导出 sim/bot_api.h 中的接口函数。

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/bot_api.h"
#include "sim/types.h"

namespace {

constexpr int kDecisionQueueSize = 22;           // 决策队列长度（含蓄力跳跃与技能按键延迟）
constexpr float kAimAxisThreshold = 0.38268343f; // sin(22.5°)，八向瞄准分界
constexpr float kSpikeLookahead = 26.0f;         // 水平方向提前发现地刺的距离
constexpr float kSpikePad = 1.0f;                // 行走探针与地刺保持的额外间隙
constexpr float kSpikeLandingPad = 4.0f;         // 跳跃落点与地刺保持的额外间隙
constexpr int kJumpPlanTimeoutTicks = 280;       // 跳跃计划最长存活（含蓄力与滞空）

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
    uint8_t buttons = 0; // 仅移动/瞄准位（不含技能位）
    bool wantSmall = false;
    bool wantUlt = false;
};

struct DefaultBotState {
    int actorIndex = 0;
    uint32_t rng = 0x9E3779B9u;

    int nextDecisionTick = 0;
    int defaultReactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;

    PendingCmd queue[kDecisionQueueSize];
    int queueHead = 0;
    int queueCount = 0;

    uint8_t activeBase = 0;
    int pendingSkillPressTick = -1;
    uint8_t pendingSkillPressBits = 0;

    // 拉扯/后撤状态（按决策时刻的 tick 记录；队列延迟后自然形成一段后撤）。
    int retreatUntilTick = -1;
    int retreatDirX = 0;

    // 卡墙检测与主动跳跃计划：0 无 / 1 跳过地刺 / 2 撞墙起跳。
    int stuckTicks = 0;
    uint8_t jumpPlanKind = 0;
    int jumpPlanStartTick = -1;
    int jumpPlanUntilTick = -1;
    int8_t jumpPlanDir = 0;
    uint8_t jumpPlanAirborne = 0;
};

struct JumpArc {
    float reach = 0.0f; // 按住 W + 方向键起跳后的保守水平位移
    float apex = 0.0f;  // 上升阶段最大高度
};

struct Decision {
    uint8_t buttons = 0;
    bool wantSmall = false;
    bool wantUlt = false;
};

void ClearJumpPlan(DefaultBotState& s) {
    s.jumpPlanKind = 0;
    s.jumpPlanStartTick = -1;
    s.jumpPlanUntilTick = -1;
    s.jumpPlanDir = 0;
    s.jumpPlanAirborne = 0;
}

void StartJumpPlan(DefaultBotState& s, int tick, int dir, uint8_t kind) {
    s.jumpPlanKind = kind;
    s.jumpPlanStartTick = tick;
    s.jumpPlanUntilTick = tick + kJumpPlanTimeoutTicks;
    s.jumpPlanDir = static_cast<int8_t>((dir > 0) ? 1 : ((dir < 0) ? -1 : 0));
    s.jumpPlanAirborne = 0;
}

void ResetState(DefaultBotState& s, uint32_t seed, int actorIndex) {
    const int index = actorIndex;
    s = DefaultBotState{};
    s.actorIndex = index;
    s.rng = (seed != 0u) ? seed : (0x9E3779B9u ^ (static_cast<uint32_t>(index) * 0x85EBCA6Bu));
    if (s.rng == 0u) {
        s.rng = 1u;
    }
    // 模块未收到面板参数时的默认反应延迟：10~16 tick；按角色槽位错峰首次决策。
    s.defaultReactionTicks = 10 + static_cast<int>(BotNextRandom(s.rng) % 7u);
    s.nextDecisionTick = (index * 2) % 6;
}

float PreferredRange(const sf::Actor& actor) {
    switch (actor.weaponKind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
        return 140.0f;
    case sf::WeaponKind::Bow:
        return 165.0f;
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
        return 140.0f;
    case sf::WeaponKind::RuyiStaff:
        return 62.0f;
    case sf::WeaponKind::MagicWand:
        return 58.0f;
    case sf::WeaponKind::IceCone:
        return 48.0f;
    case sf::WeaponKind::Shield:
        return 42.0f;
    case sf::WeaponKind::Hammer:
        return 46.0f;
    case sf::WeaponKind::MeteorHammer:
        return 76.0f;
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    default:
        return 40.0f;
    }
}

bool IsRangedKind(sf::WeaponKind kind) {
    switch (kind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
    case sf::WeaponKind::Bow:
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
        return true;
    default:
        return false;
    }
}

// --- 地图/地刺感知（只读 world，确定性） -----------------------------------

bool ActorBoxHitsSpikeAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    const float minX = cx - halfW;
    const float maxX = cx + halfW;
    const float minY = cy - halfH;
    const float maxY = cy + halfH;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (maxX > entity.min.x && minX < entity.max.x && maxY > entity.min.y &&
            minY < entity.max.y) {
            return true;
        }
    }
    return false;
}

bool RectOverlapsSolidTiles(const sf::World& world, float minX, float minY, float maxX,
                            float maxY) {
    const int tx0 =
        std::max(0, static_cast<int>(std::floor(minX / static_cast<float>(sf::TILE_SIZE))));
    const int tx1 =
        std::min(world.map.width - 1,
                 static_cast<int>(std::floor(maxX / static_cast<float>(sf::TILE_SIZE))));
    const int ty0 =
        std::max(0, static_cast<int>(std::floor(minY / static_cast<float>(sf::TILE_SIZE))));
    const int ty1 =
        std::min(world.map.height - 1,
                 static_cast<int>(std::floor(maxY / static_cast<float>(sf::TILE_SIZE))));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            const float tileMinX = static_cast<float>(tx * sf::TILE_SIZE);
            const float tileMinY = static_cast<float>(ty * sf::TILE_SIZE);
            const float tileMaxX = tileMinX + static_cast<float>(sf::TILE_SIZE);
            const float tileMaxY = tileMinY + static_cast<float>(sf::TILE_SIZE);
            if (maxX > tileMinX && minX < tileMaxX && maxY > tileMinY && minY < tileMaxY) {
                return true;
            }
        }
    }
    return false;
}

int SpikeEscapeDir(const sf::World& world, const sf::Actor& actor) {
    for (float d = 4.0f; d <= 320.0f; d += 4.0f) {
        const bool rightClear =
            !ActorBoxHitsSpikeAt(world, actor.pos.x + d, actor.pos.y, 2.0f) &&
            !ActorBoxHitsSpikeAt(world, actor.pos.x + d + 8.0f, actor.pos.y, 2.0f);
        if (rightClear) {
            return 1;
        }
        const bool leftClear =
            !ActorBoxHitsSpikeAt(world, actor.pos.x - d, actor.pos.y, 2.0f) &&
            !ActorBoxHitsSpikeAt(world, actor.pos.x - d - 8.0f, actor.pos.y, 2.0f);
        if (leftClear) {
            return -1;
        }
    }
    return (actor.facing >= 0) ? -1 : 1;
}

bool WouldEnterSpikeAhead(const sf::World& world, const sf::Actor& actor, int dir,
                          float lookahead) {
    if (dir == 0) {
        return false;
    }
    for (float d = 0.0f; d <= lookahead; d += 4.0f) {
        if (ActorBoxHitsSpikeAt(world, actor.pos.x + static_cast<float>(dir) * d, actor.pos.y,
                                kSpikePad)) {
            return true;
        }
    }
    return false;
}

bool SpikeAlongPath(const sf::World& world, const sf::Actor& actor, sf::Vec2 dir, float length) {
    const int steps = std::max(1, static_cast<int>(std::ceil(length / 10.0f)));
    for (int i = 0; i <= steps; ++i) {
        const float t = length * static_cast<float>(i) / static_cast<float>(steps);
        if (ActorBoxHitsSpikeAt(world, actor.pos.x + dir.x * t, actor.pos.y + dir.y * t, 1.0f)) {
            return true;
        }
    }
    return false;
}

bool SpikeInGroundCorridor(const sf::World& world, const sf::Actor& actor, int dir, float length) {
    if (dir == 0) {
        return false;
    }
    for (float d = 0.0f; d <= length; d += 8.0f) {
        if (ActorBoxHitsSpikeAt(world, actor.pos.x + static_cast<float>(dir) * d, actor.pos.y,
                                2.0f)) {
            return true;
        }
    }
    return false;
}

bool SpikeBelowActor(const sf::World& world, const sf::Actor& actor) {
    const float halfW = sf::ACTOR_HALF_W + 72.0f;
    const float minX = actor.pos.x - halfW;
    const float maxX = actor.pos.x + halfW;
    const float feet = actor.pos.y - sf::ACTOR_HALF_H;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (maxX > entity.min.x && minX < entity.max.x && entity.max.y <= feet + 1.0f) {
            return true;
        }
    }
    return false;
}

JumpArc EstimateJumpArc(const sf::World& world) {
    JumpArc arc{};
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float jumpVel = std::max(50.0f, t.jumpVel);
    const float holdMul = std::clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float moveSpeed = std::max(10.0f, t.moveSpeed);
    const float airAccel = std::max(10.0f, t.airAccel);
    const float riseTime = jumpVel / (gravity * holdMul);
    arc.apex = 0.5f * jumpVel * riseTime;
    const float fallTime = std::sqrt(std::max(0.0f, 2.0f * arc.apex / gravity));
    const float airTime = riseTime + fallTime;
    const float accelTime = std::min(airTime, moveSpeed / airAccel);
    // 0.94 保留安全余量；实际起跳后会落到约 reach / 0.94 处。
    arc.reach = moveSpeed * std::max(0.0f, airTime - 0.5f * accelTime) * 0.94f;
    return arc;
}

bool CanJumpOverSpike(const sf::World& world, const sf::Actor& actor, int dir, float& outReach) {
    const JumpArc arc = EstimateJumpArc(world);
    outReach = arc.reach;
    if (dir == 0 || arc.reach < 24.0f) {
        return false;
    }
    const float dirF = static_cast<float>(dir);
    const float worldMinX = sf::ACTOR_HALF_W + 2.0f;
    const float worldMaxX =
        static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W - 2.0f;
    const float nearLand = actor.pos.x + dirF * (arc.reach * 0.98f);
    const float farLand = actor.pos.x + dirF * (arc.reach * 1.15f);
    if (nearLand < worldMinX || nearLand > worldMaxX || farLand < worldMinX || farLand > worldMaxX) {
        return false;
    }

    // 落点附近必须没有地刺与实体墙；这段是按住 W 起跳后的实际落地区间。
    constexpr int kLandSamples = 8;
    for (int i = 0; i <= kLandSamples; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kLandSamples);
        const float x = nearLand + (farLand - nearLand) * u;
        if (ActorBoxHitsSpikeAt(world, x, actor.pos.y, kSpikeLandingPad)) {
            return false;
        }
        if (RectOverlapsSolidTiles(world, x - sf::ACTOR_HALF_W,
                                   actor.pos.y - sf::ACTOR_HALF_H + 1.0f,
                                   x + sf::ACTOR_HALF_W, actor.pos.y + sf::ACTOR_HALF_H)) {
            return false;
        }
    }

    // 跳跃通道不能有实体天花板/墙，也不能有高墙式地刺；贴地低矮地刺允许越过。
    const float minX = std::min(actor.pos.x, farLand) - sf::ACTOR_HALF_W;
    const float maxX = std::max(actor.pos.x, farLand) + sf::ACTOR_HALF_W;
    const float feet = actor.pos.y - sf::ACTOR_HALF_H;
    const float topY = feet + arc.apex + sf::ACTOR_HALF_H * 2.0f;
    if (RectOverlapsSolidTiles(world, minX, feet + 2.0f, maxX, topY)) {
        return false;
    }
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (entity.max.x <= minX || entity.min.x >= maxX) {
            continue;
        }
        if (entity.max.y > feet + 22.0f && entity.min.y < topY) {
            return false; // 竖直/悬挂的高地刺不适合直接跳
        }
    }
    return true;
}

// --- 技能条件（八向瞄准实际方向检测） ---------------------------------------

sf::Vec2 ButtonsAimDir(uint8_t buttons, int facing) {
    float x = ((buttons & sf::BTN_RIGHT) != 0 ? 1.0f : 0.0f) -
              ((buttons & sf::BTN_LEFT) != 0 ? 1.0f : 0.0f);
    float y = ((buttons & sf::BTN_UP) != 0 ? 1.0f : 0.0f) -
              ((buttons & sf::BTN_DOWN) != 0 ? 1.0f : 0.0f);
    if (x == 0.0f && y == 0.0f) {
        x = (facing >= 0) ? 1.0f : -1.0f;
    }
    const float len = std::sqrt(x * x + y * y);
    return {x / len, y / len};
}

bool TargetInAimCone(const sf::Actor& self, const sf::Actor& target, sf::Vec2 aimDir,
                     float minAlong, float maxAlong, float tol, float spread) {
    const sf::Vec2 rel{target.pos.x - self.pos.x, target.pos.y - self.pos.y};
    const float along = rel.x * aimDir.x + rel.y * aimDir.y;
    if (along < minAlong || along > maxAlong) {
        return false;
    }
    const float perp = std::fabs(rel.x * aimDir.y - rel.y * aimDir.x);
    return perp <= tol + spread * std::max(0.0f, along);
}

bool SmallSkillConditionMet(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                            uint8_t buttons) {
    if (self.weaponThrown != 0) {
        return false;
    }
    if (self.weaponKind == sf::WeaponKind::Katana && self.katanaRushTicks > 0) {
        return false;
    }
    if (self.weaponKind == sf::WeaponKind::RuyiStaff && self.ruyiStaffExtendTicks > 0) {
        return false;
    }
    const sf::Vec2 aim = ButtonsAimDir(buttons, self.facing);
    auto cone = [&](float minAlong, float maxAlong, float tol, float spread) {
        return TargetInAimCone(self, target, aim, minAlong, maxAlong, tol, spread);
    };
    switch (self.weaponKind) {
    case sf::WeaponKind::Katana:
        return cone(32.0f, 132.0f, 34.0f, 0.0f) &&
               !SpikeAlongPath(world, self, aim, 140.0f);
    case sf::WeaponKind::Lightsaber:
        return cone(45.0f, 340.0f, 44.0f, 0.0f);
    case sf::WeaponKind::RuyiStaff:
        return cone(38.0f, 235.0f, 42.0f, 0.0f);
    case sf::WeaponKind::MagicWand:
        return cone(28.0f, 250.0f, 54.0f, 0.0f);
    case sf::WeaponKind::IceCone:
        return cone(42.0f, 420.0f, 40.0f, 0.0f);
    case sf::WeaponKind::Bow:
        return cone(52.0f, 520.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Pistol:
        return cone(38.0f, 250.0f, 32.0f, 0.0f);
    case sf::WeaponKind::AK47:
        return cone(42.0f, 520.0f, 34.0f, 0.0f);
    case sf::WeaponKind::Laser:
        return cone(38.0f, 450.0f, 34.0f, 0.0f);
    case sf::WeaponKind::ThrowingKnife:
        return cone(42.0f, 380.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Boomerang:
        return cone(42.0f, 400.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Shield:
        return cone(36.0f, 360.0f, 38.0f, 0.0f);
    case sf::WeaponKind::Hammer:
        return cone(38.0f, 330.0f, 36.0f, 0.0f);
    case sf::WeaponKind::MeteorHammer:
        return cone(42.0f, 380.0f, 37.0f, 0.0f);
    case sf::WeaponKind::PoisonJar:
        return cone(42.0f, 290.0f, 34.0f, 0.0f);
    default:
        return false;
    }
}

bool UltimateSkillConditionMet(const sf::World& world, const sf::Actor& self,
                               const sf::Actor& target, uint8_t buttons) {
    (void)world;
    if (self.weaponThrown != 0) {
        return false;
    }
    const sf::Vec2 aim = ButtonsAimDir(buttons, self.facing);
    auto cone = [&](float minAlong, float maxAlong, float tol, float spread) {
        return TargetInAimCone(self, target, aim, minAlong, maxAlong, tol, spread);
    };
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    switch (self.weaponKind) {
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    case sf::WeaponKind::RuyiStaff:
    case sf::WeaponKind::MagicWand:
    case sf::WeaponKind::IceCone:
        // 新月冲击波：三道 ±20° 扩散，要求目标在波束覆盖锥内。
        return cone(55.0f, 430.0f, 44.0f, 0.34f);
    case sf::WeaponKind::Bow:
        return cone(60.0f, 500.0f, 38.0f, 0.25f);
    case sf::WeaponKind::Pistol:
        return cone(48.0f, 250.0f, 44.0f, 0.0f);
    case sf::WeaponKind::AK47:
        return cone(52.0f, 500.0f, 36.0f, 0.12f);
    case sf::WeaponKind::Laser:
        if ((std::fabs(target.vel.x) > 90.0f && dist > 200.0f) ||
            (std::fabs(target.vel.y) > 160.0f && dist > 120.0f)) {
            return false; // 有 0.4 秒预警，目标高速移动时先不浪费
        }
        return cone(50.0f, 460.0f, 36.0f, 0.0f);
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
    case sf::WeaponKind::MeteorHammer:
        return cone(50.0f, 420.0f, 37.0f, 0.25f);
    case sf::WeaponKind::Shield:
        return dist >= 22.0f && dist <= 225.0f;
    case sf::WeaponKind::Hammer:
        if ((std::fabs(target.vel.x) > 90.0f && dist > 200.0f) ||
            (std::fabs(target.vel.y) > 160.0f && dist > 120.0f)) {
            return false; // 光柱预警期间目标快速位移会落空
        }
        return cone(45.0f, 420.0f, 38.0f, 0.0f);
    case sf::WeaponKind::PoisonJar:
        return cone(48.0f, 280.0f, 42.0f, 0.0f);
    default:
        return false;
    }
}

// --- 目标与决策 -------------------------------------------------------------

// Bot 优先攻击玩家（Actor 0）；玩家阵亡后再找最近的异阵营/其他角色。
// 同阵营不会阻止 Bot 之间互相造成伤害（模拟层不按阵营过滤伤害）。
int FindTarget(const sf::World& world, int selfIndex) {
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS) {
        return -1;
    }
    if (selfIndex != 0) {
        const sf::Actor& player = world.actors[0];
        if (player.active != 0 && player.dead == 0) {
            return 0;
        }
    }
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    int enemyIndex = -1;
    float enemyDistSq = 1e30f;
    int anyIndex = -1;
    float anyDistSq = 1e30f;
    const sf::Vec2 selfPos = world.actors[selfIndex].pos;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0) {
            continue;
        }
        const float dx = other.pos.x - selfPos.x;
        const float dy = other.pos.y - selfPos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < anyDistSq) {
            anyDistSq = d2;
            anyIndex = j;
        }
        if (world.match.actorTeam[j] != selfTeam && d2 < enemyDistSq) {
            enemyDistSq = d2;
            enemyIndex = j;
        }
    }
    return (enemyIndex >= 0) ? enemyIndex : anyIndex;
}

Decision DecideButtons(const sf::World& world, DefaultBotState& s, int tick, float aimNoise,
                       int useSkills) {
    Decision decision{};
    const sf::Actor& self = world.actors[s.actorIndex];
    if (self.active == 0 || self.dead != 0) {
        return decision;
    }
    const int targetIndex = FindTarget(world, s.actorIndex);
    if (targetIndex < 0) {
        return decision;
    }
    const sf::Actor& target = world.actors[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);

    // 正在后撤：朝远离方向移动，期间不瞄准也不丢技能。
    if (tick < s.retreatUntilTick) {
        if (s.retreatDirX > 0) {
            decision.buttons |= sf::BTN_RIGHT;
        } else if (s.retreatDirX < 0) {
            decision.buttons |= sf::BTN_LEFT;
        }
        return decision;
    }

    // 远程武器距离太近时拉开一小段，避免一直贴脸；近战保持压制。
    if (IsRangedKind(self.weaponKind)) {
        const float preferred = PreferredRange(self);
        const float minStandoff = std::max(46.0f, preferred * 0.55f);
        if (dist < minStandoff) {
            const int away = (dx >= 0.0f) ? -1 : 1;
            s.retreatDirX = away;
            s.retreatUntilTick = tick + 8 + static_cast<int>(BotNextRandom(s.rng) % 7u);
            decision.buttons |= (away > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            return decision;
        }
    }

    // 八向瞄准：噪声影响象限选择；竖直方向目标且水平已对齐时只按 W/S，
    // 否则先保持水平移动靠近/对准，不做无意义的斜向空放。
    float aimAngle = std::atan2(dy, dx);
    if (aimNoise > 0.0001f) {
        const float noise = (BotRandom01(s.rng) * 2.0f - 1.0f) * aimNoise;
        aimAngle = WrapPi(aimAngle + noise);
    }
    const float sinA = std::sin(aimAngle);
    const float cosA = std::cos(aimAngle);
    const bool verticalOctant = std::fabs(cosA) <= kAimAxisThreshold;
    const int towardX = (dx >= 0.0f) ? 1 : -1;

    if (std::fabs(dx) <= 12.0f && std::fabs(dy) < 16.0f) {
        // 近身同一水平线：优先保持水平朝向，避免误按 W 蓄力跳。
        const int dirX =
            (dx > 0.5f) ? 1 : ((dx < -0.5f) ? -1 : ((self.facing >= 0) ? 1 : -1));
        decision.buttons |= (dirX > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
    } else if (verticalOctant) {
        if (std::fabs(dx) > 12.0f) {
            decision.buttons |= (towardX > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
        } else if (dy >= 0.0f) {
            decision.buttons |= sf::BTN_UP;
        } else {
            decision.buttons |= sf::BTN_DOWN;
        }
    } else {
        decision.buttons |= (towardX > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
        if (sinA > kAimAxisThreshold) {
            decision.buttons |= sf::BTN_UP;
        } else if (sinA < -kAimAxisThreshold) {
            decision.buttons |= sf::BTN_DOWN;
        }
    }

    if (useSkills != 0) {
        decision.wantSmall = SmallSkillConditionMet(world, self, target, decision.buttons);
        decision.wantUlt = UltimateSkillConditionMet(world, self, target, decision.buttons);
    }
    return decision;
}

void EnqueueDecision(DefaultBotState& s, const PendingCmd& cmd) {
    if (s.queueCount >= kDecisionQueueSize) {
        s.queueHead = (s.queueHead + 1) % kDecisionQueueSize;
        --s.queueCount;
    }
    const int tail = (s.queueHead + s.queueCount) % kDecisionQueueSize;
    s.queue[tail] = cmd;
    ++s.queueCount;
}

uint8_t ThinkDefault(DefaultBotState& s, const sf::World& world, const SfBotParams* params) {
    const int tick = world.tick;
    const int reactionTicks =
        (params != nullptr && params->reactionTicks > 0) ? params->reactionTicks
                                                        : s.defaultReactionTicks;
    const float aimNoise = (params != nullptr && params->aimNoiseRadians >= 0.0f)
                               ? params->aimNoiseRadians
                               : SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    const int decisionTicks = (params != nullptr && params->decisionTicks > 0)
                                  ? params->decisionTicks
                                  : SF_BOT_DEFAULT_DECISION_TICKS;
    const int useSkills = (params != nullptr) ? (params->useSkills != 0 ? 1 : 0)
                                              : SF_BOT_DEFAULT_USE_SKILLS;

    const sf::Actor& self = world.actors[s.actorIndex];
    if (self.active == 0 || self.dead != 0) {
        s.queueCount = 0;
        s.queueHead = 0;
        s.activeBase = 0;
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
        s.stuckTicks = 0;
        s.retreatUntilTick = -1;
        ClearJumpPlan(s);
        return 0;
    }

    // 1) 到期的延迟决策依次生效，并预约下一 tick 的技能按键沿（保证边沿触发）。
    while (s.queueCount > 0 && s.queue[s.queueHead].applyTick <= tick) {
        const PendingCmd pending = s.queue[s.queueHead];
        s.queueHead = (s.queueHead + 1) % kDecisionQueueSize;
        --s.queueCount;
        s.activeBase = static_cast<uint8_t>(pending.buttons & ~(sf::BTN_DASH | sf::BTN_ULT));
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;

        if (useSkills != 0 && s.jumpPlanKind == 0) {
            const int targetIndex = FindTarget(world, s.actorIndex);
            if (targetIndex >= 0) {
                const sf::Actor& target = world.actors[targetIndex];
                uint8_t bits = 0;
                // 冷却在接下来两 tick 内会各递减 1，因此 <=2 表示下一 tick 可用。
                if (pending.wantSmall && self.skillCooldown <= 2 &&
                    SmallSkillConditionMet(world, self, target, s.activeBase)) {
                    bits |= sf::BTN_DASH;
                }
                if (pending.wantUlt && self.ultimateCooldown <= 2 &&
                    UltimateSkillConditionMet(world, self, target, s.activeBase)) {
                    bits |= sf::BTN_ULT;
                }
                if (bits != 0) {
                    s.pendingSkillPressBits = bits;
                    s.pendingSkillPressTick = tick + 1;
                }
            }
        }
    }
    if (s.pendingSkillPressTick >= 0 && tick > s.pendingSkillPressTick) {
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
    }

    // 2) 错峰决策，结果延迟 reactionTicks 后进入队列（移动/瞄准方向）。
    if (tick >= s.nextDecisionTick) {
        const Decision decided = DecideButtons(world, s, tick, aimNoise, useSkills);
        PendingCmd pending{};
        pending.applyTick = tick + std::max(1, reactionTicks);
        pending.buttons = static_cast<uint8_t>(decided.buttons & ~(sf::BTN_DASH | sf::BTN_ULT));
        pending.wantSmall = decided.wantSmall;
        pending.wantUlt = decided.wantUlt;
        EnqueueDecision(s, pending);
        s.nextDecisionTick = tick + std::max(2, decisionTicks);
    }

    // 3) 跳跃计划状态推进（蓄力 40 tick -> 起跳 -> 按住 W 滞空跨越）。
    if (s.jumpPlanKind != 0) {
        if (s.jumpPlanAirborne == 0) {
            if (self.onGround == 0) {
                s.jumpPlanAirborne = 1;
            } else if (tick - s.jumpPlanStartTick > 55) {
                ClearJumpPlan(s); // 蓄力异常未能起跳，取消避免卡死
            }
        } else if (self.onGround != 0) {
            ClearJumpPlan(s); // 已落地
        }
        if (s.jumpPlanKind != 0 && tick > s.jumpPlanUntilTick) {
            ClearJumpPlan(s);
        }
    }

    uint8_t out = static_cast<uint8_t>(s.activeBase & ~(sf::BTN_DASH | sf::BTN_ULT));
    bool suppressSkill = false;

    if (s.jumpPlanKind != 0) {
        const int dir = static_cast<int>(s.jumpPlanDir);
        const uint8_t dirBit = (dir > 0) ? sf::BTN_RIGHT : ((dir < 0) ? sf::BTN_LEFT : 0);
        if (s.jumpPlanAirborne != 0) {
            // 空中按住方向 + W：低重力上升 + 水平跨越。
            out = static_cast<uint8_t>(sf::BTN_UP | dirBit);
        } else {
            // 蓄力阶段原地按 W；撞墙跳可以继续顶住方向，跳地刺时不能向前走入地刺。
            out = static_cast<uint8_t>(sf::BTN_UP | ((s.jumpPlanKind == 2) ? dirBit : 0));
        }
        suppressSkill = true;
    } else {
        // 地面按 S 会从单向平台下落；下方有地刺时禁止按 S。
        if ((out & sf::BTN_DOWN) != 0 && self.onGround != 0 && SpikeBelowActor(world, self)) {
            out = static_cast<uint8_t>(out & ~sf::BTN_DOWN);
            suppressSkill = true;
        }

        if (ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f)) {
            // 已经踏入地刺：立即向最近的安全水平方向逃离。
            const int escapeDir = SpikeEscapeDir(world, self);
            out = (escapeDir > 0) ? static_cast<uint8_t>(sf::BTN_RIGHT)
                                  : ((escapeDir < 0) ? static_cast<uint8_t>(sf::BTN_LEFT) : 0);
            suppressSkill = true;
            s.stuckTicks = 0;
        } else {
            const int moveDir = ((out & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                                ((out & sf::BTN_LEFT) != 0 ? 1 : 0);
            bool handled = false;
            if (moveDir != 0 && WouldEnterSpikeAhead(world, self, moveDir, kSpikeLookahead)) {
                float reach = 0.0f;
                if (CanJumpOverSpike(world, self, moveDir, reach)) {
                    // 地刺较窄：原地蓄力后跳过去。
                    StartJumpPlan(s, tick, moveDir, 1);
                    out = sf::BTN_UP;
                    suppressSkill = true;
                    s.stuckTicks = 0;
                    handled = true;
                } else {
                    // 地刺太宽/无法安全落地：停在安全距离，不硬闯。
                    out = 0;
                    suppressSkill = true;
                    s.stuckTicks = 0;
                    handled = true;
                }
            }
            if (!handled) {
                const bool wantsHorizontal = (out & (sf::BTN_LEFT | sf::BTN_RIGHT)) != 0;
                if (self.onGround != 0 && wantsHorizontal && std::fabs(self.vel.x) < 10.0f) {
                    ++s.stuckTicks;
                } else {
                    s.stuckTicks = 0;
                }
                if (s.stuckTicks > 14 && moveDir != 0) {
                    const bool corridorClear =
                        !SpikeInGroundCorridor(world, self, moveDir, 200.0f) &&
                        !SpikeBelowActor(world, self);
                    if (corridorClear) {
                        StartJumpPlan(s, tick, moveDir, 2);
                        out = static_cast<uint8_t>(sf::BTN_UP |
                                                   ((moveDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT));
                        suppressSkill = true;
                    }
                    s.stuckTicks = 0;
                }
            }
        }
    }

    // 4) 技能边沿按键：前一行基方向必须与决策一致，且未因危险/跳跃被覆盖。
    if (s.pendingSkillPressTick == tick && s.pendingSkillPressBits != 0) {
        const uint8_t directionMask =
            static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
        const uint8_t outBase = static_cast<uint8_t>(out & directionMask);
        const uint8_t expectedBase = static_cast<uint8_t>(s.activeBase & directionMask);
        if (!suppressSkill && outBase == expectedBase) {
            uint8_t fire = 0;
            // StepSkillInput 本 tick 会先递减冷却再判定 == 0。
            if ((s.pendingSkillPressBits & sf::BTN_DASH) != 0 && self.skillCooldown <= 1) {
                fire |= sf::BTN_DASH;
            }
            if ((s.pendingSkillPressBits & sf::BTN_ULT) != 0 && self.ultimateCooldown <= 1) {
                fire |= sf::BTN_ULT;
            }
            out = static_cast<uint8_t>(out | fire);
        }
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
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
        info->actorSize != sizeof(sf::Actor) ||
        info->tickRate != static_cast<uint32_t>(sf::TICK_RATE)) {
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
