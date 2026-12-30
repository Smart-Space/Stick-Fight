#pragma once

// bot_master 专用驱动。
//
// 驱动力争做到：精准瞄准/弹道预判、高攻击欲望、可用的危险规避、
// 全图寻路（含跳台/下落/尖刺跨越）以及队友协同围猎。
// 只读 World，不修改模拟状态；随机仅来自句柄内的确定性 xorshift32。

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "bot_master/master_intent.h"
#include "sim/bot_api.h"
#include "sim/skill/skill.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"

namespace bot_master_driver {

// --- 基础常量 ---------------------------------------------------------------
constexpr int kHeadlessReactionTicks = 12;
constexpr int kJumpChargeTimeoutTicks = 95;
constexpr int kNavMaxNodes = sf::MAP_MAX_W * sf::MAP_MAX_H + sf::MAX_MAP_ENTITIES * 3;
constexpr int kPathMaxSteps = 160;
constexpr uint8_t kEdgeNone = 0;
constexpr uint8_t kEdgeWalk = 1;
constexpr uint8_t kEdgeJump = 2;
constexpr uint8_t kEdgeDrop = 3;
constexpr uint8_t kEdgePortal = 4;
constexpr uint8_t kJumpHop = 1;
constexpr uint8_t kJumpPath = 2;
constexpr float kEdgeSafeMargin = 26.0f; // 直战时与悬空边缘保持的安全距离
constexpr int kForceAimMaxTicks = 3;
constexpr float kAheadObstacleRange = 58.0f; // 前方可起跳障碍的触发距离

// bot_master 专用驱动的收尾调参（不影响 bot_advance2）。
// 全局收紧保持距离：让双方更早进入普攻/技能命中区并持续施压，避免远距离来回拉扯。
constexpr float kMasterRangeScale = 0.65f;
// 后撤/规避不再无限逃跑，只退到 1.25 倍保持距离后停下继续瞄准和放技能，防止超时。
constexpr float kMasterEvadeHoldMul = 1.25f;
// 收尾模式：领先超过该血量时进一步压近距离（把领先优势转成击杀）。
constexpr float kMasterFinishLeadHp = 20.0f;
constexpr float kMasterFinishHoldMul = 0.8f;

enum JumpPhase : uint8_t {
    JUMP_IDLE = 0,
    JUMP_CHARGE = 1,
    JUMP_AIR = 2,
    JUMP_DROP = 3,
};

// --- 确定性 RNG 与数学工具 --------------------------------------------------
uint32_t NextRandom(uint32_t& state) {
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

float Random01(uint32_t& state) {
    return static_cast<float>(NextRandom(state) & 0xFFFFFFu) / 16777216.0f;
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

sf::Vec2 DirFromAngle(float angle) {
    return {std::cos(angle), std::sin(angle)};
}

float AngleOf(sf::Vec2 v) {
    return std::atan2(v.y, v.x);
}

// --- 路径/状态结构（全部 POD） ----------------------------------------------
struct BotPathStep {
    float px = 0.0f;
    float py = 0.0f;
    int8_t tx = -1;
    int8_t ty = -1;
    int8_t dynEntity = -1;
    int8_t portal = -1;
    uint8_t edge = kEdgeNone;
    float exitX = 0.0f;
    float exitY = 0.0f;
};

struct BotState {
    int actorIndex = 0;
    uint32_t rng = 0x9E3779B9u;
    int defaultReactionTicks = kHeadlessReactionTicks;
    int targetIndex = -1;
    int nextDecisionTick = 0;
    uint8_t prevOut = 0;

    // 参数/节奏缓存。
    int reactionTicks = kHeadlessReactionTicks;
    int decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    float aimNoise = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    int useSkills = 1;
    float aimJitter = 0.0f;
    int jitterRefreshTick = -1;

    // 战斗节奏。
    int forceAimTicks = 0;

    // 跳跃计划。
    uint8_t jumpPhase = JUMP_IDLE;
    uint8_t jumpKind = 0;
    int jumpStartTick = -1;
    int jumpHoldRemain = 0;
    float jumpTargetX = 0.0f;
    float jumpTargetFeetY = 0.0f;
    bool jumpAdvanced = false;
    int jumpPlannedHold = -1;

    // 寻路状态。
    BotPathStep path[kPathMaxSteps];
    int pathCount = 0;
    int pathIndex = 0;
    int pathProgressTick = -1;
    int pathReplanTick = -1;
    int navThinkTick = -1;
    int unreachableUntilTick = -1;
    int pathTargetIndex = -1;
    float pathGoalX = 0.0f;
    float pathGoalY = 0.0f;

    // 导航节点缓存（按需重建）。
    int navCount = 0;
    int navStaticCount = 0;
    int navTick = -1;
    int8_t navTx[kNavMaxNodes] = {};
    int8_t navTy[kNavMaxNodes] = {};
    int8_t navDyn[kNavMaxNodes] = {};
    float navDynPx[sf::MAX_MAP_ENTITIES * 3] = {};
    float navDynPy[sf::MAX_MAP_ENTITIES * 3] = {};
    uint32_t navColMask[sf::MAP_MAX_W] = {};
    int16_t nodeAt[sf::MAP_MAX_H][sf::MAP_MAX_W] = {};

    // 辅助计时。
    int stuckTicks = 0;
    float lastPosX = 0.0f;
    float lastPosY = 0.0f;

    // --- v2 导航/战斗状态（全部 POD，随句柄保存） ---------------------------
    uint32_t navStaticSig = 0u;
    bool navStaticValid = false;
    int pathActive = 0;
    int pathGoalType = 0;
    float pathGoalTol = 30.0f;
    int pathExplicitGoal = 0;

    int focusTarget = -1;
    int flankSide = 0;
    float flankMag = 0.0f;

    int sweepTimer = 0;
    int sweepSign = 1;
    int bracePhase = 0;

    uint8_t pendingSkillMask = 0; // bit0 小技能瞄准中，bit1 大招瞄准中
    int pendingSkillTicks = 0;
    uint8_t pendingAimButton = 0;
    uint8_t lastFireBits = 0;
    int lastSkillCastTick = -1000;

    int navRepathReason = 0;
    int lastPathTick = -1000;
    int unreachableCount = 0;
    int threatEscapeUntil = -1;
    int threatEscapeAxis = 0;
    int airSteerTarget = 0;
    float airSteerX = 0.0f;
    int airEscapeDir = 0;
    int airEscapeUntil = -1;
    int8_t pathPortalEntry = -1;
    bool pathPortalTeleported = false;
};

inline float NavNodeX(const BotState& s, int index) {
    if (index >= s.navStaticCount) {
        return s.navDynPx[index - s.navStaticCount];
    }
    return (static_cast<float>(s.navTx[index]) + 0.5f) *
           static_cast<float>(sf::TILE_SIZE);
}

inline float NavNodeY(const BotState& s, int index) {
    if (index >= s.navStaticCount) {
        return s.navDynPy[index - s.navStaticCount];
    }
    return static_cast<float>((static_cast<int>(s.navTy[index]) + 1) * sf::TILE_SIZE) +
           sf::ACTOR_HALF_H;
}

// --- 世界/地形查询辅助（只读、确定性） --------------------------------------
bool SolidAt(const sf::World& world, int tx, int ty) {
    if (tx < 0 || tx >= world.map.width) {
        return true;
    }
    if (ty < 0) {
        return true;
    }
    if (ty >= world.map.height) {
        return false;
    }
    return world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0;
}

bool SupportTileAt(const sf::World& world, int tx, int ty) {
    if (tx < 0 || tx >= world.map.width || ty < 0 || ty >= world.map.height) {
        return false;
    }
    return world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0;
}

inline bool RectOverlapsSolid(const sf::World& world, float minX, float minY, float maxX,
                              float maxY, bool includeOneWay = true) {
    const sf::TileMap& map = world.map;
    if (map.width <= 0 || map.height <= 0) {
        return false;
    }
    constexpr float kTile = static_cast<float>(sf::TILE_SIZE);
    constexpr float kInvTile = 1.0f / static_cast<float>(sf::TILE_SIZE);
    const float mapW = static_cast<float>(map.width) * kTile;
    const float mapH = static_cast<float>(map.height) * kTile;
    // 范围完全在右/上/左/下外侧时无需进入格点换算。
    if (maxX <= 0.0f || maxY <= 0.0f || minX >= mapW || minY >= mapH) {
        return false;
    }
    // 坐标已裁剪到非负区域；floor(v / 32) 与乘以 2 的幂倒数完全等价。
    int tx0 = (minX <= 0.0f) ? 0 : static_cast<int>(minX * kInvTile);
    int tx1 = (maxX >= mapW) ? (map.width - 1) : static_cast<int>(maxX * kInvTile);
    int ty0 = (minY <= 0.0f) ? 0 : static_cast<int>(minY * kInvTile);
    int ty1 = (maxY >= mapH) ? (map.height - 1) : static_cast<int>(maxY * kInvTile);
    // 边界恰好落在格线上时，按严格重叠语义剔除空接触的边界列/行。
    if (tx0 <= tx1 && !(maxX > static_cast<float>(tx0) * kTile &&
                        minX < static_cast<float>(tx0 + 1) * kTile)) {
        ++tx0;
    }
    if (tx1 >= tx0 && !(maxX > static_cast<float>(tx1) * kTile &&
                        minX < static_cast<float>(tx1 + 1) * kTile)) {
        --tx1;
    }
    if (ty0 <= ty1 && !(maxY > static_cast<float>(ty0) * kTile &&
                        minY < static_cast<float>(ty0 + 1) * kTile)) {
        ++ty0;
    }
    if (ty1 >= ty0 && !(maxY > static_cast<float>(ty1) * kTile &&
                        minY < static_cast<float>(ty1 + 1) * kTile)) {
        --ty1;
    }
    if (tx0 > tx1 || ty0 > ty1) {
        return false;
    }
    // 用 TileMap 的逐列行位图一次判断整段行范围，避免逐格扫描与分支。
    const uint32_t rowMask =
        ((1u << static_cast<unsigned>(ty1 + 1)) - 1u) &
        ~((1u << static_cast<unsigned>(ty0)) - 1u);
    if (includeOneWay) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (((map.solidRowsByColumn[tx] | map.oneWayRowsByColumn[tx]) & rowMask) != 0u) {
                return true;
            }
        }
    } else {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if ((map.solidRowsByColumn[tx] & rowMask) != 0u) {
                return true;
            }
        }
    }
    return false;
}

bool BodyBlockedAt(const sf::World& world, float x, float y, float shrink = 2.0f) {
    const float halfW = sf::ACTOR_HALF_W - shrink;
    const float halfH = sf::ACTOR_HALF_H - shrink;
    return RectOverlapsSolid(world, x - halfW, y - halfH, x + halfW, y + halfH);
}

bool ActorBoxHitsSpikeAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(e, sf::Vec2{cx, cy}, sf::Vec2{halfW, halfH})) {
            return true;
        }
    }
    return false;
}

bool BoxHitsSpikeBox(const sf::World& world, float cx, float cy, float halfW, float halfH) {
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(e, sf::Vec2{cx, cy}, sf::Vec2{halfW, halfH})) {
            return true;
        }
    }
    return false;
}

// 一次扫描同时得到尖刺/弹簧/虫洞重叠位掩码（bit0=尖刺，bit1=弹簧，bit2=虫洞）。
// 多个调用点原本对同一位置各扫一遍地图实体列表；同 pad 时合并为单次扫描。
inline uint8_t ActorBoxHazardMaskAt(const sf::World& world, float cx, float cy, float pad) {
    const sf::Vec2 center{cx, cy};
    const sf::Vec2 half{sf::ACTOR_HALF_W + pad, sf::ACTOR_HALF_H + pad};
    uint8_t mask = 0u;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        uint8_t bit = 0u;
        if (e.type == sf::MAP_ENTITY_SPIKE) {
            bit = 1u;
        } else if (e.type == sf::MAP_ENTITY_SPRING) {
            bit = 2u;
        } else if (e.type == sf::MAP_ENTITY_WORMHOLE) {
            bit = 4u;
        } else {
            continue;
        }
        if ((mask & bit) != 0u) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(e, center, half)) {
            mask = static_cast<uint8_t>(mask | bit);
            if (mask == 7u) {
                break;
            }
        }
    }
    return mask;
}

bool RotatingBoardTopAt(const sf::World& world, const sf::MapEntity& e, float x, float feetY,
                        float tol) {
    (void)world;
    const float c = std::cos(e.angle);
    const float s = std::sin(e.angle);
    const sf::Vec2 center{(e.min.x + e.max.x) * 0.5f, (e.min.y + e.max.y) * 0.5f};
    // 板的局部坐标：x 轴沿板长，y 轴为正面法向。
    const sf::Vec2 rel{x - center.x, feetY - center.y};
    const float localX = rel.x * c + rel.y * s;
    const float localY = -rel.x * s + rel.y * c;
    const float hx = e.halfExtents.x + sf::ACTOR_HALF_W * 0.2f;
    const float hy = e.halfExtents.y;
    if (std::fabs(localX) > hx + 4.0f) {
        return false;
    }
    if (std::fabs(localY - hy) <= tol) {
        return true;
    }
    return false;
}

bool HasSupportAtX(const sf::World& world, float x, float feetY, float tolerance) {
    const int tx = static_cast<int>(std::floor(x / static_cast<float>(sf::TILE_SIZE)));
    if (tx >= 0 && tx < world.map.width) {
        const int tyC = static_cast<int>(std::floor(feetY / static_cast<float>(sf::TILE_SIZE)));
        for (int ty = tyC - 1; ty <= tyC + 1; ++ty) {
            if (ty < 0 || ty >= world.map.height) {
                continue;
            }
            if (!SupportTileAt(world, tx, ty)) {
                continue;
            }
            const float top = static_cast<float>((ty + 1) * sf::TILE_SIZE);
            if (std::fabs(top - feetY) <= tolerance) {
                return true;
            }
        }
    }
    // 只遍历确实存在的移动平台/旋转板位图，避免对弹簧/尖刺等实体逐个筛选。
    uint32_t entityBits =
        world.map.movingPlatformMask | world.map.rotatingBoardMask;
    while (entityBits != 0u) {
        const int i = static_cast<int>(std::countr_zero(entityBits));
        entityBits &= entityBits - 1u;
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        if (e.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
            if (x >= e.min.x - 2.0f && x <= e.max.x + 2.0f &&
                std::fabs(e.max.y - feetY) <= tolerance + 4.0f) {
                return true;
            }
        } else if (e.type == sf::MAP_ENTITY_ROTATING_BOARD) {
            if (RotatingBoardTopAt(world, e, x, feetY, tolerance + 4.0f)) {
                return true;
            }
        }
    }
    return false;
}

bool HasSupportAt(const sf::World& world, const sf::Actor& self, float x, float tolerance) {
    return HasSupportAtX(world, x, self.pos.y - sf::ACTOR_HALF_H, tolerance);
}

float TopSupportBelow(const sf::World& world, float x, float fromY, float minY) {
    const int mapW = world.map.width;
    const int mapH = world.map.height;
    if (mapW <= 0 || mapH <= 0) {
        return -1e30f;
    }
    const int tx = std::max(0, std::min(mapW - 1,
                                        static_cast<int>(std::floor(x / static_cast<float>(sf::TILE_SIZE)))));
    const int tyStart = std::min(mapH - 1,
                                 static_cast<int>(std::floor(fromY / static_cast<float>(sf::TILE_SIZE))));
    const int tyEnd =
        std::max(0, static_cast<int>(std::floor(minY / static_cast<float>(sf::TILE_SIZE))));
    if (tyStart >= tyEnd && tyEnd < 32) {
        const int hi = std::min(tyStart, 31);
        const int lo = tyEnd;
        if (lo <= hi) {
            // 行位图直接定位最高支撑格，替代逐格向下扫描。
            const uint32_t lowMask = (lo == 0) ? 0u : ((1u << static_cast<unsigned>(lo)) - 1u);
            const uint32_t highMask =
                (hi >= 31) ? 0xFFFFFFFFu : ((1u << static_cast<unsigned>(hi + 1)) - 1u);
            const uint32_t rowMask = highMask & ~lowMask;
            const uint32_t rows =
                (world.map.solidRowsByColumn[tx] | world.map.oneWayRowsByColumn[tx]) & rowMask;
            if (rows != 0u) {
                const int ty = 31 - std::countl_zero(rows);
                return static_cast<float>((ty + 1) * sf::TILE_SIZE);
            }
        }
    }
    uint32_t entityBits = world.map.movingPlatformMask;
    while (entityBits != 0u) {
        const int i = static_cast<int>(std::countr_zero(entityBits));
        entityBits &= entityBits - 1u;
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        if (x >= e.min.x && x <= e.max.x && e.max.y <= fromY + 2.0f) {
            const float top = e.max.y;
            if (top >= minY) {
                return top;
            }
        }
    }
    return -1e30f;
}

int SpikeEscapeDir(const sf::World& world, const sf::Actor& self) {
    for (float d = 4.0f; d <= 280.0f; d += 4.0f) {
        const float rightX = self.pos.x + d;
        if (!ActorBoxHitsSpikeAt(world, rightX, self.pos.y, 2.0f) &&
            !BodyBlockedAt(world, rightX, self.pos.y) &&
            HasSupportAtX(world, rightX, self.pos.y - sf::ACTOR_HALF_H, 14.0f)) {
            return 1;
        }
        const float leftX = self.pos.x - d;
        if (!ActorBoxHitsSpikeAt(world, leftX, self.pos.y, 2.0f) &&
            !BodyBlockedAt(world, leftX, self.pos.y) &&
            HasSupportAtX(world, leftX, self.pos.y - sf::ACTOR_HALF_H, 14.0f)) {
            return -1;
        }
    }
    return (self.facing >= 0) ? -1 : 1;
}

bool SpikeAlongPath(const sf::World& world, const sf::Actor& self, sf::Vec2 dir, float length) {
    const int steps = std::max(1, static_cast<int>(std::ceil(length / 10.0f)));
    for (int i = 0; i <= steps; ++i) {
        const float t = length * static_cast<float>(i) / static_cast<float>(steps);
        if (ActorBoxHitsSpikeAt(world, self.pos.x + dir.x * t, self.pos.y + dir.y * t, 1.0f)) {
            return true;
        }
    }
    return false;
}

float PointSegmentDistanceSq(sf::Vec2 p, sf::Vec2 a, sf::Vec2 b) {
    const sf::Vec2 ab{b.x - a.x, b.y - a.y};
    const float lenSq = ab.x * ab.x + ab.y * ab.y;
    float t = 0.0f;
    if (lenSq > 1e-8f) {
        t = ((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / lenSq;
        t = sf::Clamp(t, 0.0f, 1.0f);
    }
    const float dx = p.x - (a.x + ab.x * t);
    const float dy = p.y - (a.y + ab.y * t);
    return dx * dx + dy * dy;
}

// --- 武器定位与技能表 -------------------------------------------------------
struct JumpArc {
    float reach = 0.0f;
    float apex = 0.0f;
    float airSeconds = 0.0f;
};

JumpArc EstimateJumpArc(const sf::World& world) {
    JumpArc arc{};
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float jumpVel = std::max(50.0f, t.jumpVel);
    const float holdMul = sf::Clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float moveSpeed = std::max(10.0f, t.moveSpeed);
    const float airAccel = std::max(10.0f, t.airAccel);
    const float riseTime = jumpVel / (gravity * holdMul);
    arc.apex = 0.5f * jumpVel * riseTime;
    const float fallTime = std::sqrt(std::max(0.0f, 2.0f * arc.apex / gravity));
    const float airTime = riseTime + fallTime;
    const float accelTime = std::min(airTime, moveSpeed / airAccel);
    arc.airSeconds = airTime;
    arc.reach = moveSpeed * std::max(0.0f, airTime - 0.5f * accelTime) * 0.94f;
    return arc;
}

float PreferredRange(sf::WeaponKind kind) {
    switch (kind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
    case sf::WeaponKind::Magnet:
    case sf::WeaponKind::Bomb:
        return 140.0f;
    case sf::WeaponKind::Bow:
        return 165.0f;
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
    case sf::WeaponKind::PlayingCard:
    case sf::WeaponKind::Shuriken:
        return 140.0f;
    case sf::WeaponKind::RuyiStaff:
        return 54.0f;
    case sf::WeaponKind::MagicWand:
        return 50.0f;
    case sf::WeaponKind::IceCone:
        return 42.0f;
    case sf::WeaponKind::Trident:
        return 46.0f;
    case sf::WeaponKind::Brush:
        return 64.0f;
    case sf::WeaponKind::Shield:
        return 34.0f;
    case sf::WeaponKind::Hammer:
        return 38.0f;
    case sf::WeaponKind::MeteorHammer:
        return 58.0f;
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    default:
        return 34.0f;
    }
}

bool IsMeleeContactKind(sf::WeaponKind kind) {
    switch (kind) {
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    case sf::WeaponKind::RuyiStaff:
    case sf::WeaponKind::MagicWand:
    case sf::WeaponKind::IceCone:
    case sf::WeaponKind::Trident:
    case sf::WeaponKind::Hammer:
    case sf::WeaponKind::MeteorHammer:
    case sf::WeaponKind::Shield:
    case sf::WeaponKind::Brush:
        return true;
    default:
        return false;
    }
}

bool IsRangedWeaponKind(sf::WeaponKind kind) {
    return kind != sf::WeaponKind::Generic && !IsMeleeContactKind(kind);
}

// 远程技能大多沿当前武器姿态角（weaponPose.angle）出膛，而不是沿手臂方向；
// 校验与瞄准时使用该实际武器指向，避免摆臂/转身过程中打偏。
sf::Vec2 ActualWeaponAimDir(const sf::Actor& self) {
    return DirFromAngle(self.weaponPose.angle);
}

struct SkillRangeProfile {
    bool valid = false;
    bool ring = false;
    float minAlong = 0.0f;
    float maxAlong = 0.0f;
    float tol = 0.0f;
    float spread = 0.0f;
    float ringMin = 0.0f;
    float ringMax = 0.0f;
};

SkillRangeProfile GetSkillProfile(sf::WeaponKind kind, bool ultimate) {
    SkillRangeProfile p{};
    p.valid = true;
    if (!ultimate) {
        switch (kind) {
        case sf::WeaponKind::Katana:
            p.minAlong = 32.0f; p.maxAlong = 132.0f; p.tol = 34.0f; return p;
        case sf::WeaponKind::Lightsaber:
            p.minAlong = 45.0f; p.maxAlong = 340.0f; p.tol = 44.0f; return p;
        case sf::WeaponKind::RuyiStaff:
            p.minAlong = 38.0f; p.maxAlong = 235.0f; p.tol = 42.0f; return p;
        case sf::WeaponKind::MagicWand:
            p.minAlong = 28.0f; p.maxAlong = 360.0f; p.tol = 54.0f; return p;
        case sf::WeaponKind::IceCone:
            p.minAlong = 42.0f; p.maxAlong = 420.0f; p.tol = 40.0f; return p;
        case sf::WeaponKind::Trident:
            p.minAlong = 42.0f; p.maxAlong = 560.0f; p.tol = 40.0f; return p;
        case sf::WeaponKind::Bow:
            p.minAlong = 52.0f; p.maxAlong = 720.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Pistol:
            p.minAlong = 38.0f; p.maxAlong = 420.0f; p.tol = 32.0f; return p;
        case sf::WeaponKind::AK47:
            p.minAlong = 42.0f; p.maxAlong = 700.0f; p.tol = 34.0f; return p;
        case sf::WeaponKind::Laser:
            p.minAlong = 38.0f; p.maxAlong = 600.0f; p.tol = 34.0f; return p;
        case sf::WeaponKind::ThrowingKnife:
            p.minAlong = 42.0f; p.maxAlong = 500.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Shuriken:
            p.minAlong = 42.0f; p.maxAlong = 500.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::PlayingCard:
            p.minAlong = 42.0f; p.maxAlong = 460.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Brush:
            p.minAlong = 42.0f; p.maxAlong = 460.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Magnet:
            p.minAlong = 42.0f; p.maxAlong = 1000.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Boomerang:
            p.minAlong = 42.0f; p.maxAlong = 650.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::Shield:
            p.minAlong = 36.0f; p.maxAlong = 520.0f; p.tol = 38.0f; return p;
        case sf::WeaponKind::Hammer:
            p.minAlong = 38.0f; p.maxAlong = 600.0f; p.tol = 36.0f; return p;
        case sf::WeaponKind::MeteorHammer:
            p.minAlong = 42.0f; p.maxAlong = 600.0f; p.tol = 37.0f; return p;
        case sf::WeaponKind::PoisonJar:
            p.minAlong = 42.0f; p.maxAlong = 420.0f; p.tol = 34.0f; return p;
        case sf::WeaponKind::Bomb:
            p.minAlong = 42.0f; p.maxAlong = 380.0f; p.tol = 36.0f; return p;
        default:
            p.valid = false;
            return p;
        }
    }
    switch (kind) {
    case sf::WeaponKind::Katana:
    case sf::WeaponKind::Lightsaber:
    case sf::WeaponKind::RuyiStaff:
    case sf::WeaponKind::MagicWand:
    case sf::WeaponKind::IceCone:
    case sf::WeaponKind::Brush:
    case sf::WeaponKind::Trident:
        p.minAlong = 55.0f; p.maxAlong = 430.0f; p.tol = 44.0f; p.spread = 0.34f; return p;
    case sf::WeaponKind::Bow:
        p.minAlong = 60.0f; p.maxAlong = 700.0f; p.tol = 38.0f; p.spread = 0.25f; return p;
    case sf::WeaponKind::Pistol:
        p.minAlong = 48.0f; p.maxAlong = 380.0f; p.tol = 44.0f; return p;
    case sf::WeaponKind::AK47:
        p.minAlong = 52.0f; p.maxAlong = 680.0f; p.tol = 36.0f; p.spread = 0.12f; return p;
    case sf::WeaponKind::Laser:
        p.minAlong = 50.0f; p.maxAlong = 900.0f; p.tol = 36.0f; return p;
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
    case sf::WeaponKind::PlayingCard:
    case sf::WeaponKind::Shuriken:
    case sf::WeaponKind::MeteorHammer:
        p.minAlong = 50.0f; p.maxAlong = 650.0f; p.tol = 37.0f; p.spread = 0.25f; return p;
    case sf::WeaponKind::Magnet:
        p.minAlong = 42.0f; p.maxAlong = 1000.0f; p.tol = 44.0f; p.spread = 0.25f; return p;
    case sf::WeaponKind::Shield:
        p.ring = true; p.ringMin = 22.0f; p.ringMax = 225.0f; return p;
    case sf::WeaponKind::Hammer:
        p.minAlong = 45.0f; p.maxAlong = 650.0f; p.tol = 38.0f; return p;
    case sf::WeaponKind::PoisonJar:
        p.minAlong = 48.0f; p.maxAlong = 420.0f; p.tol = 42.0f; return p;
    case sf::WeaponKind::Bomb:
        p.minAlong = 48.0f; p.maxAlong = 320.0f; p.tol = 42.0f; p.spread = 0.20f; return p;
    default:
        p.valid = false;
        return p;
    }
}

float SkillTravelTicks(sf::WeaponKind kind, bool ultimate, float dist) {
    const float d = std::max(0.0f, dist);
    switch (kind) {
    case sf::WeaponKind::Katana:
        return ultimate ? d / 300.0f * 60.0f : d / 560.0f * 60.0f;
    case sf::WeaponKind::Lightsaber:
        return ultimate ? d / 300.0f * 60.0f : d / 430.0f * 60.0f;
    case sf::WeaponKind::RuyiStaff:
        return ultimate ? d / 300.0f * 60.0f : 4.0f;
    case sf::WeaponKind::MagicWand:
        return ultimate ? d / 300.0f * 60.0f : 4.0f;
    case sf::WeaponKind::IceCone:
        return ultimate ? d / 300.0f * 60.0f : d / 1250.0f * 60.0f;
    case sf::WeaponKind::Trident:
        return ultimate ? d / 300.0f * 60.0f : d / 700.0f * 60.0f;
    case sf::WeaponKind::Bow:
        return ultimate ? std::max(6.0f, d / 900.0f * 60.0f)
                        : std::max(4.0f, d / 760.0f * 60.0f);
    case sf::WeaponKind::Pistol:
        return ultimate ? std::max(6.0f, d / 390.0f * 60.0f)
                        : std::max(2.0f, d / 520.0f * 60.0f);
    case sf::WeaponKind::AK47:
        return ultimate ? std::max(4.0f, d / 780.0f * 60.0f)
                        : std::max(2.0f, d / 1500.0f * 60.0f);
    case sf::WeaponKind::Laser:
        return ultimate ? 26.0f : 2.0f;
    case sf::WeaponKind::ThrowingKnife:
        return std::max(3.0f, d / 640.0f * 60.0f);
    case sf::WeaponKind::Shuriken:
        return ultimate ? std::max(3.0f, d / 560.0f * 60.0f)
                        : std::max(3.0f, d / 640.0f * 60.0f);
    case sf::WeaponKind::Boomerang:
        return std::max(3.0f, d / 620.0f * 60.0f);
    case sf::WeaponKind::PlayingCard:
        return std::max(2.0f, d / 780.0f * 60.0f);
    case sf::WeaponKind::Brush:
        return ultimate ? d / 300.0f * 60.0f : std::max(2.0f, d / 720.0f * 60.0f);
    case sf::WeaponKind::Magnet:
        return ultimate ? std::max(6.0f, d / 560.0f * 60.0f + 4.0f)
                        : std::max(4.0f, d / 600.0f * 60.0f);
    case sf::WeaponKind::Shield:
        return ultimate ? 18.0f : std::max(3.0f, d / 640.0f * 60.0f);
    case sf::WeaponKind::Hammer:
        return ultimate ? 26.0f : std::max(3.0f, d / 620.0f * 60.0f);
    case sf::WeaponKind::MeteorHammer:
        return ultimate ? std::max(3.0f, d / 680.0f * 60.0f)
                        : std::max(3.0f, d / 620.0f * 60.0f);
    case sf::WeaponKind::PoisonJar:
        return ultimate ? std::max(5.0f, d / 500.0f * 60.0f)
                        : std::max(3.0f, d / 600.0f * 60.0f);
    case sf::WeaponKind::Bomb:
        return ultimate ? std::max(5.0f, d / 540.0f * 60.0f)
                        : std::max(3.0f, d / 620.0f * 60.0f);
    default:
        return 4.0f;
    }
}

int SmallSkillDamageEstimate(const sf::Actor& self) {
    int best = 0;
    for (int i = 0; i < self.weaponSkills.smallCount && i < sf::MAX_WEAPON_SMALL_SKILLS; ++i) {
        if (self.weaponSkills.small[i].damage > best) {
            best = self.weaponSkills.small[i].damage;
        }
        if (self.weaponSkills.small[i].altDamage > best) {
            best = self.weaponSkills.small[i].altDamage;
        }
    }
    return (best > 0) ? best : 8;
}

int UltimateSkillDamageEstimate(const sf::Actor& self) {
    return (self.weaponSkills.ultimateDamage > 0) ? self.weaponSkills.ultimateDamage : 12;
}

// --- 目标/瞄准/危险度辅助 ---------------------------------------------------
int FindTarget(const sf::World& world, int selfIndex, uint8_t targetMode = 0) {
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS) {
        return -1;
    }
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    if (targetMode == sf::kMasterTargetNearest && selfIndex != 0) {
        const sf::Actor& player = world.actors[0];
        if (player.active != 0 && player.dead == 0 && world.match.actorTeam[0] != selfTeam) {
            return 0;
        }
    }
    const sf::Vec2 selfPos = world.actors[selfIndex].pos;
    int best = -1;
    float bestD2 = 1e30f;
    int bestHp = 0x7fffffff;
    int bestThreat = -1000000;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 || world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        const float dx = other.pos.x - selfPos.x;
        const float dy = other.pos.y - selfPos.y;
        const float d2 = dx * dx + dy * dy;
        int threat = 0;
        bool take = false;
        if (targetMode == sf::kMasterTargetLowestHp) {
            if (other.hp < bestHp || (other.hp == bestHp && d2 < bestD2)) {
                take = true;
            }
        } else if (targetMode == sf::kMasterTargetHighestThreat) {
            threat = (IsMeleeContactKind(other.weaponKind) ? 0 : 1000) + other.weaponDmg;
            if (threat > bestThreat || (threat == bestThreat && d2 < bestD2)) {
                take = true;
            }
        } else {
            if (d2 < bestD2) {
                take = true;
            }
        }
        if (take) {
            best = j;
            bestD2 = d2;
            bestHp = other.hp;
            bestThreat = threat;
        }
    }
    return best;
}

