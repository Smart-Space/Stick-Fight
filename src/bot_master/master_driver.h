#pragma once

// D14 bot_master 专用驱动（从 adv2_core 分叉，独立演进）。
//
// 与 bot_advance2 的关系：
// - bot_advance2.cpp 继续包含并冻结在 src/bot_advance2/adv2_core.h，对手难度不变；
// - 本文件由 src/bot_master 实时搜索与纯算法 rollout/对手预测共用，
//   后续收尾/压力/追击逻辑都在这里独立调整，不再影响 bot_advance2。
//
// 当前收尾改动（用于把超时局转成胜局）：
// 1. 全局收紧 PreferredRange（0.65×），更早贴入普攻/技能命中区并保持压迫；
// 2. 后撤/规避改为有限的保持距离带风筝，退到 1.25×hold 后停下继续输出，不再无限逃跑；
// 3. 领先 >= 20 HP 时进入收尾，保持距离再压近 0.8×，持续追打把领先转成击杀。
//
// 约束：只依赖 src/sim 头文件的只读 POD 与内联函数，不链接 raylib / 前端 / 模拟库；
// 不修改 World；随机只来自句柄内由 seed 初始化的 xorshift32，保证确定性可复现。

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>


#include "bot_master/master_intent.h"
#include "sim/bot_api.h"
#include "sim/types.h"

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
    uint8_t edge = kEdgeNone;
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

int SkillShotBranches(const sf::Actor& self, bool ultimate, SkillShotBranch out[2]) {
    auto Set = [&](int& n, float speed, float gravity, float pad, float weight) {
        if (n < 2 && weight > 0.001f) {
            out[n].speed = speed;
            out[n].gravity = gravity;
            out[n].hitPad = pad;
            out[n].weight = weight;
            ++n;
        }
    };
    int n = 0;
    switch (self.weaponKind) {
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
            Set(n, 760.0f, 380.0f, 8.0f, p);
            Set(n, 2400.0f, 0.0f, 8.0f, 1.0f - p);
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
            Set(n, 520.0f, 520.0f, 36.0f, p);
            Set(n, 760.0f, 0.0f, 10.0f, 1.0f - p);
        } else {
            Set(n, 520.0f, 520.0f, 36.0f, 1.0f);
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
    default:
        break;
    }
    return n;
}