sf::Vec2 PredictTargetPos(const sf::World& world, const sf::Actor& target, float leadTicks) {
    const float sec = std::max(0.0f, leadTicks) * sf::DT * sf::MotionScale(world.tune);
    sf::Vec2 p{target.pos.x + target.vel.x * sec, target.pos.y + target.vel.y * sec};
    if (target.onGround == 0) {
        const float g = std::max(50.0f, world.tune.gravity);
        p.y -= 0.5f * g * sec * sec;
    } else {
        p.y = target.pos.y;
    }
    const float minX = sf::ACTOR_HALF_W;
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    p.x = sf::Clamp(p.x, minX, maxX);
    const float supportTop = TopSupportBelow(world, p.x, target.pos.y, target.pos.y - 560.0f);
    if (supportTop > -1.0e20f) {
        const float minCenterY = supportTop + sf::ACTOR_HALF_H;
        if (target.onGround != 0 && p.y < minCenterY) {
            p.y = minCenterY;
        }
    }
    p.y = sf::Clamp(p.y, sf::ACTOR_HALF_H, maxY);
    return p;
}

// 技能弹种分支（按武器概率加权）：用于提前量、抛物线重力补偿与实际弹道命中判定。
struct SkillShotBranch {
    float speed = 0.0f;
    float gravity = 0.0f;
    float hitPad = 8.0f;
    float weight = 1.0f;
    float delay = 0.0f; // 从技能触发到该弹体离膛的延迟秒数
    float maxDistance = 0.0f; // 弹体最大飞行距离，0 表示不单独限制
};

float SkillFirstBranchProbability(const sf::Actor& self, float fallback) {
    if (self.weaponSkills.smallCount > 0) {
        const float p = self.weaponSkills.small[0].probability;
        if (p > 0.0f && p <= 100.0f) {
            return sf::Clamp(p / 100.0f, 0.0f, 1.0f);
        }
    }
    return fallback;
}

int SkillShotBranches(const sf::Actor& self, bool ultimate, SkillShotBranch out[4]) {
    auto Set = [&](int& n, float speed, float gravity, float pad, float weight,
                   float maxDistance = 0.0f) {
        if (n < 4 && weight > 0.001f) {
            out[n].speed = speed;
            out[n].gravity = gravity;
            out[n].hitPad = pad;
            out[n].weight = weight;
            out[n].delay = 0.0f;
            out[n].maxDistance = maxDistance;
            ++n;
        }
    };
    auto Set3 = [&](int& n, float speed, float gravity, float pad, float weight, float delay) {
        if (n < 3 && weight > 0.001f) {
            out[n].speed = speed;
            out[n].gravity = gravity;
            out[n].hitPad = pad;
            out[n].weight = weight;
            out[n].delay = delay;
            out[n].maxDistance = 0.0f;
            ++n;
        }
    };
    int n = 0;
    switch (self.weaponKind) {
    case sf::WeaponKind::AK47:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.80f);
            for (int bi = 0; bi < 3; ++bi) {
                Set3(n, 1500.0f, 0.0f, 6.0f, p / 3.0f, static_cast<float>(bi * 4) * sf::DT);
            }
            Set(n, 1500.0f, 0.0f, 6.0f, 1.0f - p);
        }
        break;
    case sf::WeaponKind::Pistol:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.70f);
            Set(n, 520.0f, 420.0f, 8.0f, p);
            Set(n, 1800.0f, 0.0f, 8.0f, 1.0f - p);
        } else {
            Set(n, 390.0f, 260.0f, 40.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Bow:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 760.0f, 380.0f, 5.0f, p);
            // 激光箭是即时折线判定，几乎无飞行延迟，不能按普通慢速弹体提前量瞄准。
            Set(n, 30000.0f, 0.0f, 5.0f, 1.0f - p);
        } else {
            Set(n, 30000.0f, 0.0f, 6.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::PoisonJar:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 540.0f, 480.0f, 10.0f, p);
            Set(n, 1600.0f, 0.0f, 8.0f, 1.0f - p);
        } else {
            Set(n, 500.0f, 400.0f, 34.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Bomb:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            // 炸弹/火花只有直接命中（或飞满射程/引信到期）才爆炸，
            // 爆炸半径不能当作近失也算直接命中的判定范围。
            Set(n, 520.0f, 520.0f, 9.0f, p);
            Set(n, 760.0f, 0.0f, 6.0f, 1.0f - p, 260.0f);
        } else {
            Set(n, 520.0f, 520.0f, 18.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Brush:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 720.0f, 0.0f, 12.0f, p);
            Set(n, 720.0f, 720.0f, 24.0f, 1.0f - p);
        } else {
            Set(n, 700.0f, 720.0f, 26.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Magnet:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 620.0f, 170.0f, 10.0f, p);
            Set(n, 560.0f, 0.0f, 8.0f, 1.0f - p);
        } else {
            Set(n, 560.0f, 0.0f, 10.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Shield:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 640.0f, 360.0f, 16.0f, p);
            Set(n, 175.0f, 0.0f, 36.0f, 1.0f - p);
        }
        break;
    case sf::WeaponKind::MeteorHammer:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 740.0f, 320.0f, 16.0f, p);
            Set(n, 620.0f, 260.0f, 12.0f, 1.0f - p);
        } else {
            Set(n, 680.0f, 0.0f, 14.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::IceCone:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.60f);
            Set(n, 1250.0f, 0.0f, 8.0f, p);
            Set(n, 760.0f, 0.0f, 15.0f, 1.0f - p);
        }
        break;
    case sf::WeaponKind::Trident:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.60f);
            Set(n, 780.0f, 0.0f, 18.0f, p, 260.0f);
            Set(n, 640.0f, 0.0f, 26.0f, 1.0f - p, 560.0f);
        } else {
            Set(n, 300.0f, 0.0f, 38.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Lightsaber:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.40f);
            Set(n, 430.0f, 0.0f, 20.0f, p);
            Set(n, 520.0f, 0.0f, 16.0f, 1.0f - p);
        }
        break;
    case sf::WeaponKind::Shuriken:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.50f);
            Set(n, 640.0f, 0.0f, 10.0f, p, 480.0f);
            Set(n, 620.0f, 0.0f, 15.0f, 1.0f - p, 200.0f);
        } else {
            Set(n, 560.0f, 0.0f, 14.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::ThrowingKnife:
        if (!ultimate) {
            Set(n, 640.0f, 0.0f, 10.0f, 1.0f);
        } else {
            Set(n, 640.0f, 0.0f, 9.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::Boomerang:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.60f);
            Set(n, 600.0f, 0.0f, 11.0f, p);
            Set(n, 520.0f, 0.0f, 21.0f, 1.0f - p);
        } else {
            Set(n, 640.0f, 0.0f, 10.0f, 1.0f);
        }
        break;
    case sf::WeaponKind::PlayingCard:
        if (!ultimate) {
            const float p = SkillFirstBranchProbability(self, 0.60f);
            Set(n, 780.0f, 0.0f, 8.0f, p);
            Set(n, 900.0f, 0.0f, 8.0f, 1.0f - p);
        } else {
            Set(n, 780.0f, 0.0f, 9.0f, 1.0f);
        }
        break;
    default:
        break;
    }
    return n;
}

sf::Vec2 PredictSkillAimPoint(const sf::World& world, const sf::Actor& self,
                              const sf::Actor& target, bool ultimate, float dist) {
    SkillShotBranch branches[4];
    const int n = SkillShotBranches(self, ultimate, branches);
    if (n <= 0) {
        const float lead = SkillTravelTicks(self.weaponKind, ultimate, dist);
        return PredictTargetPos(world, target, lead);
    }
    float totalWeight = 0.0f;
    sf::Vec2 sum{0.0f, 0.0f};
    for (int i = 0; i < n; ++i) {
        const SkillShotBranch& b = branches[i];
        const float lead = (b.speed > 1.0f)
                               ? std::max(1.0f, dist / b.speed * 60.0f)
                               : SkillTravelTicks(self.weaponKind, ultimate, dist);
        const sf::Vec2 pred = PredictTargetPos(world, target, lead);
        const float t = lead * sf::DT;
        const float drop = 0.5f * b.gravity * t * t;
        sum.x += pred.x * b.weight;
        sum.y += (pred.y + drop) * b.weight;
        totalWeight += b.weight;
    }
    if (totalWeight <= 1e-4f) {
        return PredictTargetPos(world, target, SkillTravelTicks(self.weaponKind, ultimate, dist));
    }
    return {sum.x / totalWeight, sum.y / totalWeight};
}

// 沿实际武器指向模拟带重力的弹道，检查是否命中目标预测体与是否被实体地形遮挡。
// 返回可命中分支的概率权重和（0..1）；无弹道表时返回 -1 表示沿用旧直线判定。
float SkillTrajectoryHitScore(const sf::World& world, const sf::Actor& self,
                              const sf::Actor& target, bool ultimate, sf::Vec2 aimDir) {
    SkillShotBranch branches[4];
    const int n = SkillShotBranches(self, ultimate, branches);
    if (n <= 0) {
        return -1.0f;
    }
    const float dirLen = sf::Length(aimDir);
    if (dirLen < 1e-4f) {
        return 0.0f;
    }
    aimDir = {aimDir.x / dirLen, aimDir.y / dirLen};
    const sf::WeaponTuning effTune = sf::EffectiveWeaponTuning(self);
    float muzzle = std::max(4.0f, effTune.length) + 2.0f;
    if (self.weaponKind == sf::WeaponKind::Bow) {
        muzzle = 5.0f; // 弓矢从握点前 5 单位架箭点射出
    } else if (self.weaponKind == sf::WeaponKind::Bomb) {
        muzzle = std::max(36.0f, effTune.length) * 0.55f;
    } else if (self.weaponKind == sf::WeaponKind::Shuriken ||
               self.weaponKind == sf::WeaponKind::ThrowingKnife ||
               self.weaponKind == sf::WeaponKind::Boomerang ||
               self.weaponKind == sf::WeaponKind::PlayingCard) {
        muzzle = std::max(4.0f, effTune.length) * 0.5f;
    }
    const sf::Vec2 origin{self.weaponPose.grip.x + aimDir.x * muzzle,
                          self.weaponPose.grip.y + aimDir.y * muzzle};
    bool checkHeldBlock = false;
    sf::Vec2 heldA{};
    sf::Vec2 heldB{};
    float heldPadBase = 0.0f;
    if (target.weaponThrown == 0 && self.weaponKind == sf::WeaponKind::Bomb) {
        // 只有炸弹实体会被手持武器碰撞反弹；火花无视阻挡。
        checkHeldBlock = true;
    }
    if (checkHeldBlock) {
        const sf::WeaponTuning heldTune = sf::EffectiveWeaponTuning(target);
        const float heldLen = std::max(4.0f, heldTune.length);
        const sf::Vec2 heldDir{std::cos(target.weaponPose.angle),
                               std::sin(target.weaponPose.angle)};
        const sf::Vec2 grip = target.weaponPose.grip;
        heldA = {grip.x + heldDir.x * heldLen * 0.20f,
                 grip.y + heldDir.y * heldLen * 0.20f};
        heldB = {grip.x + heldDir.x * heldLen, grip.y + heldDir.y * heldLen};
        heldPadBase = std::max(2.0f, heldTune.collisionRadius) + 2.0f;
    }
    float score = 0.0f;
    for (int bi = 0; bi < n; ++bi) {
        const SkillShotBranch& b = branches[bi];
        if (b.speed <= 1.0f) {
            continue;
        }
        float t = 0.0f;
        sf::Vec2 pred = target.pos;
        bool reachable = false;
        for (int iter = 0; iter < 3; ++iter) {
            pred = PredictTargetPos(world, target, (b.delay + t) * 60.0f);
            const float dx = pred.x - origin.x;
            const float dy = pred.y - origin.y;
            const float horizSpeed = std::fabs(aimDir.x) * b.speed;
            const float fullDist = std::sqrt(dx * dx + dy * dy);
            if (horizSpeed > 20.0f) {
                t = std::fabs(dx) / horizSpeed;
                if (dx * aimDir.x < 0.0f) {
                    break;
                }
            } else {
                t = fullDist / b.speed;
            }
            if (t <= 3.0f) {
                reachable = true;
            } else {
                reachable = false;
                break;
            }
        }
        if (!reachable) {
            continue;
        }
        if (b.maxDistance > 1.0f && b.speed * t > b.maxDistance + 12.0f) {
            continue;
        }
        bool hit = false;
        for (int s = -2; s <= 2 && !hit; ++s) {
            const float ts = sf::Clamp(t + static_cast<float>(s) * sf::DT, 0.0f, 4.0f);
            // 用目标在命中时刻的真实位置采样（含滞空重力），减少移动目标误差。
            const sf::Vec2 tp = PredictTargetPos(world, target, (b.delay + ts) * 60.0f);
            const sf::Vec2 p{origin.x + aimDir.x * b.speed * ts,
                             origin.y + aimDir.y * b.speed * ts -
                                 0.5f * b.gravity * ts * ts};
            if (std::fabs(p.x - tp.x) <= sf::ACTOR_HALF_W + b.hitPad &&
                std::fabs(p.y - tp.y) <= sf::ACTOR_HALF_H + b.hitPad) {
                hit = true;
            }
        }
        if (!hit) {
            continue;
        }
        const float pathLen = b.speed * t;
        const int steps = std::max(2, std::min(40, static_cast<int>(std::ceil(pathLen / 16.0f))));
        bool blocked = false;
        // 弓箭技能不受普通地形遮挡模型限制：弓矢穿地形，激光箭可反射且为即时判定。
        if (self.weaponKind != sf::WeaponKind::Bow) {
        for (int s = 1; s < steps; ++s) {
            const float ts = t * static_cast<float>(s) / static_cast<float>(steps);
            const sf::Vec2 p{origin.x + aimDir.x * b.speed * ts,
                             origin.y + aimDir.y * b.speed * ts -
                                 0.5f * b.gravity * ts * ts};
            if (RectOverlapsSolid(world, p.x - 2.5f, p.y - 2.5f, p.x + 2.5f, p.y + 2.5f, false)) {
                blocked = true;
                break;
            }
            if (checkHeldBlock && b.gravity > 1.0f) {
                const float rPad = heldPadBase + b.hitPad;
                if (PointSegmentDistanceSq(p, heldA, heldB) <= rPad * rPad) {
                    blocked = true;
                    break;
                }
            }
        }
        }
        if (!blocked) {
            score += b.weight;
        }
    }
    return score;
}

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

bool TargetInAimCone(const sf::Actor& self, sf::Vec2 targetPos, sf::Vec2 aimDir, float minAlong,
                     float maxAlong, float tol, float spread) {
    const sf::Vec2 rel{targetPos.x - self.pos.x, targetPos.y - self.pos.y};
    const float along = rel.x * aimDir.x + rel.y * aimDir.y;
    if (along < minAlong * 0.72f || along > maxAlong * 1.03f + 18.0f) {
        return false;
    }
    const float perp = std::fabs(rel.x * aimDir.y - rel.y * aimDir.x);
    return perp <= tol + spread * std::max(0.0f, along) + 12.0f;
}

// 当前手/武器实际指向（单手持武器取小臂方向，双手取双手中线方向）。
sf::Vec2 ActualHandAimDir(const sf::Actor& self) {
    if (self.weaponGrip == sf::WEAPON_GRIP_TWO_HAND && self.pose.armHold > 0.25f) {
        return DirFromAngle(self.pose.armAimAngle);
    }
    const int hand = (self.weaponHand != 0) ? 1 : 0;
    const float ang = self.pose.armForeAngle[hand] - self.pose.bodyAngle;
    return DirFromAngle(ang);
}

// 八向离散化后的理想按键（朝指定方向）。
uint8_t AimButtonsForDir(sf::Vec2 dir) {
    const float angle = AngleOf(dir);
    constexpr float kStep = sf::kPi / 4.0f;
    const int oct = static_cast<int>(std::lround(angle / kStep));
    static const uint8_t kBits[8] = {
        sf::BTN_RIGHT,
        static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_UP),
        sf::BTN_UP,
        static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_UP),
        sf::BTN_LEFT,
        static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_DOWN),
        sf::BTN_DOWN,
        static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_DOWN),
    };
    return kBits[((oct % 8) + 8) % 8];
}

// FindSafeAir 在评估落点时还需要 pad=1 的地刺/弹簧/虫洞重叠信息；
// 与 DangerAt 的地图实体扫描合并，避免对同一候选点重复遍历实体表。
// 区域/弹道技能实体对候选位置的威胁度。
float DangerAtImpl(const sf::World& world, int selfIndex, sf::Vec2 pos, bool includeSpikes) {
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    float danger = 0.0f;
    const float feet = pos.y - sf::ACTOR_HALF_H;

    const sf::Vec2 spikeHalf{sf::ACTOR_HALF_W - 1.0f, sf::ACTOR_HALF_H - 1.0f};
    const sf::Vec2 springHalf{sf::ACTOR_HALF_W + 4.0f, sf::ACTOR_HALF_H + 4.0f};
    const sf::Vec2 wormHalf{sf::ACTOR_HALF_W, sf::ACTOR_HALF_H};
    bool hitSpring = false;
    bool hitWormhole = false;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        if (e.type == sf::MAP_ENTITY_SPIKE) {
            if (includeSpikes && sf::MapEntityOverlapsBox(e, pos, spikeHalf)) {
                danger += 1.3f;
            }
        } else if (e.type == sf::MAP_ENTITY_SPRING) {
            if (sf::MapEntityOverlapsBox(e, pos, springHalf)) {
                hitSpring = true;
            }
        } else if (e.type == sf::MAP_ENTITY_WORMHOLE) {
            if (sf::MapEntityOverlapsBox(e, pos, wormHalf)) {
                hitWormhole = true;
            }
        }
    }
    auto considerSkillEntity = [&](int ei) {
        const sf::SkillEntity& e = world.skillEntities[ei];
        if (e.active == 0 || e.ownerIndex == static_cast<uint8_t>(selfIndex)) {
            return;
        }
        const bool enemyOwned = world.match.actorTeam[e.ownerIndex] != selfTeam;
        const bool area = e.kind == sf::SKILL_ENTITY_POISON_PUDDLE ||
                          e.kind == sf::SKILL_ENTITY_POISON_CLOUD ||
                          e.kind == sf::SKILL_ENTITY_MAGIC_WAND_STARS ||
                          e.kind == sf::SKILL_ENTITY_SHIELD_RING;
        const float ownerScale = enemyOwned ? 1.0f : (area ? 0.85f : 0.45f);
        const float radius = std::max(0.0f, e.radius);
        const bool beam = e.kind == sf::SKILL_ENTITY_LASER_ULT ||
                          e.kind == sf::SKILL_ENTITY_HAMMER_ULT ||
                          e.kind == sf::SKILL_ENTITY_LASER_THIN ||
                          e.kind == sf::SKILL_ENTITY_POISON_RAY;
        float closeness = 0.0f;
        if (beam) {
            const float dirLen = sf::Length(e.dir);
            const sf::Vec2 dir{(dirLen > 1e-4f) ? e.dir.x / dirLen : 1.0f,
                               (dirLen > 1e-4f) ? e.dir.y / dirLen : 0.0f};
            const sf::Vec2 b{e.origin.x + dir.x * 900.0f, e.origin.y + dir.y * 900.0f};
            const float pad = radius + 34.0f;
            const float d2 = PointSegmentDistanceSq(pos, e.origin, b);
            if (d2 < pad * pad) {
                closeness = 1.0f - sf::Clamp((std::sqrt(d2) - radius) / 34.0f, 0.0f, 1.0f);
            }
        } else {
            const float look = 14.0f * sf::DT;
            sf::Vec2 pred{e.pos.x + e.vel.x * look, e.pos.y + e.vel.y * look};
            if (e.kind == sf::SKILL_ENTITY_PISTOL_BULLET) {
                pred.y -= 0.5f * 420.0f * look * look;
            }
            const float pad = radius + (area ? 38.0f : 28.0f);
            const float d2 = PointSegmentDistanceSq(pos, e.pos, pred);
            if (d2 < pad * pad) {
                closeness = 1.0f - sf::Clamp((std::sqrt(d2) - radius) / (area ? 38.0f : 28.0f),
                                             0.0f, 1.0f);
            }
        }
        if (closeness > 0.0f) {
            const float scale = sf::Clamp(static_cast<float>(e.damage) / 12.0f, 0.35f, 2.0f) *
                                (e.isUltimate != 0 ? 1.25f : 1.0f) * ownerScale;
            danger += closeness * scale * (area ? 1.0f : 0.85f);
        }
    };
    uint64_t activeLo = world.skillActiveLo;
    while (activeLo != 0u) {
        const int ei = static_cast<int>(std::countr_zero(activeLo));
        activeLo &= activeLo - 1u;
        considerSkillEntity(ei);
    }
    uint64_t activeHi = world.skillActiveHi;
    while (activeHi != 0u) {
        const int ei = 64 + static_cast<int>(std::countr_zero(activeHi));
        activeHi &= activeHi - 1u;
        considerSkillEntity(ei);
    }
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 || world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        const float dx = pos.x - other.pos.x;
        const float dy = pos.y - other.pos.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        float reach = 58.0f;
        if (IsMeleeContactKind(other.weaponKind)) {
            const float armReach = std::max(4.0f, world.tune.armLen) *
                                   sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
            reach = armReach + std::max(4.0f, sf::EffectiveWeaponTuning(other).length) + 18.0f;
            reach = std::min(reach, 130.0f);
        }
        if (dist < reach) {
            danger += 0.45f * (1.0f - dist / reach);
        }
    }
    if (hitSpring) {
        danger += 0.35f;
    }
    if (hitWormhole) {
        danger += 0.75f;
    }
    if (!HasSupportAtX(world, pos.x, feet, 12.0f)) {
        danger += 0.4f;
    }
    return danger;
}

float DangerAt(const sf::World& world, int selfIndex, sf::Vec2 pos, bool includeSpikes = true) {
    return DangerAtImpl(world, selfIndex, pos, includeSpikes);
}

// --- 普通攻击的队友保护（技能/大招不检查队友，沿用项目既定要求） ------------
float ActorWeaponReach(const sf::World& world, const sf::Actor& actor) {
    const float armReach = std::max(4.0f, world.tune.armLen) *
                           sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
    const sf::WeaponTuning wt = sf::EffectiveWeaponTuning(actor);
    const float weaponLen = std::max(4.0f, wt.length);
    const float collisionRadius = std::max(0.0f, wt.collisionRadius);
    return armReach + weaponLen + collisionRadius;
}

bool IsSameTeamAlive(const sf::World& world, int selfIndex, int otherIndex) {
    if (otherIndex == selfIndex || otherIndex < 0 || otherIndex >= sf::MAX_ACTORS) {
        return false;
    }
    const sf::Actor& other = world.actors[otherIndex];
    return other.active != 0 && other.dead == 0 &&
           world.match.actorTeam[otherIndex] == world.match.actorTeam[selfIndex];
}

inline bool AnySameTeamAlive(const sf::World& world, int selfIndex) {
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active != 0 && other.dead == 0 && world.match.actorTeam[j] == selfTeam) {
            return true;
        }
    }
    return false;
}

bool SegmentsIntersect2D(sf::Vec2 a, sf::Vec2 b, sf::Vec2 c, sf::Vec2 d) {
    auto cross = [](sf::Vec2 p, sf::Vec2 q) { return p.x * q.y - p.y * q.x; };
    const sf::Vec2 ab{b.x - a.x, b.y - a.y};
    const sf::Vec2 cd{d.x - c.x, d.y - c.y};
    const sf::Vec2 ac{c.x - a.x, c.y - a.y};
    const float d1 = cross(ab, ac);
    const float d2 = cross(ab, {d.x - a.x, d.y - a.y});
    const float d3 = cross(cd, {a.x - c.x, a.y - c.y});
    const float d4 = cross(cd, {b.x - c.x, b.y - c.y});
    return ((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
           ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f));
}

float SegmentSegmentDistanceSq(sf::Vec2 a, sf::Vec2 b, sf::Vec2 c, sf::Vec2 d) {
    if (SegmentsIntersect2D(a, b, c, d)) {
        return 0.0f;
    }
    float best = PointSegmentDistanceSq(a, c, d);
    best = std::min(best, PointSegmentDistanceSq(b, c, d));
    best = std::min(best, PointSegmentDistanceSq(c, a, b));
    best = std::min(best, PointSegmentDistanceSq(d, a, b));
    return best;
}