sf::Vec2 PredictSkillAimPoint(const sf::World& world, const sf::Actor& self,
                              const sf::Actor& target, bool ultimate, float dist) {
    SkillShotBranch branches[2];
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
    SkillShotBranch branches[2];
    const int n = SkillShotBranches(self, ultimate, branches);
    if (n <= 0) {
        return -1.0f;
    }
    const float dirLen = sf::Length(aimDir);
    if (dirLen < 1e-4f) {
        return 0.0f;
    }
    aimDir = {aimDir.x / dirLen, aimDir.y / dirLen};
    const float weaponLen = std::max(4.0f, sf::EffectiveWeaponTuning(self).length) + 2.0f;
    const sf::Vec2 origin{self.weaponPose.grip.x + aimDir.x * weaponLen,
                          self.weaponPose.grip.y + aimDir.y * weaponLen};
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
            pred = PredictTargetPos(world, target, t * 60.0f);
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
        bool hit = false;
        const sf::Vec2 predCenter = pred;
        const float moveScale = sf::MotionScale(world.tune);
        for (int s = -2; s <= 2 && !hit; ++s) {
            const float ts = sf::Clamp(t + static_cast<float>(s) * sf::DT, 0.05f, 4.0f);
            const float dtFromPred = ts - t;
            const sf::Vec2 tp{predCenter.x + target.vel.x * dtFromPred * moveScale,
                              predCenter.y + target.vel.y * dtFromPred * moveScale};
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
        for (int s = 1; s < steps; ++s) {
            const float ts = t * static_cast<float>(s) / static_cast<float>(steps);
            const sf::Vec2 p{origin.x + aimDir.x * b.speed * ts,
                             origin.y + aimDir.y * b.speed * ts -
                                 0.5f * b.gravity * ts * ts};
            if (RectOverlapsSolid(world, p.x - 2.5f, p.y - 2.5f, p.x + 2.5f, p.y + 2.5f, false)) {
                blocked = true;
                break;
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
void BuildNav(sf::World const& world, BotState& s, int tick) {
    // 同一 tick 内（例如侧翼失败后的第二次 PlanPath）地图相位不变，复用已构建节点。
    if (s.navTick == tick) {
        return;
    }
    s.navCount = 0;
    s.navTick = tick;
    std::fill(&s.nodeAt[0][0],
              &s.nodeAt[0][0] + sf::MAP_MAX_H * sf::MAP_MAX_W,
              static_cast<int16_t>(-1));
    std::fill(&s.navColMask[0], &s.navColMask[0] + sf::MAP_MAX_W, 0u);
    // 地图实体类型/活跃状态在一局中固定，扫描地形格点前按类型收集一次，避免
    // 每个候选格点都完整遍历实体表并做类型过滤。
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
            if (hazardBlocked) {
                continue;
            }
            if (s.navCount >= kNavMaxNodes) {
                break;
            }
            const int index = s.navCount++;
            s.nodeAt[ty][tx] = static_cast<int16_t>(index);
            s.navColMask[tx] |= (1u << static_cast<unsigned>(ty));
            s.navTx[index] = static_cast<int8_t>(tx);
            s.navTy[index] = static_cast<int8_t>(ty);
            s.navDyn[index] = -1;
        }
    }
    // 当前移动平台/旋转板顶面允许作为临时落点（每次重建取当前相位）。
    s.navStaticCount = s.navCount;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& e = world.map.entities[i];
        if (e.active == 0 || e.type != sf::MAP_ENTITY_MOVING_PLATFORM) {
            continue;
        }
        const float halfW = (e.max.x - e.min.x) * 0.5f;
        if (halfW < 3.0f) {
            continue;
        }
        const float cx = (e.min.x + e.max.x) * 0.5f;
        const float feet = e.max.y;
        for (int k = -1; k <= 1; ++k) {
            if (s.navCount >= kNavMaxNodes) {
                break;
            }
            float x = (k == 0) ? cx : ((k < 0) ? e.min.x + std::min(14.0f, halfW) : e.max.x - std::min(14.0f, halfW));
            if (k != 0 && halfW < 20.0f) {
                continue;
            }
            const float y = feet + sf::ACTOR_HALF_H;
            if (BodyBlockedAt(world, x, y, 2.0f)) {
                continue;
            }
            if (ActorBoxHitsSpikeAt(world, x, y, -1.5f)) {
                continue;
            }
            const int dynIndex = s.navCount - s.navStaticCount;
            const int index = s.navCount++;
            s.navTx[index] = -1;
            s.navTy[index] = -1;
            s.navDyn[index] = static_cast<int8_t>(i);
            s.navDynPx[dynIndex] = x;
            s.navDynPy[dynIndex] = y;
        }
    }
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
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float bodyH = sf::ACTOR_HALF_H * 2.0f;

    // 起点与目标所在列：竖直通道净空（跳跃上升/落入目标需要）。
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
        // 下落时目标上方到起点之间不能有平台挡住落点。
        if (RectOverlapsSolid(world, toPos.x - halfW, toFeet + 4.0f, toPos.x + halfW,
                              fromFeet + 2.0f)) {
            return false;
        }
    }
    // 中间列：下落保持严格净空；跳跃允许越过低于实际跳跃高度的平台/墙体。
    // 每列内缩 1px，等价于按列行位图一次比较，避免逐列调用矩形求交。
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
            int ty1 = (interMaxY >= mapH) ? (map.height - 1)
                                          : static_cast<int>(interMaxY * kInvTile);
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
                    if (((map.solidRowsByColumn[tx] | map.oneWayRowsByColumn[tx]) &
                         rowMask) != 0u) {
                        return false;
                    }
                }
            }
        }
    }
    // 高竖直地刺挡住通道；贴地低刺可以跳过。
    const float spanMin = minX - halfW;
    const float spanMax = maxX + halfW;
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
    // 同层相邻格/平台步行。
    if (ady <= 8.0f && adx <= static_cast<float>(sf::TILE_SIZE) * 1.08f) {
        // 不同平台节点之间的窄缝不能直接走（由跳跃边处理）。
        if (s.navDyn[u] >= 0 || s.navDyn[v] >= 0) {
            if (adx > static_cast<float>(sf::TILE_SIZE) * 0.7f) {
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
    if (adx > arc.reach * 0.92f) {
        return false;
    }
    if (dy > arc.apex * 0.86f) {
        return false;
    }
    if (adx < 10.0f && dy > 8.0f) {
        return false;
    }
    // 同列/几乎同列向下：仅限上平台边缘滑落（dx 太小一般不是有效下落）。
    const float gravity = std::max(50.0f, world.tune.gravity);
    if (dy < -8.0f) {
        const float fallTime = std::sqrt(std::max(0.0f, 2.0f * (-dy) / gravity));
        const float reachFall = std::max(10.0f, world.tune.moveSpeed) * fallTime * 0.82f;
        if (adx <= reachFall && !JumpCorridorClear(world, a, b, true, activeSpikes, spikeCount)) {
            outEdge = kEdgeDrop;
            outCost = 55.0f + adx * 0.8f + (-dy) * 0.32f;
            return true;
        }
    }
    if (!JumpCorridorClear(world, a, b, false, activeSpikes, spikeCount)) {
        return false;
    }
    outEdge = kEdgeJump;
    outCost = 105.0f + adx * 0.55f + (dy > 0.0f ? dy * 0.8f : (-dy) * 0.12f);
    return true;
}

bool ShotLineClear(const sf::World& world, sf::Vec2 from, sf::Vec2 to);

bool PlanPath(const sf::World& world, BotState& s, int tick, int selfIndex, int targetIndex,
              float sideOffsetX, float rangeScale = 1.0f, float engageBias = 0.0f,
              bool explicitGoal = false, float explicitGoalX = 0.0f,
              float explicitGoalY = 0.0f) {
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    if (self.onGround == 0) {
        return false;
    }
    BuildNav(world, s, tick);
    if (s.navCount <= 0) {
        return false;
    }
    int startNode = -1;
    float bestStart = 1e30f;
    for (int i = 0; i < s.navCount; ++i) {
        const float dx = std::fabs(NavNodeX(s, i) - self.pos.x);
        const float dy = std::fabs(NavNodeY(s, i) - self.pos.y);
        if (dx > 48.0f || dy > 30.0f) {
            continue;
        }
        const float score = dx + dy * 2.0f;
        if (score < bestStart) {
            bestStart = score;
            startNode = i;
        }
    }
    if (startNode < 0) {
        return false;
    }
    const float rangeMul = sf::Clamp(rangeScale, 0.4f, 2.0f);
    const float engage = sf::Clamp(engageBias, -1.0f, 1.0f);
    const float engageMul = sf::Clamp(1.0f - 0.30f * engage, 0.55f, 1.45f);
    const float hold = (PreferredRange(self.weaponKind) * kMasterRangeScale) * rangeMul * engageMul;
    const float goalX = explicitGoal ? explicitGoalX : (target.pos.x + sideOffsetX);
    const float goalY = explicitGoal ? explicitGoalY : target.pos.y;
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

    float gScore[kNavMaxNodes];
    int16_t parent[kNavMaxNodes];
    uint8_t parentEdge[kNavMaxNodes];
    uint8_t closed[kNavMaxNodes];
    int heapNode[kNavMaxNodes];
    float heapKey[kNavMaxNodes];
    int16_t heapWhere[kNavMaxNodes];
    constexpr float kInf = 1e30f;
    for (int i = 0; i < s.navCount; ++i) {
        gScore[i] = kInf;
        parent[i] = -1;
        parentEdge[i] = kEdgeNone;
        closed[i] = 0;
        heapWhere[i] = -1;
    }
    int heapSize = 0;
    auto heapLess = [&](int slotA, int slotB) {
        if (heapKey[slotA] != heapKey[slotB]) {
            return heapKey[slotA] < heapKey[slotB];
        }
        return heapNode[slotA] < heapNode[slotB];
    };
    auto heapSwap = [&](int a, int b) {
        if (a == b) return;
        const int na = heapNode[a];
        const int nb = heapNode[b];
        const float ka = heapKey[a];
        const float kb = heapKey[b];
        heapNode[a] = nb;
        heapNode[b] = na;
        heapKey[a] = kb;
        heapKey[b] = ka;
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
            if (key >= heapKey[slot]) {
                return;
            }
            heapKey[slot] = key;
        }
        while (slot > 0) {
            const int p = (slot - 1) / 2;
            if (!heapLess(slot, p)) {
                break;
            }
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
        return 0.45f * std::sqrt(dx * dx + dy * dy);
    };
    auto relax = [&](int from, int to, uint8_t edge, float cost) {
        if (closed[to] != 0) return;
        const float ng = gScore[from] + cost;
        if (ng < gScore[to]) {
            gScore[to] = ng;
            parent[to] = static_cast<int16_t>(from);
            parentEdge[to] = edge;
            heapPushOrDecrease(to, ng + heuristic(to));
        }
    };

    int losGoalChecks = 0;
    const bool rangedShooter = IsRangedWeaponKind(self.weaponKind) && self.weaponThrown == 0;
    float rangedLosMax = 0.0f;
    if (rangedShooter) {
        const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, false);
        rangedLosMax = prof.valid ? prof.maxAlong * 0.94f
                                  : PreferredRange(self.weaponKind) * 2.6f;
    }
    auto goalReached = [&](int node) {
        if (explicitGoal) {
            return std::fabs(NavNodeX(s, node) - goalX) <= 26.0f &&
                   std::fabs(NavNodeY(s, node) - goalY) <= 30.0f;
        }
        if (std::fabs(NavNodeX(s, node) - goalX) <= 44.0f &&
            std::fabs(NavNodeY(s, node) - goalY) <= 36.0f) {
            return true;
        }
        if (std::fabs(NavNodeX(s, node) - target.pos.x) <= hold + 26.0f &&
            std::fabs(NavNodeY(s, node) - target.pos.y) <= 36.0f) {
            return true;
        }
        if (rangedShooter && losGoalChecks < 64) {
            // 远程：到达有射击视线的位置即可作为导航目标，不必贴到敌人身边。
            const sf::Vec2 from{NavNodeX(s, node), NavNodeY(s, node)};
            const float tdx = target.pos.x - from.x;
            const float tdy = target.pos.y - from.y;
            const float shotDist = std::sqrt(tdx * tdx + tdy * tdy);
            if (shotDist <= rangedLosMax) {
                ++losGoalChecks;
                const sf::Vec2 pred = PredictTargetPos(
                    world, target, SkillTravelTicks(self.weaponKind, false, shotDist));
                if (ShotLineClear(world, from, pred)) {
                    // 还要检查当前 8 向瞄准下至少有一个方向能真正命中目标，
                    // 避免停在垂直死区（例如几乎正下方但偏移很小）原地打空。
                    sf::Actor nodeSelf = self;
                    nodeSelf.pos = from;
                    nodeSelf.onGround = 1;
                    nodeSelf.weaponPose.grip = sf::Vec2{from.x, from.y + 12.0f};
                    const sf::Vec2 aimPoint =
                        PredictSkillAimPoint(world, nodeSelf, target, false, shotDist);
                    const float baseAngle =
                        std::atan2(aimPoint.y - from.y, aimPoint.x - from.x);
                    const int oct =
                        static_cast<int>(std::lround(baseAngle / (sf::kPi / 4.0f)));
                    for (int off = -1; off <= 1; ++off) {
                        const float ang = static_cast<float>(oct + off) * (sf::kPi / 4.0f);
                        const sf::Vec2 dir{std::cos(ang), std::sin(ang)};
                        if (SkillTrajectoryHitScore(world, nodeSelf, target, false, dir) >=
                            0.25f) {
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    };

    int goalNode = -1;
    gScore[startNode] = 0.0f;
    heapPushOrDecrease(startNode, heuristic(startNode));
    int expanded = 0;
    constexpr int kMaxExpanded = 900;
    while (heapSize > 0 && expanded < kMaxExpanded) {
        const int cur = heapPop();
        if (closed[cur] != 0) continue;
        closed[cur] = 1;
        ++expanded;
        if (goalReached(cur)) {
            goalNode = cur;
            break;
        }
        // 静态与动态目标节点。
        auto tryTarget = [&](int v) {
            if (v == cur || closed[v] != 0) return;
            uint8_t edge = 0;
            float cost = 0.0f;
            if (ComputeEdge(world, s, cur, v, arc, edge, cost, activeSpikes,
                            activeSpikeCount)) {
                relax(cur, v, edge, cost);
            }
        };
        const int baseTx = (s.navDyn[cur] >= 0)
                               ? static_cast<int>(std::floor(NavNodeX(s, cur) / sf::TILE_SIZE))
                               : static_cast<int>(s.navTx[cur]);
        const int baseTy = (s.navDyn[cur] >= 0)
                               ? static_cast<int>(std::floor((NavNodeY(s, cur) - sf::ACTOR_HALF_H) / sf::TILE_SIZE))
                               : static_cast<int>(s.navTy[cur]);
        const int dtyLo = std::max(-12, -baseTy);
        const int dtyHi = std::min(7, world.map.height - 1 - baseTy);
        if (dtyLo <= dtyHi) {
            const int nyLo = baseTy + dtyLo;
            const int nyHi = baseTy + dtyHi;
            const uint32_t loMask =
                (nyLo <= 0) ? 0u : ((1u << static_cast<unsigned>(nyLo)) - 1u);
            const uint32_t hiMask =
                (nyHi >= 31) ? 0xFFFFFFFFu
                             : ((1u << static_cast<unsigned>(nyHi + 1)) - 1u);
            const uint32_t rowMask = hiMask & ~loMask;
            const uint32_t selfBit =
                (baseTy >= 0 && baseTy < 32) ? (1u << static_cast<unsigned>(baseTy)) : 0u;
            for (int dtx = -7; dtx <= 7; ++dtx) {
                const int nx = baseTx + dtx;
                if (nx < 0 || nx >= world.map.width) continue;
                uint32_t colMask = s.navColMask[nx] & rowMask;
                if (dtx == 0) {
                    colMask &= ~selfBit;
                }
                while (colMask != 0u) {
                    const int ny = static_cast<int>(std::countr_zero(colMask));
                    colMask &= colMask - 1u;
                    const int v = s.nodeAt[ny][nx];
                    if (v >= 0) {
                        tryTarget(v);
                    }
                }
            }
        }
        for (int v = 0; v < s.navCount; ++v) {
            if (s.navDyn[v] >= 0) {
                tryTarget(v);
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
        if (revCount >= kPathMaxSteps) {
            return false;
        }
        revNode[revCount] = cur;
        revEdge[revCount] = parentEdge[cur];
        ++revCount;
        if (cur == startNode) break;
        cur = parent[cur];
    }
    if (cur != startNode || revCount < 1) {
        return false;
    }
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
    }
    s.pathIndex = (revCount > 1) ? 1 : 0;
    s.pathProgressTick = tick;
    s.pathTargetIndex = targetIndex;
    s.pathGoalX = goalX;
    s.pathGoalY = goalY;
    s.pathReplanTick = tick + 42 + static_cast<int>(NextRandom(s.rng) % 18u);
    return true;
}

bool DirectGroundReachable(const sf::World& world, const sf::Actor& self,
                           const sf::Actor& target) {
    if (self.onGround == 0) {
        return false;
    }
    const float selfFeet = self.pos.y - sf::ACTOR_HALF_H;
    const float targetFeet = target.pos.y - sf::ACTOR_HALF_H;
    if (target.onGround != 0 && std::fabs(selfFeet - targetFeet) > 30.0f) {
        return false;
    }
    const float minX = std::min(self.pos.x, target.pos.x);
    const float maxX = std::max(self.pos.x, target.pos.x);
    const int steps = std::max(1, static_cast<int>(std::ceil((maxX - minX) / 12.0f)));
    for (int i = 1; i < steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = minX + (maxX - minX) * t;
        if (!HasSupportAtX(world, x, selfFeet, 12.0f)) {
            return false;
        }
        if (BodyBlockedAt(world, x, self.pos.y, 2.0f)) {
            return false;
        }
    }
    return true;
}

// 非计划滞空（出生下落/被击飞）：挑选附近可安全落地的 x。
// 在可达落点范围内优先朝目标方向/目标侧安全地面靠拢，同时避开地刺/坑洞/弹射物。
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
        const float radius = std::max(0.0f, e.radius);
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
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float halfH = sf::ACTOR_HALF_H - 2.0f;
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
        if (vy <= 0.0f && pos.y - sf::ACTOR_HALF_H <= targetFeetY) {
            outLandX = pos.x;
            outTicks = stepIdx + 1;
            return true;
        }
        if (pos.y < 0.0f) {
            return false;
        }
        // 实体/单向平台在角色碰撞中均为不可穿透障碍。
        if (RectOverlapsSolid(world, pos.x - halfW, pos.y - halfH, pos.x + halfW, pos.y + halfH)) {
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
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float halfH = sf::ACTOR_HALF_H - 2.0f;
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
        if (RectOverlapsSolid(world, pos.x - halfW, pos.y - halfH, pos.x + halfW,
                              pos.y + halfH)) {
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
        if (RectOverlapsSolid(world, pos.x - halfW, pos.y - halfH, pos.x + halfW,
                              pos.y + halfH)) {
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
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float halfH = sf::ACTOR_HALF_H - 2.0f;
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
        if (vy <= 0.0f && pos.y - sf::ACTOR_HALF_H <= targetFeetY) {
            heldTerminated = true;
            heldTerminalSuccess = true;
            heldTerminalLandX = pos.x;
            heldTerminalTicks = prefixSteps + 1;
            break;
        }
        if (pos.y < 0.0f ||
            RectOverlapsSolid(world, pos.x - halfW, pos.y - halfH, pos.x + halfW,
                              pos.y + halfH) ||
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
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float halfH = sf::ACTOR_HALF_H - 2.0f;
    AirSpike spikes[sf::MAX_MAP_ENTITIES];
    const int spikeCount = GatherAirSpikes(world, spikes);
    if (!RectOverlapsSolid(world, p.x - halfW, p.y - halfH, p.x + halfW, p.y + halfH)) {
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
            if (s.vy <= 0.0f && s.pos.y - sf::ACTOR_HALF_H <= targetFeetY) {
                heldTerminal = 1;
                terminalLandX = s.pos.x;
                break;
            }
            if (s.pos.y < 0.0f ||
                RectOverlapsSolid(world, s.pos.x - halfW, s.pos.y - halfH,
                                  s.pos.x + halfW, s.pos.y + halfH) ||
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
        if (!RectOverlapsSolid(world, ap.x - halfW, ap.y - halfH, ap.x + halfW, ap.y + halfH)) {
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
                if (RectOverlapsSolid(world, s.pos.x - halfW, s.pos.y - halfH,
                                      s.pos.x + halfW, s.pos.y + halfH)) {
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
                if (RectOverlapsSolid(world, s.pos.x - halfW, s.pos.y - halfH,
                                      s.pos.x + halfW, s.pos.y + halfH)) {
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

// --- 技能判断/释放 ----------------------------------------------------------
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
    if (self.weaponKind == sf::WeaponKind::Katana && !ultimate &&
        SpikeAlongPath(world, self, aimDir, 140.0f)) {
        return false;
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
    SkillShotBranch probeBranches[2];
    if (SkillShotBranches(self, ultimate, probeBranches) > 0) {
        // 先做廉价距离范围剔除，再模拟弹道；结果与先模拟后判范围一致。
        if (distNow < minAlong * 0.72f || distNow > prof.maxAlong * 1.03f + 18.0f) {
            return false;
        }
        // 多弹种按概率加权：只要有一条弹种分支能命中即可尝试（如手枪 30% 射线分支）。
        const float ballisticScore =
            SkillTrajectoryHitScore(world, self, target, ultimate, aimDir);
        return ballisticScore >= 0.25f;
    }
    const sf::Vec2 pred = PredictSkillAimPoint(world, self, target, ultimate, distNow);
    if (!TargetInAimCone(self, pred, aimDir, minAlong, prof.maxAlong, prof.tol, prof.spread)) {
        return false;
    }
    if (RangedWeaponNeedsShotLine(self.weaponKind) &&
        !ShotLineClear(world, self.pos, pred)) {
        return false;
    }
    return true;
}

// 远程弹道/射线技能：除了范围轮廓，还要让当前武器枪口实际指向预测命中点附近，
// 否则 8 向瞄准与摆臂/转身误差会让子弹直接打偏。
bool RangedSkillAimAccurate(const sf::World& world, const sf::Actor& self,
                            const sf::Actor& target, bool ultimate, sf::Vec2 aimDir) {
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, ultimate);
    if (!prof.valid || !SkillDirectionValid(world, self, target, ultimate, aimDir)) {
        return false;
    }
    SkillShotBranch branches[2];
    if (SkillShotBranches(self, ultimate, branches) > 0) {
        // 带重力/多弹种的技能已经按实际武器指向做了弹道命中判定。
        return true;
    }
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float distNow = std::sqrt(dx * dx + dy * dy);
    const sf::Vec2 pred = PredictSkillAimPoint(world, self, target, ultimate, distNow);
    const float weaponLen = std::max(4.0f, sf::EffectiveWeaponTuning(self).length) + 2.0f;
    const sf::Vec2 muzzle{self.weaponPose.grip.x + aimDir.x * weaponLen,
                          self.weaponPose.grip.y + aimDir.y * weaponLen};
    const sf::Vec2 rel{pred.x - muzzle.x, pred.y - muzzle.y};
    const float along = rel.x * aimDir.x + rel.y * aimDir.y;
    if (along < 0.0f) {
        return false;
    }
    const float perp = std::fabs(rel.x * aimDir.y - rel.y * aimDir.x);
    const float maxPerp = std::min(prof.tol, 24.0f);
    return perp <= maxPerp;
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

// 远程攻击者与目标之间只有尖刺/弹簧/虫洞，且弹道可越过障碍命中：应原地/贴边射击，
// 而不是反复尝试起跳跨过障碍。返回最近障碍距离供走位保持安全间距。
bool ShouldHoldShotOverHazard(const sf::World& world, int selfIndex, int targetIndex,
                              float& outNear, float& outFar) {
    outNear = 0.0f;
    outFar = 0.0f;
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS || targetIndex < 0 ||
        targetIndex >= sf::MAX_ACTORS) {
        return false;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    if (self.active == 0 || self.dead != 0 || target.active == 0 || target.dead != 0 ||
        self.onGround == 0 || self.weaponThrown != 0 ||
        !IsRangedWeaponKind(self.weaponKind)) {
        return false;
    }
    if (!HazardBetweenActors(world, self, target, outNear, outFar)) {
        return false;
    }
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const SkillRangeProfile smallProf = GetSkillProfile(self.weaponKind, false);
    const SkillRangeProfile ultProf = GetSkillProfile(self.weaponKind, true);
    float maxRange = 0.0f;
    if (smallProf.valid) maxRange = std::max(maxRange, smallProf.maxAlong);
    if (ultProf.valid) maxRange = std::max(maxRange, ultProf.maxAlong);
    if (maxRange <= 0.0f) {
        maxRange = PreferredRange(self.weaponKind) * 2.2f;
    }
    if (dist > maxRange * 0.94f + 24.0f) {
        return false;
    }
    const bool ultReady = self.ultimateCooldown <= 1;
    const int minCooldown = std::min(self.skillCooldown, self.ultimateCooldown);
    if (minCooldown > 100 && dist > PreferredRange(self.weaponKind) * 1.5f) {
        return false;
    }
    const sf::Vec2 aimPoint = PredictSkillAimPoint(world, self, target, ultReady, dist);
    if (!ShotLineClear(world, self.pos, aimPoint)) {
        return false;
    }
    return true;
}

void ApplySkills(const sf::World& world, BotState& s, int tick, int selfIndex, int targetIndex,
                 uint8_t& ioButtons, uint8_t& ioFireBits, uint8_t allowSkills = 3u,
                 bool allowAir = false) {
    (void)tick;
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    ioFireBits = 0;
    if (s.useSkills == 0 || self.weaponThrown != 0 || s.jumpPhase != JUMP_IDLE ||
        (self.onGround == 0 && !allowAir)) {
        return;
    }
    const bool smallCd = self.skillCooldown <= 1 && (allowSkills & 1u) != 0;
    const bool ultCd = self.ultimateCooldown <= 1 && (allowSkills & 2u) != 0;
    if (!smallCd && !ultCd) {
        return;
    }
    const bool smallBusy = (self.weaponKind == sf::WeaponKind::Katana && self.katanaRushTicks > 0) ||
                           (self.weaponKind == sf::WeaponKind::RuyiStaff && self.ruyiStaffExtendTicks > 0);
    const bool smallReady = smallCd && !smallBusy;
    const bool ultReady = ultCd;

    const bool ranged = IsRangedWeaponKind(self.weaponKind);
    const bool rangedVsMelee = ranged && IsMeleeContactKind(target.weaponKind);
    const sf::Vec2 actualAim =
        rangedVsMelee ? ActualWeaponAimDir(self) : ActualHandAimDir(self);
    auto directionValid = [&](bool ultimate, sf::Vec2 dir) {
        if (rangedVsMelee) {
            return RangedSkillAimAccurate(world, self, target, ultimate, dir);
        }
        return SkillDirectionValid(world, self, target, ultimate, dir);
    };
    const uint8_t prevHeld = s.prevOut;
    bool wantSmall = false;
    bool wantUlt = false;
    bool needAim = false;
    sf::Vec2 aimDirTarget{0.0f, 0.0f};
    float aimPriority = -1.0f;

    if (smallReady && !((prevHeld & sf::BTN_DASH) != 0)) {
        if (self.weaponKind == sf::WeaponKind::Katana) {
            // 打刀小技能方向取本 tick 按键八向指向。
            const sf::Vec2 curButtonsAim = ButtonsAimDir(ioButtons, self.facing);
            if (SkillDirectionValid(world, self, target, false, curButtonsAim)) {
                wantSmall = true;
            } else {
                sf::Vec2 ideal{};
                if (IdealSkillFeasible(world, self, target, false, ideal)) {
                    const sf::Vec2 oct = DirFromAngle(
                        AngleOf(ButtonsAimDir(AimButtonsForDir(ideal), self.facing)));
                    if (SkillDirectionValid(world, self, target, false, oct)) {
                        needAim = true;
                        aimDirTarget = ideal;
                        aimPriority = static_cast<float>(SmallSkillDamageEstimate(self)) * 0.5f;
                    }
                }
            }
        } else {
            if (directionValid(false, actualAim)) {
                wantSmall = true;
            } else if (!allowAir) {
                sf::Vec2 ideal{};
                if (IdealSkillFeasible(world, self, target, false, ideal)) {
                    const uint8_t idealButtons = AimButtonsForDir(ideal);
                    const sf::Vec2 oct = ButtonsAimDir(idealButtons, self.facing);
                    if (directionValid(false, oct)) {
                        needAim = true;
                        aimDirTarget = ideal;
                        aimPriority = static_cast<float>(SmallSkillDamageEstimate(self)) * 0.5f;
                    }
                }
            }
        }
    }
    if (ultReady && !((prevHeld & sf::BTN_ULT) != 0)) {
        if (directionValid(true, actualAim)) {
            wantUlt = true;
        } else if (!allowAir) {
            sf::Vec2 aimDir{};
            if (IdealSkillFeasible(world, self, target, true, aimDir)) {
                const uint8_t idealButtons = AimButtonsForDir(aimDir);
                const sf::Vec2 oct = ButtonsAimDir(idealButtons, self.facing);
                if (directionValid(true, oct)) {
                    const float pr = static_cast<float>(UltimateSkillDamageEstimate(self));
                    if (!needAim || pr > aimPriority) {
                        needAim = true;
                        aimDirTarget = aimDir;
                        aimPriority = pr;
                    }
                }
            }
        }
    }

    uint8_t fire = 0;
    if (wantSmall) fire |= sf::BTN_DASH;
    if (wantUlt) fire |= sf::BTN_ULT;

    if (fire == 0 && needAim) {
        // 摆臂 tick：朝预测目标转动手/武器，下一 tick 姿态到位后再开火。
        if (s.forceAimTicks < kForceAimMaxTicks) {
            const uint8_t aimButtons = AimButtonsForDir(aimDirTarget);
            const int axisX = ((aimButtons & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                              ((aimButtons & sf::BTN_LEFT) != 0 ? 1 : 0);
            bool safe = true;
            if (axisX != 0 && self.onGround != 0) {
                const float feet = self.pos.y - sf::ACTOR_HALF_H;
                if (!HasSupportAtX(world, self.pos.x + static_cast<float>(axisX) * 8.0f,
                                   feet, 12.0f)) {
                    safe = false; // 已贴边时不强行朝悬空侧摆臂，避免滑落
                }
            }
            if (safe) {
                ioButtons = static_cast<uint8_t>(
                    (ioButtons & ~static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN)) |
                    aimButtons);
                ++s.forceAimTicks;
            }
        }
    } else {
        s.forceAimTicks = 0;
    }
    // 如果当前姿态恰好已经对准了某个需要摆臂的技能，下一 tick 会走 want 分支；
    // 若 pressed 位残留（连续两 tick 都满足）prevent held 再次触发由 prevOut 判断。
    ioFireBits = fire;
}

// --- 战斗走位与按键打分 -----------------------------------------------------
struct CombatOutput {
    uint8_t buttons = 0;
    bool startedJump = false;
};

bool SpikeOrHazardAheadQuick(const sf::World& world, const sf::Actor& self, int dir, float& nearD,
                             float& farD) {
    return AheadObstacle(world, self, dir, nearD, farD);
}

// --- 组合动作分层意图辅助（只被 layered 模式使用，不影响 v4 宏动作行为） -------------
float LayeredMoveRangeMul(uint8_t moveMode) {
    // 组合动作分层距离带：贴近旧 v4 已调参有效射程，避免默认站位过远导致空耗/超时。
    switch (moveMode) {
    case sf::kMasterMoveApproach:
        return 0.45f;
    case sf::kMasterMoveHold:
        return 0.65f;
    case sf::kMasterMoveRetreat:
        return 1.05f;
    case sf::kMasterMoveVertical:
        return 0.55f;
    case sf::kMasterMoveStrafe:
    default:
        return 0.70f;
    }
}

bool HorizontalSupportClear(const sf::World& world, const sf::Actor& self, float fromX, float toX) {
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float minX = std::min(fromX, toX);
    const float maxX = std::max(fromX, toX);
    const int steps = std::max(1, static_cast<int>(std::ceil((maxX - minX) / 12.0f)));
    for (int i = 1; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float x = minX + (maxX - minX) * t;
        if (BodyBlockedAt(world, x, self.pos.y, 2.0f)) {
            return false;
        }
        if (!HasSupportAtX(world, x, feet, 12.0f)) {
            return false;
        }
        if (ActorBoxHazardMaskAt(world, x, self.pos.y, 1.0f) != 0u) {
            return false;
        }
    }
    return true;
}

float FindRetreatGoalX(const sf::World& world, int selfIndex, const sf::Actor& self,
                       const sf::Actor& target) {
    const int away = (self.pos.x >= target.pos.x) ? 1 : -1;
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const float minX = sf::ACTOR_HALF_W + 4.0f;
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W - 4.0f;
    float best = self.pos.x;
    for (float d = 32.0f; d <= 280.0f; d += 8.0f) {
        const float x = self.pos.x + static_cast<float>(away) * d;
        if (x < minX || x > maxX) {
            break;
        }
        if (BodyBlockedAt(world, x, self.pos.y, 2.0f) ||
            !HasSupportAtX(world, x, feet, 12.0f)) {
            break;
        }
        if (ActorBoxHazardMaskAt(world, x, self.pos.y, 1.0f) != 0u) {
            break;
        }
        if (DangerAt(world, selfIndex, sf::Vec2{x, self.pos.y}) > 0.75f) {
            continue;
        }
        best = x;
    }
    return best;
}

bool SelectVerticalGoal(const BotState& s, const sf::Actor& self,
                        const sf::Actor& target, float& outX, float& outY) {
    if (s.navCount <= 0) {
        return false;
    }
    float bestScore = -1e30f;
    int bestNode = -1;
    for (int i = 0; i < s.navCount; ++i) {
        const float y = NavNodeY(s, i);
        if (y <= self.pos.y + 16.0f) {
            continue;
        }
        const float dx = std::fabs(NavNodeX(s, i) - self.pos.x);
        if (dx > 300.0f) {
            continue;
        }
        const float targetDx = std::fabs(NavNodeX(s, i) - target.pos.x);
        float score = (y - self.pos.y) * 1.15f - targetDx * 0.18f - dx * 0.22f;
        if (y > target.pos.y + 12.0f) {
            score += 18.0f;
        }
        if (score > bestScore) {
            bestScore = score;
            bestNode = i;
        }
    }
    if (bestNode < 0) {
        return false;
    }
    outX = NavNodeX(s, bestNode);
    outY = NavNodeY(s, bestNode);
    return true;
}

CombatOutput DirectCombat(const sf::World& world, BotState& s, int tick, int selfIndex,
                          int targetIndex, bool urgentCast, float rangeScale = 1.0f,
                          float engageBias = 0.0f, uint8_t evadeMode = 0,
                          bool layered = false, uint8_t moveMode = 0,
                          uint8_t combatMode = 0, bool holdOverHazard = false,
                          float hazardNear = 0.0f) {
    CombatOutput out{};
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const bool melee = IsMeleeContactKind(self.weaponKind);
    const bool ranged = IsRangedWeaponKind(self.weaponKind);
    const bool vsMelee = ranged && IsMeleeContactKind(target.weaponKind);
    const float preferred = PreferredRange(self.weaponKind);
    const float hpLead = static_cast<float>(self.hp - target.hp);
    const bool finishMode = !layered && hpLead >= kMasterFinishLeadHp;
    const bool evade = !layered && (evadeMode != 0) && !finishMode;
    float holdScale = kMasterRangeScale;
    if (finishMode) {
        holdScale *= kMasterFinishHoldMul;
    }
    float hold = (preferred * holdScale) * sf::Clamp(rangeScale, 0.4f, 2.0f);
    if (layered) {
        hold = preferred * LayeredMoveRangeMul(moveMode);
        if (vsMelee) {
            const float reach = ActorWeaponReach(world, target);
            hold = std::max(preferred * 0.90f, reach + 45.0f);
        }
    }
    const float engage = sf::Clamp(engageBias, -1.0f, 1.0f);

    sf::Vec2 desiredAimPoint{target.pos.x, target.pos.y};
    if (urgentCast) {
        const bool ultReady = self.ultimateCooldown <= 1;
        desiredAimPoint = PredictSkillAimPoint(world, self, target, ultReady, dist);
    } else if (ranged) {
        const bool ultReady = self.ultimateCooldown <= 1;
        desiredAimPoint = PredictSkillAimPoint(world, self, target, ultReady, dist);
    } else {
        desiredAimPoint = PredictTargetPos(world, target, 2.0f);
    }
    sf::Vec2 desiredAimDir = sf::Normalize(sf::Vec2{desiredAimPoint.x - self.pos.x,
                                                    desiredAimPoint.y - self.pos.y});
    if (s.aimJitter != 0.0f && !urgentCast && melee) {
        desiredAimDir = sf::Rotate(desiredAimDir, s.aimJitter);
    }

    int desiredMoveX = 0;
    float moveWeight = 0.35f;
    const int toward = (dx >= 0.0f) ? 1 : -1;
    if (layered) {
        // 组合动作：机动/站位头直接决定站位策略；驱动只负责把意图变成安全按键。
        if (moveMode == sf::kMasterMoveApproach) {
            if (dist > hold) {
                desiredMoveX = toward;
            } else {
                desiredMoveX = (self.vel.x * toward > 25.0f) ? -toward : 0;
            }
            moveWeight = 0.85f;
        } else if (moveMode == sf::kMasterMoveHold) {
            const float low = hold * 0.82f;
            const float high = hold * 1.18f;
            if (dist > high) {
                desiredMoveX = toward;
                moveWeight = 0.65f;
            } else if (dist < low) {
                desiredMoveX = -toward;
                moveWeight = 0.55f;
            } else {
                desiredMoveX = 0;
                moveWeight = 0.12f;
            }
        } else if (moveMode == sf::kMasterMoveRetreat) {
            if (dist < hold) {
                desiredMoveX = -toward;
                moveWeight = 0.95f;
            } else {
                desiredMoveX = 0;
                moveWeight = 0.15f;
            }
        } else if (moveMode == sf::kMasterMoveVertical) {
            if (dist > hold * 0.85f) {
                desiredMoveX = toward;
            } else {
                desiredMoveX = 0;
            }
            moveWeight = 0.55f;
        } else { // kMasterMoveStrafe
            const float low = hold * 0.78f;
            const float high = hold * 1.25f;
            if (dist < low) {
                desiredMoveX = -toward;
                moveWeight = 0.75f;
            } else if (dist > high) {
                desiredMoveX = toward;
                moveWeight = 0.70f;
            } else {
                // 距离带内横向拉扯：优先离开更危险的一侧，否则按周期换向。
                const float dangerRight = DangerAt(world, selfIndex,
                                                   sf::Vec2{self.pos.x + 20.0f, self.pos.y});
                const float dangerLeft = DangerAt(world, selfIndex,
                                                  sf::Vec2{self.pos.x - 20.0f, self.pos.y});
                if (std::fabs(dangerRight - dangerLeft) > 0.05f) {
                    desiredMoveX = (dangerRight > dangerLeft) ? -1 : 1;
                } else {
                    desiredMoveX = (((tick / 42) & 1) != 0) ? 1 : -1;
                }
                moveWeight = 0.55f;
            }
        }
        // 战斗承诺头：技能承诺时略微降低走位权重以完成瞄准/释放；保留/拉扯时不额外干扰。
        if (combatMode == sf::kMasterCombatSmallSkill ||
            combatMode == sf::kMasterCombatUltimate) {
            moveWeight = std::min(moveWeight, 0.45f);
        }
    } else if (evade) {
        // 后撤/规避：拉到保持距离带而不是无限逃跑，距离足够时停下继续瞄准/放技能。
        const float evadeHold = hold * kMasterEvadeHoldMul;
        if (dist < evadeHold) {
            desiredMoveX = (dx >= 0.0f) ? -1 : 1;
            moveWeight = 0.85f;
        } else {
            desiredMoveX = 0;
            moveWeight = 0.18f;
        }
    } else if (melee) {
        const int towardM = toward;
        const float engageThreshold = 0.40f - 0.15f * engage;
        if (dist > hold * engageThreshold) {
            desiredMoveX = towardM;
        } else {
            desiredMoveX = (self.vel.x * towardM > 25.0f) ? -towardM : 0;
        }
        moveWeight = 0.85f;
    } else {
        // 远程/技能型：在收窄后的保持距离带内瞄准，过近后撤，过远接近。
        // engageBias 调整保持距离带。
        const float lowMul = sf::Clamp(0.72f - 0.25f * engage, 0.35f, 0.95f);
        const float highMul = sf::Clamp(1.15f - 0.25f * engage, 0.70f, 1.60f);
        if (dist < hold * lowMul) {
            desiredMoveX = (dx >= 0.0f) ? -1 : 1;
            moveWeight = 0.95f;
        } else if (dist > hold * highMul) {
            desiredMoveX = (dx >= 0.0f) ? 1 : -1;
            moveWeight = 0.85f;
        } else {
            desiredMoveX = 0;
            moveWeight = 0.18f;
        }
    }
    bool kiteDuringCooldown = false;
    if (vsMelee) {
        // 远程（尤其手枪类）面对近战武器：技能可用时在安全射程带站定输出，靠命中击退创造空间；
        // 冷却期且身后有空间时短暂后撤，等冷却结束再转身输出，避免站着吃近战伤害。
        const int cd = std::min(self.skillCooldown, self.ultimateCooldown);
        const int away = -toward;
        const float behindX = self.pos.x + static_cast<float>(away) * 62.0f;
        const float minX = sf::ACTOR_HALF_W + 4.0f;
        const float maxX =
            static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W - 4.0f;
        const bool behindOpen =
            behindX >= minX && behindX <= maxX && !BodyBlockedAt(world, behindX, self.pos.y, 2.0f) &&
            ActorBoxHazardMaskAt(world, behindX, self.pos.y, 2.0f) == 0u &&
            HasSupportAtX(world, behindX, feet, 12.0f);
        if (cd > 6 && dist < hold * 1.28f && dist > 28.0f && behindOpen &&
            (!layered || moveMode != sf::kMasterMoveRetreat)) {
            desiredMoveX = away;
            moveWeight = 1.35f;
            kiteDuringCooldown = true;
        } else if (dist > hold * 1.08f) {
            desiredMoveX = toward;
            moveWeight = 0.70f;
        } else {
            desiredMoveX = 0;
            moveWeight = 0.05f;
        }
    }
    const bool hazardHoldActive =
        holdOverHazard && (!layered || moveMode != sf::kMasterMoveRetreat) && !evade;
    if (hazardHoldActive) {
        // 与目标之间只有尖刺/弹簧/虫洞：贴近安全边缘后停下对射，而不是起跳跨过去。
        const float edgeGap = hazardNear - (sf::ACTOR_HALF_W + 10.0f);
        if (edgeGap > 22.0f && dist > hold * 0.90f) {
            desiredMoveX = toward;
            moveWeight = 0.55f;
        } else if (edgeGap > 4.0f) {
            desiredMoveX = 0;
            moveWeight = 0.05f;
        } else {
            desiredMoveX = -toward;
            moveWeight = 0.70f;
        }
    }
    if (urgentCast && !evade) {
        moveWeight = std::min(moveWeight, 0.35f);
    }

    float aimWeight = melee ? 1.15f : (urgentCast ? 1.6f : 1.15f);
    if (layered) {
        if (combatMode == sf::kMasterCombatPressure) {
            aimWeight *= 1.25f;
        } else if (combatMode == sf::kMasterCombatHold) {
            aimWeight *= 0.65f;
        } else {
            aimWeight = urgentCast ? 1.75f : 1.10f;
        }
    }
    if (vsMelee && desiredMoveX == 0) {
        aimWeight *= 1.35f;
        moveWeight = std::min(moveWeight, 0.06f);
    }
    if (hazardHoldActive && desiredMoveX == 0) {
        aimWeight = std::max(aimWeight, 1.45f);
        moveWeight = std::min(moveWeight, 0.05f);
    }
    if (kiteDuringCooldown) {
        // 后撤期间不要求瞄准目标（按钮方向同时决定移动与瞄准）。
        aimWeight = 0.15f;
        moveWeight = std::max(moveWeight, 1.35f);
    }

    const bool targetAbove = target.pos.y > self.pos.y + 20.0f;
    const bool targetBelow = target.pos.y < self.pos.y - 20.0f;
    if (ranged && targetBelow && !hazardHoldActive && !kiteDuringCooldown &&
        (!layered || moveMode != sf::kMasterMoveRetreat)) {
        const float adx = std::fabs(dx);
        const float ady = std::fabs(dy);
        // 8 向瞄准在正下方附近有命中死区：目标不足以竖直直射、又近到需要下平台时，
        // 优先横向贴近/落下对齐，而不是一直按 Down 原地打空。
        if (adx > 24.0f && adx < ady * 0.55f && ady > 90.0f) {
            if (desiredMoveX == 0) {
                desiredMoveX = toward;
            }
            moveWeight = std::max(moveWeight, 1.45f);
            aimWeight = std::min(aimWeight, 0.65f);
        }
    }
    static const uint8_t kCandidates[9] = {
        0,
        sf::BTN_LEFT,
        sf::BTN_RIGHT,
        sf::BTN_UP,
        sf::BTN_DOWN,
        static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_UP),
        static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_UP),
        static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_DOWN),
        static_cast<uint8_t>(sf::BTN_RIGHT | sf::BTN_DOWN),
    };
    const float dangerHere = DangerAt(world, selfIndex, self.pos);
    const float facingDirX = (self.facing >= 0) ? 1.0f : -1.0f;
    const TeamSafetyContext teamCtx = MakeTeamSafetyContext(world, selfIndex);
    // 前方左/右地形与危险只取决于方向，提前按方向计算一次，避免 9 个候选重复求值。
    struct GroundDirInfo {
        bool blocked = false;
        bool supported = true;
        float nextDanger = 0.0f;
    };
    GroundDirInfo dirInfo[2] = {};
    if (self.onGround != 0) {
        for (int di = 0; di < 2; ++di) {
            const int axis = (di == 0) ? -1 : 1;
            const float nextX = self.pos.x + static_cast<float>(axis) * kEdgeSafeMargin;
            GroundDirInfo& info = dirInfo[di];
            info.blocked = BodyBlockedAt(world, nextX, self.pos.y, 2.0f);
            info.supported = HasSupportAtX(world, nextX, feet, 12.0f);
            const float dangerX = self.pos.x + static_cast<float>(axis) * 16.0f;
            info.nextDanger = DangerAt(world, selfIndex, sf::Vec2{dangerX, self.pos.y});
        }
    }
    uint8_t bestBits = 0;
    float bestScore = -1e30f;
    for (uint8_t bits : kCandidates) {
        const int axisX = ((bits & sf::BTN_RIGHT) != 0 ? 1 : 0) - ((bits & sf::BTN_LEFT) != 0 ? 1 : 0);
        const int axisY = ((bits & sf::BTN_UP) != 0 ? 1 : 0) - ((bits & sf::BTN_DOWN) != 0 ? 1 : 0);
        const bool hasDir = (axisX != 0 || axisY != 0);
        if (self.onGround != 0 && (bits & sf::BTN_UP) != 0) {
            if (!targetAbove && !(layered && moveMode == sf::kMasterMoveVertical)) {
                continue;
            }
            if (self.jumpCharge >= 22 &&
                !(vsMelee && targetAbove)) {
                continue;
            }
        }
        if (self.onGround != 0 && (bits & sf::BTN_DOWN) != 0 && !targetBelow && bits == sf::BTN_DOWN) {
            // 地面单独按 S 只用于向下瞄准/下落；不额外惩罚。
        }
        const sf::Vec2 aimDir = hasDir ? ButtonsAimDir(bits, self.facing)
                                       : sf::Vec2{facingDirX, 0.0f};
        float aimDot = sf::Dot(aimDir, desiredAimDir);
        if (!hasDir) {
            aimDot *= (vsMelee && desiredMoveX == 0) ? 1.0f : 0.28f;
        }
        sf::Vec2 moveDir{static_cast<float>(axisX), 0.0f};
        if (self.onGround == 0) {
            moveDir = hasDir ? aimDir : sf::Vec2{0.0f, 0.0f};
        }
        float moveScore = 0.0f;
        if (desiredMoveX != 0) {
            moveScore = sf::Dot(moveDir, sf::Vec2{static_cast<float>(desiredMoveX), 0.0f});
        } else {
            moveScore = -std::fabs(moveDir.x);
        }
        float score = aimWeight * aimDot + moveWeight * moveScore;
        // 队友安全软扣分：普通攻击扫到队友。
        if (WeaponAimThreatensTeammateCtx(teamCtx, aimDir)) {
            score -= 2.5f;
        }
        if (teamCtx.hasTeammates) {
            for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                if (!IsSameTeamAlive(world, selfIndex, j)) continue;
                const sf::Actor& mate = world.actors[j];
                const float mdx = mate.pos.x - self.pos.x;
                const float mdy = mate.pos.y - self.pos.y;
                const float d2 = mdx * mdx + mdy * mdy;
                if (d2 < 46.0f * 46.0f && d2 > 1e-4f && hasDir) {
                    const float d = std::sqrt(d2);
                    const float dot = (mdx * moveDir.x) / d;
                    if (dot > 0.15f) {
                        score -= 0.55f * dot;
                    }
                }
            }
        }
        // 前方障碍/地形：实体/单向墙、悬空边缘。
        if (self.onGround != 0 && axisX != 0) {
            const GroundDirInfo& info = dirInfo[axisX > 0 ? 1 : 0];
            if (info.blocked) {
                score -= 2.2f;
            }
            if (!info.supported) {
                score -= 1.8f;
            }
            if (info.nextDanger > dangerHere + 0.05f) {
                score -= (info.nextDanger - dangerHere) * (evade ? 3.4f : 1.6f);
            }
        }
        if (score > bestScore + 1e-4f) {
            bestScore = score;
            bestBits = bits;
        }
    }
    out.buttons = bestBits;
    return out;
}

// 直走模式执行层：贴地前进时遇到尖刺/弹簧/虫洞自动计算短跳落点并起跳（先原地
// 蓄满 40 tick，起跳后立即松开 W 压低弧线）；
// 对会走落平台的移动做保护（边缘瞄准由技能摆臂逻辑单独处理）。
CombatOutput SanitizeDirectMove(const sf::World& world, BotState& s, int tick, int selfIndex,
                                uint8_t buttons, bool holdOverHazard = false) {
    CombatOutput out{};
    out.buttons = buttons;
    const sf::Actor& self = world.actors[selfIndex];
    constexpr uint8_t kHorizMask = static_cast<uint8_t>(sf::BTN_LEFT | sf::BTN_RIGHT);
    const int axisX = ((buttons & sf::BTN_RIGHT) != 0 ? 1 : 0) - ((buttons & sf::BTN_LEFT) != 0 ? 1 : 0);
    if (self.onGround == 0 || axisX == 0) {
        return out;
    }
    // 前方障碍：优先尝试短跳越过（含普通地面尖刺群、弹簧、虫洞）。
    float nearD = 0.0f;
    float farD = 0.0f;
    if (SpikeOrHazardAheadQuick(world, self, axisX, nearD, farD)) {
        if (holdOverHazard) {
            // 隔着障碍可以射击时，不跳过去；靠近安全边缘后停下输出。
            const float gap = nearD - (sf::ACTOR_HALF_W + 8.0f);
            if (gap > 10.0f) {
                return out;
            }
            if (self.vel.x * static_cast<float>(axisX) > 20.0f) {
                out.buttons = (self.vel.x > 0.0f) ? sf::BTN_LEFT : sf::BTN_RIGHT;
            } else {
                out.buttons = static_cast<uint8_t>(buttons & ~kHorizMask);
            }
            return out;
        }
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        float landX = 0.0f;
        if (FindHopLanding(world, self, axisX, nearD, farD, landX)) {
            if (StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                out.buttons = sf::BTN_UP;
                out.startedJump = true;
                return out;
            }
        }
        // 太宽/无法安全落地：若走到障碍边缘再起跳就可行，则继续安全靠近；
        // 否则停在障碍前，保留纵向瞄准位。
        const float advance = nearD - sf::ACTOR_HALF_W - 4.0f;
        bool canStepCloser = false;
        const int targetIndex = s.targetIndex;
        const bool stallBreak =
            tick >= 240 && targetIndex >= 0 && targetIndex < sf::MAX_ACTORS &&
            (tick - self.lastHurtTick) >= 180 &&
            (tick - world.actors[targetIndex].lastHurtTick) >= 180;
        if (stallBreak && advance > 2.0f) {
            const float approachX = self.pos.x + static_cast<float>(axisX) * advance;
            if (!BodyBlockedAt(world, approachX, self.pos.y, 2.0f) &&
                ActorBoxHazardMaskAt(world, approachX, self.pos.y, 1.0f) == 0u &&
                HasSupportAtX(world, approachX, self.pos.y - sf::ACTOR_HALF_H, 12.0f)) {
                sf::Actor testSelf = self;
                testSelf.pos.x = approachX;
                testSelf.vel.x = 0.0f;
                testSelf.onGround = 1;
                float tNear = 0.0f;
                float tFar = 0.0f;
                float tLand = 0.0f;
                if (SpikeOrHazardAheadQuick(world, testSelf, axisX, tNear, tFar) &&
                    FindHopLanding(world, testSelf, axisX, tNear, tFar, tLand) &&
                    PreflightJump(world, testSelf, tLand, feet)) {
                    canStepCloser = true;
                }
            }
        }
        if (canStepCloser) {
            return out;
        }
        out.buttons = static_cast<uint8_t>(buttons & ~kHorizMask);
        return out;
    }
    const float nextX = self.pos.x + static_cast<float>(axisX) * kEdgeSafeMargin;
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    auto brakeOrStop = [&]() {
        if (self.vel.x * static_cast<float>(axisX) > 20.0f) {
            out.buttons = (self.vel.x > 0.0f) ? sf::BTN_LEFT : sf::BTN_RIGHT;
        } else {
            out.buttons = static_cast<uint8_t>(buttons & ~kHorizMask);
        }
    };
    if (BodyBlockedAt(world, nextX, self.pos.y, 2.0f)) {
        brakeOrStop();
        return out;
    }
    if (!HasSupportAtX(world, nextX, feet, 12.0f)) {
        // 目标在下方且前方有安全落点时，允许主动走下平台/坑沿，避免困在高台。
        const int targetIndex = s.targetIndex;
        bool allowDrop = false;
        if (IsRangedWeaponKind(self.weaponKind) && targetIndex >= 0 &&
            targetIndex < sf::MAX_ACTORS) {
            const sf::Actor& target = world.actors[targetIndex];
            if (target.pos.y < self.pos.y - 34.0f) {
                const float probeX = self.pos.x + static_cast<float>(axisX) * 20.0f;
                const float support = TopSupportBelow(world, probeX, feet - 2.0f, feet - 620.0f);
                if (support > -1.0e20f && support < feet - 34.0f) {
                    const float landY = support + sf::ACTOR_HALF_H;
                    if (!BodyBlockedAt(world, probeX, landY, 2.0f) &&
                        ActorBoxHazardMaskAt(world, probeX, landY, 2.0f) == 0u &&
                        HasSupportAtX(world, probeX - 10.0f, support, 10.0f) &&
                        HasSupportAtX(world, probeX + 10.0f, support, 10.0f) &&
                        DangerAt(world, selfIndex, sf::Vec2{probeX, landY}, false) <= 0.8f) {
                        allowDrop = true;
                    }
                }
            }
        }
        if (!allowDrop) {
            brakeOrStop();
            return out;
        }
        return out;
    }
    return out;
}

// 路径跟随：返回 true 表示本 tick 由寻路执行层接管。
bool FollowPath(const sf::World& world, BotState& s, int tick, int selfIndex, uint8_t& outButtons) {
    outButtons = 0;
    if (s.pathCount <= 0 || s.pathIndex >= s.pathCount) {
        return false;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const BotPathStep& step = s.path[s.pathIndex];
    const BotPathStep& prev = s.path[(s.pathIndex > 0) ? (s.pathIndex - 1) : 0];

    if (step.edge == kEdgeJump) {
        float prevX = prev.px;
        float prevY = prev.py;
        if (prev.dynEntity >= 0) {
            for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
                if (i != prev.dynEntity) continue;
                const sf::MapEntity& e = world.map.entities[i];
                if (e.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
                    prevX = (e.min.x + e.max.x) * 0.5f;
                    prevY = e.max.y + sf::ACTOR_HALF_H;
                }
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
            // 意外离地：等待落地后重规划。
            outButtons = 0;
            return true;
        }
        const float targetFeet = step.py - sf::ACTOR_HALF_H;
        if (StartJumpPlan(world, s, tick, selfIndex, kJumpPath, step.px, targetFeet)) {
            outButtons = sf::BTN_UP;
            return true;
        }
        ClearPath(s);
        s.pathReplanTick = tick + 12;
        outButtons = 0;
        return true;
    }
    if (step.edge == kEdgeDrop) {
        if (self.onGround != 0) {
            if (s.jumpPhase != JUMP_IDLE) {
                ClearJump(s);
            }
            const float dx = step.px - self.pos.x;
            const float dirF = ((prev.px <= step.px) ? 1.0f : -1.0f);
            if (std::fabs(dx) <= 4.0f) {
                // 已到目标列却仍在原地（没有洞口）：路径失效。
                ClearPath(s);
                s.pathReplanTick = tick + 12;
                outButtons = 0;
                return true;
            }
            const int dir = (std::fabs(dx) > 4.0f) ? ((dx > 0.0f) ? 1 : -1) : static_cast<int>(dirF);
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
        outButtons = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0);
        return true;
    }
    // 普通行走步骤。
    const float dx = step.px - self.pos.x;
    if (std::fabs(dx) > 4.0f) {
        const int dir = (dx > 0.0f) ? 1 : -1;
        // 走路步骤也不硬撞墙/踩入失效平台。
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

void AdvancePathIndex(const sf::World& world, BotState& s, int tick, const sf::Actor& self) {
    bool advanced = false;
    while (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        float px = step.px;
        float py = step.py;
        if (step.dynEntity >= 0) {
            for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
                if (i != step.dynEntity) continue;
                const sf::MapEntity& e = world.map.entities[i];
                if (e.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
                    px = (e.min.x + e.max.x) * 0.5f;
                    py = e.max.y + sf::ACTOR_HALF_H;
                }
            }
        }
        const float tol = (step.dynEntity >= 0) ? 26.0f : 11.0f;
        const float tolY = (step.dynEntity >= 0) ? 24.0f : 18.0f;
        if (self.onGround != 0 && std::fabs(px - self.pos.x) <= tol &&
            std::fabs(py - self.pos.y) <= tolY) {
            ++s.pathIndex;
            s.pathProgressTick = tick;
            advanced = true;
        } else {
            break;
        }
    }
    (void)advanced;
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
}

void ResetState(BotState& s, uint32_t seed, int actorIndex) {
    s = BotState{};
    s.actorIndex = actorIndex;
    s.rng = (seed != 0u) ? seed : (0x9E3779B9u ^ (static_cast<uint32_t>(actorIndex) * 0x85EBCA6Bu));
    if (s.rng == 0u) s.rng = 1u;
    s.defaultReactionTicks = 10 + static_cast<int>(NextRandom(s.rng) % 7u);
    s.nextDecisionTick = (actorIndex * 2) % 6;
    s.pathTargetIndex = -1;
}

// 为多 Bot 队友分配相对目标的侧翼偏移（1v3 时左右包夹）。
float ComputeFlankOffsetX(const sf::World& world, int selfIndex, int targetIndex,
                          float rangeScale = 1.0f, float engageBias = 0.0f) {
    const uint8_t team = world.match.actorTeam[selfIndex];
    int rank = 0;
    int total = 0;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            rank = total;
        }
        const sf::Actor& a = world.actors[j];
        if (a.active == 0 || a.dead != 0 || world.match.actorTeam[j] != team) {
            continue;
        }
        ++total;
    }
    if (total <= 1) {
        return 0.0f;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const float rangeMul = sf::Clamp(rangeScale, 0.4f, 2.0f);
    const float engage = sf::Clamp(engageBias, -1.0f, 1.0f);
    const float engageMul = sf::Clamp(1.0f - 0.30f * engage, 0.55f, 1.45f);
    const float hold = (PreferredRange(self.weaponKind) * kMasterRangeScale) * rangeMul * engageMul;
    if (rank == 0) return -hold * 0.62f;
    if (rank == 1) return hold * 0.62f;
    const float dx = self.pos.x - world.actors[targetIndex].pos.x;
    return (dx >= 0.0f) ? hold * 0.35f : -hold * 0.35f;
}

uint8_t ThinkMaster(BotState& s, const sf::World& world, const SfBotParams* params,
                      const sf::MasterIntent* intent = nullptr) {
    const float rangeScale = (intent != nullptr) ? sf::Clamp(intent->rangeScale, 0.4f, 2.0f) : 1.0f;
    const float engageBias = (intent != nullptr) ? sf::Clamp(intent->engageBias, -1.0f, 1.0f) : 0.0f;
    const bool layered = (intent != nullptr && intent->layered != 0);
    const uint8_t moveMode = layered ? intent->moveMode : 0u;
    const uint8_t combatMode = layered ? intent->combatMode : 0u;
    uint8_t allowSkills = (intent != nullptr) ? intent->allowSkills : 3u;
    if (layered) {
        switch (combatMode) {
        case sf::kMasterCombatSmallSkill:
            allowSkills = 1u;
            break;
        case sf::kMasterCombatUltimate:
            allowSkills = 2u;
            break;
        case sf::kMasterCombatPressure:
        case sf::kMasterCombatHold:
        default:
            allowSkills = 0u;
            break;
        }
    }
    const uint8_t evadeMode = (intent != nullptr) ? intent->evadeMode : 0u;
    const uint8_t targetMode = (intent != nullptr) ? intent->targetMode : sf::kMasterTargetNearest;
    const int tick = world.tick;
    s.reactionTicks = (params != nullptr && params->reactionTicks > 0) ? params->reactionTicks
                                                                        : s.defaultReactionTicks;
    s.aimNoise = (params != nullptr && params->aimNoiseRadians >= 0.0f)
                     ? params->aimNoiseRadians
                     : SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    s.decisionTicks = (params != nullptr && params->decisionTicks > 0)
                          ? params->decisionTicks
                          : SF_BOT_DEFAULT_DECISION_TICKS;
    s.useSkills = (params != nullptr) ? (params->useSkills != 0 ? 1 : 0)
                                      : SF_BOT_DEFAULT_USE_SKILLS;

    const int selfIndex = s.actorIndex;
    const sf::Actor& self = world.actors[selfIndex];
    if (self.active == 0 || self.dead != 0) {
        ResetTransient(s);
        return 0;
    }
    const int targetIndex = FindTarget(world, selfIndex, targetMode);
    if (targetIndex < 0) {
        ResetTransient(s);
        return MakeButtonsTeamSafe(world, selfIndex, 0);
    }
    if (targetIndex != s.targetIndex) {
        s.targetIndex = targetIndex;
        ClearPath(s);
        s.pathTargetIndex = -1;
        s.unreachableUntilTick = -1;
        if (s.nextDecisionTick > tick) s.nextDecisionTick = tick;
    }
    const sf::Actor& target = world.actors[targetIndex];
    float hazardNear = 0.0f;
    float hazardFar = 0.0f;
    const bool holdOverHazard =
        ShouldHoldShotOverHazard(world, selfIndex, targetIndex, hazardNear, hazardFar);
    (void)hazardFar;
    if (layered && combatMode == sf::kMasterCombatPressure &&
        IsRangedWeaponKind(self.weaponKind) &&
        (IsMeleeContactKind(target.weaponKind) || holdOverHazard)) {
        // 远程对近战/隔障碍对射：压力动作自动交小技能避免停下挨打或空站；
        // 大招仍由搜索显式选择时机。
        allowSkills = 1u;
    }

    // 参数化瞄准抖动（按参数刷新；近战瞄准用，不影响技能对准）。
    if (tick != s.jitterRefreshTick) {
        s.jitterRefreshTick = tick;
        const float amp = s.aimNoise * 0.55f;
        s.aimJitter = (2.0f * Random01(s.rng) - 1.0f) * amp;
    }

    // 踩到尖刺：立即脱困（最高优先级）；水平出口被墙/坑挡住时改跳向附近安全落点。
    if (ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f) && s.jumpPhase == JUMP_IDLE) {
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        auto sideSafe = [&](int dir) {
            const float probeX = self.pos.x + static_cast<float>(dir) * (sf::ACTOR_HALF_W + 12.0f);
            return !BodyBlockedAt(world, probeX, self.pos.y, 2.0f) &&
                   ActorBoxHazardMaskAt(world, probeX, self.pos.y, 2.0f) == 0u &&
                   HasSupportAtX(world, probeX, feet, 12.0f);
        };
        int esc = SpikeEscapeDir(world, self);
        bool horizontalOk = sideSafe(esc);
        if (!horizontalOk && sideSafe(-esc)) {
            esc = -esc;
            horizontalOk = true;
        }
        // 近战对远程时不做原地蓄力强跳：被枪线压制在尖刺上原地蓄力会持续挨打，
        // 优先保持水平脱困；其余情况（近战对近战/远程自身）允许强跳脱困。
        const bool allowSpikeJump =
            !(IsMeleeContactKind(self.weaponKind) && IsRangedWeaponKind(target.weaponKind));
        if (!horizontalOk && allowSpikeJump) {
            const float landX = FindSafeAirLandingX(world, selfIndex, self,
                                                    self.pos.x + static_cast<float>(esc) * 150.0f);
            if (std::fabs(landX - self.pos.x) > 12.0f &&
                !ActorBoxHitsSpikeAt(world, landX, self.pos.y, 2.0f) &&
                HasSupportAtX(world, landX, feet, 12.0f)) {
                if (!StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                    // 起跳点本身与尖刺重叠时预检会被拒绝：允许原地蓄力强跳脱困。
                    s.jumpPhase = JUMP_CHARGE;
                    s.jumpKind = kJumpHop;
                    s.jumpStartTick = tick;
                    s.jumpHoldRemain = 0;
                    s.jumpTargetX = landX;
                    s.jumpTargetFeetY = feet;
                    s.jumpAdvanced = false;
                    s.jumpPlannedHold = -1;
                }
            }
        }
        if (s.jumpPhase == JUMP_IDLE) {
            const uint8_t bits = (esc > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            s.prevOut = bits;
            return bits;
        }
        // 已进入跳跃蓄力：落到下方统一由 StepJumpPlan 输出 BTN_UP。
    }

    // 远程被近战逼到墙角/平台边缘且无后撤空间时，尝试越过对手落到另一侧重新拉开距离。
    if (s.jumpPhase == JUMP_IDLE && self.onGround != 0 &&
        IsRangedWeaponKind(self.weaponKind) && IsMeleeContactKind(target.weaponKind)) {
        const float dx = target.pos.x - self.pos.x;
        const float dy = target.pos.y - self.pos.y;
        if (std::fabs(dy) <= 42.0f && std::fabs(dx) > 20.0f && std::fabs(dx) < 96.0f) {
            const int toward = (dx > 0.0f) ? 1 : -1;
            const int away = -toward;
            const float feet = self.pos.y - sf::ACTOR_HALF_H;
            const float mapMinX = sf::ACTOR_HALF_W + 2.0f;
            const float mapMaxX =
                static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W - 2.0f;
            const float behindX = self.pos.x + static_cast<float>(away) * 46.0f;
            const bool behindBlocked =
                behindX < mapMinX || behindX > mapMaxX ||
                BodyBlockedAt(world, behindX, self.pos.y, 2.0f) ||
                ActorBoxHazardMaskAt(world, behindX, self.pos.y, 2.0f) != 0u ||
                !HasSupportAtX(world, behindX, feet, 12.0f);
            if (behindBlocked) {
                const float reach = ActorWeaponReach(world, target);
                float landX = target.pos.x +
                              static_cast<float>(toward) * (reach + sf::ACTOR_HALF_W + 26.0f);
                landX = sf::Clamp(landX, mapMinX, mapMaxX);
                if (std::fabs(landX - self.pos.x) > 36.0f &&
                    !BodyBlockedAt(world, landX, self.pos.y, 2.0f) &&
                    ActorBoxHazardMaskAt(world, landX, self.pos.y, 2.0f) == 0u &&
                    HasSupportAtX(world, landX, feet, 12.0f) &&
                    StartJumpPlan(world, s, tick, selfIndex, kJumpHop, landX, feet)) {
                    // 下面立即由跳跃控制器输出蓄力按键。
                }
            }
        }
    }

    // 正在执行跳跃计划：直接由跳跃控制器接管。
    uint8_t jumpButtons = 0;
    if (StepJumpPlan(world, s, tick, self, jumpButtons)) {
        const uint8_t safe = MakeButtonsTeamSafe(world, selfIndex, jumpButtons, true);
        s.prevOut = safe;
        return safe;
    }

    // 推进路点/判断是否到达。
    AdvancePathIndex(world, s, tick, self);
    if (s.pathCount > 0 && s.pathIndex >= s.pathCount) {
        ClearPath(s);
    }

    // 空中（非计划内：出生下落/被击飞）：朝附近安全落点水平修正，避免落进地刺/坑洞。
    if (self.onGround == 0) {
        float steerTargetX = target.pos.x;
        if ((layered && moveMode == sf::kMasterMoveRetreat) || (!layered && evadeMode != 0)) {
            const float away = (self.pos.x >= target.pos.x) ? 1.0f : -1.0f;
            steerTargetX = FindSafeAirLandingX(world, selfIndex, self,
                                               self.pos.x + away * 180.0f);
        } else if (!AirTowardTargetSafe(world, self, target)) {
            steerTargetX = FindSafeAirLandingX(world, selfIndex, self, target.pos.x);
        }
        const int ax = AirSteerAxis(self.vel.x, steerTargetX - self.pos.x, world.tune);
        uint8_t bits = (ax > 0) ? sf::BTN_RIGHT : ((ax < 0) ? sf::BTN_LEFT : 0);
        bits = MakeButtonsTeamSafe(world, selfIndex, bits, true);
        if (s.useSkills != 0 && s.jumpPhase == JUMP_IDLE &&
            IsRangedWeaponKind(self.weaponKind) &&
            IsMeleeContactKind(target.weaponKind)) {
            uint8_t fireBits = 0;
            uint8_t skillButtons = bits;
            ApplySkills(world, s, tick, selfIndex, targetIndex, skillButtons, fireBits, 3u, true);
            bits = static_cast<uint8_t>(skillButtons | fireBits);
        }
        s.prevOut = bits;
        return bits;
    }

    // 后撤/规避模式：不再向目标寻路，交由直战层远离目标并避开危险。
    if (holdOverHazard) {
        // 隔着尖刺/弹簧/虫洞可射击：站定对射，不再寻路跳越。
        if (s.pathCount > 0) {
            ClearPath(s);
        }
    } else if (!layered) {
        if (evadeMode != 0) {
            if (s.pathCount > 0) {
                ClearPath(s);
            }
        } else {
            // 定期决定是否需要寻路（平台/高差/断桥）。
            if (tick >= s.navThinkTick) {
                s.navThinkTick = tick + 5;
                const bool directOk = DirectGroundReachable(world, self, target);
                if (directOk) {
                    // 同层连续：不再保留旧的长路径。
                    if (s.pathCount > 0 && tick >= s.pathReplanTick - 28) {
                        ClearPath(s);
                    }
                } else {
                    const bool canReplan = tick >= s.unreachableUntilTick &&
                                           (s.pathCount == 0 ||
                                            (tick >= s.pathReplanTick &&
                                             (s.pathTargetIndex != targetIndex ||
                                              std::fabs(target.pos.x - s.pathGoalX) > 72.0f ||
                                              std::fabs(target.pos.y - s.pathGoalY) > 48.0f)));
                    if (canReplan && s.pathCount == 0) {
                        float side = ComputeFlankOffsetX(world, selfIndex, targetIndex,
                                                         rangeScale, engageBias);
                        if (side != 0.0f) {
                            side = sf::Clamp(side, -150.0f, 150.0f);
                        }
                        bool ok = PlanPath(world, s, tick, selfIndex, targetIndex, side,
                                           rangeScale, engageBias);
                        if (!ok && side != 0.0f) {
                            ok = PlanPath(world, s, tick, selfIndex, targetIndex, 0.0f,
                                          rangeScale, engageBias);
                        }
                        if (!ok) {
                            ClearPath(s);
                            s.unreachableUntilTick = tick + 26;
                        } else {
                            s.unreachableUntilTick = -1;
                        }
                    }
                }
            }
            if (s.pathCount > 0) {
                const bool directOk = DirectGroundReachable(world, self, target);
                if (directOk) {
                    ClearPath(s);
                } else if (s.pathIndex < s.pathCount) {
                    // 路径长期无进展：放弃旧路径并稍后重规划，期间用直战/技能周旋。
                    if (s.jumpPhase == JUMP_IDLE && s.pathProgressTick >= 0 &&
                        tick - s.pathProgressTick > 95) {
                        ClearPath(s);
                        s.unreachableUntilTick = tick + 30;
                        s.pathReplanTick = tick + 40;
                    }
                }
            }
        }
    } else {
        // 组合动作：导航/寻路仍由执行层负责，但目标点由机动意图决定。
        if (tick >= s.navThinkTick) {
            s.navThinkTick = tick + 5;
            if (moveMode == sf::kMasterMoveRetreat) {
                const float goalX = FindRetreatGoalX(world, selfIndex, self, target);
                const bool directOk = HorizontalSupportClear(world, self, self.pos.x, goalX);
                if (directOk || std::fabs(goalX - self.pos.x) < 12.0f) {
                    if (s.pathCount > 0) {
                        ClearPath(s);
                    }
                } else {
                    const bool stale = s.pathCount > 0 &&
                                       (std::fabs(goalX - s.pathGoalX) > 40.0f ||
                                        std::fabs(self.pos.y - s.pathGoalY) > 36.0f);
                    const bool canPlan = tick >= s.unreachableUntilTick &&
                                         (s.pathCount == 0 ||
                                          (tick >= s.pathReplanTick && stale));
                    if (canPlan) {
                        if (s.pathCount > 0) {
                            ClearPath(s);
                        }
                        if (!PlanPath(world, s, tick, selfIndex, targetIndex, 0.0f,
                                      rangeScale, engageBias, true, goalX, self.pos.y)) {
                            ClearPath(s);
                            s.unreachableUntilTick = tick + 26;
                        } else {
                            s.unreachableUntilTick = -1;
                        }
                    }
                }
            } else if (moveMode == sf::kMasterMoveVertical) {
                BuildNav(world, s, tick);
                float goalX = 0.0f;
                float goalY = 0.0f;
                const bool hasVerticalGoal =
                    SelectVerticalGoal(s, self, target, goalX, goalY);
                if (hasVerticalGoal) {
                    const bool nearGoal =
                        std::fabs(self.pos.x - goalX) <= 30.0f &&
                        std::fabs(self.pos.y - goalY) <= 34.0f;
                    if (nearGoal) {
                        if (s.pathCount > 0) {
                            ClearPath(s);
                        }
                    } else {
                        const bool stale = s.pathCount > 0 &&
                                           (std::fabs(goalX - s.pathGoalX) > 40.0f ||
                                            std::fabs(goalY - s.pathGoalY) > 32.0f);
                        const bool canPlan = tick >= s.unreachableUntilTick &&
                                             (s.pathCount == 0 ||
                                              (tick >= s.pathReplanTick && stale));
                        if (canPlan) {
                            if (s.pathCount > 0) {
                                ClearPath(s);
                            }
                            if (!PlanPath(world, s, tick, selfIndex, targetIndex, 0.0f,
                                          rangeScale, engageBias, true, goalX, goalY)) {
                                ClearPath(s);
                                s.unreachableUntilTick = tick + 26;
                            } else {
                                s.unreachableUntilTick = -1;
                            }
                        }
                    }
                } else if (!DirectGroundReachable(world, self, target)) {
                    // 当前无可用高台目标时，仍可按常规目标寻路接近。
                    const bool stale = s.pathCount > 0 &&
                                       (s.pathTargetIndex != targetIndex ||
                                        std::fabs(target.pos.x - s.pathGoalX) > 72.0f ||
                                        std::fabs(target.pos.y - s.pathGoalY) > 48.0f);
                    const bool canPlan = tick >= s.unreachableUntilTick &&
                                         (s.pathCount == 0 ||
                                          (tick >= s.pathReplanTick && stale));
                    if (canPlan) {
                        if (s.pathCount > 0) {
                            ClearPath(s);
                        }
                        if (!PlanPath(world, s, tick, selfIndex, targetIndex, 0.0f,
                                      rangeScale, engageBias)) {
                            ClearPath(s);
                            s.unreachableUntilTick = tick + 26;
                        } else {
                            s.unreachableUntilTick = -1;
                        }
                    }
                }
            } else {
                // 接近/保持/侧移：与旧逻辑一致，按直接可达性决定是否走导航。
                const bool directOk = DirectGroundReachable(world, self, target);
                if (directOk) {
                    if (s.pathCount > 0 && tick >= s.pathReplanTick - 28) {
                        ClearPath(s);
                    }
                } else {
                    const bool canReplan = tick >= s.unreachableUntilTick &&
                                           (s.pathCount == 0 ||
                                            (tick >= s.pathReplanTick &&
                                             (s.pathTargetIndex != targetIndex ||
                                              std::fabs(target.pos.x - s.pathGoalX) > 72.0f ||
                                              std::fabs(target.pos.y - s.pathGoalY) > 48.0f)));
                    if (canReplan) {
                        if (s.pathCount > 0) {
                            ClearPath(s);
                        }
                        float side = ComputeFlankOffsetX(world, selfIndex, targetIndex,
                                                         rangeScale, engageBias);
                        if (side != 0.0f) {
                            side = sf::Clamp(side, -150.0f, 150.0f);
                        }
                        bool ok = PlanPath(world, s, tick, selfIndex, targetIndex, side,
                                           rangeScale, engageBias);
                        if (!ok && side != 0.0f) {
                            ok = PlanPath(world, s, tick, selfIndex, targetIndex, 0.0f,
                                          rangeScale, engageBias);
                        }
                        if (!ok) {
                            ClearPath(s);
                            s.unreachableUntilTick = tick + 26;
                        } else {
                            s.unreachableUntilTick = -1;
                        }
                    }
                }
            }
        }
        if (s.pathCount > 0 && s.pathIndex < s.pathCount) {
            bool clearPathNow = false;
            if (moveMode == sf::kMasterMoveApproach || moveMode == sf::kMasterMoveHold ||
                moveMode == sf::kMasterMoveStrafe) {
                clearPathNow = DirectGroundReachable(world, self, target);
            }
            if (clearPathNow) {
                ClearPath(s);
            } else if (s.jumpPhase == JUMP_IDLE && s.pathProgressTick >= 0 &&
                       tick - s.pathProgressTick > 95) {
                ClearPath(s);
                s.unreachableUntilTick = tick + 30;
                s.pathReplanTick = tick + 40;
            }
        }
    }

    bool urgentCast = false;
    if (s.useSkills != 0 && self.weaponThrown == 0) {
        const bool smallReady = self.skillCooldown <= 1 && (allowSkills & 1u) != 0 &&
                                !((self.weaponKind == sf::WeaponKind::Katana && self.katanaRushTicks > 0) ||
                                  (self.weaponKind == sf::WeaponKind::RuyiStaff &&
                                   self.ruyiStaffExtendTicks > 0));
        const bool ultReady = self.ultimateCooldown <= 1 && (allowSkills & 2u) != 0;
        if (smallReady || ultReady) {
            sf::Vec2 dummy{};
            if ((smallReady && IdealSkillFeasible(world, self, target, false, dummy)) ||
                (ultReady && IdealSkillFeasible(world, self, target, true, dummy))) {
                urgentCast = true;
            }
        }
    }

    uint8_t base = 0;
    bool pathDriving = false;
    if (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        pathDriving = true;
        if (!FollowPath(world, s, tick, selfIndex, base)) {
            // 路径失效后回退到直战。
            pathDriving = false;
        }
    }
    if (!pathDriving) {
        CombatOutput combat = DirectCombat(world, s, tick, selfIndex, targetIndex, urgentCast,
                                           rangeScale, engageBias, evadeMode, layered,
                                           moveMode, combatMode, holdOverHazard, hazardNear);
        uint8_t raw = combat.buttons;
        if (s.jumpPhase == JUMP_IDLE) {
            CombatOutput san = SanitizeDirectMove(world, s, tick, selfIndex, raw,
                                                  holdOverHazard);
            if (san.startedJump) {
                // 本 tick 开始蓄力跳：输出 UP，清除技能(跳跃中不施法)。
                base = san.buttons;
                base = MakeButtonsTeamSafe(world, selfIndex, base, true);
                s.prevOut = base;
                return base;
            }
            raw = san.buttons;
        }
        base = raw;
    }
    // 地面蓄力保护：避免为了瞄准抬 W 意外蓄满起跳；对近战敌人需要向上追击/跃起时不拦截。
    const bool allowJumpCharge =
        IsRangedWeaponKind(self.weaponKind) && IsMeleeContactKind(target.weaponKind) &&
        target.pos.y > self.pos.y + 20.0f;
    if (!allowJumpCharge && self.onGround != 0 && (base & sf::BTN_UP) != 0 &&
        self.jumpCharge >= 34 && s.jumpPhase == JUMP_IDLE) {
        base = static_cast<uint8_t>(base & ~sf::BTN_UP);
    }
    if (!allowJumpCharge && self.onGround != 0 && (base & sf::BTN_UP) != 0 &&
        self.jumpCharge >= 22 && s.jumpPhase == JUMP_IDLE && !pathDriving) {
        // 直战里通常不需要原地跳：短按抬臂瞄准已经足够，避免误蓄满。
        if ((base & sf::BTN_DOWN) == 0) {
            // 保留对角/上举瞄准到 34 tick 前；超过 22 后先松开避免误跳。
            if (self.jumpCharge >= 26) {
                base = static_cast<uint8_t>(base & ~sf::BTN_UP);
            }
        }
    }
    base = MakeButtonsTeamSafe(world, selfIndex, base, false);

    uint8_t fireBits = 0;
    if (s.useSkills != 0 && s.jumpPhase == JUMP_IDLE && self.onGround != 0) {
        uint8_t beforeSkill = base;
        ApplySkills(world, s, tick, selfIndex, targetIndex, base, fireBits, allowSkills);
        const bool forcedAim = (base != beforeSkill);
        if (!forcedAim) {
            // 普通攻击队友安全兜底（技能按键另加，不影响普攻方向）。
            base = MakeButtonsTeamSafe(world, selfIndex, base, false);
        } else {
            // 技能摆臂 tick 也需要避免普通攻击扫到队友：若扫到则取消摆臂，
            // 技能本身仍可在下一 tick 依据实际姿态尝试。
            const TeamSafetyContext skillTeamCtx =
                MakeTeamSafetyContext(world, selfIndex);
            if (CurrentWeaponPoseThreatensTeammateCtx(skillTeamCtx) ||
                WeaponAimThreatensTeammateCtx(skillTeamCtx,
                                              ButtonsAimDir(base, self.facing))) {
                base = MakeButtonsTeamSafe(world, selfIndex, base, false);
                fireBits = 0;
            }
        }
        // 打刀小技能方向依赖当前按键；若队友安全修正改动了基础按键，取消该次释放。
        if ((fireBits & sf::BTN_DASH) != 0 && self.weaponKind == sf::WeaponKind::Katana &&
            base != beforeSkill) {
            fireBits = 0;
        }
    }
    uint8_t out = static_cast<uint8_t>(base | fireBits);
    s.prevOut = out;
    return out;
}

} // namespace bot_master_driver