bool TeammateNearAnyWormhole(const sf::World& world, int selfIndex, float margin) {
    if (!AnySameTeamAlive(world, selfIndex)) {
        return false;
    }
    const sf::Vec2 half{sf::ACTOR_HALF_W + margin, sf::ACTOR_HALF_H + margin};
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_WORMHOLE) {
            continue;
        }
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            if (sf::MapEntityOverlapsBox(e, other.pos, half)) {
                return true;
            }
        }
    }
    return false;
}

bool SegmentCrossesWormhole(const sf::World& world, sf::Vec2 a, sf::Vec2 b, float pad) {
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_WORMHOLE) {
            continue;
        }
        const float len = sf::Length(b - a);
        const int steps = std::max(1, static_cast<int>(std::ceil(len / 8.0f)));
        for (int s = 0; s <= steps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(steps);
            const sf::Vec2 p{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            if (sf::MapEntityOverlapsBox(e, p, sf::Vec2{pad, pad})) {
                return true;
            }
        }
    }
    return false;
}

// 队友威胁查询上下文：同一角色/世界在一轮候选评估中（9 个瞄准方向、多次
// MakeButtonsTeamSafe 候选）武器几何、队友身体线段与虫洞邻近性保持不变，预先
// 计算一次可避免反复读取武器数据、构建队友线段和扫描地图实体。
struct TeamSafetyContext {
    const sf::World* world = nullptr;
    int selfIndex = 0;
    bool hasTeammates = false;
    bool weaponThrown = false;
    float startAlong = 0.0f;
    float endAlong = 0.0f;
    float weaponLen = 0.0f;
    sf::Vec2 origin{};
    float clearanceSq = 0.0f;
    int mateCount = 0;
    sf::Vec2 mateBodyA[sf::MAX_ACTORS];
    sf::Vec2 mateBodyB[sf::MAX_ACTORS];
    bool mateNearWormhole = false;
};

inline TeamSafetyContext MakeTeamSafetyContext(const sf::World& world, int selfIndex) {
    TeamSafetyContext ctx{};
    ctx.world = &world;
    ctx.selfIndex = selfIndex;
    const sf::Actor& self = world.actors[selfIndex];
    ctx.weaponThrown = (self.weaponThrown != 0);
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 ||
            world.match.actorTeam[j] != selfTeam) {
            continue;
        }
        ctx.mateBodyA[ctx.mateCount] = sf::Vec2{other.pos.x, other.pos.y - 27.0f};
        ctx.mateBodyB[ctx.mateCount] = sf::Vec2{other.pos.x, other.pos.y + 25.0f};
        ++ctx.mateCount;
    }
    ctx.hasTeammates = ctx.mateCount > 0;
    if (!ctx.hasTeammates || ctx.weaponThrown) {
        return ctx;
    }
    const sf::WeaponTuning wt = sf::EffectiveWeaponTuning(self);
    const float collisionRadius = std::max(0.0f, wt.collisionRadius);
    const float armLen = std::max(4.0f, world.tune.armLen);
    const float armAimReach = sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
    const float armReach = armLen * armAimReach;
    float weaponLen = std::max(4.0f, wt.length);
    if (self.ruyiStaffExtendTicks > 0) {
        weaponLen = std::max(weaponLen, self.ruyiStaffExtendLength);
    }
    ctx.weaponLen = weaponLen;
    ctx.startAlong = armReach * 0.35f;
    ctx.endAlong = armReach + weaponLen;
    ctx.origin = sf::Vec2{self.pos.x, self.pos.y + 18.0f};
    const float bodyRadius = 10.5f;
    const float clearance = collisionRadius + bodyRadius + 8.0f;
    ctx.clearanceSq = clearance * clearance;
    ctx.mateNearWormhole = TeammateNearAnyWormhole(world, selfIndex, 70.0f);
    return ctx;
}

inline bool SegmentThreatensContextTeammates(const TeamSafetyContext& ctx, sf::Vec2 a,
                                             sf::Vec2 b) {
    for (int i = 0; i < ctx.mateCount; ++i) {
        if (SegmentSegmentDistanceSq(a, b, ctx.mateBodyA[i], ctx.mateBodyB[i]) <=
            ctx.clearanceSq) {
            return true;
        }
    }
    if (ctx.mateNearWormhole && ctx.world != nullptr &&
        SegmentCrossesWormhole(*ctx.world, a, b, 26.0f)) {
        return true;
    }
    return false;
}

inline bool WeaponAimThreatensTeammateCtx(const TeamSafetyContext& ctx, sf::Vec2 aimDir) {
    if (!ctx.hasTeammates || ctx.weaponThrown) {
        return false;
    }
    const sf::Vec2 a{ctx.origin.x + aimDir.x * ctx.startAlong,
                     ctx.origin.y + aimDir.y * ctx.startAlong};
    const sf::Vec2 b{ctx.origin.x + aimDir.x * ctx.endAlong,
                     ctx.origin.y + aimDir.y * ctx.endAlong};
    return SegmentThreatensContextTeammates(ctx, a, b);
}

inline bool CurrentWeaponPoseThreatensTeammateCtx(const TeamSafetyContext& ctx) {
    if (!ctx.hasTeammates || ctx.weaponThrown || ctx.world == nullptr) {
        return false;
    }
    const sf::Actor& self = ctx.world->actors[ctx.selfIndex];
    const sf::Vec2 dir{std::cos(self.weaponPose.angle), std::sin(self.weaponPose.angle)};
    const sf::Vec2 a = self.weaponPose.grip;
    const sf::Vec2 b{a.x + dir.x * ctx.weaponLen, a.y + dir.y * ctx.weaponLen};
    return SegmentThreatensContextTeammates(ctx, a, b);
}

bool JumpAimThreatensTeammate(const sf::World& world, int selfIndex, int dirX) {
    const TeamSafetyContext ctx = MakeTeamSafetyContext(world, selfIndex);
    if (!ctx.hasTeammates) {
        return false;
    }
    if (CurrentWeaponPoseThreatensTeammateCtx(ctx)) {
        return true;
    }
    if (WeaponAimThreatensTeammateCtx(ctx, sf::Vec2{0.0f, 1.0f})) {
        return true;
    }
    if (dirX != 0) {
        constexpr float kInvSqrt2 = 0.70710678f;
        const sf::Vec2 diag{static_cast<float>(dirX) * kInvSqrt2, kInvSqrt2};
        if (WeaponAimThreatensTeammateCtx(ctx, diag)) {
            return true;
        }
    }
    return false;
}

bool TeammateBlocksLanding(const sf::World& world, int selfIndex, const sf::Actor& self,
                           float landX, float landY, float keepOut) {
    const float selfDist = std::sqrt((self.pos.x - landX) * (self.pos.x - landX) +
                                     (self.pos.y - landY) * (self.pos.y - landY));
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const float d = std::sqrt((other.pos.x - landX) * (other.pos.x - landX) +
                                  (other.pos.y - landY) * (other.pos.y - landY));
        if (d < std::min(keepOut, 44.0f)) {
            return true;
        }
        const bool sameSide = (other.pos.x - landX) * (self.pos.x - landX) >= 0.0f;
        if (d < 320.0f && sameSide && d < selfDist - 2.0f) {
            return true;
        }
        if (d < 320.0f && sameSide && std::fabs(d - selfDist) <= 2.0f && j < selfIndex) {
            return true;
        }
    }
    return false;
}

// 只对普通攻击的瞄准/移动做队友规避；技能与大招不受此限制。
uint8_t MakeButtonsTeamSafe(const sf::World& world, int selfIndex, uint8_t buttons,
                            bool preserveSafeMotion = false) {
    constexpr uint8_t kDirMask = static_cast<uint8_t>(
        sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
    const sf::Actor& self = world.actors[selfIndex];
    if (self.active == 0 || self.dead != 0) {
        return buttons;
    }
    if (!AnySameTeamAlive(world, selfIndex)) {
        return buttons;
    }
    const TeamSafetyContext teamCtx = MakeTeamSafetyContext(world, selfIndex);
    const sf::Vec2 desiredAim = ButtonsAimDir(buttons, self.facing);
    const sf::WeaponTuning wt = sf::EffectiveWeaponTuning(self);
    const float armReach = std::max(4.0f, world.tune.armLen) *
                           sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
    float weaponLen = std::max(4.0f, wt.length);
    if (self.ruyiStaffExtendTicks > 0) {
        weaponLen = std::max(weaponLen, self.ruyiStaffExtendLength);
    }
    const float collisionRadius = std::max(0.0f, wt.collisionRadius);
    const float allySpacing =
        std::min(245.0f, armReach + weaponLen + collisionRadius + 18.0f + 11.0f + 16.0f + 15.0f);
    int closeAllyCount = 0;
    auto candidateMovement = [&](uint8_t candidateBits, sf::Vec2& outDir) {
        const int axis = ((candidateBits & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                         ((candidateBits & sf::BTN_LEFT) != 0 ? 1 : 0);
        const int upDown = (self.onGround != 0)
                               ? 0
                               : ((candidateBits & sf::BTN_UP) != 0 ? 1 : 0) -
                                     ((candidateBits & sf::BTN_DOWN) != 0 ? 1 : 0);
        if (axis == 0 && upDown == 0) {
            outDir = {0.0f, 0.0f};
            return false;
        }
        const float moveLen = std::sqrt(static_cast<float>(axis * axis + upDown * upDown));
        outDir = {static_cast<float>(axis) / moveLen, static_cast<float>(upDown) / moveLen};
        return true;
    };
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const float ddx = other.pos.x - self.pos.x;
        const float ddy = other.pos.y - self.pos.y;
        if (ddx * ddx + ddy * ddy < allySpacing * allySpacing) {
            ++closeAllyCount;
        }
    }
    auto movesTowardCloseAlly = [&](uint8_t candidateBits) {
        sf::Vec2 moveDir{};
        if (!candidateMovement(candidateBits, moveDir)) {
            return false;
        }
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            const float ddx = other.pos.x - self.pos.x;
            const float ddy = other.pos.y - self.pos.y;
            const float distSq = ddx * ddx + ddy * ddy;
            if (distSq >= allySpacing * allySpacing || distSq < 1e-4f) {
                continue;
            }
            const float dist = std::sqrt(distSq);
            const float dot = (ddx * moveDir.x + ddy * moveDir.y) / dist;
            if (dot > 0.12f) {
                return true;
            }
        }
        return false;
    };
    auto separationScore = [&](uint8_t candidateBits) {
        sf::Vec2 moveDir{};
        if (!candidateMovement(candidateBits, moveDir)) {
            return 0.0f;
        }
        float score = 0.0f;
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            const float ddx = other.pos.x - self.pos.x;
            const float ddy = other.pos.y - self.pos.y;
            const float distSq = ddx * ddx + ddy * ddy;
            if (distSq >= allySpacing * allySpacing || distSq < 1e-4f) {
                continue;
            }
            const float dist = std::sqrt(distSq);
            score -= (ddx * moveDir.x + ddy * moveDir.y) / dist;
        }
        return score;
    };
    const bool currentPoseThreat = CurrentWeaponPoseThreatensTeammateCtx(teamCtx);
    const bool anyAllyClose = closeAllyCount > 0 || currentPoseThreat;
    if ((preserveSafeMotion || !anyAllyClose) && !currentPoseThreat &&
        !WeaponAimThreatensTeammateCtx(teamCtx, desiredAim) &&
        !movesTowardCloseAlly(static_cast<uint8_t>(buttons & kDirMask))) {
        return buttons;
    }
    uint8_t candidates[9];
    int count = 0;
    candidates[count++] = 0;
    candidates[count++] = sf::BTN_LEFT;
    candidates[count++] = sf::BTN_RIGHT;
    candidates[count++] = static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_DOWN);
    candidates[count++] = static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_DOWN);
    candidates[count++] = sf::BTN_DOWN;
    if (self.onGround == 0) {
        candidates[count++] = sf::BTN_UP;
        candidates[count++] = static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_UP);
        candidates[count++] = static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_UP);
    }
    const float desiredAngle = std::atan2(desiredAim.y, desiredAim.x);
    uint8_t best = 0;
    float bestDiff = 1e30f;
    float bestSep = -1e30f;
    bool found = false;
    for (int i = 0; i < count; ++i) {
        const uint8_t candidate = candidates[i];
        if (movesTowardCloseAlly(candidate)) {
            continue;
        }
        const sf::Vec2 aim = ButtonsAimDir(candidate, self.facing);
        if (WeaponAimThreatensTeammateCtx(teamCtx, aim)) {
            continue;
        }
        const float sep = separationScore(candidate);
        const float diff = std::fabs(WrapPi(std::atan2(aim.y, aim.x) - desiredAngle));
        bool better = false;
        if (!found) {
            better = true;
        } else if (anyAllyClose) {
            if (sep > bestSep + 0.08f) {
                better = true;
            } else if (std::fabs(sep - bestSep) <= 0.08f && diff < bestDiff) {
                better = true;
            }
        } else if (diff < bestDiff) {
            better = true;
        }
        if (better) {
            found = true;
            bestSep = sep;
            bestDiff = diff;
            best = candidate;
        }
    }
    if (!found) {
        bool hasFallback = false;
        float bestValue = -1.0e30f;
        uint8_t fallback = 0;
        for (int i = 0; i < count; ++i) {
            const uint8_t candidate = candidates[i];
            const float sep = separationScore(candidate);
            const float towardPenalty = movesTowardCloseAlly(candidate) ? 4.0f : 0.0f;
            const float value = sep - towardPenalty;
            if (!hasFallback || value > bestValue) {
                hasFallback = true;
                bestValue = value;
                fallback = candidate;
            }
        }
        best = fallback;
    }
    return static_cast<uint8_t>((buttons & ~kDirMask) | best);
}

// --- 导航格点与 A* ----------------------------------------------------------
// 静态格点按地图/危险物签名缓存，仅在签名变化时重建；移动平台/旋转板作为
// 每次规划时更新的动态节点追加在尾部，避免每 tick 重复扫描全图。
uint32_t ComputeNavSignature(const sf::World& world) {
    uint32_t h = 2166136261u;
    auto Mix = [&](uint32_t v) {
        h ^= v;
        h *= 16777619u;
        h ^= h >> 15;
    };
    const int w = std::min(world.map.width, sf::MAP_MAX_W);
    const int hMap = std::min(world.map.height, sf::MAP_MAX_H);
    Mix(static_cast<uint32_t>(world.map.width));
    Mix(static_cast<uint32_t>(world.map.height));
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        if (e.type != sf::MAP_ENTITY_SPIKE && e.type != sf::MAP_ENTITY_SPRING &&
            e.type != sf::MAP_ENTITY_WORMHOLE) {
            continue;
        }
        auto MixF = [&](float f) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &f, sizeof(bits));
            Mix(bits);
        };
        MixF(e.min.x); MixF(e.min.y); MixF(e.max.x); MixF(e.max.y);
        MixF(e.attachAngle);
    }
    for (int tx = 0; tx < w; ++tx) {
        Mix(world.map.solidRowsByColumn[tx]);
        Mix(world.map.oneWayRowsByColumn[tx]);
    }
    (void)hMap;
    return h == 0u ? 1u : h;
}

void BuildNav(sf::World const& world, BotState& s, int tick) {
    (void)tick;
    const uint32_t sig = ComputeNavSignature(world);
    if (!s.navStaticValid || s.navStaticSig != sig) {
        s.navCount = 0;
        s.navStaticValid = true;
        s.navStaticSig = sig;
        std::fill(&s.nodeAt[0][0],
                  &s.nodeAt[0][0] + sf::MAP_MAX_H * sf::MAP_MAX_W,
                  static_cast<int16_t>(-1));
        std::fill(&s.navColMask[0], &s.navColMask[0] + sf::MAP_MAX_W, 0u);
        const sf::MapEntity* spikeEntities[sf::MAX_MAP_ENTITIES];
        const sf::MapEntity* softHazardEntities[sf::MAX_MAP_ENTITIES];
        int spikeEntityCount = 0;
        int softHazardCount = 0;
        const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
        for (int i = 0; i < entityCount; ++i) {
            const sf::MapEntity& e = world.map.entities[i];
            if (e.active == 0) {
                continue;
            }
            if (e.type == sf::MAP_ENTITY_SPIKE) {
                spikeEntities[spikeEntityCount++] = &e;
            } else if (e.type == sf::MAP_ENTITY_SPRING || e.type == sf::MAP_ENTITY_WORMHOLE) {
                softHazardEntities[softHazardCount++] = &e;
            }
        }
        const sf::Vec2 spikeHalf{sf::ACTOR_HALF_W - 1.5f, sf::ACTOR_HALF_H - 1.5f};
        const sf::Vec2 softHalf{sf::ACTOR_HALF_W - 1.0f, sf::ACTOR_HALF_H - 1.0f};
        const int w = std::min(world.map.width, sf::MAP_MAX_W);
        const int h = std::min(world.map.height, sf::MAP_MAX_H);
        for (int ty = 0; ty < h; ++ty) {
            for (int tx = 0; tx < w; ++tx) {
                if (!SupportTileAt(world, tx, ty)) {
                    continue;
                }
                if (SolidAt(world, tx, ty + 1) || SolidAt(world, tx, ty + 2)) {
                    continue;
                }
                const float x = (static_cast<float>(tx) + 0.5f) * static_cast<float>(sf::TILE_SIZE);
                const float y = static_cast<float>((ty + 1) * sf::TILE_SIZE) + sf::ACTOR_HALF_H;
                const sf::Vec2 center{x, y};
                bool hazardBlocked = false;
                for (int i = 0; i < spikeEntityCount; ++i) {
                    if (sf::MapEntityOverlapsBox(*spikeEntities[i], center, spikeHalf)) {
                        hazardBlocked = true;
                        break;
                    }
                }
                if (!hazardBlocked) {
                    for (int i = 0; i < softHazardCount; ++i) {
                        if (sf::MapEntityOverlapsBox(*softHazardEntities[i], center, softHalf)) {
                            hazardBlocked = true;
                            break;
                        }
                    }
                }
                if (hazardBlocked || s.navCount >= sf::MAP_MAX_W * sf::MAP_MAX_H) {
                    continue;
                }
                const int index = s.navCount++;
                s.nodeAt[ty][tx] = static_cast<int16_t>(index);
                s.navColMask[tx] |= (1u << static_cast<unsigned>(ty));
                s.navTx[index] = static_cast<int8_t>(tx);
                s.navTy[index] = static_cast<int8_t>(ty);
                s.navDyn[index] = -1;
            }
        }
        s.navStaticCount = s.navCount;
    }
    // 每次规划刷新动态节点（移动平台顶面 + 旋转板正面）。
    s.navCount = s.navStaticCount;
    int dynIndex = 0;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) {
            continue;
        }
        if (e.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
            const float halfW = (e.max.x - e.min.x) * 0.5f;
            if (halfW < 3.0f) {
                continue;
            }
            const float cx = (e.min.x + e.max.x) * 0.5f;
            const float feet = e.max.y;
            for (int k = -1; k <= 1; ++k) {
                if (s.navCount >= kNavMaxNodes || dynIndex >= sf::MAX_MAP_ENTITIES * 3) {
                    break;
                }
                if (k != 0 && halfW < 20.0f) {
                    continue;
                }
                const float x = (k == 0) ? cx
                                         : ((k < 0) ? e.min.x + std::min(14.0f, halfW)
                                                    : e.max.x - std::min(14.0f, halfW));
                const float y = feet + sf::ACTOR_HALF_H;
                if (BodyBlockedAt(world, x, y, 2.0f) || ActorBoxHazardMaskAt(world, x, y, 0.0f) != 0u) {
                    continue;
                }
                const int index = s.navCount++;
                s.navTx[index] = -1;
                s.navTy[index] = -1;
                s.navDyn[index] = static_cast<int8_t>(i);
                s.navDynPx[dynIndex] = x;
                s.navDynPy[dynIndex] = y;
                ++dynIndex;
            }
        } else if (e.type == sf::MAP_ENTITY_ROTATING_BOARD) {
            const sf::Vec2 center{(e.min.x + e.max.x) * 0.5f, (e.min.y + e.max.y) * 0.5f};
            const sf::Vec2 center2 = sf::MapEntityVisualCenter(e);
            const sf::Vec2 half = sf::MapEntityVisualHalfExtents(e);
            (void)center;
            float sA = 0.0f, cA = 1.0f;
            sf::CachedSinCos(e.angle, sA, cA);
            const sf::Vec2 axisX{cA, sA};
            const sf::Vec2 axisY{-sA, cA};
            for (int k = -1; k <= 1; ++k) {
                if (s.navCount >= kNavMaxNodes || dynIndex >= sf::MAX_MAP_ENTITIES * 3) {
                    break;
                }
                if (k != 0 && half.x < 16.0f) {
                    continue;
                }
                const float lx = static_cast<float>(k) * half.x * 0.62f;
                const sf::Vec2 foot{center2.x + axisX.x * lx + axisY.x * (half.y + 1.0f),
                                    center2.y + axisX.y * lx + axisY.y * (half.y + 1.0f)};
                const float x = foot.x;
                const float y = foot.y + sf::ACTOR_HALF_H;
                if (x < sf::ACTOR_HALF_W || x > static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W) {
                    continue;
                }
                if (BodyBlockedAt(world, x, y, 2.0f) || ActorBoxHazardMaskAt(world, x, y, 0.0f) != 0u) {
                    continue;
                }
                const int index = s.navCount++;
                s.navTx[index] = -1;
                s.navTy[index] = -1;
                s.navDyn[index] = static_cast<int8_t>(i);
                s.navDynPx[dynIndex] = x;
                s.navDynPy[dynIndex] = y;
                ++dynIndex;
            }
        }
    }
    s.navTick = tick;
}

bool DynamicOverlapsRect(const sf::World& world, float minX, float minY, float maxX,
                         float maxY) {
    auto CheckEntity = [&](const sf::MapEntity& e) -> bool {
        if (e.active == 0) return false;
        if (e.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
            return maxX > e.min.x && minX < e.max.x && maxY > e.min.y && minY < e.max.y;
        }
        if (e.type == sf::MAP_ENTITY_ROTATING_BOARD) {
            const sf::Vec2 center{(e.min.x + e.max.x) * 0.5f, (e.min.y + e.max.y) * 0.5f};
            const sf::Vec2 half{(maxX - minX) * 0.5f, (maxY - minY) * 0.5f};
            const sf::Vec2 bc{(minX + maxX) * 0.5f, (minY + maxY) * 0.5f};
            return sf::OrientedRectOverlapsBox(center, e.angle, e.halfExtents, bc, half);
        }
        return false;
    };
    uint32_t mask = world.map.movingPlatformMask | world.map.rotatingBoardMask;
    while (mask != 0u) {
        const int i = static_cast<int>(std::countr_zero(mask));
        mask &= mask - 1u;
        if (i >= 0 && i < sf::MAX_MAP_ENTITIES && CheckEntity(world.map.entities[i])) {
            return true;
        }
    }
    return false;
}

bool BodyOverlapsWorldSolid(const sf::World& world, float cx, float cy, float halfW,
                            float halfH) {
    if (RectOverlapsSolid(world, cx - halfW, cy - halfH, cx + halfW, cy + halfH)) {
        return true;
    }
    return DynamicOverlapsRect(world, cx - halfW, cy - halfH, cx + halfW, cy + halfH);
}

bool WalkPathClear(const sf::World& world, sf::Vec2 a, sf::Vec2 b) {
    const float dist = std::fabs(b.x - a.x);
    const int steps = std::max(1, static_cast<int>(std::ceil(dist / 12.0f)));
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = a.x + (b.x - a.x) * t;
        const float y = a.y + (b.y - a.y) * t;
        if (BodyBlockedAt(world, x, y, 2.0f)) {
            return false;
        }
        if (ActorBoxHazardMaskAt(world, x, y, 0.0f) != 0u) {
            return false;
        }
    }
    return true;
}

bool JumpCorridorClear(const sf::World& world, sf::Vec2 fromPos, sf::Vec2 toPos, bool dropOnly,
                       const sf::MapEntity* const* activeSpikes, int spikeCount) {
    const float fromFeet = fromPos.y - sf::ACTOR_HALF_H;
    const float toFeet = toPos.y - sf::ACTOR_HALF_H;
    const float minFeet = std::min(fromFeet, toFeet);
    const float maxFeet = std::max(fromFeet, toFeet);
    const float halfW = sf::ACTOR_HALF_W + 3.0f;
    const float bodyH = sf::ACTOR_HALF_H * 2.0f;
    if (RectOverlapsSolid(world, fromPos.x - halfW, fromFeet + 4.0f, fromPos.x + halfW,
                          maxFeet + bodyH + 4.0f)) {
        return false;
    }
    if (!dropOnly) {
        if (RectOverlapsSolid(world, toPos.x - halfW, toFeet + 4.0f, toPos.x + halfW,
                              toFeet + bodyH + 2.0f)) {
            return false;
        }
    } else {
        if (RectOverlapsSolid(world, toPos.x - halfW, toFeet + 4.0f, toPos.x + halfW,
                              fromFeet + 2.0f)) {
            return false;
        }
    }
    const float minX = std::min(fromPos.x, toPos.x);
    const float maxX = std::max(fromPos.x, toPos.x);
    const sf::TileMap& map = world.map;
    constexpr float kTile = static_cast<float>(sf::TILE_SIZE);
    constexpr float kInvTile = 1.0f / kTile;
    const int txMin = static_cast<int>(std::floor(minX / kTile));
    const int txMax = static_cast<int>(std::floor(maxX / kTile));
    if (txMax - txMin >= 2 && map.width > 0 && map.height > 0) {
        const float interMinY = minFeet + 4.0f;
        const float interMaxY = maxFeet + bodyH + 2.0f;
        const float mapH = static_cast<float>(map.height) * kTile;
        if (interMaxY > 0.0f && interMinY < mapH) {
            int ty0 = (interMinY <= 0.0f) ? 0 : static_cast<int>(interMinY * kInvTile);
            int ty1 = (interMaxY >= mapH) ? (map.height - 1) : static_cast<int>(interMaxY * kInvTile);
            if (ty0 <= ty1 && !(interMaxY > static_cast<float>(ty0) * kTile &&
                                interMinY < static_cast<float>(ty0 + 1) * kTile)) {
                ++ty0;
            }
            if (ty1 >= ty0 && !(interMaxY > static_cast<float>(ty1) * kTile &&
                                interMinY < static_cast<float>(ty1 + 1) * kTile)) {
                --ty1;
            }
            if (ty0 <= ty1) {
                const uint32_t rowMask =
                    ((1u << static_cast<unsigned>(ty1 + 1)) - 1u) &
                    ~((1u << static_cast<unsigned>(ty0)) - 1u);
                const int colBegin = std::max(txMin + 1, 0);
                const int colEnd = std::min(txMax - 1, map.width - 1);
                for (int tx = colBegin; tx <= colEnd; ++tx) {
                    if (((map.solidRowsByColumn[tx] | map.oneWayRowsByColumn[tx]) & rowMask) != 0u) {
                        return false;
                    }
                }
            }
        }
    }
    const float spanMin = minX - halfW;
    const float spanMax = maxX + halfW;
    // 跳跃最低抛物线也会让脚底上升约 100px：检查横向跨度内的头顶净空
    // （静态瓦片 + 当前相位移动平台/旋转板），避免在平台下方硬跳被挡住。
    {
        const float overMinY = std::max(minFeet + 4.0f, maxFeet + bodyH + 2.0f);
        const float overMaxY = fromFeet + 176.0f;
        if (overMaxY > overMinY) {
            if (RectOverlapsSolid(world, spanMin, overMinY, spanMax, overMaxY)) {
                return false;
            }
            if (DynamicOverlapsRect(world, spanMin, overMinY, spanMax, overMaxY)) {
                return false;
            }
        }
    }
    for (int i = 0; i < spikeCount; ++i) {
        const sf::MapEntity& e = *activeSpikes[i];
        if (e.max.x <= spanMin || e.min.x >= spanMax) {
            continue;
        }
        if (e.max.y > minFeet + 22.0f && e.min.y < maxFeet + bodyH + 8.0f) {
            return false;
        }
    }
    return true;
}

bool ComputeEdge(const sf::World& world, const BotState& s, int u, int v, const JumpArc& arc,
                 uint8_t& outEdge, float& outCost, const sf::MapEntity* const* activeSpikes,
                 int spikeCount) {
    const sf::Vec2 a{NavNodeX(s, u), NavNodeY(s, u)};
    const sf::Vec2 b{NavNodeX(s, v), NavNodeY(s, v)};
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float adx = std::fabs(dx);
    const float ady = std::fabs(dy);
    if (adx < 1.0f && ady < 1.0f) {
        return false;
    }
    if (ady <= 8.0f && adx <= static_cast<float>(sf::TILE_SIZE) * 1.12f) {
        if (s.navDyn[u] >= 0 || s.navDyn[v] >= 0) {
            if (adx > static_cast<float>(sf::TILE_SIZE) * 0.85f) {
                return false;
            }
        }
        if (!WalkPathClear(world, a, b)) {
            return false;
        }
        outEdge = kEdgeWalk;
        outCost = adx + ady * 2.0f;
        return true;
    }
    // 下落/跳下：水平速度 × 下落时间；必须净空。
    if (dy < -10.0f) {
        const float gravity = std::max(50.0f, world.tune.gravity);
        const float fallTime = std::sqrt(std::max(0.0f, 2.0f * (-dy) / gravity));
        const float reachFall = std::max(10.0f, world.tune.moveSpeed) * fallTime * 0.90f + 8.0f;
        if (adx <= reachFall && JumpCorridorClear(world, a, b, true, activeSpikes, spikeCount)) {
            outEdge = kEdgeDrop;
            outCost = 110.0f + adx * 1.05f + (-dy) * 0.30f;
            return true;
        }
        // 下落净空被平台自身挡住（垂直向下）时不能再走跳跃边；只有远距离大跳
        // 允许继续走下方跳跃检查。
        if (dy < -10.0f && adx < 52.0f) {
            return false;
        }
    }
    if (dy > arc.apex * 0.86f) {
        return false;
    }
    if (adx > arc.reach * 0.86f + 4.0f) {
        return false;
    }
    if (adx < 10.0f && dy > 8.0f) {
        return false;
    }
    if (!JumpCorridorClear(world, a, b, false, activeSpikes, spikeCount)) {
        return false;
    }
    outEdge = kEdgeJump;
    outCost = 230.0f + adx * 1.35f + (dy > 0.0f ? dy * 1.5f : (-dy) * 0.10f);
    return true;
}

bool IsContactActor(const sf::Actor& actor);

struct PortalLinkInfo {
    int entryIdx = -1;
    float cx = 0.0f;
    float cy = 0.0f;
    float exitX = 0.0f;
    float exitY = 0.0f;
    int targets[8] = {};
    int targetCount = 0;
};

bool PlanPathInternal(const sf::World& world, BotState& s, int tick, int selfIndex, float goalX,
                      float goalY, float tolX, bool explicitGoal, int targetIndex,
                      bool allowDynamic) {
    const sf::Actor& self = world.actors[selfIndex];
    if (self.onGround == 0 && s.jumpPhase == JUMP_IDLE) {
        return false;
    }
    if (s.navCount <= 0 || s.navStaticCount <= 0) {
        return false;
    }
    int startNode = -1;
    float bestStart = 1e30f;
    auto findStart = [&](bool dynamicPass) {
        const int begin = dynamicPass ? s.navStaticCount : 0;
        const int end = dynamicPass ? s.navCount : s.navStaticCount;
        for (int i = begin; i < end; ++i) {
            const float dx = std::fabs(NavNodeX(s, i) - self.pos.x);
            const float dy = std::fabs(NavNodeY(s, i) - self.pos.y);
            const float limX = dynamicPass ? 62.0f : 52.0f;
            const float limY = dynamicPass ? 46.0f : 34.0f;
            if (dx > limX || dy > limY) continue;
            const float score = dx + dy * 2.0f + (dynamicPass ? 4.0f : 0.0f);
            if (score < bestStart) {
                bestStart = score;
                startNode = i;
            }
        }
    };
    findStart(false);
    if (startNode < 0) {
        findStart(true);
    }
    if (startNode < 0) {
        return false;
    }
    const JumpArc arc = EstimateJumpArc(world);
    const sf::MapEntity* activeSpikes[sf::MAX_MAP_ENTITIES];
    int activeSpikeCount = 0;
    const int mapEntityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < mapEntityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active != 0 && e.type == sf::MAP_ENTITY_SPIKE) {
            activeSpikes[activeSpikeCount++] = &e;
        }
    }
    // 预先解析虫洞对的出口落点及出口附近导航节点。
    PortalLinkInfo portals[16];
    int portalCount = 0;
    for (int i = 0; i < mapEntityCount && portalCount < 16; ++i) {
        const sf::MapEntity& entry = world.map.entities[i];
        if (entry.active == 0 || entry.type != sf::MAP_ENTITY_WORMHOLE) continue;
        const int link = entry.wormholeLink;
        if (link < 0 || link >= mapEntityCount) continue;
        const sf::MapEntity& exitE = world.map.entities[link];
        if (exitE.active == 0 || exitE.type != sf::MAP_ENTITY_WORMHOLE) continue;
        const sf::Vec2 ec = sf::MapEntityVisualCenter(entry);
        const sf::Vec2 xc = sf::MapEntityVisualCenter(exitE);
        const float support = TopSupportBelow(world, xc.x, exitE.max.y + 80.0f,
                                              exitE.max.y - 560.0f);
        if (support < -1.0e20f) continue;
        const float landY = support + sf::ACTOR_HALF_H;
        PortalLinkInfo& p = portals[portalCount];
        p.entryIdx = i;
        p.cx = ec.x;
        p.cy = ec.y;
        p.exitX = xc.x;
        p.exitY = xc.y;
        int bestIdx[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
        float bestDist[8];
        for (int k = 0; k < 8; ++k) bestDist[k] = 1e30f;
        const int begin = allowDynamic ? 0 : 0;
        const int end = allowDynamic ? s.navCount : s.navStaticCount;
        for (int v = begin; v < end; ++v) {
            const float vx = NavNodeX(s, v);
            const float vy = NavNodeY(s, v);
            if (std::fabs(vy - landY) > 44.0f || std::fabs(vx - xc.x) > 120.0f) continue;
            float d = std::fabs(vx - xc.x) + std::fabs(vy - landY) * 1.4f;
            if (v >= s.navStaticCount) d += 60.0f;
            for (int k = 0; k < 8; ++k) {
                if (d < bestDist[k]) {
                    for (int m = 7; m > k; --m) {
                        bestDist[m] = bestDist[m - 1];
                        bestIdx[m] = bestIdx[m - 1];
                    }
                    bestDist[k] = d;
                    bestIdx[k] = v;
                    break;
                }
            }
        }
        for (int k = 0; k < 8; ++k) {
            if (bestIdx[k] >= 0) p.targets[p.targetCount++] = bestIdx[k];
        }
        if (p.targetCount > 0) ++portalCount;
    }
    float gScore[kNavMaxNodes];
    int16_t parent[kNavMaxNodes];
    uint8_t parentEdge[kNavMaxNodes];
    int8_t parentPortal[kNavMaxNodes];
    float parentExitX[kNavMaxNodes];
    float parentExitY[kNavMaxNodes];
    uint8_t closed[kNavMaxNodes];
    int heapNode[kNavMaxNodes];
    float heapKey[kNavMaxNodes];
    int16_t heapWhere[kNavMaxNodes];
    constexpr float kInf = 1e30f;
    const int nodeTotal = s.navCount;
    for (int i = 0; i < nodeTotal; ++i) {
        gScore[i] = kInf;
        parent[i] = -1;
        parentEdge[i] = kEdgeNone;
        parentPortal[i] = -1;
        parentExitX[i] = 0.0f;
        parentExitY[i] = 0.0f;
        closed[i] = 0;
        heapWhere[i] = -1;
    }
    int heapSize = 0;
    auto heapLess = [&](int sa, int sb) {
        if (heapKey[sa] != heapKey[sb]) return heapKey[sa] < heapKey[sb];
        return heapNode[sa] < heapNode[sb];
    };
    auto heapSwap = [&](int a, int b) {
        if (a == b) return;
        const int na = heapNode[a], nb = heapNode[b];
        const float ka = heapKey[a], kb = heapKey[b];
        heapNode[a] = nb; heapNode[b] = na;
        heapKey[a] = kb; heapKey[b] = ka;
        heapWhere[na] = static_cast<int16_t>(b);
        heapWhere[nb] = static_cast<int16_t>(a);
    };
    auto heapPushOrDecrease = [&](int node, float key) {
        int slot = heapWhere[node];
        if (slot < 0) {
            slot = heapSize++;
            heapNode[slot] = node;
            heapKey[slot] = key;
            heapWhere[node] = static_cast<int16_t>(slot);
        } else {
            if (key >= heapKey[slot]) return;
            heapKey[slot] = key;
        }
        while (slot > 0) {
            const int p = (slot - 1) / 2;
            if (!heapLess(slot, p)) break;
            heapSwap(slot, p);
            slot = p;
        }
    };
    auto heapPop = [&]() {
        const int top = heapNode[0];
        heapWhere[top] = -1;
        --heapSize;
        if (heapSize > 0) {
            heapNode[0] = heapNode[heapSize];
            heapKey[0] = heapKey[heapSize];
            heapWhere[heapNode[0]] = 0;
            int slot = 0;
            for (;;) {
                const int left = slot * 2 + 1;
                if (left >= heapSize) break;
                const int right = left + 1;
                int child = left;
                if (right < heapSize && heapLess(right, left)) child = right;
                if (!heapLess(child, slot)) break;
                heapSwap(slot, child);
                slot = child;
            }
        }
        return top;
    };
    auto heuristic = [&](int node) {
        const float dx = NavNodeX(s, node) - goalX;
        const float dy = NavNodeY(s, node) - goalY;
        return 0.58f * std::sqrt(dx * dx + dy * dy);
    };
    auto relax = [&](int from, int to, uint8_t edge, float cost) {
        if (closed[to] != 0) return;
        const float ng = gScore[from] + cost;
        if (ng < gScore[to]) {
            gScore[to] = ng;
            parent[to] = static_cast<int16_t>(from);
            parentEdge[to] = edge;
            parentPortal[to] = -1;
            heapPushOrDecrease(to, ng + heuristic(to));
        }
    };
    auto relaxPortal = [&](int from, int to, const PortalLinkInfo& p, float cost) {
        if (closed[to] != 0) return;
        const float ng = gScore[from] + cost;
        if (ng < gScore[to]) {
            gScore[to] = ng;
            parent[to] = static_cast<int16_t>(from);
            parentEdge[to] = kEdgePortal;
            parentPortal[to] = static_cast<int8_t>(p.entryIdx);
            parentExitX[to] = p.exitX;
            parentExitY[to] = p.exitY;
            heapPushOrDecrease(to, ng + heuristic(to));
        }
    };
    const float tol = std::max(18.0f, tolX);
    auto goalReached = [&](int node) {
        if (!allowDynamic && node >= s.navStaticCount) return false;
        const float nx = NavNodeX(s, node);
        const float ny = NavNodeY(s, node);
        if (std::fabs(ny - goalY) > 36.0f) return false;
        return std::fabs(nx - goalX) <= tol;
    };
    int goalNode = -1;
    gScore[startNode] = 0.0f;
    heapPushOrDecrease(startNode, heuristic(startNode));
    int expanded = 0;
    constexpr int kMaxExpanded = 650;
    while (heapSize > 0 && expanded < kMaxExpanded) {
        const int cur = heapPop();
        if (closed[cur] != 0) continue;
        closed[cur] = 1;
        ++expanded;
        if (goalReached(cur)) {
            goalNode = cur;
            break;
        }
        auto tryTarget = [&](int v) {
            if (v == cur || closed[v] != 0) return;
            if (!allowDynamic && v >= s.navStaticCount) return;
            uint8_t edge = 0;
            float cost = 0.0f;
            if (ComputeEdge(world, s, cur, v, arc, edge, cost, activeSpikes, activeSpikeCount)) {
                // 从平台跳下时不要直接落到近战敌人的武器范围里，否则空中会被连续挑空。
                if (edge == kEdgeDrop && targetIndex >= 0 && targetIndex < sf::MAX_ACTORS) {
                    const sf::Actor& tgt = world.actors[targetIndex];
                    if (tgt.active != 0 && tgt.dead == 0 && IsContactActor(tgt)) {
                        const float landX = NavNodeX(s, v);
                        const float landY = NavNodeY(s, v);
                        const float safeR = ActorWeaponReach(world, tgt) + 36.0f;
                        if (std::fabs(landY - tgt.pos.y) < 56.0f &&
                            std::fabs(landX - tgt.pos.x) < safeR) {
                            cost += 700.0f;
                        }
                    }
                }
                relax(cur, v, edge, cost);
            }
        };
        const int baseTx = (s.navDyn[cur] >= 0)
                               ? static_cast<int>(std::floor(NavNodeX(s, cur) / sf::TILE_SIZE))
                               : static_cast<int>(s.navTx[cur]);
        const int baseTy = (s.navDyn[cur] >= 0)
                               ? static_cast<int>(std::floor((NavNodeY(s, cur) - sf::ACTOR_HALF_H) /
                                                             sf::TILE_SIZE))
                               : static_cast<int>(s.navTy[cur]);
        const int dtxLim = 8;
        const int dtyLo = std::max(-14, -baseTy);
        const int dtyHi = std::min(9, world.map.height - 1 - baseTy);
        if (dtyLo <= dtyHi) {
            const int nyLo = baseTy + dtyLo;
            const int nyHi = baseTy + dtyHi;
            const uint32_t loMask = (nyLo <= 0) ? 0u : ((1u << static_cast<unsigned>(nyLo)) - 1u);
            const uint32_t hiMask = (nyHi >= 31) ? 0xFFFFFFFFu
                                                 : ((1u << static_cast<unsigned>(nyHi + 1)) - 1u);
            const uint32_t rowMask = hiMask & ~loMask;
            const uint32_t selfBit =
                (baseTy >= 0 && baseTy < 32) ? (1u << static_cast<unsigned>(baseTy)) : 0u;
            for (int dtx = -dtxLim; dtx <= dtxLim; ++dtx) {
                const int nx = baseTx + dtx;
                if (nx < 0 || nx >= world.map.width) continue;
                uint32_t colMask = s.navColMask[nx] & rowMask;
                if (dtx == 0) colMask &= ~selfBit;
                while (colMask != 0u) {
                    const int ny = static_cast<int>(std::countr_zero(colMask));
                    colMask &= colMask - 1u;
                    const int v = s.nodeAt[ny][nx];
                    if (v >= 0) tryTarget(v);
                }
            }
        }
        if (allowDynamic) {
            for (int v = s.navStaticCount; v < nodeTotal; ++v) {
                if (s.navDyn[v] >= 0) tryTarget(v);
            }
        }
        // 虫洞传送边：贴近入口节点的支撑面可进入虫洞并到达出口落点附近。
        // 禁止刚出虫洞立刻再走传送边（会被出口反向抑制卡住），并把传送代价调到
        // 高于短距离跨虫洞跳跃，避免短距离同对虫洞来回传送的怪路径。
        if (portalCount > 0 && parentEdge[cur] != kEdgePortal) {
            const float nx = NavNodeX(s, cur);
            const float ny = NavNodeY(s, cur);
            for (int pi = 0; pi < portalCount; ++pi) {
                const PortalLinkInfo& p = portals[pi];
                if (std::fabs(nx - p.cx) > 82.0f) continue;
                const bool vertOverlap =
                    (ny + sf::ACTOR_HALF_H >= p.cy - 44.0f) &&
                    (ny - sf::ACTOR_HALF_H <= p.cy + 44.0f);
                if (!vertOverlap) continue;
                for (int k = 0; k < p.targetCount; ++k) {
                    const int v = p.targets[k];
                    if (v == cur || closed[v] != 0) continue;
                    if (!allowDynamic && v >= s.navStaticCount) continue;
                    const float cost = 240.0f + std::fabs(nx - p.cx) * 0.25f +
                                       std::fabs(NavNodeX(s, v) - p.exitX) * 0.25f;
                    relaxPortal(cur, v, p, cost);
                }
            }
        }
    }
    if (goalNode < 0) {
        return false;
    }
    int revNode[kPathMaxSteps];
    uint8_t revEdge[kPathMaxSteps];
    int revCount = 0;
    int cur = goalNode;
    while (cur >= 0) {
        if (revCount >= kPathMaxSteps) return false;
        revNode[revCount] = cur;
        revEdge[revCount] = parentEdge[cur];
        ++revCount;
        if (cur == startNode) break;
        cur = parent[cur];
    }
    if (cur != startNode || revCount < 1) return false;
    s.pathCount = revCount;
    for (int i = 0; i < revCount; ++i) {
        const int srcIndex = revCount - 1 - i;
        const int node = revNode[srcIndex];
        BotPathStep& step = s.path[i];
        step.tx = s.navTx[node];
        step.ty = s.navTy[node];
        step.dynEntity = s.navDyn[node];
        step.px = NavNodeX(s, node);
        step.py = NavNodeY(s, node);
        step.edge = (i == 0) ? kEdgeNone : revEdge[srcIndex];
        step.portal = (i == 0) ? -1 : parentPortal[node];
        step.exitX = parentExitX[node];
        step.exitY = parentExitY[node];
    }
    s.pathIndex = (revCount > 1) ? 1 : 0;
    s.pathProgressTick = tick;
    s.pathTargetIndex = targetIndex;
    s.pathGoalX = goalX;
    s.pathGoalY = goalY;
    s.pathGoalTol = tol;
    s.pathExplicitGoal = explicitGoal ? 1 : 0;
    s.pathGoalType = explicitGoal ? 1 : 0;
    s.pathReplanTick = tick + 26 + static_cast<int>(NextRandom(s.rng) % 14u);
    s.pathActive = 1;
    s.lastPathTick = tick;
    return true;
}

bool PlanPath(const sf::World& world, BotState& s, int tick, int selfIndex, float goalX,
              float goalY, float tolX, bool explicitGoal, int targetIndex = -1) {
    BuildNav(world, s, tick);
    if (PlanPathInternal(world, s, tick, selfIndex, goalX, goalY, tolX, explicitGoal, targetIndex,
                         false)) {
        return true;
    }
    if (s.navCount > s.navStaticCount) {
        return PlanPathInternal(world, s, tick, selfIndex, goalX, goalY, tolX, explicitGoal,
                                targetIndex, true);
    }
    return false;
}

bool HorizontalGroundClear(const sf::World& world, const sf::Actor& self, float fromX, float toX,
                           bool avoidAllHazards = true) {
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float minX = std::min(fromX, toX);
    const float maxX = std::max(fromX, toX);
    const int steps = std::max(1, static_cast<int>(std::ceil((maxX - minX) / 10.0f)));
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = minX + (maxX - minX) * t;
        if (BodyBlockedAt(world, x, self.pos.y, 2.0f)) return false;
        if (!HasSupportAtX(world, x, feet, 12.0f)) return false;
        if (avoidAllHazards && ActorBoxHazardMaskAt(world, x, self.pos.y, 1.0f) != 0u) return false;
    }
    return true;
}

struct AirLandingHazard {
    uint8_t type = 0;
    sf::Vec2 center{};
    sf::Vec2 half{};
    float angle = 0.0f;
    float c = 1.0f;
    float s = 0.0f;
};

inline bool AirLandingHazardOverlaps(const AirLandingHazard& h, sf::Vec2 boxCenter,
                                     sf::Vec2 boxHalf) {
    if (h.angle == 0.0f) {
        return std::fabs(boxCenter.x - h.center.x) < h.half.x + boxHalf.x &&
               std::fabs(boxCenter.y - h.center.y) < h.half.y + boxHalf.y;
    }
    // 与 sf::OrientedRectOverlapsBox 相同的分离轴测试；cos/sin 已按实体预计算。
    const sf::Vec2 rectAxisX{h.c, h.s};
    const sf::Vec2 rectAxisY{-h.s, h.c};
    const sf::Vec2 delta{boxCenter.x - h.center.x, boxCenter.y - h.center.y};
    const sf::Vec2 axes[4] = {rectAxisX, rectAxisY, sf::Vec2{1.0f, 0.0f}, sf::Vec2{0.0f, 1.0f}};
    for (const sf::Vec2& axis : axes) {
        const float dist = std::fabs(sf::Dot(delta, axis));
        const float r1 = h.half.x * std::fabs(sf::Dot(rectAxisX, axis)) +
                         h.half.y * std::fabs(sf::Dot(rectAxisY, axis));
        const float r2 = boxHalf.x * std::fabs(axis.x) + boxHalf.y * std::fabs(axis.y);
        if (dist >= r1 + r2) {
            return false;
        }
    }
    return true;
}

float FindSafeAirLandingX(const sf::World& world, int selfIndex, const sf::Actor& self,
                          float targetX) {
    const float halfW = sf::ACTOR_HALF_W;
    const float mapMaxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - halfW;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    const float fallLimit = self.pos.y - 620.0f;
    const float fromY = std::min(self.pos.y + 6.0f, maxY);
    const float predictedX =
        sf::Clamp(self.pos.x + self.vel.x * 0.30f, halfW, std::max(halfW, mapMaxX));
    const float refSupport = TopSupportBelow(world, self.pos.x, fromY, fallLimit);
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);

    // 落点评分需要对约 36 个候选 x 求危险度；地图实体/技能实体/敌人几何在一次
    // FindSafeAir 调用内不变，预先筛选并展开一次，候选循环只做重叠与距离计算。
    AirLandingHazard hazards[sf::MAX_MAP_ENTITIES];
    int hazardCount = 0;
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || (e.type != sf::MAP_ENTITY_SPIKE &&
                              e.type != sf::MAP_ENTITY_SPRING &&
                              e.type != sf::MAP_ENTITY_WORMHOLE)) {
            continue;
        }
        AirLandingHazard& h = hazards[hazardCount++];
        h.type = e.type;
        h.center = sf::MapEntityVisualCenter(e);
        h.half = sf::MapEntityVisualHalfExtents(e);
        h.angle = sf::MapEntityVisualAngle(e);
        if (h.angle != 0.0f) {
            h.c = std::cos(h.angle);
            h.s = std::sin(h.angle);
        }
    }

    struct AirLandingSkillThreat {
        sf::Vec2 segA{};
        sf::Vec2 segB{};
        float radius = 0.0f;
        float padSq = 0.0f;
        float radiusDenom = 0.0f;
        float scale = 0.0f;
        float areaMul = 1.0f;
    };
    AirLandingSkillThreat skills[sf::MAX_SKILL_ENTITIES];
    int skillThreatCount = 0;
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    auto considerSkill = [&](int ei) {
        const sf::SkillEntity& e = world.skillEntities[ei];
        if (e.active == 0 || e.ownerIndex == static_cast<uint8_t>(selfIndex)) {
            return;
        }
        const bool enemyOwned = world.match.actorTeam[e.ownerIndex] != selfTeam;
        const bool area = e.kind == sf::SKILL_ENTITY_POISON_PUDDLE ||
                          e.kind == sf::SKILL_ENTITY_POISON_CLOUD ||
                          e.kind == sf::SKILL_ENTITY_MAGIC_WAND_STARS ||
                          e.kind == sf::SKILL_ENTITY_SHIELD_RING;
        const float ownerScale = enemyOwned ? 1.0f : (area ? 0.85f : 0.45f);
        const float radius = std::max(std::max(0.0f, e.radius), std::max(0.0f, e.bladeRadius));
        const bool beam = e.kind == sf::SKILL_ENTITY_LASER_ULT ||
                          e.kind == sf::SKILL_ENTITY_HAMMER_ULT ||
                          e.kind == sf::SKILL_ENTITY_LASER_THIN ||
                          e.kind == sf::SKILL_ENTITY_POISON_RAY;
        AirLandingSkillThreat& st = skills[skillThreatCount++];
        st.radius = radius;
        if (beam) {
            const float dirLen = sf::Length(e.dir);
            const sf::Vec2 dir{(dirLen > 1e-4f) ? e.dir.x / dirLen : 1.0f,
                               (dirLen > 1e-4f) ? e.dir.y / dirLen : 0.0f};
            st.segA = e.origin;
            st.segB = sf::Vec2{e.origin.x + dir.x * 900.0f,
                               e.origin.y + dir.y * 900.0f};
            const float pad = radius + 34.0f;
            st.padSq = pad * pad;
            st.radiusDenom = 34.0f;
        } else {
            const float look = 14.0f * sf::DT;
            sf::Vec2 pred{e.pos.x + e.vel.x * look, e.pos.y + e.vel.y * look};
            if (e.kind == sf::SKILL_ENTITY_PISTOL_BULLET) {
                pred.y -= 0.5f * 420.0f * look * look;
            }
            const float denom = area ? 38.0f : 28.0f;
            const float pad = radius + denom;
            st.segA = e.pos;
            st.segB = pred;
            st.padSq = pad * pad;
            st.radiusDenom = denom;
        }
        st.scale = sf::Clamp(static_cast<float>(e.damage) / 12.0f, 0.35f, 2.0f) *
                   (e.isUltimate != 0 ? 1.25f : 1.0f) * ownerScale;
        st.areaMul = area ? 1.0f : 0.85f;
    };
    uint64_t activeSkillLo = world.skillActiveLo;
    while (activeSkillLo != 0u) {
        const int ei = static_cast<int>(std::countr_zero(activeSkillLo));
        activeSkillLo &= activeSkillLo - 1u;
        considerSkill(ei);
    }
    uint64_t activeSkillHi = world.skillActiveHi;
    while (activeSkillHi != 0u) {
        const int ei = 64 + static_cast<int>(std::countr_zero(activeSkillHi));
        activeSkillHi &= activeSkillHi - 1u;
        considerSkill(ei);
    }

    struct AirLandingActorThreat {
        sf::Vec2 pos{};
        float reach = 0.0f;
    };
    AirLandingActorThreat actorThreats[sf::MAX_ACTORS];
    int actorThreatCount = 0;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 || world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        float reach = 58.0f;
        if (IsMeleeContactKind(other.weaponKind)) {
            const float armReach = std::max(4.0f, world.tune.armLen) *
                                   sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
            reach = armReach + std::max(4.0f, sf::EffectiveWeaponTuning(other).length) + 18.0f;
            reach = std::min(reach, 130.0f);
        }
        AirLandingActorThreat& at = actorThreats[actorThreatCount++];
        at.pos = other.pos;
        at.reach = reach;
    }

    const sf::Vec2 spikeHalf{sf::ACTOR_HALF_W - 1.0f, sf::ACTOR_HALF_H - 1.0f};
    const sf::Vec2 probeHalf{sf::ACTOR_HALF_W + 1.0f, sf::ACTOR_HALF_H + 1.0f};
    const sf::Vec2 springHalf{sf::ACTOR_HALF_W + 4.0f, sf::ACTOR_HALF_H + 4.0f};
    const sf::Vec2 wormHalf{sf::ACTOR_HALF_W, sf::ACTOR_HALF_H};
    float bestX = self.pos.x;
    float bestScore = 1e30f;
    int bestOrder = INT_MAX;
    for (int pass = 0; pass < 2; ++pass) {
        const float radius = (pass == 0) ? 140.0f : 260.0f;
        const float step = (pass == 0) ? 8.0f : 12.0f;
        // 保持与原扫描一致的候选 x 序列；按离 targetX 由近到远访问，先建立较优
        // bestScore，再用非负危险度下界剪枝；并列时仍按原序号取值。
        float candidateX[64];
        int candidateCount = 0;
        for (float off = -radius; off <= radius + 0.1f; off += step) {
            candidateX[candidateCount++] = predictedX + off;
        }
        const float desiredOff = sf::Clamp(targetX - predictedX, -radius, radius);
        int centerIndex = static_cast<int>(
            std::lround((desiredOff + radius) / step));
        centerIndex = std::max(0, std::min(candidateCount - 1, centerIndex));
        int nextLeft = centerIndex;
        int nextRight = centerIndex + 1;
        bool takeLeft = true;
        for (int visit = 0; visit < candidateCount; ++visit) {
            int candIndex;
            if (visit == 0) {
                candIndex = nextLeft--;
            } else if (nextLeft < 0) {
                candIndex = nextRight++;
            } else if (nextRight >= candidateCount) {
                candIndex = nextLeft--;
            } else if (takeLeft) {
                candIndex = nextLeft--;
                takeLeft = false;
            } else {
                candIndex = nextRight++;
                takeLeft = true;
            }
            const float x = candidateX[candIndex];
            if (x < halfW || x > mapMaxX) {
                continue;
            }
            // 危险度恒 >= 0：位置项已不可能优于当前最优时可直接剪枝。
            const float baseScore = std::fabs(x - targetX) * 0.8f +
                                    std::fabs(x - predictedX) * 0.35f;
            if (baseScore > bestScore ||
                (baseScore == bestScore && candIndex > bestOrder)) {
                continue;
            }
            const float support = TopSupportBelow(world, x, fromY, fallLimit);
            if (support < -1.0e20f) {
                continue;
            }
            if (refSupport > -1.0e20f && std::fabs(support - refSupport) > 28.0f) {
                continue;
            }
            const float cy = support + sf::ACTOR_HALF_H;
            if (BodyBlockedAt(world, x, cy, 2.0f)) {
                continue;
            }
            if (!HasSupportAtX(world, x - 10.0f, support, 10.0f) ||
                !HasSupportAtX(world, x + 10.0f, support, 10.0f)) {
                continue;
            }
            const sf::Vec2 pos{x, cy};
            float danger = 0.0f;
            bool hitSpring = false;
            bool hitWormhole = false;
            bool spikePad1 = false;
            bool springPad1 = false;
            bool wormholePad1 = false;
            for (int hi = 0; hi < hazardCount; ++hi) {
                const AirLandingHazard& h = hazards[hi];
                if (h.type == sf::MAP_ENTITY_SPIKE) {
                    const bool hit = AirLandingHazardOverlaps(h, pos, spikeHalf);
                    if (hit) {
                        danger += 1.3f;
                    }
                    if (!spikePad1 &&
                        (hit || AirLandingHazardOverlaps(h, pos, probeHalf))) {
                        spikePad1 = true;
                    }
                } else if (h.type == sf::MAP_ENTITY_SPRING) {
                    if (AirLandingHazardOverlaps(h, pos, springHalf)) {
                        hitSpring = true;
                        if (!springPad1 &&
                            AirLandingHazardOverlaps(h, pos, probeHalf)) {
                            springPad1 = true;
                        }
                    }
                } else if (h.type == sf::MAP_ENTITY_WORMHOLE) {
                    if (AirLandingHazardOverlaps(h, pos, wormHalf)) {
                        hitWormhole = true;
                        wormholePad1 = true;
                    } else if (!wormholePad1 &&
                               AirLandingHazardOverlaps(h, pos, probeHalf)) {
                        wormholePad1 = true;
                    }
                }
            }
            for (int si = 0; si < skillThreatCount; ++si) {
                const AirLandingSkillThreat& st = skills[si];
                const float d2 = PointSegmentDistanceSq(pos, st.segA, st.segB);
                if (d2 < st.padSq) {
                    const float closeness =
                        1.0f - sf::Clamp((std::sqrt(d2) - st.radius) / st.radiusDenom,
                                         0.0f, 1.0f);
                    if (closeness > 0.0f) {
                        danger += closeness * st.scale * st.areaMul;
                    }
                }
            }
            for (int ai = 0; ai < actorThreatCount; ++ai) {
                const AirLandingActorThreat& at = actorThreats[ai];
                const float dx = pos.x - at.pos.x;
                const float dy = pos.y - at.pos.y;
                const float dist = std::sqrt(dx * dx + dy * dy);
                if (dist < at.reach) {
                    danger += 0.45f * (1.0f - dist / at.reach);
                }
            }
            if (hitSpring) {
                danger += 0.35f;
            }
            if (hitWormhole) {
                danger += 0.75f;
            }
            // 候选点来自 TopSupportBelow(x,support)，HasSupportAtX(x,support) 必为真，
            // 因此原 DangerAt 的 +0.4 无支撑惩罚为 0。
            if (spikePad1) {
                danger += 3.0f;
            }
            if (springPad1 || wormholePad1) {
                danger += 1.5f;
            }
            const float score = danger * 280.0f + std::fabs(x - targetX) * 0.8f +
                                std::fabs(x - predictedX) * 0.35f;
            if (score < bestScore ||
                (score == bestScore && candIndex < bestOrder)) {
                bestScore = score;
                bestX = x;
                bestOrder = candIndex;
            }
        }
        if (bestScore < 1e29f) {
            break;
        }
    }
    return bestX;
}

// 非计划滞空时，朝目标方向移动是否会安全落在当前这一层地面（无尖刺/不断层）。
bool AirTowardTargetSafe(const sf::World& world, const sf::Actor& self, const sf::Actor& target) {
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    const float fallLimit = self.pos.y - 620.0f;
    const float fromY = std::min(self.pos.y + 6.0f, maxY);
    const float refSupport = TopSupportBelow(world, self.pos.x, fromY, fallLimit);
    if (refSupport < -1.0e20f) {
        return false;
    }
    // 采样段内地图不变：先收集活跃地刺几何，避免每一步都扫描完整实体表。
    AirLandingHazard spikes[sf::MAX_MAP_ENTITIES];
    int spikeCount = 0;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        AirLandingHazard& h = spikes[spikeCount++];
        h.type = e.type;
        h.center = sf::MapEntityVisualCenter(e);
        h.half = sf::MapEntityVisualHalfExtents(e);
        h.angle = sf::MapEntityVisualAngle(e);
        if (h.angle != 0.0f) {
            h.c = std::cos(h.angle);
            h.s = std::sin(h.angle);
        }
    }
    const sf::Vec2 spikeHalf{sf::ACTOR_HALF_W + 2.0f, sf::ACTOR_HALF_H + 2.0f};
    const float minX = std::min(self.pos.x, target.pos.x);
    const float maxX = std::max(self.pos.x, target.pos.x);
    const int steps = std::max(1, static_cast<int>(std::ceil((maxX - minX) / 12.0f)));
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = minX + (maxX - minX) * t;
        const float support = TopSupportBelow(world, x, fromY, fallLimit);
        if (support < -1.0e20f || std::fabs(support - refSupport) > 24.0f) {
            return false;
        }
        const float cy = support + sf::ACTOR_HALF_H;
        const sf::Vec2 probe{x, cy};
        bool hitSpike = false;
        for (int si = 0; si < spikeCount; ++si) {
            if (AirLandingHazardOverlaps(spikes[si], probe, spikeHalf)) {
                hitSpike = true;
                break;
            }
        }
        if (hitSpike || BodyBlockedAt(world, x, cy, 2.0f)) {
            return false;
        }
    }
    return true;
}

// --- 可变高度跳跃模拟与执行 ------------------------------------------------
int AirSteerAxis(float vx, float dx, const sf::Tuning& t) {
    const float desired = sf::Clamp(dx * 4.0f, -std::max(10.0f, t.moveSpeed), std::max(10.0f, t.moveSpeed));
    if (vx < desired - 6.0f) return 1;
    if (vx > desired + 6.0f) return -1;
    return 0;
}

// 跳跃落点预检期间地图不变：一次性收集活跃尖刺并预计算几何，避免每步重复遍历 32 个实体。
struct AirSpike {
    sf::Vec2 center{};
    sf::Vec2 half{};
    float angle = 0.0f;
};

inline int GatherAirSpikes(const sf::World& world, AirSpike* out) {
    int count = 0;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        AirSpike& s = out[count++];
        s.center = sf::MapEntityVisualCenter(e);
        s.half = sf::MapEntityVisualHalfExtents(e);
        s.angle = sf::MapEntityVisualAngle(e);
    }
    return count;
}

inline bool AirBoxHitsSpikes(const AirSpike* spikes, int count, float cx, float cy, float halfW,
                      float halfH) {
    const sf::Vec2 boxCenter{cx, cy};
    const sf::Vec2 boxHalf{halfW, halfH};
    for (int i = 0; i < count; ++i) {
        const AirSpike& s = spikes[i];
        if (s.angle == 0.0f) {
            if (std::fabs(cx - s.center.x) < s.half.x + halfW &&
                std::fabs(cy - s.center.y) < s.half.y + halfH) {
                return true;
            }
        } else if (sf::OrientedRectOverlapsBox(s.center, s.angle, s.half, boxCenter, boxHalf)) {
            return true;
        }
    }
    return false;
}

struct AirState {
    sf::Vec2 pos{};
    float vx = 0.0f;
    float vy = 0.0f;
};

// 从任意腾空状态继续模拟（holdTicks=0 时即普通下落/上升尾段）。
// 返回 true 表示全程无碰撞且落点可达；outLandX 为落点中心 x，outTicks 为总滞空 tick。
inline bool SimulateAirTail(const sf::World& world, const AirSpike* spikes, int spikeCount,
                     sf::Vec2 pos, float vx, float vy, int holdTicks, int startStep,
                     float targetX, float targetFeetY, float& outLandX, int& outTicks) {
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float holdMul = sf::Clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float maxFall = std::max(50.0f, t.maxFallSpeed);
    const float mdt = sf::DT * sf::MotionScale(t);
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    const float halfW = sf::ACTOR_HALF_W + 3.0f;
    const float halfH = sf::ACTOR_HALF_H;
    int holdRemain = holdTicks;
    for (int stepIdx = startStep; stepIdx < 420; ++stepIdx) {
        bool hold = false;
        if (holdRemain > 0 && vy > 0.0f) {
            hold = true;
            --holdRemain;
        }
        const int ax = AirSteerAxis(vx, targetX - pos.x, t);
        if (ax > 0) {
            vx = sf::MoveToward(vx, t.moveSpeed, t.airAccel * mdt);
        } else if (ax < 0) {
            vx = sf::MoveToward(vx, -t.moveSpeed, t.airAccel * mdt);
        }
        const float gMul = (hold && vy > 0.0f) ? holdMul : 1.0f;
        vy -= gravity * gMul * mdt;
        if (vy < -maxFall) vy = -maxFall;
        const float prevFeet = pos.y - sf::ACTOR_HALF_H;
        pos.x += vx * mdt;
        pos.y += vy * mdt;
        if (pos.x < sf::ACTOR_HALF_W) {
            pos.x = sf::ACTOR_HALF_W;
            if (vx < 0.0f) vx = 0.0f;
        } else if (pos.x > maxX) {
            pos.x = maxX;
            if (vx > 0.0f) vx = 0.0f;
        }
        if (pos.y > maxY) {
            pos.y = maxY;
            if (vy > 0.0f) vy = 0.0f;
        }
        if (vy <= 0.0f && prevFeet > targetFeetY + 0.25f &&
            pos.y - sf::ACTOR_HALF_H <= targetFeetY + 0.25f) {
            outLandX = pos.x;
            outTicks = stepIdx + 1;
            return true;
        }
        if (pos.y < 0.0f) {
            return false;
        }
        // 实体/单向平台在角色碰撞中均为不可穿透障碍；移动平台/旋转板同样阻挡。
        if (BodyOverlapsWorldSolid(world, pos.x, pos.y, halfW, halfH)) {
            return false;
        }
        if (AirBoxHitsSpikes(spikes, spikeCount, pos.x, pos.y, halfW, halfH - 3.0f)) {
            return false;
        }
    }
    return false;
}

// 进阶跳跃模拟：与物理一致分轴滑动碰撞，可贴平台侧面上升；
// 跳向更高落点时先垂直上升到脚底高过目标再水平移动；仅从上方越过目标高度才判定落地。
// 进阶跳跃尾段模拟：从任意状态继续（holdTicks=0 时即普通尾段）。
inline bool SimulateAirAdvancedTail(const sf::World& world, const AirSpike* spikes, int spikeCount,
                             sf::Vec2 pos, float vx, float vy, int holdTicks, int startStep,
                             float targetX, float targetFeetY, float& outLandX, int& outTicks) {
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float holdMul = sf::Clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float maxFall = std::max(50.0f, t.maxFallSpeed);
    const float mdt = sf::DT * sf::MotionScale(t);
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    const float halfW = sf::ACTOR_HALF_W + 3.0f;
    const float halfH = sf::ACTOR_HALF_H;
    int holdRemain = holdTicks;
    for (int stepIdx = startStep; stepIdx < 420; ++stepIdx) {
        bool hold = false;
        if (holdRemain > 0 && vy > 0.0f) {
            hold = true;
            --holdRemain;
        }
        const bool steerAllowed = (pos.y - sf::ACTOR_HALF_H) > (targetFeetY + 1.0f);
        if (steerAllowed) {
            const int ax = AirSteerAxis(vx, targetX - pos.x, t);
            if (ax > 0) {
                vx = sf::MoveToward(vx, t.moveSpeed, t.airAccel * mdt);
            } else if (ax < 0) {
                vx = sf::MoveToward(vx, -t.moveSpeed, t.airAccel * mdt);
            }
        }
        const float gMul = (hold && vy > 0.0f) ? holdMul : 1.0f;
        vy -= gravity * gMul * mdt;
        if (vy < -maxFall) vy = -maxFall;

        const float prevX = pos.x;
        pos.x += vx * mdt;
        if (pos.x < sf::ACTOR_HALF_W) {
            pos.x = sf::ACTOR_HALF_W;
            if (vx < 0.0f) vx = 0.0f;
        } else if (pos.x > maxX) {
            pos.x = maxX;
            if (vx > 0.0f) vx = 0.0f;
        }
        if (BodyOverlapsWorldSolid(world, pos.x, pos.y, halfW, halfH)) {
            pos.x = prevX;
            vx = 0.0f;
        }

        const float prevFeet = pos.y - sf::ACTOR_HALF_H;
        const float prevY = pos.y;
        pos.y += vy * mdt;
        if (pos.y > maxY) {
            pos.y = maxY;
            if (vy > 0.0f) vy = 0.0f;
        }
        if (vy <= 0.0f && prevFeet > targetFeetY + 0.25f &&
            pos.y - sf::ACTOR_HALF_H <= targetFeetY + 0.25f) {
            if (AirBoxHitsSpikes(spikes, spikeCount, pos.x, pos.y, halfW, halfH - 3.0f)) {
                return false;
            }
            outLandX = pos.x;
            outTicks = stepIdx + 1;
            return true;
        }
        if (BodyOverlapsWorldSolid(world, pos.x, pos.y, halfW, halfH)) {
            pos.y = prevY;
            vy = 0.0f;
        }
        if (pos.y < 0.0f) {
            return false;
        }
        if (AirBoxHitsSpikes(spikes, spikeCount, pos.x, pos.y, halfW, halfH - 3.0f)) {
            return false;
        }
    }
    return false;
}

bool SimulateAirToAdvanced(const sf::World& world, sf::Vec2 pos, float vx, float vy, int holdTicks,
                           float targetX, float targetFeetY, float& outLandX, int& outTicks) {
    AirSpike spikes[sf::MAX_MAP_ENTITIES];
    const int spikeCount = GatherAirSpikes(world, spikes);
    return SimulateAirAdvancedTail(world, spikes, spikeCount, pos, vx, vy, holdTicks, 0,
                                   targetX, targetFeetY, outLandX, outTicks);
}

// 给定当前腾空状态，选择最合适的剩余按住 W tick 数。
int ComputeAirHold(const sf::World& world, const sf::Actor& self, float targetX, float targetFeetY) {
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float holdMul = sf::Clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float mdt = sf::DT * sf::MotionScale(t);
    float maxHoldF = 0.0f;
    if (self.vel.y > 0.0f) {
        maxHoldF = self.vel.y / (gravity * holdMul * mdt);
    }
    const int maxHold = std::min(120, std::max(0, static_cast<int>(std::ceil(maxHoldF))));
    AirSpike spikes[sf::MAX_MAP_ENTITIES];
    const int spikeCount = GatherAirSpikes(world, spikes);
    int bestHold = -1;
    float bestErr = 1e30f;
    auto consider = [&](int hold, bool ok, float landX, int ticks) {
        if (!ok) {
            return;
        }
        const float err = std::fabs(landX - targetX) + static_cast<float>(ticks) * 0.015f;
        if (err < bestErr) {
            bestErr = err;
            bestHold = hold;
        }
    };
    // 按住 W 的低重力上升前缀对所有 hold 共享：先一次性推进到 vy<=0 / 碰撞 / 满 hold，
    // 再让每个 hold 从对应前缀状态以普通重力跑尾段，避免重复模拟上升段。
    const float maxFall = std::max(50.0f, t.maxFallSpeed);
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    const float halfW = sf::ACTOR_HALF_W + 3.0f;
    const float halfH = sf::ACTOR_HALF_H;
    AirState prefix[128];
    int prefixSteps = 0;
    prefix[0] = AirState{self.pos, self.vel.x, self.vel.y};
    bool heldTerminated = false;
    bool heldTerminalSuccess = false;
    float heldTerminalLandX = 0.0f;
    int heldTerminalTicks = 0;
    while (prefixSteps < maxHold && prefix[prefixSteps].vy > 0.0f) {
        sf::Vec2 pos = prefix[prefixSteps].pos;
        float vx = prefix[prefixSteps].vx;
        float vy = prefix[prefixSteps].vy;
        const int ax = AirSteerAxis(vx, targetX - pos.x, t);
        if (ax > 0) {
            vx = sf::MoveToward(vx, t.moveSpeed, t.airAccel * mdt);
        } else if (ax < 0) {
            vx = sf::MoveToward(vx, -t.moveSpeed, t.airAccel * mdt);
        }
        vy -= gravity * holdMul * mdt;
        if (vy < -maxFall) vy = -maxFall;
        pos.x += vx * mdt;
        pos.y += vy * mdt;
        if (pos.x < sf::ACTOR_HALF_W) {
            pos.x = sf::ACTOR_HALF_W;
            if (vx < 0.0f) vx = 0.0f;
        } else if (pos.x > maxX) {
            pos.x = maxX;
            if (vx > 0.0f) vx = 0.0f;
        }
        if (pos.y > maxY) {
            pos.y = maxY;
            if (vy > 0.0f) vy = 0.0f;
        }
        const float prevFeetH = pos.y - sf::ACTOR_HALF_H - vy * mdt;
        if (vy <= 0.0f && prevFeetH > targetFeetY + 0.25f &&
            pos.y - sf::ACTOR_HALF_H <= targetFeetY + 0.25f) {
            heldTerminated = true;
            heldTerminalSuccess = true;
            heldTerminalLandX = pos.x;
            heldTerminalTicks = prefixSteps + 1;
            break;
        }
        if (pos.y < 0.0f ||
            BodyOverlapsWorldSolid(world, pos.x, pos.y, halfW, halfH) ||
            AirBoxHitsSpikes(spikes, spikeCount, pos.x, pos.y, halfW, halfH - 3.0f)) {
            heldTerminated = true;
            heldTerminalSuccess = false;
            break;
        }
        prefix[prefixSteps + 1] = AirState{pos, vx, vy};
        ++prefixSteps;
    }
    for (int hold = 0; hold <= prefixSteps && hold <= maxHold; ++hold) {
        const AirState& st = prefix[hold];
        float landX = 0.0f;
        int ticks = 0;
        const bool ok = SimulateAirTail(world, spikes, spikeCount, st.pos, st.vx, st.vy, 0, hold,
                                        targetX, targetFeetY, landX, ticks);
        consider(hold, ok, landX, ticks);
    }
    // 终止发生在“按住 W”前缀的下一步时，对所有 hold >= prefixSteps+1 结果一致，
    // 取最小的该 hold 参与比较（严格小于保证并列时仍取最小 hold）。
    if (heldTerminated && prefixSteps + 1 <= maxHold) {
        consider(prefixSteps + 1, heldTerminalSuccess, heldTerminalLandX, heldTerminalTicks);
    }
    return bestHold;
}

// 预检：优先常规轨迹；失败时尝试进阶轨迹（贴平台侧面滑动 + 先升后平移）。
inline uint32_t PreflightFailSignature(const sf::World& world);

struct PreflightFailCacheEntry {
    bool valid = false;
    bool success = false;
    bool advanced = false;
    int hold = -1;
    uint32_t signature = 0u;
    float selfX = 0.0f;
    float selfY = 0.0f;
    float targetX = 0.0f;
    float targetFeetY = 0.0f;
};

// 纯函数结果的线程本地小缓存：同一地图/调参/起跳位置/落点预检结果（成功或失败）
// 直接复用；搜索推演中同一根快照被多个候选复制时也能命中，不影响确定性。
inline PreflightFailCacheEntry* PreflightFailCacheTable() {
    static thread_local PreflightFailCacheEntry cache[128];
    return cache;
}

inline uint32_t PreflightFailSlot(const sf::Actor& self, float targetX, float targetFeetY,
                           uint32_t signature) {
    uint32_t h = signature ^ 0x9E3779B9u;
    auto MixFloat = [&](float f) {
        uint32_t bits = 0u;
        std::memcpy(&bits, &f, sizeof(bits));
        h ^= bits;
        h *= 16777619u;
        h ^= h >> 13;
    };
    MixFloat(self.pos.x);
    MixFloat(self.pos.y);
    MixFloat(targetX);
    MixFloat(targetFeetY);
    return h & 127u;
}

inline const PreflightFailCacheEntry* FindPreflightCache(const sf::Actor& self, float targetX,
                                                         float targetFeetY,
                                                         uint32_t signature) {
    const PreflightFailCacheEntry& e =
        PreflightFailCacheTable()[PreflightFailSlot(self, targetX, targetFeetY, signature)];
    if (e.valid && e.signature == signature && e.selfX == self.pos.x &&
        e.selfY == self.pos.y && e.targetX == targetX && e.targetFeetY == targetFeetY) {
        return &e;
    }
    return nullptr;
}

inline void StorePreflightCache(const sf::Actor& self, float targetX, float targetFeetY,
                                uint32_t signature, bool success, bool advanced, int hold) {
    PreflightFailCacheEntry& e =
        PreflightFailCacheTable()[PreflightFailSlot(self, targetX, targetFeetY, signature)];
    e.valid = true;
    e.success = success;
    e.advanced = advanced;
    e.hold = hold;
    e.signature = signature;
    e.selfX = self.pos.x;
    e.selfY = self.pos.y;
    e.targetX = targetX;
    e.targetFeetY = targetFeetY;
}

inline void StorePreflightFailCache(const sf::Actor& self, float targetX, float targetFeetY,
                             uint32_t signature) {
    StorePreflightCache(self, targetX, targetFeetY, signature, false, false, -1);
}

bool PreflightJump(const sf::World& world, const sf::Actor& self, float targetX,
                   float targetFeetY, bool* outAdvanced = nullptr, int* outHold = nullptr) {
    if (outAdvanced != nullptr) *outAdvanced = false;
    if (outHold != nullptr) *outHold = -1;
    const uint32_t failSignature = PreflightFailSignature(world);
    if (const PreflightFailCacheEntry* cached =
            FindPreflightCache(self, targetX, targetFeetY, failSignature)) {
        if (cached->success) {
            if (outAdvanced != nullptr) *outAdvanced = cached->advanced;
            if (outHold != nullptr) *outHold = cached->hold;
            return true;
        }
        return false;
    }
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float jumpVel = std::max(50.0f, t.jumpVel);
    const float holdMul = sf::Clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float mdt = sf::DT * sf::MotionScale(t);
    const float maxFall = std::max(50.0f, t.maxFallSpeed);
    // 起跳 tick：控制器先写入 jumpVel，再以按住 W 的低重力积分一帧。
    sf::Vec2 p = self.pos;
    float vx = 0.0f;
    float vy = jumpVel;
    const int ax0 = AirSteerAxis(vx, targetX - p.x, t);
    if (ax0 > 0) vx = sf::MoveToward(vx, t.moveSpeed, t.airAccel * mdt);
    if (ax0 < 0) vx = sf::MoveToward(vx, -t.moveSpeed, t.airAccel * mdt);
    vy -= gravity * holdMul * mdt;
    if (vy < -maxFall) vy = -maxFall;
    p.x += vx * mdt;
    p.y += vy * mdt;
    const float maxHoldF = (vy > 0.0f) ? (vy / (gravity * holdMul * mdt)) : 0.0f;
    const int maxHold = std::min(120, std::max(0, static_cast<int>(std::ceil(maxHoldF))));
    const float halfW = sf::ACTOR_HALF_W + 3.0f;
    const float halfH = sf::ACTOR_HALF_H;
    AirSpike spikes[sf::MAX_MAP_ENTITIES];
    const int spikeCount = GatherAirSpikes(world, spikes);
    if (!BodyOverlapsWorldSolid(world, p.x, p.y, halfW, halfH)) {
        // 不同 hold 值共享“持续按住 W”的前缀轨迹：先一次推进得到各前缀状态，
        // 再只需从每个前缀状态用普通重力模拟尾段，结果与逐个 hold 从零模拟逐位一致。
        AirState prefix[128];
        int prefixCount = 1;
        prefix[0] = AirState{p, vx, vy};
        int heldCount = 0;
        int heldTerminal = 0; // 0=未终止，1=触地，2=碰撞/出界
        float terminalLandX = 0.0f;
        while (heldCount < maxHold) {
            AirState s = prefix[heldCount];
            if (s.vy <= 0.0f) {
                break;
            }
            const int ax = AirSteerAxis(s.vx, targetX - s.pos.x, t);
            if (ax > 0) {
                s.vx = sf::MoveToward(s.vx, t.moveSpeed, t.airAccel * mdt);
            } else if (ax < 0) {
                s.vx = sf::MoveToward(s.vx, -t.moveSpeed, t.airAccel * mdt);
            }
            s.vy -= gravity * holdMul * mdt;
            if (s.vy < -maxFall) s.vy = -maxFall;
            s.pos.x += s.vx * mdt;
            s.pos.y += s.vy * mdt;
            if (s.pos.x < sf::ACTOR_HALF_W) {
                s.pos.x = sf::ACTOR_HALF_W;
                if (s.vx < 0.0f) s.vx = 0.0f;
            } else if (s.pos.x > static_cast<float>(world.map.width * sf::TILE_SIZE) -
                                         sf::ACTOR_HALF_W) {
                s.pos.x = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
                if (s.vx > 0.0f) s.vx = 0.0f;
            }
            if (s.pos.y > static_cast<float>(world.map.height * sf::TILE_SIZE) -
                              sf::ACTOR_HALF_H) {
                s.pos.y = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
                if (s.vy > 0.0f) s.vy = 0.0f;
            }
            const float prevFeetP = s.pos.y - sf::ACTOR_HALF_H - s.vy * mdt;
            if (s.vy <= 0.0f && prevFeetP > targetFeetY + 0.25f &&
                s.pos.y - sf::ACTOR_HALF_H <= targetFeetY + 0.25f) {
                heldTerminal = 1;
                terminalLandX = s.pos.x;
                break;
            }
            if (s.pos.y < 0.0f ||
                BodyOverlapsWorldSolid(world, s.pos.x, s.pos.y, halfW, halfH) ||
                AirBoxHitsSpikes(spikes, spikeCount, s.pos.x, s.pos.y, halfW, halfH - 3.0f)) {
                heldTerminal = 2;
                break;
            }
            prefix[prefixCount++] = s;
            ++heldCount;
        }
        const int evaluateMax = std::min(maxHold, heldCount);
        for (int hold = 0; hold <= evaluateMax; ++hold) {
            const AirState& st = prefix[hold];
            float landX = 0.0f;
            int ticks = 0;
            if (!SimulateAirTail(world, spikes, spikeCount, st.pos, st.vx, st.vy, 0, hold,
                                 targetX, targetFeetY, landX, ticks)) {
                continue;
            }
            if (std::fabs(landX - targetX) <= 16.0f) {
                StorePreflightCache(self, targetX, targetFeetY, failSignature, true, false, -1);
                return true;
            }
        }
        if (heldTerminal == 1 && heldCount + 1 <= maxHold &&
            std::fabs(terminalLandX - targetX) <= 16.0f) {
            StorePreflightCache(self, targetX, targetFeetY, failSignature, true, false, -1);
            return true;
        }
        // 进阶兜底：起跳 tick 不提前水平移动，先垂直上升越过目标平台面。
        sf::Vec2 ap = self.pos;
        float avy = jumpVel - gravity * holdMul * mdt;
        if (avy < -maxFall) avy = -maxFall;
        ap.y += avy * mdt;
        if (!BodyOverlapsWorldSolid(world, ap.x, ap.y, halfW, halfH)) {
            float bestErr = 1e30f;
            int bestHold = -1;
            AirState advPrefix[128];
            int advPrefixCount = 1;
            advPrefix[0] = AirState{ap, 0.0f, avy};
            int advHeldCount = 0;
            int advHeldTerminal = 0;
            float advTerminalLandX = 0.0f;
            const float maxX =
                static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
            const float maxY =
                static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
            while (advHeldCount < maxHold) {
                AirState s = advPrefix[advHeldCount];
                if (s.vy <= 0.0f) {
                    break;
                }
                const bool steerAllowed = (s.pos.y - sf::ACTOR_HALF_H) > (targetFeetY + 1.0f);
                if (steerAllowed) {
                    const int ax = AirSteerAxis(s.vx, targetX - s.pos.x, t);
                    if (ax > 0) {
                        s.vx = sf::MoveToward(s.vx, t.moveSpeed, t.airAccel * mdt);
                    } else if (ax < 0) {
                        s.vx = sf::MoveToward(s.vx, -t.moveSpeed, t.airAccel * mdt);
                    }
                }
                s.vy -= gravity * holdMul * mdt;
                if (s.vy < -maxFall) s.vy = -maxFall;

                const float prevX = s.pos.x;
                s.pos.x += s.vx * mdt;
                if (s.pos.x < sf::ACTOR_HALF_W) {
                    s.pos.x = sf::ACTOR_HALF_W;
                    if (s.vx < 0.0f) s.vx = 0.0f;
                } else if (s.pos.x > maxX) {
                    s.pos.x = maxX;
                    if (s.vx > 0.0f) s.vx = 0.0f;
                }
                if (BodyOverlapsWorldSolid(world, s.pos.x, s.pos.y, halfW, halfH)) {
                    s.pos.x = prevX;
                    s.vx = 0.0f;
                }

                const float prevFeet = s.pos.y - sf::ACTOR_HALF_H;
                const float prevY = s.pos.y;
                s.pos.y += s.vy * mdt;
                if (s.pos.y > maxY) {
                    s.pos.y = maxY;
                    if (s.vy > 0.0f) s.vy = 0.0f;
                }
                if (s.vy <= 0.0f && prevFeet > targetFeetY + 0.25f &&
                    s.pos.y - sf::ACTOR_HALF_H <= targetFeetY + 0.25f) {
                    if (AirBoxHitsSpikes(spikes, spikeCount, s.pos.x, s.pos.y, halfW,
                                         halfH - 3.0f)) {
                        advHeldTerminal = 2;
                    } else {
                        advHeldTerminal = 1;
                        advTerminalLandX = s.pos.x;
                    }
                    break;
                }
                if (BodyOverlapsWorldSolid(world, s.pos.x, s.pos.y, halfW, halfH)) {
                    s.pos.y = prevY;
                    s.vy = 0.0f;
                }
                if (s.pos.y < 0.0f ||
                    AirBoxHitsSpikes(spikes, spikeCount, s.pos.x, s.pos.y, halfW,
                                     halfH - 3.0f)) {
                    advHeldTerminal = 2;
                    break;
                }
                advPrefix[advPrefixCount++] = s;
                ++advHeldCount;
            }
            auto consider = [&](int hold, float landX) {
                const float err = std::fabs(landX - targetX);
                if (err < bestErr) {
                    bestErr = err;
                    bestHold = hold;
                }
            };
            const int advEvaluateMax = std::min(maxHold, advHeldCount);
            for (int hold = 0; hold <= advEvaluateMax; ++hold) {
                const AirState& st = advPrefix[hold];
                float landX = 0.0f;
                int ticks = 0;
                if (!SimulateAirAdvancedTail(world, spikes, spikeCount, st.pos, st.vx, st.vy, 0,
                                             hold, targetX, targetFeetY, landX, ticks)) {
                    continue;
                }
                consider(hold, landX);
            }
            if (advHeldTerminal == 1 && advHeldCount + 1 <= maxHold) {
                consider(advHeldCount + 1, advTerminalLandX);
            }
            if (bestHold >= 0 && bestErr <= 16.0f) {
                StorePreflightCache(self, targetX, targetFeetY, failSignature, true, true,
                                    bestHold);
                if (outAdvanced != nullptr) *outAdvanced = true;
                if (outHold != nullptr) *outHold = bestHold;
                return true;
            }
        }
    }
    StorePreflightFailCache(self, targetX, targetFeetY, failSignature);
    return false;
}

// PreflightJump 结果只依赖以下世界/地形/调参状态；缓存键包含这些内容的紧凑哈希，
// 地图重载/运行时调参或尖刺几何变化会使缓存失效。
inline uint32_t PreflightFailSignature(const sf::World& world) {
    uint32_t h = 2166136261u;
    auto Mix = [&](uint32_t v) {
        h ^= v;
        h *= 16777619u;
        h ^= h >> 15;
    };
    auto MixFloat = [&](float f) {
        uint32_t bits = 0u;
        std::memcpy(&bits, &f, sizeof(bits));
        Mix(bits);
    };
    Mix(static_cast<uint32_t>(world.map.width));
    Mix(static_cast<uint32_t>(world.map.height));
    const int mapW = std::min(world.map.width, sf::MAP_MAX_W);
    for (int tx = 0; tx < mapW; ++tx) {
        Mix(world.map.solidRowsByColumn[tx]);
        Mix(world.map.oneWayRowsByColumn[tx]);
    }
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        MixFloat(e.min.x);
        MixFloat(e.min.y);
        MixFloat(e.max.x);
        MixFloat(e.max.y);
        MixFloat(e.baseMin.x);
        MixFloat(e.baseMin.y);
        MixFloat(e.baseMax.x);
        MixFloat(e.baseMax.y);
        MixFloat(e.attachAngle);
    }
    uint32_t dynMask = world.map.movingPlatformMask | world.map.rotatingBoardMask;
    while (dynMask != 0u) {
        const int i = static_cast<int>(std::countr_zero(dynMask));
        dynMask &= dynMask - 1u;
        if (i < 0 || i >= entityCount) continue;
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) continue;
        MixFloat(e.min.x);
        MixFloat(e.min.y);
        MixFloat(e.max.x);
        MixFloat(e.max.y);
        MixFloat(e.angle);
    }
    const sf::Tuning& t = world.tune;
    MixFloat(t.gravity);
    MixFloat(t.jumpVel);
    MixFloat(t.jumpHoldGravityMul);
    MixFloat(t.maxFallSpeed);
    MixFloat(t.moveSpeed);
    MixFloat(t.airAccel);
    MixFloat(t.worldSpeed);
    return h == 0u ? 1u : h;
}

// --- 障碍检测/起跳落点 -----------------------------------------------------
// 返回前方（方向 dir）actor 纵向范围内最近的尖刺/弹簧/虫洞障碍区间 [near, far]。
bool AheadObstacle(const sf::World& world, const sf::Actor& self, int dir, float& outNear,
                   float& outFar) {
    outNear = 0.0f;
    outFar = 0.0f;
    if (dir == 0) {
        return false;
    }
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float bodyTop = feet + sf::ACTOR_HALF_H * 2.0f;
    bool found = false;
    float nearX = 1e30f;
    float farX = -1e30f;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0) continue;
        if (e.type == sf::MAP_ENTITY_SPIKE || e.type == sf::MAP_ENTITY_SPRING ||
            e.type == sf::MAP_ENTITY_WORMHOLE) {
            const float dxA = e.min.x - self.pos.x;
            const float dxB = e.max.x - self.pos.x;
            const float alongMin = (dir > 0) ? dxA : -dxB;
            const float alongMax = (dir > 0) ? dxB : -dxA;
            if (alongMax < 2.0f || alongMin > kAheadObstacleRange) continue;
            if (e.max.y <= feet + 1.0f || e.min.y >= bodyTop) continue;
            // 已经贴在/压在实体上时不算前方障碍（典型：刚出虫洞时身体与出口矩形重叠，
            // 不应因此把出口当障碍再起跳）。
            if (e.max.x > self.pos.x - sf::ACTOR_HALF_W - 2.0f &&
                e.min.x < self.pos.x + sf::ACTOR_HALF_W + 2.0f &&
                e.max.y > feet + 2.0f && e.min.y < bodyTop - 2.0f) {
                continue;
            }
            const float amin = std::max(0.0f, alongMin);
            if (!found) {
                found = true;
                nearX = amin;
                farX = alongMax;
            } else if (amin <= farX + 6.0f) {
                farX = std::max(farX, alongMax);
                nearX = std::min(nearX, amin);
            } else if (amin < nearX) {
                nearX = amin;
                farX = alongMax;
            }
        }
    }
    if (!found) {
        return false;
    }
    outNear = nearX;
    outFar = farX;
    return true;
}

// 同高度/同一路径上的地图实体障碍（尖刺/弹簧/虫洞）是否夹在自身与目标之间。
// 远程武器可隔着这类非实体障碍射击，不需要总想着跳过去。
bool HazardBetweenActors(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                         float& outNear, float& outFar) {
    outNear = 0.0f;
    outFar = 0.0f;
    const float dx = target.pos.x - self.pos.x;
    if (std::fabs(dx) < sf::ACTOR_HALF_W * 2.0f) {
        return false;
    }
    const int dir = (dx > 0.0f) ? 1 : -1;
    const float feetMin = std::min(self.pos.y, target.pos.y) - sf::ACTOR_HALF_H - 4.0f;
    const float topMax = std::max(self.pos.y, target.pos.y) + sf::ACTOR_HALF_H + 4.0f;
    const float selfX = self.pos.x;
    const float targetX = target.pos.x;
    bool found = false;
    float nearDist = 1e30f;
    float farDist = -1e30f;
    const int entityCount = std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES);
    for (int i = 0; i < entityCount; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 ||
            (e.type != sf::MAP_ENTITY_SPIKE && e.type != sf::MAP_ENTITY_SPRING &&
             e.type != sf::MAP_ENTITY_WORMHOLE)) {
            continue;
        }
        if (e.max.y <= feetMin || e.min.y >= topMax) {
            continue;
        }
        float a = 0.0f;
        float b = 0.0f;
        if (dir > 0) {
            if (e.max.x <= selfX - sf::ACTOR_HALF_W * 0.25f || e.min.x >= targetX) {
                continue;
            }
            a = std::max(0.0f, e.min.x - selfX);
            b = std::max(0.0f, e.max.x - selfX);
        } else {
            if (e.min.x >= selfX + sf::ACTOR_HALF_W * 0.25f || e.max.x <= targetX) {
                continue;
            }
            a = std::max(0.0f, selfX - e.max.x);
            b = std::max(0.0f, selfX - e.min.x);
        }
        found = true;
        if (a < nearDist) {
            nearDist = a;
        }
        if (b > farDist) {
            farDist = b;
        }
    }
    if (!found) {
        return false;
    }
    outNear = nearDist;
    outFar = farDist;
    return true;
}

bool FindHopLanding(const sf::World& world, const sf::Actor& self, int dir, float nearDist,
                    float farDist, float& outLandX) {
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float farEdgeX = self.pos.x + static_cast<float>(dir) * (farDist + 4.0f);
    for (float extra = 8.0f; extra <= 40.0f; extra += 4.0f) {
        const float landX = farEdgeX + static_cast<float>(dir) * (sf::ACTOR_HALF_W + extra);
        const float minX = sf::ACTOR_HALF_W + 2.0f;
        const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W - 2.0f;
        if (landX < minX || landX > maxX) continue;
        if (!HasSupportAtX(world, landX, feet, 12.0f)) continue;
        if (BodyBlockedAt(world, landX, self.pos.y, 2.0f)) continue;
        if (ActorBoxHazardMaskAt(world, landX, self.pos.y, 2.0f) != 0u) continue;
        const float travel = std::fabs(landX - self.pos.x);
        if (travel < nearDist + 34.0f || travel > 245.0f) continue;
        outLandX = landX;
        return true;
    }
    (void)farDist;
    return false;
}

void ClearJump(BotState& s) {
    s.jumpPhase = JUMP_IDLE;
    s.jumpKind = 0;
    s.jumpStartTick = -1;
    s.jumpHoldRemain = 0;
    s.jumpAdvanced = false;
    s.jumpPlannedHold = -1;
}

void ClearPath(BotState& s) {
    s.pathCount = 0;
    s.pathIndex = 0;
    s.pathProgressTick = -1;
    s.pathActive = 0;
    s.pathPortalEntry = -1;
    s.pathPortalTeleported = false;
}

void OnLanded(BotState& s, int tick, const sf::Actor& self) {
    const uint8_t kind = s.jumpKind;
    ClearJump(s);
    if (kind == kJumpPath && s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        if (std::fabs(step.px - self.pos.x) <= 28.0f &&
            std::fabs(step.py - self.pos.y) <= 30.0f) {
            ++s.pathIndex;
            s.pathProgressTick = tick;
        } else {
            ClearPath(s);
            s.pathReplanTick = tick + 8;
        }
    }
}

bool StartJumpPlan(const sf::World& world, BotState& s, int tick, int selfIndex, uint8_t kind,
                   float targetX, float targetFeetY) {
    const sf::Actor& self = world.actors[selfIndex];
    if (self.onGround == 0 || s.jumpPhase != JUMP_IDLE) {
        return false;
    }
    const float landCenterY = targetFeetY + sf::ACTOR_HALF_H;
    const int dirX = (targetX >= self.pos.x) ? 1 : -1;
    if (JumpAimThreatensTeammate(world, selfIndex, dirX)) {
        return false;
    }
    if (TeammateBlocksLanding(world, selfIndex, self, targetX, landCenterY,
                              ActorWeaponReach(world, self) + 26.0f)) {
        return false;
    }
    bool advanced = false;
    int plannedHold = -1;
    if (!PreflightJump(world, self, targetX, targetFeetY, &advanced, &plannedHold)) {
        return false;
    }
    s.jumpPhase = JUMP_CHARGE;
    s.jumpKind = kind;
    s.jumpStartTick = tick;
    s.jumpHoldRemain = 0;
    s.jumpTargetX = targetX;
    s.jumpTargetFeetY = targetFeetY;
    s.jumpAdvanced = advanced;
    s.jumpPlannedHold = plannedHold;
    return true;
}

// 跳跃计划每 tick 执行；返回 true 表示本 tick 按键由跳跃控制器接管。
bool StepJumpPlan(const sf::World& world, BotState& s, int tick, const sf::Actor& self,
                  uint8_t& outButtons) {
    if (s.jumpPhase == JUMP_IDLE) {
        return false;
    }
    if (s.jumpPhase == JUMP_CHARGE) {
        if (self.onGround == 0) {
            s.jumpPhase = JUMP_AIR;
            int hold = -1;
            if (s.jumpAdvanced && s.jumpPlannedHold >= 0) {
                hold = s.jumpPlannedHold;
            } else {
                hold = ComputeAirHold(world, self, s.jumpTargetX, s.jumpTargetFeetY);
            }
            if (hold < 0) {
                const int fallback = 0;
                hold = fallback;
            }
            s.jumpHoldRemain = hold;
            // 本 tick 离地：继续执行空中阶段（下面立即处理）。
        } else {
            if (tick - s.jumpStartTick > kJumpChargeTimeoutTicks) {
                ClearJump(s);
                return false;
            }
            outButtons = sf::BTN_UP;
            return true;
        }
    }
    if (s.jumpPhase == JUMP_AIR) {
        if (self.onGround != 0) {
            OnLanded(s, tick, self);
            return false;
        }
        if (tick - s.jumpStartTick > 320) {
            ClearJump(s);
            return false;
        }
        uint8_t bits = 0;
        if (s.jumpHoldRemain > 0 && self.vel.y > 0.0f) {
            bits |= sf::BTN_UP;
            --s.jumpHoldRemain;
        }
        const bool steerAllowed =
            !s.jumpAdvanced || (self.pos.y - sf::ACTOR_HALF_H) > (s.jumpTargetFeetY + 1.0f);
        if (steerAllowed) {
            const int ax = AirSteerAxis(self.vel.x, s.jumpTargetX - self.pos.x, world.tune);
            if (ax > 0) bits |= sf::BTN_RIGHT;
            if (ax < 0) bits |= sf::BTN_LEFT;
        }
        outButtons = bits;
        return true;
    }
    if (s.jumpPhase == JUMP_DROP) {
        if (self.onGround != 0) {
            OnLanded(s, tick, self);
            return false;
        }
        if (tick - s.jumpStartTick > 360) {
            ClearJump(s);
            return false;
        }
        const int ax = AirSteerAxis(self.vel.x, s.jumpTargetX - self.pos.x, world.tune);
        uint8_t bits = 0;
        if (ax > 0) bits |= sf::BTN_RIGHT;
        if (ax < 0) bits |= sf::BTN_LEFT;
        outButtons = bits;
        return true;
    }
    return false;
}
// ============================================================================
// 技能判定、瞄准与释放
// ============================================================================
bool RangedWeaponNeedsShotLine(sf::WeaponKind kind) {
    switch (kind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
    case sf::WeaponKind::Magnet:
    case sf::WeaponKind::Bomb:
        return true;
    default:
        return false;
    }
}

bool ShotLineClear(const sf::World& world, sf::Vec2 from, sf::Vec2 to) {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    const int steps = std::max(1, static_cast<int>(std::ceil(len / 10.0f)));
    for (int i = 1; i < steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = from.x + dx * t;
        const float y = from.y + dy * t;
        if (RectOverlapsSolid(world, x - 1.5f, y - 1.5f, x + 1.5f, y + 1.5f, false)) {
            return false;
        }
    }
    return true;
}

enum SkillAimSource : uint8_t {
    kSkillAimButtons = 0,
    kSkillAimHand = 1,
    kSkillAimWeapon = 2,
};

SkillAimSource GetSkillAimSource(sf::WeaponKind kind, bool ultimate) {
    if (kind == sf::WeaponKind::Katana && !ultimate) {
        return kSkillAimButtons;
    }
    switch (kind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::Bow:
    case sf::WeaponKind::PoisonJar:
    case sf::WeaponKind::Magnet:
    case sf::WeaponKind::Bomb:
        return kSkillAimWeapon;
    default:
        return kSkillAimHand;
    }
}

sf::Vec2 ExactHandAimDir(const sf::World& world, const sf::Actor& self) {
    sf::StickSkeleton skel{};
    sf::SolveStickSkeleton(world.tune, self.pose, skel);
    sf::Vec2 hand{};
    sf::Vec2 dir{static_cast<float>(self.facing >= 0 ? 1 : -1), 0.0f};
    sf::skill::SolveWeaponHandAim(self, skel, hand, dir);
    if (sf::LengthSq(dir) > 1e-8f) {
        return sf::Normalize(dir);
    }
    return {static_cast<float>(self.facing >= 0 ? 1 : -1), 0.0f};
}

sf::Vec2 SkillAimDirForSource(const sf::World& world, const sf::Actor& self,
                              SkillAimSource source, uint8_t buttons) {
    switch (source) {
    case kSkillAimButtons:
        return ButtonsAimDir(buttons, self.facing);
    case kSkillAimHand:
        return ExactHandAimDir(world, self);
    case kSkillAimWeapon:
    default:
        return DirFromAngle(self.weaponPose.angle);
    }
}

bool SkillDirectionValid(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                         bool ultimate, sf::Vec2 aimDir) {
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, ultimate);
    if (!prof.valid) {
        return false;
    }
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float distNow = std::sqrt(dx * dx + dy * dy);
    if (prof.ring) {
        return distNow >= prof.ringMin && distNow <= prof.ringMax * 0.97f;
    }
    if (self.weaponKind == sf::WeaponKind::Katana && !ultimate) {
        if (SpikeAlongPath(world, self, aimDir, 140.0f)) {
            return false;
        }
        const float rayLen = std::min(132.0f, distNow + 24.0f);
        if (!ShotLineClear(world, self.pos,
                           sf::Vec2{self.pos.x + aimDir.x * rayLen, self.pos.y + aimDir.y * rayLen})) {
            return false;
        }
    }
    if ((self.weaponKind == sf::WeaponKind::Laser || self.weaponKind == sf::WeaponKind::Hammer) &&
        ultimate) {
        if ((std::fabs(target.vel.x) > 160.0f && distNow > 260.0f) ||
            (std::fabs(target.vel.y) > 220.0f && distNow > 160.0f)) {
            return false;
        }
    }
    const float minAlong = IsRangedWeaponKind(self.weaponKind)
                               ? std::min(prof.minAlong, 6.0f)
                               : prof.minAlong;
    SkillShotBranch probeBranches[4];
    if (SkillShotBranches(self, ultimate, probeBranches) > 0) {
        if (distNow < minAlong * 0.72f || distNow > prof.maxAlong * 1.03f + 18.0f) {
            return false;
        }
        const float ballisticScore =
            SkillTrajectoryHitScore(world, self, target, ultimate, aimDir);
        float needScore = 0.25f;
        if (self.weaponKind == sf::WeaponKind::AK47 && !ultimate) {
            needScore = 0.45f;
        } else if (self.weaponKind == sf::WeaponKind::Bomb && !ultimate) {
            // 炸弹与火花轨迹差异大，尽量在两个分支都能命中时再出手。
            needScore = 0.95f;
        } else if (self.weaponKind == sf::WeaponKind::Bow && !ultimate) {
            // 弓矢抛物线较慢，激光箭几乎即时，两个分支落点差异大，等同时覆盖再射。
            needScore = 0.95f;
        }
        // 残血目标值得接受较低命中分支概率，避免因过度求稳拖到超时。
        if (target.hp <= 20 && needScore > 0.25f) {
            needScore = 0.25f;
        }
        return ballisticScore >= needScore;
    }
    const sf::Vec2 pred = PredictSkillAimPoint(world, self, target, ultimate, distNow);
    if (!TargetInAimCone(self, pred, aimDir, minAlong, prof.maxAlong, prof.tol, prof.spread)) {
        return false;
    }
    if (RangedWeaponNeedsShotLine(self.weaponKind) && !ShotLineClear(world, self.pos, pred)) {
        return false;
    }
    return true;
}

bool IdealSkillFeasible(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                        bool ultimate, sf::Vec2& outDir) {
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, ultimate);
    if (!prof.valid) {
        return false;
    }
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float distNow = std::sqrt(dx * dx + dy * dy);
    if (prof.ring) {
        outDir = {0.0f, 0.0f};
        return distNow >= prof.ringMin && distNow <= prof.ringMax * 0.97f;
    }
    const sf::Vec2 pred = PredictSkillAimPoint(world, self, target, ultimate, distNow);
    sf::Vec2 rel{pred.x - self.pos.x, pred.y - self.pos.y};
    const float dist = sf::Length(rel);
    if (dist < 1.0f) {
        return false;
    }
    const float minAlong = IsRangedWeaponKind(self.weaponKind)
                               ? std::min(prof.minAlong, 6.0f)
                               : prof.minAlong;
    if (dist < minAlong * 0.72f || dist > prof.maxAlong * 1.03f + 18.0f) {
        return false;
    }
    outDir = rel / dist;
    return true;
}

// 技能是否可能误伤同队：直线/锥形/区域技能都做保守的队友与射线相交检查。
bool SkillWouldHitAlly(const sf::World& world, int selfIndex, const sf::Actor& target,
                       bool ultimate, sf::Vec2 aimDir) {
    if (!AnySameTeamAlive(world, selfIndex)) {
        return false;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::WeaponKind kind = self.weaponKind;
    if (kind == sf::WeaponKind::MagicWand && !ultimate) {
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) continue;
            const sf::Actor& mate = world.actors[j];
            const float dx = mate.pos.x - self.pos.x;
            const float dy = mate.pos.y - self.pos.y;
            if (dx * dx + dy * dy < 120.0f * 120.0f) return true;
        }
        return false;
    }
    if (kind == sf::WeaponKind::Shield && ultimate) {
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) continue;
            const sf::Actor& mate = world.actors[j];
            const float dx = mate.pos.x - self.pos.x;
            const float dy = mate.pos.y - self.pos.y;
            if (dx * dx + dy * dy < 235.0f * 235.0f) return true;
        }
        return false;
    }
    const SkillRangeProfile prof = GetSkillProfile(kind, ultimate);
    float range = prof.valid ? prof.maxAlong : 600.0f;
    if (!prof.valid || prof.ring || range <= 1.0f) {
        range = 600.0f;
    }
    range = std::min(range, 1000.0f);
    const sf::Vec2 origin = self.pos;
    const sf::Vec2 dir = (sf::LengthSq(aimDir) > 1e-6f) ? sf::Normalize(aimDir) : sf::Vec2{1.0f, 0.0f};
    const sf::Vec2 end{origin.x + dir.x * range, origin.y + dir.y * range};
    float pad = 27.0f;
    if (ultimate && (kind == sf::WeaponKind::Katana || kind == sf::WeaponKind::Lightsaber ||
                     kind == sf::WeaponKind::RuyiStaff || kind == sf::WeaponKind::MagicWand ||
                     kind == sf::WeaponKind::IceCone || kind == sf::WeaponKind::Brush ||
                     kind == sf::WeaponKind::Trident)) {
        pad = 38.0f;
    }
    const float padSq = pad * pad;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) continue;
        const sf::Actor& mate = world.actors[j];
        const sf::Vec2 a{mate.pos.x, mate.pos.y - 27.0f};
        const sf::Vec2 b{mate.pos.x, mate.pos.y + 25.0f};
        if (SegmentSegmentDistanceSq(origin, end, a, b) <= padSq) {
            return true;
        }
    }
    if (kind == sf::WeaponKind::Bomb || (kind == sf::WeaponKind::Pistol && ultimate) ||
        kind == sf::WeaponKind::PoisonJar || kind == sf::WeaponKind::MeteorHammer ||
        (kind == sf::WeaponKind::Shield && !ultimate)) {
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) continue;
            const sf::Actor& mate = world.actors[j];
            const float dx = mate.pos.x - target.pos.x;
            const float dy = mate.pos.y - target.pos.y;
            if (dx * dx + dy * dy < 72.0f * 72.0f) return true;
        }
    }
    return false;
}

struct SkillPlan {
    uint8_t fireNowMask = 0; // bit0 小技能，bit1 大招
    bool hardAim = false;
    bool hardAimButtonsSource = false;
    uint8_t aimButton = 0;
    sf::Vec2 aimDir{0.0f, 0.0f};
    float aimPriority = -1.0f;
    uint8_t pendingMask = 0;
};

void PlanOneSkill(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                  bool ultimate, uint8_t bit, SkillPlan& plan, int selfIndex) {
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, ultimate);
    if (!prof.valid) return;
    if (!ultimate && self.weaponKind == sf::WeaponKind::MeteorHammer) {
        const float ddx = target.pos.x - self.pos.x;
        const float ddy = target.pos.y - self.pos.y;
        // 近距离直接用锤子普通近战更赚；贴脸扔出去会失去武器并挨打。
        if (ddx * ddx + ddy * ddy < 160.0f * 160.0f) return;
    }
    if (self.weaponKind == sf::WeaponKind::Magnet) {
        // 磁铁光球会追踪、磁感线流也是即时大范围贯射，只需武器大致指向目标
        // 即可施放，不做严格直线弹道命中解算。
        const float mdx = target.pos.x - self.pos.x;
        const float mdy = target.pos.y - self.pos.y;
        const float md2 = mdx * mdx + mdy * mdy;
        if (md2 <= 900.0f * 900.0f && md2 > 1.0f) {
            const float md = std::sqrt(md2);
            const sf::Vec2 idealDir{mdx / md, mdy / md};
            const sf::Vec2 actualDir = SkillAimDirForSource(
                world, self, GetSkillAimSource(self.weaponKind, ultimate), 0);
            // 磁感线流是直线即时判定，小技能近距离需要更精确对准枪口方向。
            const float tolDot = ultimate ? 0.60f : ((md < 90.0f) ? 0.96f : 0.90f);
            if (sf::Dot(actualDir, idealDir) >= tolDot) {
                plan.fireNowMask = static_cast<uint8_t>(plan.fireNowMask | bit);
                return;
            }
            const float prio = ultimate ? static_cast<float>(UltimateSkillDamageEstimate(self)) * 1.2f
                                        : static_cast<float>(SmallSkillDamageEstimate(self));
            if (!plan.hardAim || prio > plan.aimPriority) {
                plan.hardAim = true;
                plan.hardAimButtonsSource = false;
                plan.aimDir = idealDir;
                plan.aimButton = AimButtonsForDir(idealDir);
                plan.aimPriority = prio;
            }
        }
        return;
    }
    const SkillAimSource src = GetSkillAimSource(self.weaponKind, ultimate);
    sf::Vec2 ideal{};
    if (!IdealSkillFeasible(world, self, target, ultimate, ideal)) {
        return;
    }
    if (src == kSkillAimButtons) {
        bool found = false;
        float bestDot = -2.0f;
        uint8_t bestBtn = 0;
        sf::Vec2 bestDir{1.0f, 0.0f};
        constexpr float kStep = sf::kPi / 4.0f;
        for (int oct = 0; oct < 8; ++oct) {
            const float ang = static_cast<float>(oct) * kStep;
            const sf::Vec2 dir{std::cos(ang), std::sin(ang)};
            if (!SkillDirectionValid(world, self, target, ultimate, dir)) continue;
            if (SkillWouldHitAlly(world, selfIndex, target, ultimate, dir)) continue;
            const float d = sf::Dot(dir, ideal);
            if (!found || d > bestDot) {
                found = true;
                bestDot = d;
                bestDir = dir;
                const uint8_t bits = AimButtonsForDir(dir);
                bestBtn = bits;
            }
        }
        if (found) {
            plan.fireNowMask = static_cast<uint8_t>(plan.fireNowMask | bit);
            const float prio = ultimate ? static_cast<float>(UltimateSkillDamageEstimate(self)) * 1.2f
                                        : static_cast<float>(SmallSkillDamageEstimate(self));
            if (!plan.hardAim || prio > plan.aimPriority) {
                plan.hardAim = true;
                plan.hardAimButtonsSource = true;
                plan.aimButton = bestBtn;
                plan.aimDir = bestDir;
                plan.aimPriority = prio;
            }
            plan.pendingMask = static_cast<uint8_t>(plan.pendingMask | bit);
        }
        return;
    }
    const sf::Vec2 actualDir = SkillAimDirForSource(world, self, src, 0);
    if (SkillDirectionValid(world, self, target, ultimate, actualDir) &&
        !SkillWouldHitAlly(world, selfIndex, target, ultimate, actualDir)) {
        plan.fireNowMask = static_cast<uint8_t>(plan.fireNowMask | bit);
        return;
    }
    bool found = false;
    float bestDot = -2.0f;
    uint8_t bestBtn = 0;
    sf::Vec2 bestDir{1.0f, 0.0f};
    constexpr float kStep = sf::kPi / 4.0f;
    for (int oct = 0; oct < 8; ++oct) {
        const float ang = static_cast<float>(oct) * kStep;
        const sf::Vec2 dir{std::cos(ang), std::sin(ang)};
        if (!SkillDirectionValid(world, self, target, ultimate, dir)) continue;
        if (SkillWouldHitAlly(world, selfIndex, target, ultimate, dir)) continue;
        const float d = sf::Dot(dir, ideal);
        if (!found || d > bestDot) {
            found = true;
            bestDot = d;
            bestDir = dir;
            bestBtn = AimButtonsForDir(dir);
        }
    }
    if (found) {
        plan.pendingMask = static_cast<uint8_t>(plan.pendingMask | bit);
        const float prio = ultimate ? static_cast<float>(UltimateSkillDamageEstimate(self)) * 1.2f
                                    : static_cast<float>(SmallSkillDamageEstimate(self));
        if (!plan.hardAim || prio > plan.aimPriority) {
            plan.hardAim = true;
            plan.hardAimButtonsSource = false;
            plan.aimButton = bestBtn;
            plan.aimDir = bestDir;
            plan.aimPriority = prio;
        }
    }
}

void PlanSkills(const sf::World& world, BotState& s, int selfIndex, int targetIndex,
                uint8_t allowSkills, SkillPlan& plan) {
    plan = SkillPlan{};
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    if (s.useSkills == 0 || allowSkills == 0 || self.weaponThrown != 0 ||
        s.jumpPhase == JUMP_CHARGE) {
        return;
    }
    const bool smallBusy =
        (self.weaponKind == sf::WeaponKind::Katana && self.katanaRushTicks > 0) ||
        (self.weaponKind == sf::WeaponKind::RuyiStaff && self.ruyiStaffExtendTicks > 0);
    const bool smallReady = self.skillCooldown <= 1 && !smallBusy && (allowSkills & 1u) != 0;
    const bool ultReady = self.ultimateCooldown <= 1 && (allowSkills & 2u) != 0;
    if (!smallReady && !ultReady) {
        return;
    }
    if (smallReady) {
        PlanOneSkill(world, self, target, false, 1u, plan, selfIndex);
    }
    if (ultReady) {
        PlanOneSkill(world, self, target, true, 2u, plan, selfIndex);
    }
}

// ============================================================================
// 威胁场：同一 tick 内复用敌人技能实体/危险地形/近战威胁，供走位快速打分
// ============================================================================
bool IsContactActor(const sf::Actor& actor);

struct ThreatSkill {
    sf::Vec2 a{};
    sf::Vec2 b{};
    float radius = 0.0f;
    float pad = 0.0f;
    float denom = 28.0f;
    float scale = 1.0f;
    float areaMul = 0.85f;
    bool beam = false;
};

struct ThreatContext {
    const sf::World* world = nullptr;
    int selfIndex = 0;
    uint8_t selfTeam = 0;
    AirLandingHazard hazards[sf::MAX_MAP_ENTITIES];
    int hazardCount = 0;
    ThreatSkill skills[sf::MAX_SKILL_ENTITIES];
    int skillCount = 0;
    struct EnemyInfo {
        int index = -1;
        sf::Vec2 pos{};
        float reach = 0.0f;
    };
    EnemyInfo enemies[sf::MAX_ACTORS];
    int enemyCount = 0;

    void Build(const sf::World& w, int idx) {
        world = &w;
        selfIndex = idx;
        selfTeam = w.match.actorTeam[idx];
        hazardCount = 0;
        skillCount = 0;
        enemyCount = 0;
        const int entityCount = std::min(w.map.entityCount, sf::MAX_MAP_ENTITIES);
        for (int i = 0; i < entityCount; ++i) {
            const sf::MapEntity& e = w.map.entities[i];
            if (e.active == 0 ||
                (e.type != sf::MAP_ENTITY_SPIKE && e.type != sf::MAP_ENTITY_SPRING &&
                 e.type != sf::MAP_ENTITY_WORMHOLE)) {
                continue;
            }
            AirLandingHazard& h = hazards[hazardCount++];
            h.type = e.type;
            h.center = sf::MapEntityVisualCenter(e);
            h.half = sf::MapEntityVisualHalfExtents(e);
            h.angle = sf::MapEntityVisualAngle(e);
            if (h.angle != 0.0f) {
                h.c = std::cos(h.angle);
                h.s = std::sin(h.angle);
            } else {
                h.c = 1.0f;
                h.s = 0.0f;
            }
        }
        auto considerSkill = [&](int ei) {
            if (skillCount >= sf::MAX_SKILL_ENTITIES) return;
            const sf::SkillEntity& e = w.skillEntities[ei];
            if (e.active == 0) return;
            if (e.ownerIndex == static_cast<uint8_t>(idx)) return;
            const bool enemyOwned = e.ownerIndex < sf::MAX_ACTORS &&
                                    w.match.actorTeam[e.ownerIndex] != selfTeam;
            const float ownerScale = enemyOwned ? 1.0f : 0.55f;
            const bool area = e.kind == sf::SKILL_ENTITY_POISON_PUDDLE ||
                              e.kind == sf::SKILL_ENTITY_POISON_CLOUD ||
                              e.kind == sf::SKILL_ENTITY_MAGIC_WAND_STARS ||
                              e.kind == sf::SKILL_ENTITY_SHIELD_RING ||
                              e.kind == sf::SKILL_ENTITY_BOMB_EXPLOSION;
            const float radius = std::max(std::max(0.0f, e.radius), std::max(0.0f, e.bladeRadius));
            const bool beam = e.kind == sf::SKILL_ENTITY_LASER_ULT ||
                              e.kind == sf::SKILL_ENTITY_HAMMER_ULT ||
                              e.kind == sf::SKILL_ENTITY_LASER_THIN ||
                              e.kind == sf::SKILL_ENTITY_POISON_RAY;
            ThreatSkill& st = skills[skillCount++];
            st.radius = radius;
            st.beam = beam;
            if (beam) {
                const float dirLen = sf::Length(e.dir);
                const sf::Vec2 dir{(dirLen > 1e-4f) ? e.dir.x / dirLen : 1.0f,
                                   (dirLen > 1e-4f) ? e.dir.y / dirLen : 0.0f};
                st.a = e.origin;
                st.b = sf::Vec2{e.origin.x + dir.x * 900.0f, e.origin.y + dir.y * 900.0f};
                st.pad = radius + 34.0f;
                st.denom = 34.0f;
            } else {
                const float look = 20.0f * sf::DT;
                sf::Vec2 pred{e.pos.x + e.vel.x * look, e.pos.y + e.vel.y * look};
                if (e.kind == sf::SKILL_ENTITY_PISTOL_BULLET) {
                    pred.y -= 0.5f * 420.0f * look * look;
                } else if (e.kind == sf::SKILL_ENTITY_BOMB) {
                    pred.y -= 0.5f * 520.0f * look * look;
                }
                const float denom = area ? 38.0f : 28.0f;
                st.a = e.pos;
                st.b = pred;
                st.pad = radius + denom;
                st.denom = denom;
            }
            st.scale = sf::Clamp(static_cast<float>(e.damage) / 12.0f, 0.35f, 2.0f) *
                       (e.isUltimate != 0 ? 1.25f : 1.0f) * ownerScale;
            // 持续区域危险会反复跳小伤害，应当明确值得走出去，而不是只躲大伤害。
            if (area) st.scale = std::max(st.scale, 0.85f);
            st.areaMul = area ? 1.0f : 0.85f;
        };
        uint64_t activeLo = w.skillActiveLo;
        while (activeLo != 0u) {
            const int ei = static_cast<int>(std::countr_zero(activeLo));
            activeLo &= activeLo - 1u;
            considerSkill(ei);
        }
        uint64_t activeHi = w.skillActiveHi;
        while (activeHi != 0u) {
            const int ei = 64 + static_cast<int>(std::countr_zero(activeHi));
            activeHi &= activeHi - 1u;
            considerSkill(ei);
        }
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            const sf::Actor& other = w.actors[j];
            if (other.active == 0 || other.dead != 0 || w.match.actorTeam[j] == selfTeam) {
                continue;
            }
            bool contact = false;
            if (other.weaponThrown == 0 && other.weaponDmg > 0) {
                const sf::WeaponStrikeProfile st =
                    sf::ResolveWeaponStrike(other.weaponKind, sf::EffectiveWeaponTuning(other));
                contact = st.enabled;
            }
            EnemyInfo& info = enemies[enemyCount++];
            info.index = j;
            info.pos = other.pos;
            info.reach = contact ? std::min(145.0f, ActorWeaponReach(w, other) + 14.0f) : 0.0f;
        }
    }
};

float EvalDanger(const ThreatContext& ctx, sf::Vec2 pos, bool includeSpikes,
                 float enemyActorScale) {
    float danger = 0.0f;
    const sf::Vec2 spikeHalf{sf::ACTOR_HALF_W - 1.0f, sf::ACTOR_HALF_H - 1.0f};
    const sf::Vec2 springHalf{sf::ACTOR_HALF_W + 4.0f, sf::ACTOR_HALF_H + 4.0f};
    const sf::Vec2 wormHalf{sf::ACTOR_HALF_W, sf::ACTOR_HALF_H};
    for (int i = 0; i < ctx.hazardCount; ++i) {
        const AirLandingHazard& h = ctx.hazards[i];
        if (h.type == sf::MAP_ENTITY_SPIKE) {
            if (includeSpikes && AirLandingHazardOverlaps(h, pos, spikeHalf)) {
                danger += 1.65f;
            }
        } else if (h.type == sf::MAP_ENTITY_SPRING) {
            if (AirLandingHazardOverlaps(h, pos, springHalf)) {
                danger += 0.30f;
            }
        } else if (h.type == sf::MAP_ENTITY_WORMHOLE) {
            if (AirLandingHazardOverlaps(h, pos, wormHalf)) {
                danger += 0.50f;
            }
        }
    }
    for (int i = 0; i < ctx.skillCount; ++i) {
        const ThreatSkill& st = ctx.skills[i];
        const float d2 = PointSegmentDistanceSq(pos, st.a, st.b);
        if (d2 >= st.pad * st.pad) continue;
        const float closeness =
            1.0f - sf::Clamp((std::sqrt(d2) - st.radius) / st.denom, 0.0f, 1.0f);
        if (closeness > 0.0f) {
            danger += closeness * st.scale * st.areaMul;
        }
    }
    if (enemyActorScale > 0.0f) {
        for (int i = 0; i < ctx.enemyCount; ++i) {
            const ThreatContext::EnemyInfo& en = ctx.enemies[i];
            if (en.reach <= 1.0f) continue;
            const float dx = pos.x - en.pos.x;
            const float dy = pos.y - en.pos.y;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist < en.reach) {
                danger += enemyActorScale * (1.0f - dist / en.reach);
            }
        }
    }
    return danger;
}

bool IsContactActor(const sf::Actor& actor) {
    if (actor.weaponThrown != 0 || actor.weaponDmg <= 0) {
        return false;
    }
    const sf::WeaponStrikeProfile strike =
        sf::ResolveWeaponStrike(actor.weaponKind, sf::EffectiveWeaponTuning(actor));
    return strike.enabled;
}

bool IsContactWeapon(const sf::World& world, const sf::Actor& self) {
    (void)world;
    return IsContactActor(self);
}

bool CanStandSafeX(const sf::World& world, const sf::Actor& self, float x) {
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    if (x < sf::ACTOR_HALF_W || x > maxX) return false;
    if (BodyBlockedAt(world, x, self.pos.y, 2.0f)) return false;
    if (!HasSupportAtX(world, x, feet, 12.0f)) return false;
    if (ActorBoxHazardMaskAt(world, x, self.pos.y, 1.0f) != 0u) return false;
    return true;
}

float ComputeDesiredRange(const sf::World& world, const sf::Actor& self,
                          const sf::Actor& target, bool contact) {
    if (contact) {
        const float reach = ActorWeaponReach(world, self);
        return sf::Clamp(reach * 0.72f, 34.0f, 66.0f);
    }
    float desired = PreferredRange(self.weaponKind) * 0.78f;
    desired = sf::Clamp(desired, 88.0f, 150.0f);
    if (IsContactActor(target)) {
        const float enemyReach = ActorWeaponReach(world, target);
        desired = std::max(desired, enemyReach + 38.0f);
        desired = std::min(desired, 175.0f);
    }
    return desired;
}

void ComputeFlankSlot(const sf::World& world, int selfIndex, int targetIndex, float desiredRange,
                      int& outSide, float& outMag) {
    const uint8_t team = world.match.actorTeam[selfIndex];
    int allies[sf::MAX_ACTORS];
    int n = 0;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& a = world.actors[j];
        if (a.active == 0 || a.dead != 0 || world.match.actorTeam[j] != team) continue;
        allies[n++] = j;
    }
    if (n <= 1) {
        const sf::Actor& self = world.actors[selfIndex];
        const sf::Actor& target = world.actors[targetIndex];
        outSide = (self.pos.x >= target.pos.x) ? 1 : -1;
        outMag = 1.0f;
        return;
    }
    // 按相对目标的 x 排序，尽量从左/右交替分配包夹站位；同侧多名队友拉开距离。
    const sf::Actor& target = world.actors[targetIndex];
    for (int i = 1; i < n; ++i) {
        const int key = allies[i];
        const float kx = world.actors[key].pos.x - target.pos.x;
        int j = i - 1;
        while (j >= 0) {
            const int prev = allies[j];
            const float px = world.actors[prev].pos.x - target.pos.x;
            if (px < kx || (px == kx && prev < key)) break;
            allies[j + 1] = prev;
            --j;
        }
        allies[j + 1] = key;
    }
    int rank = 0;
    for (int i = 0; i < n; ++i) {
        if (allies[i] == selfIndex) {
            rank = i;
            break;
        }
    }
    int side = ((rank & 1) == 0) ? -1 : 1;
    int sideRank = 0;
    for (int i = 0; i < rank; ++i) {
        const int s = ((i & 1) == 0) ? -1 : 1;
        if (s == side) ++sideRank;
    }
    outSide = side;
    outMag = 0.88f + 0.34f * static_cast<float>(sideRank);
    (void)desiredRange;
}

bool AimMoveSafe(const sf::World& world, const ThreatContext& ctx, const sf::Actor& self,
                 uint8_t aimButton, bool targetBelow, float enemyScale) {
    const int axisX = ((aimButton & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                      ((aimButton & sf::BTN_LEFT) != 0 ? 1 : 0);
    if (axisX == 0) return true;
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float nextX = self.pos.x + static_cast<float>(axisX) * 22.0f;
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    if (nextX < sf::ACTOR_HALF_W || nextX > maxX) return false;
    if (BodyBlockedAt(world, nextX, self.pos.y, 2.0f)) return false;
    if (!targetBelow && !HasSupportAtX(world, nextX, feet, 12.0f)) return false;
    if (ActorBoxHazardMaskAt(world, nextX, self.pos.y, 1.0f) != 0u) return false;
    const float dHere = EvalDanger(ctx, self.pos, true, enemyScale);
    const float dNext = EvalDanger(ctx, sf::Vec2{nextX, self.pos.y}, true, enemyScale);
    if (dNext > dHere + 0.12f && dNext > 0.25f) return false;
    return true;
}

int FindEscapeAxis(const sf::World& world, const ThreatContext& ctx, int selfIndex,
                   bool contactSelf) {
    const sf::Actor& self = world.actors[selfIndex];
    const float enemyScale = contactSelf ? 0.25f : 1.0f;
    const float dHere = EvalDanger(ctx, self.pos, true, enemyScale);
    if (dHere < 0.35f) return 0;
    int bestAxis = 0;
    float bestScore = dHere;
    for (int axis = -1; axis <= 1; axis += 2) {
        bool ok = false;
        float testX = self.pos.x + static_cast<float>(axis) * 30.0f;
        for (int step = 0; step < 5; ++step) {
            if (CanStandSafeX(world, self, testX)) {
                ok = true;
                break;
            }
            testX += static_cast<float>(axis) * 30.0f;
        }
        if (!ok) continue;
        const float d = EvalDanger(ctx, sf::Vec2{testX, self.pos.y}, true, enemyScale);
        if (d < bestScore - 0.10f) {
            bestScore = d;
            bestAxis = axis;
        }
    }
    return bestAxis;
}

uint8_t DirButtonForSign(int axis) {
    return (axis > 0) ? sf::BTN_RIGHT : ((axis < 0) ? sf::BTN_LEFT : 0u);
}

int dirFromAimButton(uint8_t buttons) {
    return ((buttons & sf::BTN_RIGHT) != 0 ? 1 : 0) - ((buttons & sf::BTN_LEFT) != 0 ? 1 : 0);
}

// ============================================================================
// 路径执行与状态复位
// ============================================================================
void AdvancePathIndex(const sf::World& world, BotState& s, int tick, const sf::Actor& self) {
    (void)world;
    bool advanced = false;
    while (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        const float tolX = (step.dynEntity >= 0) ? 26.0f : 14.0f;
        const float tolY = (step.dynEntity >= 0) ? 26.0f : 20.0f;
        if (self.onGround != 0 && std::fabs(step.px - self.pos.x) <= tolX &&
            std::fabs(step.py - self.pos.y) <= tolY) {
            ++s.pathIndex;
            s.pathProgressTick = tick;
            advanced = true;
        } else {
            break;
        }
    }
    (void)advanced;
}

bool FollowPath(const sf::World& world, BotState& s, int tick, int selfIndex, uint8_t& outButtons) {
    outButtons = 0;
    if (s.pathCount <= 0 || s.pathIndex >= s.pathCount) {
        return false;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const BotPathStep& step = s.path[s.pathIndex];
    const BotPathStep& prev = s.path[(s.pathIndex > 0) ? (s.pathIndex - 1) : 0];
    if (self.onGround != 0 && step.edge == kEdgeWalk &&
        std::fabs(step.py - self.pos.y) > 44.0f) {
        ClearPath(s);
        s.pathReplanTick = tick + 6;
        s.unreachableUntilTick = tick + 8;
        return false;
    }

    if (step.edge == kEdgePortal && step.portal >= 0 &&
        step.portal < std::min(world.map.entityCount, sf::MAX_MAP_ENTITIES)) {
        const sf::MapEntity& we = world.map.entities[step.portal];
        const float wcX = (we.min.x + we.max.x) * 0.5f;
        const float wcY = (we.min.y + we.max.y) * 0.5f;
        if (s.pathPortalEntry != step.portal) {
            s.pathPortalEntry = step.portal;
            s.pathPortalTeleported = false;
        }
        const uint8_t selfBit = static_cast<uint8_t>(1u << selfIndex);
        if (!s.pathPortalTeleported) {
            const float dxE = self.pos.x - step.exitX;
            const float dyE = self.pos.y - step.exitY;
            const float dxW = self.pos.x - wcX;
            const float dyW = self.pos.y - wcY;
            if (dxE * dxE + dyE * dyE < 86.0f * 86.0f &&
                dxE * dxE + dyE * dyE < dxW * dxW + dyW * dyW - 100.0f) {
                s.pathPortalTeleported = true;
            }
        }
        if (!s.pathPortalTeleported && (we.overlapMask & selfBit) != 0 &&
            sf::MapEntityOverlapsBox(we, self.pos,
                                     sf::Vec2{sf::ACTOR_HALF_W, sf::ACTOR_HALF_H})) {
            // 刚传送出来且仍与入口虫洞重叠：先横向走出虫洞范围，解除反向抑制后再进入。
            const float halfBox = (we.max.x - we.min.x) * 0.5f;
            const int side = (prev.px >= wcX) ? 1 : -1;
            const float outX = wcX + static_cast<float>(side) * (halfBox + sf::ACTOR_HALF_W + 8.0f);
            const float dxOut = outX - self.pos.x;
            if (std::fabs(dxOut) > 2.0f) {
                outButtons = (dxOut > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else {
                outButtons = (side > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            }
            return true;
        }
        if (s.pathPortalTeleported) {
            if (self.onGround == 0) {
                const int ax = AirSteerAxis(self.vel.x, step.px - self.pos.x, world.tune);
                outButtons = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0u);
                return true;
            }
            if (std::fabs(step.py - self.pos.y) > 48.0f) {
                ClearPath(s);
                s.pathReplanTick = tick + 6;
                s.unreachableUntilTick = tick + 8;
                return false;
            }
            const float dx = step.px - self.pos.x;
            if (std::fabs(dx) > 4.0f) {
                outButtons = (dx > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else {
                outButtons = 0;
            }
            return true;
        }
        if (self.onGround != 0 && std::fabs(self.pos.y - wcY) > 110.0f &&
            std::fabs(self.pos.y - step.exitY) > 110.0f) {
            ClearPath(s);
            s.pathReplanTick = tick + 6;
            s.unreachableUntilTick = tick + 8;
            return false;
        }
        if (self.onGround == 0) {
            const int ax = AirSteerAxis(self.vel.x, wcX - self.pos.x, world.tune);
            outButtons = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0u);
            return true;
        }
        const float dx = wcX - self.pos.x;
        if (std::fabs(dx) > 3.0f) {
            outButtons = (dx > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
        } else {
            outButtons = 0;
        }
        return true;
    }
    if (step.edge == kEdgeJump) {
        float prevX = prev.px;
        const float jumpDx = step.px - prev.px;
        if (self.onGround != 0 && std::fabs(jumpDx) > 20.0f) {
            // 起跳点紧贴尖刺/虫洞等实体时，制动过冲会直接踩进危险区；向反方向
            // 退开半个身位再蓄力起跳，给刹车和起跳留安全余量。
            const float dirSign = (jumpDx > 0.0f) ? 1.0f : -1.0f;
            if (ActorBoxHazardMaskAt(world, prev.px + dirSign * 10.0f, prev.py, 1.0f) != 0u) {
                prevX -= dirSign * 12.0f;
            }
        }
        const float dx = prevX - self.pos.x;
        if (std::fabs(dx) > 4.0f || std::fabs(self.vel.x) > 26.0f) {
            if (std::fabs(dx) > 3.5f) {
                outButtons = (dx > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else if (std::fabs(self.vel.x) > 22.0f) {
                outButtons = (self.vel.x > 0.0f) ? sf::BTN_LEFT : sf::BTN_RIGHT;
            } else {
                outButtons = 0;
            }
            return true;
        }
        if (self.onGround == 0) {
            outButtons = 0;
            return true;
        }
        const float targetFeet = step.py - sf::ACTOR_HALF_H;
        if (StartJumpPlan(world, s, tick, selfIndex, kJumpPath, step.px, targetFeet)) {
            outButtons = sf::BTN_UP;
            return true;
        }
        ClearPath(s);
        s.pathReplanTick = tick + 10;
        s.unreachableUntilTick = tick + 12;
        return false;
    }
    if (step.edge == kEdgeDrop) {
        if (self.onGround != 0) {
            if (s.jumpPhase != JUMP_IDLE) {
                ClearJump(s);
            }
            const float dx = step.px - self.pos.x;
            if (std::fabs(dx) <= 3.0f) {
                ClearPath(s);
                s.pathReplanTick = tick + 10;
                s.unreachableUntilTick = tick + 12;
                return false;
            }
            const int dir = (dx > 0.0f) ? 1 : -1;
            const float nextX = self.pos.x + static_cast<float>(dir) * 16.0f;
            if (BodyBlockedAt(world, nextX, self.pos.y, 2.0f)) {
                ClearPath(s);
                s.pathReplanTick = tick + 10;
                s.unreachableUntilTick = tick + 12;
                return false;
            }
            outButtons = (dir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            return true;
        }
        if (s.jumpPhase == JUMP_IDLE) {
            s.jumpPhase = JUMP_DROP;
            s.jumpStartTick = tick;
            s.jumpKind = kJumpPath;
            s.jumpTargetX = step.px;
            s.jumpTargetFeetY = step.py - sf::ACTOR_HALF_H;
            s.jumpHoldRemain = 0;
        }
        const int ax = AirSteerAxis(self.vel.x, step.px - self.pos.x, world.tune);
        outButtons = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0u);
        return true;
    }
    const float dx = step.px - self.pos.x;
    if (std::fabs(dx) > 4.0f) {
        const int dir = (dx > 0.0f) ? 1 : -1;
        const float nextX = self.pos.x + static_cast<float>(dir) * 14.0f;
        if (self.onGround != 0 && BodyBlockedAt(world, nextX, self.pos.y, 2.0f)) {
            outButtons = 0;
        } else {
            outButtons = (dir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
        }
    } else {
        outButtons = 0;
    }
    return true;
}

void ResetTransient(BotState& s) {
    ClearPath(s);
    ClearJump(s);
    s.prevOut = 0;
    s.forceAimTicks = 0;
    s.stuckTicks = 0;
    s.pathReplanTick = -1;
    s.unreachableUntilTick = -1;
    s.navThinkTick = -1;
    s.pendingSkillMask = 0;
    s.pendingSkillTicks = 0;
    s.lastFireBits = 0;
    s.threatEscapeUntil = -1;
    s.threatEscapeAxis = 0;
    s.airSteerTarget = 0;
    s.airEscapeDir = 0;
    s.airEscapeUntil = -1;
}

void ResetState(BotState& s, uint32_t seed, int actorIndex) {
    s = BotState{};
    s.actorIndex = actorIndex;
    s.rng = (seed != 0u) ? seed : (0x9E3779B9u ^ (static_cast<uint32_t>(actorIndex) * 0x85EBCA6Bu));
    if (s.rng == 0u) s.rng = 1u;
    s.defaultReactionTicks = 10 + static_cast<int>(NextRandom(s.rng) % 7u);
    s.nextDecisionTick = (actorIndex * 2) % 6;
    s.pathTargetIndex = -1;
    s.focusTarget = -1;
    s.lastSkillCastTick = -1000;
    s.navStaticValid = false;
}

// 多队友时选择“队伍共同焦点目标”：低血/近队伍重心优先，保证集火。
int ChooseFocusTarget(const sf::World& world, int selfIndex) {
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    sf::Vec2 centroid{0.0f, 0.0f};
    int allyCount = 0;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& a = world.actors[j];
        if (a.active == 0 || a.dead != 0 || world.match.actorTeam[j] != selfTeam) continue;
        centroid.x += a.pos.x;
        centroid.y += a.pos.y;
        ++allyCount;
    }
    if (allyCount > 0) {
        centroid.x /= static_cast<float>(allyCount);
        centroid.y /= static_cast<float>(allyCount);
    }
    const sf::Actor& self = world.actors[selfIndex];
    int best = -1;
    float bestScore = -1e30f;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& e = world.actors[j];
        if (j == selfIndex || e.active == 0 || e.dead != 0 ||
            world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        const float dTeam = std::sqrt((e.pos.x - centroid.x) * (e.pos.x - centroid.x) +
                                      (e.pos.y - centroid.y) * (e.pos.y - centroid.y));
        const float dSelf = std::sqrt((e.pos.x - self.pos.x) * (e.pos.x - self.pos.x) +
                                      (e.pos.y - self.pos.y) * (e.pos.y - self.pos.y));
        float score = (100.0f - static_cast<float>(e.hp)) * 1.1f;
        score -= dTeam * 0.22f;
        score -= dSelf * 0.16f;
        // 优先正在攻击/威胁高的敌人，同时让全队选到同一个目标。
        score += static_cast<float>(e.weaponDmg) * 0.25f;
        if (IsContactActor(e)) score += 6.0f;
        if (e.skillCooldown <= 1 || e.ultimateCooldown <= 1) score += 4.0f;
        if (score > bestScore || (score == bestScore && j < best)) {
            bestScore = score;
            best = j;
        }
    }
    return best;
}

// ============================================================================
// 主决策：寻路 + 战斗走位 + 精准技能释放
// ============================================================================
// 队友安全最终兜底在保留脉冲/刹车按键时不进行大幅改向（由 preserveSafeMotion 控制）。
uint8_t ThinkMaster(BotState& s, const sf::World& world, const SfBotParams* params,
                    const sf::MasterIntent* intent) {
    const int tick = world.tick;
    const int selfIndex = s.actorIndex;
    const uint8_t allowSkills = (intent != nullptr) ? intent->allowSkills : 3u;
    if (params != nullptr) {
        s.reactionTicks = (params->reactionTicks > 0) ? params->reactionTicks : s.defaultReactionTicks;
        s.aimNoise = (params->aimNoiseRadians >= 0.0f) ? params->aimNoiseRadians
                                                       : SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
        s.decisionTicks = (params->decisionTicks > 0) ? params->decisionTicks
                                                      : SF_BOT_DEFAULT_DECISION_TICKS;
        s.useSkills = (params->useSkills != 0) ? 1 : 0;
    } else {
        s.useSkills = 1;
    }
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS) return 0;
    const sf::Actor& self = world.actors[selfIndex];
    if (self.active == 0 || self.dead != 0) {
        ResetTransient(s);
        return 0;
    }

    int targetIndex = ChooseFocusTarget(world, selfIndex);
    if (targetIndex < 0) {
        ResetTransient(s);
        return 0;
    }
    if (targetIndex != s.focusTarget) {
        s.focusTarget = targetIndex;
        s.targetIndex = targetIndex;
        ClearPath(s);
        s.pathTargetIndex = -1;
        s.unreachableUntilTick = -1;
        s.sweepTimer = 0;
        s.sweepSign = 1;
        s.pendingSkillMask = 0;
        s.pendingSkillTicks = 0;
    }
    const sf::Actor& target = world.actors[targetIndex];

    // 挥砍节奏：周期性翻转武器瞄准侧，让刃部反复扫过目标身体刷新接触命中。
    ++s.sweepTimer;
    {
        const int period = 7 + (s.actorIndex % 3);
        if (s.sweepTimer >= period) {
            s.sweepTimer = 0;
            s.sweepSign = -s.sweepSign;
        }
    }

    // 1. 跳跃计划优先执行；滞空/下落中仍然允许瞄准并释放技能。
    if (s.jumpPhase != JUMP_IDLE) {
        uint8_t jb = 0;
        if (StepJumpPlan(world, s, tick, self, jb)) {
            if (self.onGround == 0 || s.jumpPhase == JUMP_AIR || s.jumpPhase == JUMP_DROP) {
                SkillPlan jp;
                PlanSkills(world, s, selfIndex, targetIndex, allowSkills, jp);
                uint8_t fb = 0;
                if ((jp.fireNowMask & 1u) != 0) fb |= sf::BTN_DASH;
                if ((jp.fireNowMask & 2u) != 0) fb |= sf::BTN_ULT;
                fb = static_cast<uint8_t>(fb & ~s.prevOut);
                if (fb != 0) {
                    jb = static_cast<uint8_t>(jb | fb);
                } else if (jp.hardAim &&
                           (s.jumpPhase == JUMP_DROP || s.jumpHoldRemain <= 0)) {
                    jb = jp.aimButton;
                }
                s.lastFireBits = fb;
            }
            uint8_t safe = MakeButtonsTeamSafe(world, selfIndex, jb, true);
            s.prevOut = safe;
            return safe;
        }
    }

    // 2. 踩在尖刺上立即脱困。
    if (self.onGround != 0 && s.jumpPhase == JUMP_IDLE &&
        ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f)) {
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        auto sideSafe = [&](int dir) {
            const float probeX = self.pos.x + static_cast<float>(dir) * (sf::ACTOR_HALF_W + 12.0f);
            return !BodyBlockedAt(world, probeX, self.pos.y, 2.0f) &&
                   ActorBoxHazardMaskAt(world, probeX, self.pos.y, 2.0f) == 0u &&
                   HasSupportAtX(world, probeX, feet, 12.0f);
        };
        int esc = SpikeEscapeDir(world, self);
        if (!sideSafe(esc) && sideSafe(-esc)) esc = -esc;
        if (sideSafe(esc) || sideSafe(-esc)) {
            const uint8_t bits = (esc > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            s.prevOut = bits;
            return bits;
        }
        // 两侧都走不了：尝试跳向安全落点。
        const float landX = FindSafeAirLandingX(world, selfIndex, self,
                                                self.pos.x + static_cast<float>(esc) * 140.0f);
        if (std::fabs(landX - self.pos.x) > 12.0f && HasSupportAtX(world, landX, feet, 12.0f)) {
            if (!StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                s.jumpPhase = JUMP_CHARGE;
                s.jumpKind = kJumpHop;
                s.jumpStartTick = tick;
                s.jumpHoldRemain = 0;
                s.jumpTargetX = landX;
                s.jumpTargetFeetY = feet;
                s.jumpAdvanced = false;
                s.jumpPlannedHold = -1;
            }
            s.prevOut = sf::BTN_UP;
            return sf::BTN_UP;
        }
        const uint8_t bits = (esc > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
        s.prevOut = bits;
        return bits;
    }

    ThreatContext ctx;
    ctx.Build(world, selfIndex);
    const bool contact = IsContactWeapon(world, self);
    const float desiredRange = ComputeDesiredRange(world, self, target, contact);
    int flankSide = 0;
    float flankMag = 1.0f;
    ComputeFlankSlot(world, selfIndex, targetIndex, desiredRange, flankSide, flankMag);
    s.flankSide = flankSide;
    s.flankMag = flankMag;
    const float mapMaxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float rawStandX =
        sf::Clamp(target.pos.x + static_cast<float>(flankSide) * desiredRange * flankMag,
                  sf::ACTOR_HALF_W, std::max(sf::ACTOR_HALF_W, mapMaxX));
    const bool sameLevel = std::fabs(target.pos.y - self.pos.y) <= 36.0f;
    const bool targetBelow = target.pos.y < self.pos.y - 36.0f;
    float standX = rawStandX;
    if (self.onGround != 0 && sameLevel && !CanStandSafeX(world, self, standX)) {
        // 不要为了走到理想射程点而掉下平台边缘。
        bool found = false;
        for (int off = 8; off <= 176 && !found; off += 8) {
            for (int sgn = 0; sgn < 2 && !found; ++sgn) {
                const float cx = sf::Clamp(rawStandX + static_cast<float>(sgn == 0 ? off : -off),
                                           sf::ACTOR_HALF_W,
                                           std::max(sf::ACTOR_HALF_W, mapMaxX));
                if (CanStandSafeX(world, self, cx)) {
                    standX = cx;
                    found = true;
                }
            }
        }
        if (!found) {
            const float altX =
                sf::Clamp(target.pos.x - static_cast<float>(flankSide) * desiredRange * flankMag,
                          sf::ACTOR_HALF_W, std::max(sf::ACTOR_HALF_W, mapMaxX));
            if (CanStandSafeX(world, self, altX)) {
                standX = altX;
                found = true;
            }
        }
        if (!found && CanStandSafeX(world, self, self.pos.x)) standX = self.pos.x;
    }
    const bool directClear =
        self.onGround != 0 && sameLevel && HorizontalGroundClear(world, self, self.pos.x, standX);

    // 3. 空中控制（非计划内腾空）。
    if (self.onGround == 0 && s.pathActive == 0) {
        float steerX = target.pos.x;
        if (targetBelow) {
            // 下落时目标在下方：不要直接落到目标头顶（会被目标身体托住而无法落地），
            // 改落向侧面的安全带，同时给同队包夹留出位置。
            float side = (flankSide != 0) ? static_cast<float>(flankSide)
                                          : ((self.pos.x >= target.pos.x) ? 1.0f : -1.0f);
            float off = std::max(62.0f, desiredRange);
            // 目标持有近战武器时，下落路径要避开其横向攻击范围，
            // 否则会在落地前被长武器连续挑空/连击。
            if (IsContactActor(target)) {
                off = std::max(off, ActorWeaponReach(world, target) + 34.0f);
            }
            float wantX = sf::Clamp(target.pos.x + side * off, sf::ACTOR_HALF_W,
                                    std::max(sf::ACTOR_HALF_W, mapMaxX));
            if (std::fabs(wantX - target.pos.x) < std::min(off * 0.75f, 58.0f)) {
                side = -side;
                wantX = sf::Clamp(target.pos.x + side * off, sf::ACTOR_HALF_W,
                                  std::max(sf::ACTOR_HALF_W, mapMaxX));
            }
            steerX = FindSafeAirLandingX(world, selfIndex, self, wantX);
            const float safeSideDist = IsContactActor(target)
                                           ? ActorWeaponReach(world, target) + 20.0f
                                           : 46.0f;
            if (std::fabs(steerX - target.pos.x) < safeSideDist) {
                const float otherX = sf::Clamp(target.pos.x - side * off, sf::ACTOR_HALF_W,
                                               std::max(sf::ACTOR_HALF_W, mapMaxX));
                const float alt = FindSafeAirLandingX(world, selfIndex, self, otherX);
                if (std::fabs(alt - target.pos.x) > std::fabs(steerX - target.pos.x)) {
                    steerX = alt;
                }
            }
        } else if (!AirTowardTargetSafe(world, self, target)) {
            steerX = FindSafeAirLandingX(world, selfIndex, self, standX);
        }
        const int ax = AirSteerAxis(self.vel.x, steerX - self.pos.x, world.tune);
        const uint8_t bits = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0u);
        // 被击飞/自然滞空时也允许立刻释放技能或挥砍反击，避免只能被动挨打。
        SkillPlan airPlan;
        PlanSkills(world, s, selfIndex, targetIndex, allowSkills, airPlan);
        const bool airAimSafe =
            !targetBelow || std::fabs(target.pos.x - self.pos.x) >= 46.0f || self.vel.y > 0.0f;
        if (airPlan.fireNowMask != 0 || (airPlan.hardAim && airAimSafe)) {
            uint8_t fb = 0;
            if ((airPlan.fireNowMask & 1u) != 0) fb |= sf::BTN_DASH;
            if ((airPlan.fireNowMask & 2u) != 0) fb |= sf::BTN_ULT;
            fb = static_cast<uint8_t>(fb & ~s.prevOut);
            uint8_t base = airPlan.aimButton;
            if (fb == 0 && !airPlan.hardAim) base = bits;
            const uint8_t out = static_cast<uint8_t>(base | fb);
            s.prevOut = out;
            s.lastFireBits = fb;
            return out;
        }
        if (contact && !targetBelow && AirTowardTargetSafe(world, self, target)) {
            const float rdx = target.pos.x - self.pos.x;
            const float rdy = target.pos.y - self.pos.y;
            const uint8_t aim = AimButtonsForDir(sf::Vec2{rdx, rdy});
            s.prevOut = aim;
            return aim;
        }
        s.prevOut = bits;
        return bits;
    }

    // 4. 路径管理与执行。
    if (s.pathActive && (s.pathCount <= 0 || s.pathIndex >= s.pathCount)) {
        ClearPath(s);
    }
    if (s.pathActive && directClear && s.jumpPhase == JUMP_IDLE) {
        ClearPath(s);
    }
    if (s.pathActive && s.jumpPhase == JUMP_IDLE) {
        const bool staleGoal =
            std::fabs(standX - s.pathGoalX) > 48.0f ||
            std::fabs(target.pos.y - s.pathGoalY) > 40.0f ||
            s.pathTargetIndex != targetIndex;
        if (staleGoal && tick >= s.lastPathTick + 10) {
            ClearPath(s);
            s.navThinkTick = tick;
        }
    }
    if (!s.pathActive && !directClear && self.onGround != 0 && tick >= s.navThinkTick &&
        tick >= s.unreachableUntilTick) {
        s.navThinkTick = tick + 6;
        bool ok = PlanPath(world, s, tick, selfIndex, standX, target.pos.y, 27.0f, true, targetIndex);
        if (!ok && flankSide != 0) {
            ok = PlanPath(world, s, tick, selfIndex, target.pos.x, target.pos.y, 34.0f, true,
                          targetIndex);
        }
        if (!ok && sameLevel) {
            // 同层但被尖刺/障碍隔断时，尝试直接朝目标规划（允许更宽松落点）。
            ok = PlanPath(world, s, tick, selfIndex, target.pos.x, target.pos.y, 46.0f, false,
                          targetIndex);
        }
        if (!ok) {
            s.unreachableUntilTick = tick + 16;
            s.unreachableCount = std::min(s.unreachableCount + 1, 8);
        } else {
            s.unreachableCount = 0;
            if (s.pathCount <= 1 || s.pathIndex >= s.pathCount) {
                ClearPath(s);
            }
        }
    }
    if (self.onGround != 0 && s.pathActive && s.pathIndex < s.pathCount) {
        AdvancePathIndex(world, s, tick, self);
        if (s.pathIndex >= s.pathCount) {
            ClearPath(s);
        }
    }
    if (s.pathActive && s.jumpPhase == JUMP_IDLE && s.pathProgressTick >= 0 &&
        tick - s.pathProgressTick > 200) {
        ClearPath(s);
        s.unreachableUntilTick = tick + 16;
        s.navThinkTick = tick + 6;
    }
    // 沿路径移动途中，如果技能已能命中，优先停下瞄准/开火（保留路径，开火后继续走）。
    if (s.jumpPhase == JUMP_IDLE && s.pathActive && s.pathIndex < s.pathCount) {
        SkillPlan castPlan;
        PlanSkills(world, s, selfIndex, targetIndex, allowSkills, castPlan);
        if (castPlan.hardAim || castPlan.fireNowMask != 0) {
            uint8_t fb = 0;
            if ((castPlan.fireNowMask & 1u) != 0) fb |= sf::BTN_DASH;
            if ((castPlan.fireNowMask & 2u) != 0) fb |= sf::BTN_ULT;
            fb = static_cast<uint8_t>(fb & ~s.prevOut);
            uint8_t base = castPlan.aimButton;
            if (fb == 0 && castPlan.hardAim && self.onGround != 0 && (tick & 1) != 0 &&
                (base & sf::BTN_UP) != 0) {
                base = static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
            }
            const uint8_t safeBase =
                IsContactWeapon(world, self)
                    ? MakeButtonsTeamSafe(world, selfIndex, base,
                                          base == static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT))
                    : base;
            const uint8_t out = static_cast<uint8_t>(safeBase | fb);
            s.prevOut = out;
            s.lastFireBits = fb;
            return out;
        }
    }
    if (s.pathActive && s.pathIndex < s.pathCount) {
        uint8_t pb = 0;
        if (FollowPath(world, s, tick, selfIndex, pb)) {
            if (s.jumpPhase != JUMP_IDLE) {
                s.prevOut = MakeButtonsTeamSafe(world, selfIndex, pb, true);
                return s.prevOut;
            }
            const uint8_t safe = MakeButtonsTeamSafe(world, selfIndex, pb, false);
            s.prevOut = safe;
            return safe;
        }
    }

    // 5. 危险规避：持续评估当前位置，必要时横向逃离危险区。
    if (self.onGround != 0) {
        const float enemyScale = contact ? 0.25f : 1.0f;
        const float dHere = EvalDanger(ctx, self.pos, true, enemyScale);
        if (tick >= s.threatEscapeUntil) {
            if (dHere > 0.62f) {
                const int esc = FindEscapeAxis(world, ctx, selfIndex, contact);
                if (esc != 0) {
                    s.threatEscapeAxis = esc;
                    s.threatEscapeUntil = tick + 18;
                }
            }
        }
        if (tick < s.threatEscapeUntil && s.threatEscapeAxis != 0) {
            // 危险区里只做横向移动；若已在安全位置提前结束。
            if (dHere < 0.20f) {
                s.threatEscapeUntil = tick;
            } else {
                const float escapeX = self.pos.x + static_cast<float>(s.threatEscapeAxis) * 24.0f;
                if (CanStandSafeX(world, self, escapeX)) {
                    uint8_t bits = DirButtonForSign(s.threatEscapeAxis);
                    bits = MakeButtonsTeamSafe(world, selfIndex, bits, false);
                    s.prevOut = bits;
                    return bits;
                }
                s.threatEscapeUntil = tick;
            }
        }
    }

    // 6. 直战：技能规划 + 瞄准/走位。
    SkillPlan skillPlan;
    PlanSkills(world, s, selfIndex, targetIndex, allowSkills, skillPlan);

    uint8_t baseButtons = 0;
    bool useBrace = false;
    bool forceExactAim = false;
    bool retreating = false;
    uint8_t fireBits = 0;
    if ((skillPlan.fireNowMask & 1u) != 0) fireBits |= sf::BTN_DASH;
    if ((skillPlan.fireNowMask & 2u) != 0) fireBits |= sf::BTN_ULT;
    fireBits = static_cast<uint8_t>(fireBits & ~s.prevOut);

    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const int toward = (dx >= 0.0f) ? 1 : -1;
    const float bodyY = self.pos.y + 8.0f;
    const float aimAng = std::atan2(target.pos.y - bodyY, target.pos.x - self.pos.x);
    const float enemyScale = contact ? 0.25f : 1.0f;

    // 远程纯技能武器在冷却较长且近战敌人贴身时，转向后撤拉开距离；快冷却时再回头瞄准。
    int nextCd = 100000;
    if (contact == false) {
        if (self.skillCooldown > 1) nextCd = std::min(nextCd, self.skillCooldown);
        if (self.ultimateCooldown > 1) nextCd = std::min(nextCd, self.ultimateCooldown);
        if (self.skillCooldown <= 1 || self.ultimateCooldown <= 1) nextCd = 0;
    }
    bool canKite = false;
    if (!contact && IsContactActor(target) && !targetBelow) {
        const int away = -toward;
        const float probeX = self.pos.x + static_cast<float>(away) * 42.0f;
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        canKite = (nextCd > 9) && (dist < desiredRange * 0.82f) && probeX > sf::ACTOR_HALF_W &&
                  probeX < mapMaxX && !BodyBlockedAt(world, probeX, self.pos.y, 2.0f) &&
                  HasSupportAtX(world, probeX, feet, 12.0f) &&
                  ActorBoxHazardMaskAt(world, probeX, self.pos.y, 1.0f) == 0u &&
                  EvalDanger(ctx, sf::Vec2{probeX, self.pos.y}, true, enemyScale) <
                      EvalDanger(ctx, self.pos, true, enemyScale);
    }

    if (canKite && !skillPlan.hardAim) {
        retreating = true;
        const int away = -toward;
        baseButtons = DirButtonForSign(away);
        fireBits = 0;
    } else if (skillPlan.hardAim) {
        useBrace = (dist <= desiredRange * 1.15f) || !AimMoveSafe(
            world, ctx, self, skillPlan.aimButton, targetBelow, enemyScale);
        if (skillPlan.hardAimButtonsSource && (skillPlan.fireNowMask & 1u) != 0) {
            forceExactAim = true;
            useBrace = false;
        }
        if (skillPlan.hardAimButtonsSource && (skillPlan.fireNowMask & 2u) != 0 &&
            self.weaponKind == sf::WeaponKind::Katana && self.ultimateCooldown <= 1) {
            // 打刀大招按手部方向，不需要强制按键方向；保持默认即可。
        }
        baseButtons = skillPlan.aimButton;
        if (useBrace && !forceExactAim) {
            baseButtons = ((tick & 1) == 0) ? skillPlan.aimButton
                                            : static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
        }
    } else if (contact) {
        // 近战/接触武器：直接朝目标瞄准保证移动目标命中率；若连续接触且已命中
        // （命中遮罩未刷新），再主动摆到垂直方向/后撤一帧断开接触，回头打下一击。
        uint8_t aimBtn = AimButtonsForDir(DirFromAngle(aimAng));
        const uint8_t targetBit = static_cast<uint8_t>(1u << targetIndex);
        const bool contactHeld =
            self.onGround != 0 &&
            (self.weaponContactMask & targetBit) != 0 &&
            (self.weaponHitMask & targetBit) != 0;
        bool brokeContact = false;
        if (contactHeld) {
            // 持续贴住目标时命中遮罩不会刷新：长条武器摆到垂直方向断开接触，
            // 圆盘盾牌旋转不改变盾面位置则后撤一步；回头再打下一击。
            if (self.weaponKind == sf::WeaponKind::Shield) {
                const uint8_t awayBtn = DirButtonForSign(-toward);
                if (AimMoveSafe(world, ctx, self, awayBtn, targetBelow, enemyScale)) {
                    aimBtn = awayBtn;
                    brokeContact = true;
                }
            } else {
                for (int k = 0; k < 2 && !brokeContact; ++k) {
                    const float sign = ((k == 0) ? s.sweepSign : -s.sweepSign) > 0 ? 1.0f : -1.0f;
                    const sf::Vec2 perp = DirFromAngle(aimAng + sign * sf::kPi * 0.5f);
                    const uint8_t cand = AimButtonsForDir(perp);
                    if (AimMoveSafe(world, ctx, self, cand, targetBelow, enemyScale)) {
                        aimBtn = cand;
                        brokeContact = true;
                    }
                }
            }
            if (brokeContact) {
                useBrace = false;
                forceExactAim = false;
            }
        }
        const bool approach = !brokeContact && (dist > desiredRange * 1.22f || targetBelow);
        const bool moveOk = brokeContact ||
                            AimMoveSafe(world, ctx, self, aimBtn, targetBelow, enemyScale);
        if (!brokeContact) {
            useBrace = !approach || !moveOk;
        }
        if (useBrace && approach && self.onGround != 0) {
            // 靠近途中被地形/危险物挡住：先检查能不能短跳越过障碍。
            const int axisX = (dirFromAimButton(aimBtn) > 0) ? 1 : ((dirFromAimButton(aimBtn) < 0) ? -1 : 0);
            float nearD = 0.0f, farD = 0.0f;
            if (axisX != 0 && AheadObstacle(world, self, axisX, nearD, farD) &&
                nearD < kAheadObstacleRange && (target.pos.x - self.pos.x) * static_cast<float>(axisX) > nearD - 8.0f) {
                float landX = 0.0f;
                const float feet = self.pos.y - sf::ACTOR_HALF_H;
                if (FindHopLanding(world, self, axisX, nearD, farD, landX)) {
                    const bool landOnTarget =
                        std::fabs(landX - target.pos.x) < 42.0f &&
                        std::fabs(target.pos.y - self.pos.y) < 70.0f;
                    if (!landOnTarget &&
                        StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                        s.prevOut = sf::BTN_UP;
                        return sf::BTN_UP;
                    }
                }
            }
        }
        uint8_t moveAimBtn = aimBtn;
        if (approach && std::fabs(dx) > 8.0f &&
            (self.weaponKind == sf::WeaponKind::Shuriken ||
             self.weaponKind == sf::WeaponKind::IceCone ||
             self.weaponKind == sf::WeaponKind::Trident ||
             self.weaponKind == sf::WeaponKind::Boomerang ||
             self.weaponKind == sf::WeaponKind::MeteorHammer)) {
            // 目标在空中时纯上下瞄准无法贴靠；这些武器接近时补上水平移动位。
            moveAimBtn = static_cast<uint8_t>(
                moveAimBtn | ((toward > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT));
        }
        baseButtons = useBrace ? (((tick & 1) == 0) ? aimBtn
                                                     : static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT))
                               : moveAimBtn;
        if (useBrace) {
            // 在够得着的距离内保持站桩连砍；若向前移动被边缘/危险阻挡则原地脉冲维持瞄准。
        }
    } else {
        // 纯技能远程：向目标预瞄/贴近；到达理想射程后脉冲站桩瞄准，技能就绪即可射。
        sf::Vec2 aimDir{dx, dy};
        if (std::fabs(dx) + std::fabs(dy) > 1e-3f) {
            aimDir = sf::Normalize(aimDir);
        }
        const uint8_t aimBtn = AimButtonsForDir(aimDir);
        const SkillRangeProfile smallProf = GetSkillProfile(self.weaponKind, false);
        const float minFireRange =
            (smallProf.valid && !smallProf.ring) ? smallProf.minAlong * 1.06f : 52.0f;
        const bool tooClose = dist < minFireRange;
        const int away = -toward;
        const bool canBackOff = tooClose && self.onGround != 0 &&
                                AimMoveSafe(world, ctx, self, DirButtonForSign(away),
                                            targetBelow, enemyScale);
        const bool approach = !tooClose && (dist > desiredRange * 1.12f || !sameLevel);
        const bool moveOk = AimMoveSafe(world, ctx, self, aimBtn, targetBelow, enemyScale);
        if (canBackOff) {
            baseButtons = DirButtonForSign(away);
            useBrace = false;
            retreating = true;
        } else {
            useBrace = !approach || !moveOk;
            baseButtons = useBrace ? (((tick & 1) == 0) ? aimBtn
                                                         : static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT))
                                   : aimBtn;
        }
    }

    // 地面直战兜底：遇到尖刺等障碍时尝试短跳；被断层的边缘阻挡时不要继续冲。
    if (!retreating && self.onGround != 0 && baseButtons != 0) {
        const int axisX = ((baseButtons & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                          ((baseButtons & sf::BTN_LEFT) != 0 ? 1 : 0);
        if (axisX != 0) {
            float nearD = 0.0f;
            float farD = 0.0f;
            if (AheadObstacle(world, self, axisX, nearD, farD) && nearD < kAheadObstacleRange) {
                const float targetDx = target.pos.x - self.pos.x;
                const bool towardTargetObstacle = targetDx * static_cast<float>(axisX) > nearD - 8.0f;
                if (towardTargetObstacle) {
                    float landX = 0.0f;
                    const float feet = self.pos.y - sf::ACTOR_HALF_H;
                    if (FindHopLanding(world, self, axisX, nearD, farD, landX)) {
                        const bool landOnTarget =
                            std::fabs(landX - target.pos.x) < 42.0f &&
                            std::fabs(target.pos.y - self.pos.y) < 70.0f;
                        if (!landOnTarget &&
                            StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                            s.prevOut = sf::BTN_UP;
                            return sf::BTN_UP;
                        }
                    }
                    useBrace = true;
                    baseButtons = ((tick & 1) == 0) ? baseButtons
                                                    : static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
                }
            }
            const float feet = self.pos.y - sf::ACTOR_HALF_H;
            const float nextX = self.pos.x + static_cast<float>(axisX) * kEdgeSafeMargin;
            if (!targetBelow && !HasSupportAtX(world, nextX, feet, 12.0f)) {
                useBrace = true;
                baseButtons = ((tick & 1) == 0) ? baseButtons
                                                : static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
            }
        }
    }
    // 目标明显在下方且无路径时，允许主动走下平台边缘并在空中朝落点修正。
    if (!retreating && targetBelow && self.onGround != 0 && !s.pathActive && !useBrace) {
        // 已经有水平朝目标方向移动；Sanitize 边缘判断在上面被 targetBelow 放行。
    }

    // 地面按键瞄准向上时不能连续按住 W，否则会被跳跃蓄力系统当成起跳输入。
    // 隔帧用左右同时按（站桩、不改变面向/不移动、aim 保持）替换含 W 的瞄准键，让
    // jumpCharge 归零；实际释放技能那帧保留完整瞄准键，避免破坏按方向键判定的技能。
    if (self.onGround != 0 && (tick & 1) != 0 && fireBits == 0 &&
        (baseButtons & sf::BTN_UP) != 0) {
        baseButtons = static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
    }

    // 7. 最终队友普通攻击安全兜底（纯技能武器无普通伤害，不打断瞄准）。
    const uint8_t preSafe = baseButtons;
    uint8_t safeBase = baseButtons;
    if (contact) {
        const bool isBrace = (baseButtons == static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT));
        safeBase = MakeButtonsTeamSafe(world, selfIndex, baseButtons, isBrace);
    }
    if (self.weaponKind == sf::WeaponKind::Katana && (fireBits & sf::BTN_DASH) != 0 &&
        safeBase != preSafe) {
        fireBits = static_cast<uint8_t>(fireBits & ~sf::BTN_DASH);
    }
    // 手持武器飞行/刚出手时不再重复按技能。
    if (self.weaponThrown != 0) {
        fireBits = 0;
    }
    const uint8_t out = static_cast<uint8_t>(safeBase | fireBits);
    s.prevOut = out;
    s.lastFireBits = fireBits;
    return out;
}

} // namespace bot_master_driver
