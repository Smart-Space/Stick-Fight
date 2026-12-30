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
// 队形与寻路常量（均为世界单位/tick，按模拟坐标 Y 向上）。
constexpr int kNavMaxNodes = sf::MAP_MAX_W * sf::MAP_MAX_H; // 可站立格点上限
constexpr int kPathMaxSteps = 512;        // 单条寻路路径最大路点数量
constexpr float kPathWaypointTolerance = 12.0f; // 认为到达路点的水平/竖直容差
constexpr float kJumpPathStartTolerance = 9.0f; // 路径跳跃起跳点水平对齐容差
constexpr uint8_t kPathEdgeNone = 0;      // 起点
constexpr uint8_t kPathEdgeWalk = 1;      // 同层水平行走
constexpr uint8_t kPathEdgeJump = 2;      // 起跳（跳上平台/跨沟/跨窄地刺）
constexpr uint8_t kPathEdgeDrop = 3;      // 走下平台边缘下落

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

struct BotPathStep {
    int16_t tx = 0;
    int16_t ty = 0;
    uint8_t edge = 0; // 从上一步到本步的移动类型 kPathEdge*
    uint8_t pad = 0;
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

    // 卡墙检测与主动跳跃计划：0 无 / 1 跳过地刺 / 2 撞墙起跳 / 3 寻路跳跃。
    int stuckTicks = 0;
    uint8_t jumpPlanKind = 0;
    int jumpPlanStartTick = -1;
    int jumpPlanUntilTick = -1;
    int8_t jumpPlanDir = 0;
    uint8_t jumpPlanAirborne = 0;
    float pathJumpTargetX = 0.0f; // 寻路跳跃的目标落点 x（空中持续修正方向）
    float pathJumpTargetY = 0.0f; // 寻路跳跃的目标落点中心 y（先竖直升起再横移）

    // 队形与寻路状态（每个 Bot 独立维护，全部为固定数组 POD）。
    int flankSide = 0; // 当前分配的夹击侧：-1 玩家左侧 / +1 玩家右侧
    int flankRank = 0; // 在同阵营存活 Bot 中的编号（用于分配左右与远侧）
    BotPathStep path[kPathMaxSteps];
    int pathCount = 0;
    int pathIndex = 0;
    int16_t goalTx = -1;
    int16_t goalTy = -1;
    float holdDistance = 0.0f; // 夹击位与目标的理想保持距离（近战/远程分别计算）
    bool combatMode = false;   // 已到夹击位进入交战，不再每决策走回站位格
    int combatTarget = -1;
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
    s.pathJumpTargetX = 0.0f;
    s.pathJumpTargetY = 0.0f;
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
        return 62.0f;
    case sf::WeaponKind::MagicWand:
        return 58.0f;
    case sf::WeaponKind::IceCone:
        return 48.0f;
    case sf::WeaponKind::Trident:
        return 48.0f;
    case sf::WeaponKind::Brush:
        return 78.0f;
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
    case sf::WeaponKind::PlayingCard:
    case sf::WeaponKind::Magnet:
    case sf::WeaponKind::Shuriken:
    case sf::WeaponKind::Bomb:
        return true;
    default:
        return false;
    }
}

// --- 地图/地刺感知（只读 world，确定性） -----------------------------------

bool ActorBoxHitsSpikeAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(entity, sf::Vec2{cx, cy}, sf::Vec2{halfW, halfH})) {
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

// --- 队形与平台寻路（只读 World，固定容量，完全确定性） ---------------------
//
// 把地图离散成“可站立格点”：支撑方块（solid 或 oneWay）上方两格无阻挡，
// 且不在地刺/地刺提前量范围内。路点之间允许三种移动：
//   - 同层相邻行走；
//   - 起跳（跳上更高平台、跨过缺口或低矮窄地刺，要求跳跃通道净空）；
//   - 从平台边缘走下/落向更低格点。
// Bot 只在每个决策 tick 重算路点，执行层按当前 tick 的位置推进路点。

struct NavGraph {
    int count = 0;
    int16_t tx[kNavMaxNodes] = {};
    int16_t ty[kNavMaxNodes] = {};
    float cx[kNavMaxNodes] = {};
    float cy[kNavMaxNodes] = {};
    int16_t nodeAt[sf::MAP_MAX_H][sf::MAP_MAX_W] = {};
};

struct PathResult {
    int count = 0;
    int cost = 0;
    int16_t tx[kPathMaxSteps] = {};
    int16_t ty[kPathMaxSteps] = {};
    uint8_t edge[kPathMaxSteps] = {};
};

bool IsTileBlockedForBody(const sf::World& world, int tx, int ty) {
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

bool IsSupportTile(const sf::World& world, int tx, int ty) {
    if (tx < 0 || tx >= world.map.width || ty < 0 || ty >= world.map.height) {
        return false;
    }
    return world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0;
}

float NavNodeX(int tx) {
    return (static_cast<float>(tx) + 0.5f) * static_cast<float>(sf::TILE_SIZE);
}

float NavNodeY(int ty) {
    return static_cast<float>((ty + 1) * sf::TILE_SIZE) + sf::ACTOR_HALF_H;
}

// 站立点附近（含水平提前量）有地刺则不可作为寻路节点，避免走进地刺或停在
// 地刺预警边缘来回试探。
bool StandPointHasSpikeDanger(const sf::World& world, float x, float y) {
    for (float dx = -kSpikeLookahead; dx <= kSpikeLookahead; dx += 4.0f) {
        if (ActorBoxHitsSpikeAt(world, x + dx, y, kSpikePad)) {
            return true;
        }
    }
    return false;
}

bool IsStandableNavNode(const sf::World& world, int tx, int ty) {
    if (!IsSupportTile(world, tx, ty)) {
        return false;
    }
    if (IsTileBlockedForBody(world, tx, ty + 1) || IsTileBlockedForBody(world, tx, ty + 2)) {
        return false;
    }
    const float x = NavNodeX(tx);
    const float y = NavNodeY(ty);
    if (StandPointHasSpikeDanger(world, x, y)) {
        return false;
    }
    return true;
}

void BuildNavGraph(const sf::World& world, NavGraph& graph) {
    graph.count = 0;
    for (int ty = 0; ty < sf::MAP_MAX_H; ++ty) {
        for (int tx = 0; tx < sf::MAP_MAX_W; ++tx) {
            graph.nodeAt[ty][tx] = -1;
        }
    }
    const int h = std::min(world.map.height, sf::MAP_MAX_H);
    const int w = std::min(world.map.width, sf::MAP_MAX_W);
    for (int ty = 0; ty < h; ++ty) {
        for (int tx = 0; tx < w; ++tx) {
            if (!IsStandableNavNode(world, tx, ty)) {
                continue;
            }
            if (graph.count >= kNavMaxNodes) {
                return;
            }
            const int index = graph.count++;
            graph.tx[index] = static_cast<int16_t>(tx);
            graph.ty[index] = static_cast<int16_t>(ty);
            graph.cx[index] = NavNodeX(tx);
            graph.cy[index] = NavNodeY(ty);
            graph.nodeAt[ty][tx] = static_cast<int16_t>(index);
        }
    }
}

int FindStartNavNode(const NavGraph& graph, const sf::Actor& self) {
    int best = -1;
    if (self.onGround != 0) {
        float bestScore = 1e30f;
        for (int i = 0; i < graph.count; ++i) {
            const float dy = std::fabs(graph.cy[i] - self.pos.y);
            const float dx = std::fabs(graph.cx[i] - self.pos.x);
            if (dy > 20.0f || dx > 42.0f) {
                continue;
            }
            const float score = dx + dy * 0.5f;
            if (score < bestScore) {
                bestScore = score;
                best = i;
            }
        }
        if (best >= 0) {
            return best;
        }
        // 站在移动平台/旋转板上时没有对应的静态格点：交给无寻路兜底，
        // 避免用一个错误的下方静态路点来回拉扯。
        return -1;
    }
    float bestDistSq = 1e30f;
    for (int i = 0; i < graph.count; ++i) {
        if (graph.cy[i] > self.pos.y + 12.0f) {
            continue;
        }
        const float dx = graph.cx[i] - self.pos.x;
        const float dy = graph.cy[i] - self.pos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            best = i;
        }
    }
    return best;
}

bool JumpCorridorClear(const sf::World& world, sf::Vec2 fromPos, sf::Vec2 toPos, float apex) {
    const float fromFeet = fromPos.y - sf::ACTOR_HALF_H;
    const float toFeet = toPos.y - sf::ACTOR_HALF_H;
    const float higherFeet = std::max(fromFeet, toFeet);
    const float minX = std::min(fromPos.x, toPos.x) - sf::ACTOR_HALF_W;
    const float maxX = std::max(fromPos.x, toPos.x) + sf::ACTOR_HALF_W;
    const float topY = higherFeet + apex * 0.90f + sf::ACTOR_HALF_H * 2.0f;
    // 起跳点正上方必须全程净空：不能从低平台/天花板下面直接起跳（会顶头掉回原地）。
    if (RectOverlapsSolidTiles(world, fromPos.x - sf::ACTOR_HALF_W, fromFeet + 2.0f,
                               fromPos.x + sf::ACTOR_HALF_W, topY)) {
        return false;
    }
    // 高台/单向平台/墙体：从较高地面之上一直检查到跳跃顶点 + 身高。
    if (RectOverlapsSolidTiles(world, minX, higherFeet + 4.0f, maxX, topY)) {
        return false;
    }
    // 低矮贴地地刺允许被跳过；高竖地刺挡住跳跃通道。
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (entity.max.x <= minX || entity.min.x >= maxX) {
            continue;
        }
        if (entity.max.y > higherFeet + 22.0f && entity.min.y < topY) {
            return false;
        }
    }
    return true;
}

struct NavMinHeap {
    int size = 0;
    int node[kNavMaxNodes] = {};
    int key[kNavMaxNodes] = {};
    int where[kNavMaxNodes] = {};

    void Init(int count) {
        size = 0;
        for (int i = 0; i < count; ++i) {
            where[i] = -1;
        }
    }
    bool LessKey(int keyA, int nodeA, int keyB, int nodeB) const {
        return (keyA < keyB) || (keyA == keyB && nodeA < nodeB);
    }
    void SwapSlots(int a, int b) {
        if (a == b) {
            return;
        }
        const int nodeA = node[a];
        const int nodeB = node[b];
        const int keyA = key[a];
        const int keyB = key[b];
        node[a] = nodeB;
        key[a] = keyB;
        node[b] = nodeA;
        key[b] = keyA;
        where[nodeA] = b;
        where[nodeB] = a;
    }
    void PushOrDecrease(int n, int k) {
        int slot = where[n];
        if (slot < 0) {
            slot = size++;
            node[slot] = n;
            key[slot] = k;
            where[n] = slot;
        } else {
            if (!LessKey(k, n, key[slot], node[slot])) {
                return;
            }
            key[slot] = k;
        }
        while (slot > 0) {
            const int parentSlot = (slot - 1) / 2;
            if (!LessKey(key[slot], node[slot], key[parentSlot], node[parentSlot])) {
                break;
            }
            SwapSlots(slot, parentSlot);
            slot = parentSlot;
        }
    }
    int Pop() {
        const int top = node[0];
        where[top] = -1;
        --size;
        if (size > 0) {
            node[0] = node[size];
            key[0] = key[size];
            where[node[0]] = 0;
            int slot = 0;
            for (;;) {
                const int left = slot * 2 + 1;
                if (left >= size) {
                    break;
                }
                const int right = left + 1;
                int child = left;
                if (right < size && LessKey(key[right], node[right], key[left], node[left])) {
                    child = right;
                }
                if (!LessKey(key[child], node[child], key[slot], node[slot])) {
                    break;
                }
                SwapSlots(slot, child);
                slot = child;
            }
        }
        return top;
    }
};

bool FindNavPathAStar(const sf::World& world, const NavGraph& graph, int start, int goal,
                      const JumpArc& arc, PathResult& out) {
    if (start < 0 || goal < 0 || start >= graph.count || goal >= graph.count) {
        return false;
    }
    const int n = graph.count;
    int parent[kNavMaxNodes];
    uint8_t parentEdge[kNavMaxNodes];
    int gScore[kNavMaxNodes];
    uint8_t closed[kNavMaxNodes];
    for (int i = 0; i < n; ++i) {
        parent[i] = -1;
        parentEdge[i] = 0;
        gScore[i] = 0x3FFFFFFF;
        closed[i] = 0;
    }
    NavMinHeap heap{};
    heap.Init(n);
    auto heuristic = [&](int node) {
        const int dx = std::abs(static_cast<int>(graph.tx[node]) - static_cast<int>(graph.tx[goal]));
        const int dy = std::abs(static_cast<int>(graph.ty[node]) - static_cast<int>(graph.ty[goal]));
        return (dx + dy) * 7;
    };
    gScore[start] = 0;
    heap.PushOrDecrease(start, heuristic(start));
    const float maxReach = arc.reach * 0.90f;
    const float maxRise = arc.apex * 0.86f;
    const int maxTx = std::max(1, static_cast<int>(std::ceil(maxReach / sf::TILE_SIZE)) + 1);
    const int maxUpTy = std::max(1, static_cast<int>(std::ceil(maxRise / sf::TILE_SIZE)) + 1);
    const int maxDownTy = std::min(sf::MAP_MAX_H, world.map.height);

    auto relax = [&](int from, int to, int edgeKind, int edgeCost) {
        if (closed[to] != 0) {
            return;
        }
        const int nextG = gScore[from] + edgeCost;
        if (nextG >= gScore[to]) {
            return;
        }
        gScore[to] = nextG;
        parent[to] = from;
        parentEdge[to] = static_cast<uint8_t>(edgeKind);
        heap.PushOrDecrease(to, nextG + heuristic(to));
    };

    while (heap.size > 0) {
        const int cur = heap.Pop();
        if (closed[cur] != 0) {
            continue;
        }
        closed[cur] = 1;
        if (cur == goal) {
            break;
        }
        const int curTx = graph.tx[cur];
        const int curTy = graph.ty[cur];
        const sf::Vec2 curPos{graph.cx[cur], graph.cy[cur]};

        // 同层左右相邻行走。
        for (int dir = -1; dir <= 1; dir += 2) {
            const int nx = curTx + dir;
            if (nx < 0 || nx >= world.map.width || curTy < 0 || curTy >= world.map.height) {
                continue;
            }
            const int to = graph.nodeAt[curTy][nx];
            if (to >= 0) {
                relax(cur, to, kPathEdgeWalk, 10);
            }
        }

        // 起跳/下落目标：在跳跃包络内扫描可站立格点。
        for (int dtx = -maxTx; dtx <= maxTx; ++dtx) {
            const int nx = curTx + dtx;
            if (nx < 0 || nx >= world.map.width) {
                continue;
            }
            for (int dty = -maxDownTy; dty <= maxUpTy; ++dty) {
                const int ny = curTy + dty;
                if (ny < 0 || ny >= world.map.height || (dtx == 0 && dty == 0)) {
                    continue;
                }
                const int to = graph.nodeAt[ny][nx];
                if (to < 0) {
                    continue;
                }
                if (ny == curTy && std::abs(dtx) <= 1) {
                    continue; // 相邻行走已处理
                }
                const sf::Vec2 toPos{graph.cx[to], graph.cy[to]};
                const float dx = toPos.x - curPos.x;
                const float dy = toPos.y - curPos.y;
                const float absDx = std::fabs(dx);
                if (dy > 4.0f) {
                    // 跳上更高平台：不能正上方直跳（会被平台底面挡住）。
                    if (absDx < sf::TILE_SIZE * 0.75f || absDx > maxReach || dy > maxRise) {
                        continue;
                    }
                    if (!JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                        continue;
                    }
                    const int cost =
                        18 + static_cast<int>(absDx / sf::TILE_SIZE) * 8 +
                        static_cast<int>(dy / sf::TILE_SIZE) * 12;
                    relax(cur, to, kPathEdgeJump, cost);
                } else if (dy < -4.0f) {
                    // 从当前平台边缘跳下/落下：要求朝目标方向相邻同层列没有可站立点，
                    // 否则继续向前走仍在原平台上，不会自然下落。
                    if (absDx < sf::TILE_SIZE * 0.75f || dtx == 0) {
                        continue;
                    }
                    const int outTx = curTx + (dtx > 0 ? 1 : -1);
                    if (outTx < 0 || outTx >= world.map.width) {
                        continue;
                    }
                    if (curTy >= 0 && curTy < world.map.height &&
                        graph.nodeAt[curTy][outTx] >= 0) {
                        continue;
                    }
                    const float dropHeight = -dy;
                    const float motion = std::max(0.1f, sf::MotionScale(world.tune));
                    const float gravity = std::max(50.0f, world.tune.gravity);
                    const float fallScaled = std::sqrt(2.0f * dropHeight / gravity) / motion;
                    const float naturalReach =
                        std::max(10.0f, world.tune.moveSpeed) * fallScaled * 0.82f;
                    // 落点水平范围内若有地刺，不能直接走下去，必须起跳越过。
                    bool spikeAcross = false;
                    const float spanMinX = std::min(curPos.x, toPos.x) - sf::ACTOR_HALF_W;
                    const float spanMaxX = std::max(curPos.x, toPos.x) + sf::ACTOR_HALF_W;
                    for (int ei = 0; ei < world.map.entityCount && ei < sf::MAX_MAP_ENTITIES;
                         ++ei) {
                        const sf::MapEntity& entity = world.map.entities[ei];
                        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
                            continue;
                        }
                        if (entity.max.x > spanMinX && entity.min.x < spanMaxX) {
                            spikeAcross = true;
                            break;
                        }
                    }
                    if (absDx > naturalReach || spikeAcross) {
                        // 直接下落够不到/会踩刺：需要起跳增加滞空与水平距离。
                        const float maxJumpDropReach =
                            maxReach * 1.15f + std::min(180.0f, dropHeight * 0.45f);
                        if (absDx > maxJumpDropReach) {
                            continue;
                        }
                        if (!JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                            continue;
                        }
                        const int cost =
                            24 + static_cast<int>(absDx / sf::TILE_SIZE) * 7 +
                            static_cast<int>(dropHeight / sf::TILE_SIZE) * 3;
                        relax(cur, to, kPathEdgeJump, cost);
                    } else {
                        const int cost =
                            10 + static_cast<int>(absDx / sf::TILE_SIZE) * 5 +
                            static_cast<int>(dropHeight / sf::TILE_SIZE) * 2;
                        relax(cur, to, kPathEdgeDrop, cost);
                    }
                } else {
                    // 同层跨沟/跨窄地刺：需要起跳越过。
                    if (absDx <= sf::TILE_SIZE * 1.1f || absDx > maxReach) {
                        continue;
                    }
                    if (!JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                        continue;
                    }
                    const int cost = 16 + static_cast<int>(absDx / sf::TILE_SIZE) * 9;
                    relax(cur, to, kPathEdgeJump, cost);
                }
            }
        }
    }

    if (closed[goal] == 0 || gScore[goal] >= 0x3FFFFFFF) {
        return false;
    }
    int revNode[kPathMaxSteps];
    uint8_t revEdge[kPathMaxSteps];
    int revCount = 0;
    int cur = goal;
    while (cur >= 0) {
        if (revCount >= kPathMaxSteps) {
            return false;
        }
        revNode[revCount] = cur;
        revEdge[revCount] = parentEdge[cur];
        ++revCount;
        if (cur == start) {
            break;
        }
        cur = parent[cur];
    }
    if (cur != start || revCount <= 0) {
        return false;
    }
    out.count = revCount;
    out.cost = gScore[goal];
    for (int i = 0; i < revCount; ++i) {
        const int srcIndex = revCount - 1 - i;
        const int nodeIndex = revNode[srcIndex];
        out.tx[i] = graph.tx[nodeIndex];
        out.ty[i] = graph.ty[nodeIndex];
        out.edge[i] = (i == 0) ? kPathEdgeNone : revEdge[srcIndex];
    }
    return true;
}

bool PlanPathToDesired(const sf::World& world, const NavGraph& graph, int startNode, int selfIndex,
                       sf::Vec2 desired, PathResult& out) {
    struct GoalCandidate {
        int node = -1;
        float score = 1e30f;
    };
    constexpr int kGoalCandidates = 6;
    GoalCandidate candidates[kGoalCandidates];
    for (int i = 0; i < graph.count; ++i) {
        const float dx = graph.cx[i] - desired.x;
        const float dy = graph.cy[i] - desired.y;
        float score = dx * dx + dy * dy * 1.15f;
        // 不与玩家/队友站位重合，避免多 Bot 叠在同一格或站在目标身体里。
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (j == selfIndex) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            if (other.active == 0 || other.dead != 0) {
                continue;
            }
            if (std::fabs(graph.cx[i] - other.pos.x) < 28.0f &&
                std::fabs(graph.cy[i] - other.pos.y) < 28.0f) {
                score += 120.0f * 120.0f;
            }
        }
        // 维护按 score 升序的前 K 个候选目标。
        int insertAt = kGoalCandidates;
        for (int k = 0; k < kGoalCandidates; ++k) {
            if (score < candidates[k].score) {
                insertAt = k;
                break;
            }
        }
        if (insertAt >= kGoalCandidates) {
            continue;
        }
        for (int k = kGoalCandidates - 1; k > insertAt; --k) {
            candidates[k] = candidates[k - 1];
        }
        candidates[insertAt].node = i;
        candidates[insertAt].score = score;
    }
    const JumpArc arc = EstimateJumpArc(world);
    for (int k = 0; k < kGoalCandidates; ++k) {
        if (candidates[k].node < 0) {
            continue;
        }
        if (FindNavPathAStar(world, graph, startNode, candidates[k].node, arc, out)) {
            return true;
        }
    }
    return false;
}

void AdvancePathIndex(DefaultBotState& s, const sf::Actor& self) {
    while (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        const float nx = NavNodeX(step.tx);
        const float ny = NavNodeY(step.ty);
        if (self.onGround != 0 &&
            std::fabs(self.pos.x - nx) <= kPathWaypointTolerance &&
            std::fabs(self.pos.y - ny) <= kPathWaypointTolerance + 4.0f) {
            ++s.pathIndex;
            continue;
        }
        break;
    }
}

// 根据存活同阵营 Bot 编号分配夹击侧，并寻路到玩家侧翼/上方平台。
// 有 3 个 Bot 时优先让第三个绕到玩家上方的高台；地图无高台则退回左右远侧。
void PlanFormationPath(const sf::World& world, DefaultBotState& s, int selfIndex, int targetIndex) {
    s.pathCount = 0;
    s.pathIndex = 0;
    s.goalTx = -1;
    s.goalTy = -1;
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS || targetIndex < 0 ||
        targetIndex >= sf::MAX_ACTORS) {
        return;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    if (self.active == 0 || self.dead != 0 || target.active == 0 || target.dead != 0) {
        s.combatMode = false;
        s.combatTarget = -1;
        return;
    }
    if (s.combatMode) {
        const float cdx = target.pos.x - self.pos.x;
        const float cdy = target.pos.y - self.pos.y;
        const float cdist = std::sqrt(cdx * cdx + cdy * cdy);
        const float hold = (s.holdDistance > 1.0f) ? s.holdDistance
                                                  : std::max(38.0f, PreferredRange(self));
        if (s.combatTarget == targetIndex && cdist <= hold + 55.0f &&
            std::fabs(cdy) <= 90.0f) {
            // 已在交战距离内：保持当前站位侧，不再每决策把路径拉回旧站位格。
            s.pathCount = 0;
            s.pathIndex = 0;
            return;
        }
        s.combatMode = false;
        s.combatTarget = -1;
    }

    // 目标方向的地面上有无法安全跳过的宽地刺/高台顶板阻挡时，不绕平台硬闯，
    // 直接交给原地瞄准 + 地刺安全逻辑停在安全距离（窄且可跳的地刺不受影响）。
    const float targetDx = target.pos.x - self.pos.x;
    if (std::fabs(targetDx) > 8.0f) {
        const int dirToTarget = (targetDx > 0.0f) ? 1 : -1;
        const float maxScan = std::min(520.0f, std::fabs(targetDx) + 48.0f);
        bool spikeAhead = false;
        for (float d = 8.0f; d <= maxScan; d += 8.0f) {
            if (ActorBoxHitsSpikeAt(world, self.pos.x + static_cast<float>(dirToTarget) * d,
                                    self.pos.y, kSpikePad)) {
                spikeAhead = true;
                break;
            }
        }
        if (spikeAhead) {
            float forbiddenReach = 0.0f;
            if (!CanJumpOverSpike(world, self, dirToTarget, forbiddenReach)) {
                return;
            }
        }
    }

    NavGraph graph{};
    BuildNavGraph(world, graph);
    if (graph.count <= 0) {
        return;
    }
    const int startNode = FindStartNavNode(graph, self);
    if (startNode < 0) {
        return;
    }

    // 同阵营存活角色名次（按角色槽位固定顺序，所有 Bot 视角一致）。
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    int roster[sf::MAX_ACTORS] = {};
    int rosterCount = 0;
    int rank = 0;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& other = world.actors[j];
        if (j != selfIndex &&
            (other.active == 0 || other.dead != 0 || world.match.actorTeam[j] != selfTeam)) {
            continue;
        }
        if (j == selfIndex && (self.active == 0 || self.dead != 0)) {
            continue;
        }
        roster[rosterCount++] = j;
    }
    for (int k = 0; k < rosterCount; ++k) {
        if (roster[k] == selfIndex) {
            rank = k;
            break;
        }
    }
    const int total = rosterCount;
    s.flankRank = rank;

    const float prefDist = std::max(38.0f, PreferredRange(self));
    // 近战夹击距离适当拉大：既保证武器够得到目标，又让两侧 Bot 之间超过
    // “手臂 + 武器”的误伤范围，避免隔着玩家扫到对面队友。
    float holdDist = prefDist;
    if (!IsRangedKind(self.weaponKind)) {
        const float armReach = std::max(4.0f, world.tune.armLen) *
                               sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
        const float meleeReach =
            armReach + std::max(4.0f, sf::EffectiveWeaponTuning(self).length);
        holdDist = std::max(holdDist, meleeReach * 0.72f + 13.0f);
    }
    s.holdDistance = holdDist;

    // 夹击侧分配：优先让已经在一左一右的 Bot 保持原位；若所有 Bot 都在同一侧，
    // 只让最靠近目标的那个 Bot 跨到空的一侧（从目标头顶跳过），其余留在原侧排队，
    // 这样不需要 Bot 之间互相穿行/挥武器也能形成两侧夹击。
    int rawSide[sf::MAX_ACTORS] = {};
    int leftCount = 0;
    int rightCount = 0;
    for (int k = 0; k < rosterCount; ++k) {
        const sf::Actor& mate = world.actors[roster[k]];
        int sideValue = 0;
        if (mate.pos.x < target.pos.x - 6.0f) {
            sideValue = -1;
            ++leftCount;
        } else if (mate.pos.x > target.pos.x + 6.0f) {
            sideValue = 1;
            ++rightCount;
        }
        rawSide[k] = sideValue;
    }
    int emptySide = 0;
    if (leftCount == 0 && rightCount > 0) {
        emptySide = -1;
    } else if (rightCount == 0 && leftCount > 0) {
        emptySide = 1;
    }
    int crosserIndex = -1;
    if (emptySide != 0 && total >= 2) {
        float bestDist = 1e30f;
        for (int k = 0; k < rosterCount; ++k) {
            if (rawSide[k] == emptySide) {
                continue;
            }
            if (rawSide[k] == 0) {
                continue; // 已经在目标正上方/正下方的居中角色优先作为换边者
            }
            const float dist = std::fabs(world.actors[roster[k]].pos.x - target.pos.x);
            if (dist < bestDist || (dist == bestDist && roster[k] < roster[crosserIndex])) {
                bestDist = dist;
                crosserIndex = k;
            }
        }
        if (crosserIndex < 0) {
            // 全员居中时选槽位最靠前的一个换边。
            crosserIndex = 0;
        }
    }

    int side = s.flankSide;
    bool isCrosser = false;
    if (total <= 1) {
        if (self.pos.x < target.pos.x - 8.0f) {
            side = -1;
        } else if (self.pos.x > target.pos.x + 8.0f) {
            side = 1;
        } else if (side == 0) {
            side = (self.facing >= 0) ? 1 : -1;
        }
    } else {
        if (rank == crosserIndex && emptySide != 0) {
            side = emptySide;
            isCrosser = true;
        } else {
            side = rawSide[rank];
            if (side == 0) {
                side = (rank % 2 == 0) ? -1 : 1;
            }
        }
    }
    if (side == 0) {
        side = 1;
    }
    s.flankSide = side;

    float dist = holdDist;
    if (total >= 3 && rank >= 2) {
        dist *= 1.35f;
    }
    const float marginX = sf::ACTOR_HALF_W + 8.0f;
    const float maxX =
        std::max(marginX, static_cast<float>(world.map.width * sf::TILE_SIZE) - marginX);
    const float sideX = sf::Clamp(target.pos.x + static_cast<float>(side) * dist, marginX, maxX);
    const sf::Vec2 fallbackDesired{sideX, target.pos.y};

    sf::Vec2 desiredPoints[2];
    int desiredCount = 0;
    if (total >= 3 && rank >= 2 && !isCrosser) {
        // 寻找玩家上方的高台格点（平台夹击位）。
        int upper = -1;
        float upperScore = 1e30f;
        for (int i = 0; i < graph.count; ++i) {
            const float dx = graph.cx[i] - target.pos.x;
            const float dy = graph.cy[i] - target.pos.y;
            if (dy < 48.0f || dy > 165.0f || std::fabs(dx) > 150.0f) {
                continue;
            }
            const float score = dx * dx + (dy - 96.0f) * (dy - 96.0f);
            if (score < upperScore) {
                upperScore = score;
                upper = i;
            }
        }
        if (upper >= 0) {
            desiredPoints[desiredCount++] = {graph.cx[upper], graph.cy[upper]};
            s.flankSide = (graph.cx[upper] < target.pos.x) ? -1 : 1;
            desiredPoints[desiredCount++] = fallbackDesired;
        } else {
            desiredPoints[desiredCount++] = fallbackDesired;
        }
    } else {
        desiredPoints[desiredCount++] = fallbackDesired;
    }

    for (int d = 0; d < desiredCount; ++d) {
        PathResult result{};
        if (!PlanPathToDesired(world, graph, startNode, selfIndex, desiredPoints[d], result)) {
            continue;
        }
        s.pathCount = std::min(result.count, kPathMaxSteps);
        for (int i = 0; i < s.pathCount; ++i) {
            s.path[i].tx = result.tx[i];
            s.path[i].ty = result.ty[i];
            s.path[i].edge = result.edge[i];
            s.path[i].pad = 0;
        }
        if (s.pathCount > 0) {
            s.goalTx = result.tx[s.pathCount - 1];
            s.goalTy = result.ty[s.pathCount - 1];
            // 直接从下一个路点开始走（path[0] 是起跳/起始格点，只用于跳跃对齐）。
            s.pathIndex = 1;
            AdvancePathIndex(s, self);
        }
        return;
    }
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

// --- 队友保护（不误伤同阵营 Bot） -------------------------------------------

bool IsSameTeamAlive(const sf::World& world, int selfIndex, int otherIndex) {
    if (otherIndex == selfIndex || otherIndex < 0 || otherIndex >= sf::MAX_ACTORS) {
        return false;
    }
    const sf::Actor& other = world.actors[otherIndex];
    return other.active != 0 && other.dead == 0 &&
           world.match.actorTeam[otherIndex] == world.match.actorTeam[selfIndex];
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

// 当前瞄准/移动方向是否会让手持武器扫到队友。
// 用“手臂 + 武器”的实际长度线段与队友竖直身体胶囊做距离检测；
// 比简单的短射线更接近真实命中范围，同时不会把另一侧夹击队友误判为阻挡。
bool WeaponAimThreatensTeammate(const sf::World& world, int selfIndex, sf::Vec2 aimDir) {
    const sf::Actor& self = world.actors[selfIndex];
    if (self.weaponThrown != 0) {
        return false;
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
    const float startAlong = armReach * 0.35f;
    const float endAlong = armReach + weaponLen;
    // 手臂从肩部（约角色中心上方 18 单位）伸出，竖直瞄准时向上够得更远。
    const sf::Vec2 origin{self.pos.x, self.pos.y + 18.0f};
    const sf::Vec2 a{origin.x + aimDir.x * startAlong, origin.y + aimDir.y * startAlong};
    const sf::Vec2 b{origin.x + aimDir.x * endAlong, origin.y + aimDir.y * endAlong};
    const float bodyRadius = 10.5f;
    const float clearance = collisionRadius + bodyRadius + 8.0f;
    const float clearanceSq = clearance * clearance;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const sf::Vec2 bodyA{other.pos.x, other.pos.y - 27.0f};
        const sf::Vec2 bodyB{other.pos.x, other.pos.y + 25.0f};
        if (SegmentSegmentDistanceSq(a, b, bodyA, bodyB) <= clearanceSq) {
            return true;
        }
    }
    return false;
}

bool PointInAimCone(sf::Vec2 selfPos, sf::Vec2 point, sf::Vec2 aimDir, float maxDist,
                    float width, float spread, float minAlong) {
    const sf::Vec2 rel{point.x - selfPos.x, point.y - selfPos.y};
    const float along = rel.x * aimDir.x + rel.y * aimDir.y;
    if (along < minAlong || along > maxDist + 14.0f) {
        return false;
    }
    const float perp = std::fabs(rel.x * aimDir.y - rel.y * aimDir.x);
    return perp <= width + spread * std::max(0.0f, along) + 14.0f;
}

bool AnyTeammateInAimCone(const sf::World& world, int selfIndex, sf::Vec2 aimDir, float maxDist,
                          float width, float spread) {
    const sf::Actor& self = world.actors[selfIndex];
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        for (int k = -1; k <= 1; ++k) {
            const sf::Vec2 sample{other.pos.x, other.pos.y + static_cast<float>(k) * 17.0f};
            if (PointInAimCone(self.pos, sample, aimDir, maxDist, width, spread, 0.0f)) {
                return true;
            }
        }
    }
    return false;
}

bool AnyTeammateInForwardHalfPlane(const sf::World& world, int selfIndex, sf::Vec2 aimDir,
                                   float maxDist) {
    const sf::Actor& self = world.actors[selfIndex];
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const float dx = other.pos.x - self.pos.x;
        const float dy = other.pos.y - self.pos.y;
        const float along = dx * aimDir.x + dy * aimDir.y;
        if (along < -24.0f || along > maxDist) {
            continue;
        }
        return true;
    }
    return false;
}

sf::Vec2 CurrentArmAimDir(const sf::Actor& self) {
    const int hand = (self.weaponHand != 0) ? 1 : 0;
    const float angle = self.pose.armForeAngle[hand] - self.pose.bodyAngle;
    return {std::cos(angle), std::sin(angle)};
}

bool AnyTeammateInRadius(const sf::World& world, int selfIndex, sf::Vec2 center, float radius) {
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const float minX = other.pos.x - sf::ACTOR_HALF_W;
        const float maxX = other.pos.x + sf::ACTOR_HALF_W;
        const float minY = other.pos.y - sf::ACTOR_HALF_H;
        const float maxY = other.pos.y + sf::ACTOR_HALF_H;
        if (center.x + radius > minX && center.x - radius < maxX &&
            center.y + radius > minY && center.y - radius < maxY) {
            return true;
        }
    }
    return false;
}

sf::Vec2 RotateAimDir(sf::Vec2 dir, float angle) {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    return {dir.x * c - dir.y * s, dir.x * s + dir.y * c};
}

// 技能施放是否会波及/贯穿到队友。直射弹丸只需检查到目标附近（玩家会挡住子弹），
// 穿透/范围/反射类技能按更远的射程检查；地面范围技能额外检查目标周围半径。
bool SkillSafeForTeammates(const sf::World& world, int selfIndex, const sf::Actor& target,
                           sf::Vec2 aimDir, bool ultimate) {
    const sf::Actor& self = world.actors[selfIndex];
    const float targetDist = std::sqrt(
        (target.pos.x - self.pos.x) * (target.pos.x - self.pos.x) +
        (target.pos.y - self.pos.y) * (target.pos.y - self.pos.y));
    auto cone = [&](float maxDist, float width, float spread) {
        return AnyTeammateInAimCone(world, selfIndex, aimDir, maxDist, width, spread);
    };
    auto radius = [&](sf::Vec2 center, float r) {
        return AnyTeammateInRadius(world, selfIndex, center, r);
    };
    auto forward = [&](float maxDist) {
        return AnyTeammateInForwardHalfPlane(world, selfIndex, aimDir, maxDist);
    };

    switch (self.weaponKind) {
    case sf::WeaponKind::Katana:
        if (!ultimate) {
            return !cone(165.0f, 26.0f, 0.14f) && !radius(self.pos, 150.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f); // 三道新月波贯穿前方
    case sf::WeaponKind::Lightsaber:
        if (!ultimate) {
            return !forward(760.0f) && !radius(self.pos, 110.0f); // 光球/飞剑可能穿透
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::RuyiStaff:
        if (!ultimate) {
            // 伸长棒/光球：伸长到 3 倍长度并可能回摆，近处队友都需避开。
            return !cone(290.0f, 32.0f, 0.10f) && !radius(self.pos, 225.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::MagicWand:
        if (!ultimate) {
            // 40% 星光场以自身为圆心 256 半径，60% 前方 340 闪电。
            return !radius(self.pos, 260.0f) && !forward(370.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::IceCone:
        if (!ultimate) {
            return !forward(900.0f) && !radius(self.pos, 100.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::Trident:
        if (!ultimate) {
            return !forward(900.0f) && !radius(self.pos, 100.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::Bow:
        if (!ultimate) {
            return !forward(760.0f) && !radius(self.pos, 210.0f);
        }
        return !forward(800.0f) && !radius(self.pos, 210.0f);
    case sf::WeaponKind::Pistol:
        if (!ultimate) {
            return !cone(std::max(320.0f, targetDist + 60.0f), 16.0f, 0.03f) &&
                   !radius(self.pos, 90.0f);
        }
        return !cone(targetDist + 120.0f, 45.0f, 0.25f) &&
               !radius(target.pos, 72.0f) && !radius(self.pos, 100.0f);
    case sf::WeaponKind::AK47:
        if (!ultimate) {
            return !cone(std::max(340.0f, targetDist + 100.0f), 18.0f, 0.05f) &&
                   !radius(self.pos, 100.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 110.0f);
    case sf::WeaponKind::Laser:
        if (!ultimate) {
            return !forward(900.0f) && !radius(self.pos, 100.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 100.0f); // 粗激光贯穿
    case sf::WeaponKind::Hammer:
        if (!ultimate) {
            return !cone(540.0f, 30.0f, 0.08f) && !radius(self.pos, 225.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::MeteorHammer:
        if (!ultimate) {
            return !cone(560.0f, 30.0f, 0.08f) && !radius(self.pos, 225.0f);
        }
        return !forward(700.0f) && !radius(self.pos, 200.0f);
    case sf::WeaponKind::PoisonJar:
        if (!ultimate) {
            return !cone(std::max(380.0f, targetDist + 80.0f), 36.0f, 0.12f) &&
                   !radius(target.pos, 120.0f) && !radius(self.pos, 100.0f);
        }
        return !cone(targetDist + 140.0f, 56.0f, 0.18f) &&
               !radius(target.pos, 185.0f) && !radius(self.pos, 110.0f);
    case sf::WeaponKind::Bomb:
        if (!ultimate) {
            // 炸弹抛物/火花直线爆炸范围约 48，队友需避开前向投掷锥与爆炸半径。
            return !cone(std::max(360.0f, targetDist + 80.0f), 38.0f, 0.10f) &&
                   !radius(target.pos, 95.0f) && !radius(self.pos, 100.0f);
        }
        return !cone(targetDist + 120.0f, 48.0f, 0.18f) &&
               !radius(target.pos, 100.0f) && !radius(self.pos, 110.0f);
    case sf::WeaponKind::Shield:
        if (!ultimate) {
            return !cone(580.0f, 34.0f, 0.06f) && !radius(self.pos, 200.0f);
        }
        return !radius(self.pos, 255.0f); // 光圈最大半径 240
    case sf::WeaponKind::ThrowingKnife:
        if (!ultimate) {
            return !cone(std::max(380.0f, targetDist + 80.0f), 26.0f, 0.05f) &&
                   !radius(self.pos, 225.0f);
        }
        return !forward(560.0f) && !radius(self.pos, 225.0f);
    case sf::WeaponKind::PlayingCard:
        if (!ultimate) {
            // 普通牌 420 射程；魔法牌无限射程，按瞄准锥预留更长的安全距离。
            return !cone(std::max(420.0f, targetDist + 80.0f), 26.0f, 0.06f) &&
                   !radius(self.pos, 225.0f);
        }
        return !forward(620.0f) && !radius(self.pos, 225.0f);
    case sf::WeaponKind::Brush:
        if (!ultimate) {
            // 墨水球 380 射程；涂鸦轮廓生成在前方约 48~172 范围，附近队友需避开。
            return !cone(std::max(420.0f, targetDist + 80.0f), 34.0f, 0.06f) &&
                   !radius(self.pos, 205.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 90.0f);
    case sf::WeaponKind::Magnet:
        if (!ultimate) {
            // 60% 两颗光球含追踪弹，40% 磁感线流无限射程贯穿；队友需离开前向与身边。
            return !forward(900.0f) && !radius(self.pos, 180.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 200.0f);
    case sf::WeaponKind::Boomerang:
        if (!ultimate) {
            return !cone(560.0f, 30.0f, 0.08f) && !radius(self.pos, 225.0f);
        }
        return !forward(560.0f) && !radius(self.pos, 225.0f);
    case sf::WeaponKind::Shuriken:
        if (!ultimate) {
            // 50% 扔出返回 480 射程；50% 定身旋转半径约 200 附近；队友需避开前向与身边。
            return !cone(std::max(420.0f, targetDist + 80.0f), 32.0f, 0.06f) &&
                   !radius(self.pos, 225.0f);
        }
        return !forward(900.0f) && !radius(self.pos, 225.0f);
    default:
        return true;
    }
}

// 当前武器二级摆实际朝向是否已贴近/指向队友（手臂/武器物理摆动滞后时，
// 即使按钮指向目标，旧姿态也可能扫到旁边的队友）。
bool CurrentWeaponPoseThreatensTeammate(const sf::World& world, int selfIndex) {
    const sf::Actor& self = world.actors[selfIndex];
    if (self.weaponThrown != 0) {
        return false;
    }
    const sf::WeaponTuning wt = sf::EffectiveWeaponTuning(self);
    const float collisionRadius = std::max(0.0f, wt.collisionRadius);
    const float weaponLen = std::max(4.0f, wt.length);
    const sf::Vec2 dir{std::cos(self.weaponPose.angle), std::sin(self.weaponPose.angle)};
    const sf::Vec2 a = self.weaponPose.grip;
    const sf::Vec2 b{a.x + dir.x * weaponLen, a.y + dir.y * weaponLen};
    const float bodyRadius = 10.5f;
    const float clearance = collisionRadius + bodyRadius + 8.0f;
    const float clearanceSq = clearance * clearance;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        const sf::Vec2 bodyA{other.pos.x, other.pos.y - 27.0f};
        const sf::Vec2 bodyB{other.pos.x, other.pos.y + 25.0f};
        if (SegmentSegmentDistanceSq(a, b, bodyA, bodyB) <= clearanceSq) {
            return true;
        }
    }
    return false;
}

// 起跳蓄力/空中会按 W（竖直瞄准）或 W+方向（斜上瞄准），同样要避免把武器
// 举进上方/斜上方队友身体里。
bool JumpAimThreatensTeammate(const sf::World& world, int selfIndex, int dirX) {
    if (CurrentWeaponPoseThreatensTeammate(world, selfIndex)) {
        return true;
    }
    const sf::Vec2 up{0.0f, 1.0f};
    if (WeaponAimThreatensTeammate(world, selfIndex, up)) {
        return true;
    }
    if (dirX != 0) {
        constexpr float kInvSqrt2 = 0.70710678f;
        const sf::Vec2 diag{static_cast<float>(dirX) * kInvSqrt2, kInvSqrt2};
        if (WeaponAimThreatensTeammate(world, selfIndex, diag)) {
            return true;
        }
    }
    return false;
}

// 把会导致武器扫到队友的瞄准/移动方向换成最接近的安全方向（优先不误伤）。
uint8_t MakeButtonsTeamSafe(const sf::World& world, int selfIndex, uint8_t buttons) {
    constexpr uint8_t kDirMask = static_cast<uint8_t>(
        sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
    const sf::Actor& self = world.actors[selfIndex];
    if (self.active == 0 || self.dead != 0) {
        return buttons;
    }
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
        // 落地时 W/S 主要影响瞄准/蓄力，不产生可靠的水平位移；地面分离只按左右算。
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
            return false; // 原地不动/只转向不主动靠近队友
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
                return true; // 候选移动方向会贴近/穿过近处队友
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
            // 朝远离队友的方向得正分；垂直侧移 0 分；靠近队友为负分。
            score -= (ddx * moveDir.x + ddy * moveDir.y) / dist;
        }
        return score;
    };
    const bool currentPoseThreat = CurrentWeaponPoseThreatensTeammate(world, selfIndex);
    const bool anyAllyClose = closeAllyCount > 0 || currentPoseThreat;
    if (!anyAllyClose && !WeaponAimThreatensTeammate(world, selfIndex, desiredAim) &&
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
        if (WeaponAimThreatensTeammate(world, selfIndex, aim)) {
            continue;
        }
        const float sep = separationScore(candidate);
        const float diff =
            std::fabs(WrapPi(std::atan2(aim.y, aim.x) - desiredAngle));
        bool better = false;
        if (!found) {
            better = true;
        } else if (anyAllyClose) {
            // 队友在武器扫掠半径内时，优先拉开距离，其次才考虑原方向。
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
    return static_cast<uint8_t>((buttons & ~kDirMask) | best);
}

bool SmallSkillConditionMet(const sf::World& world, int selfIndex, const sf::Actor& self,
                            const sf::Actor& target, uint8_t buttons) {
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
    if (!SkillSafeForTeammates(world, selfIndex, target, aim, false)) {
        return false;
    }
    const sf::Vec2 poseAim = CurrentArmAimDir(self);
    if (!SkillSafeForTeammates(world, selfIndex, target, poseAim, false)) {
        return false;
    }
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
    case sf::WeaponKind::Trident:
        return cone(42.0f, 560.0f, 40.0f, 0.0f);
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
    case sf::WeaponKind::PlayingCard:
        return cone(42.0f, 420.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Brush:
        return cone(42.0f, 420.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Magnet:
        return cone(42.0f, 900.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Boomerang:
        return cone(42.0f, 400.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Shuriken:
        return cone(42.0f, 480.0f, 36.0f, 0.0f);
    case sf::WeaponKind::Shield:
        return cone(36.0f, 360.0f, 38.0f, 0.0f);
    case sf::WeaponKind::Hammer:
        return cone(38.0f, 330.0f, 36.0f, 0.0f);
    case sf::WeaponKind::MeteorHammer:
        return cone(42.0f, 380.0f, 37.0f, 0.0f);
    case sf::WeaponKind::PoisonJar:
        return cone(42.0f, 290.0f, 34.0f, 0.0f);
    case sf::WeaponKind::Bomb:
        return cone(38.0f, 360.0f, 34.0f, 0.04f);
    default:
        return false;
    }
}

bool UltimateSkillConditionMet(const sf::World& world, int selfIndex, const sf::Actor& self,
                               const sf::Actor& target, uint8_t buttons) {
    if (self.weaponThrown != 0) {
        return false;
    }
    const sf::Vec2 aim = ButtonsAimDir(buttons, self.facing);
    if (!SkillSafeForTeammates(world, selfIndex, target, aim, true)) {
        return false;
    }
    const sf::Vec2 poseAim = CurrentArmAimDir(self);
    if (!SkillSafeForTeammates(world, selfIndex, target, poseAim, true)) {
        return false;
    }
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
    case sf::WeaponKind::Brush:
    case sf::WeaponKind::Trident:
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
    case sf::WeaponKind::PlayingCard:
    case sf::WeaponKind::Shuriken:
    case sf::WeaponKind::MeteorHammer:
        return cone(50.0f, 420.0f, 37.0f, 0.25f);
    case sf::WeaponKind::Magnet:
        return cone(42.0f, 520.0f, 44.0f, 0.25f); // 五颗追踪光球扇形展开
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
    case sf::WeaponKind::Bomb:
        return cone(48.0f, 320.0f, 42.0f, 0.20f);
    default:
        return false;
    }
}

// --- 目标与决策 -------------------------------------------------------------

// Bot 优先攻击玩家（Actor 0）；玩家阵亡后再找最近的异阵营存活角色，
// 没有异阵营目标就停止攻击（不会把同阵营 Bot 当成目标互相残杀）。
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
    const sf::Vec2 selfPos = world.actors[selfIndex].pos;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == selfIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 ||
            world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        const float dx = other.pos.x - selfPos.x;
        const float dy = other.pos.y - selfPos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < enemyDistSq) {
            enemyDistSq = d2;
            enemyIndex = j;
        }
    }
    return enemyIndex;
}

// 后退一步是否有空间（用于保持夹击距离；靠墙时不硬退，继续原地攻击）。
bool HasBackpedalRoom(const sf::World& world, const sf::Actor& self, int dirX) {
    if (dirX == 0) {
        return false;
    }
    const float nextX = self.pos.x + static_cast<float>(dirX) * 16.0f;
    const float minX = nextX - sf::ACTOR_HALF_W + 2.0f;
    const float maxX = nextX + sf::ACTOR_HALF_W - 2.0f;
    const float maxWorldX = static_cast<float>(world.map.width * sf::TILE_SIZE);
    if (minX < 0.0f || maxX > maxWorldX) {
        return false;
    }
    const float minY = self.pos.y - sf::ACTOR_HALF_H + 2.0f;
    const float maxY = self.pos.y + sf::ACTOR_HALF_H - 2.0f;
    if (RectOverlapsSolidTiles(world, minX, minY, maxX, maxY)) {
        return false;
    }
    if (ActorBoxHitsSpikeAt(world, nextX, self.pos.y, 1.0f)) {
        return false;
    }
    return true;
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

    // 每次决策重算夹击队形与平台寻路路径；路径每 tick 推进，执行层自动沿路点走。
    // 寻路跳跃进行中保持原路径，避免空中重算打断落点。
    if (s.jumpPlanKind == 0) {
        PlanFormationPath(world, s, s.actorIndex, targetIndex);
        if (s.pathCount > 0 && s.pathIndex >= s.pathCount) {
            const float cdx = target.pos.x - self.pos.x;
            const float cdy = target.pos.y - self.pos.y;
            const float cdist = std::sqrt(cdx * cdx + cdy * cdy);
            const float hold = (s.holdDistance > 1.0f) ? s.holdDistance
                                                      : std::max(38.0f, PreferredRange(self));
            if (cdist <= hold + 60.0f && std::fabs(cdy) <= 95.0f) {
                s.combatMode = true;
                s.combatTarget = targetIndex;
                s.pathCount = 0;
                s.pathIndex = 0;
            }
        }
    }

    // 正在后撤：朝远离方向移动，期间不瞄准也不丢技能。
    if (tick < s.retreatUntilTick) {
        if (s.retreatDirX > 0) {
            decision.buttons |= sf::BTN_RIGHT;
        } else if (s.retreatDirX < 0) {
            decision.buttons |= sf::BTN_LEFT;
        }
        decision.buttons = MakeButtonsTeamSafe(world, s.actorIndex, decision.buttons);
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
            decision.buttons = MakeButtonsTeamSafe(world, s.actorIndex, decision.buttons);
            return decision;
        }
    }

    // 还没走到分配的夹击侧翼/上方平台：沿寻路路点移动，不提前原地丢技能。
    // 移动方向同时就是武器瞄准方向；队友保护会避免瞄准线扫到己方 Bot。
    if (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        if (step.edge == kPathEdgeJump) {
            // 跳跃路点：先在起跳格点中心站定，由执行层确认头顶净空后再蓄力。
            const int prevIndex = s.pathIndex - 1;
            if (prevIndex >= 0) {
                const float prevX = NavNodeX(s.path[prevIndex].tx);
                if (self.pos.x < prevX - 5.0f) {
                    decision.buttons |= sf::BTN_RIGHT;
                } else if (self.pos.x > prevX + 5.0f) {
                    decision.buttons |= sf::BTN_LEFT;
                }
            }
        } else {
            const float waypointX = NavNodeX(step.tx);
            const float moveDx = waypointX - self.pos.x;
            if (moveDx > 4.0f) {
                decision.buttons |= sf::BTN_RIGHT;
            } else if (moveDx < -4.0f) {
                decision.buttons |= sf::BTN_LEFT;
            }
        }
        decision.buttons = MakeButtonsTeamSafe(world, s.actorIndex, decision.buttons);
        return decision;
    }

    // 保持夹击间距：太贴近目标时（且后方有空间）先退开，避免所有 Bot 挤进
    // 目标身体导致彼此武器重叠；靠墙/退回地刺时则留在原地继续攻击。
    const float holdDist =
        (s.holdDistance > 1.0f) ? s.holdDistance : std::max(38.0f, PreferredRange(self));
    if (!IsRangedKind(self.weaponKind) && dist < holdDist - 10.0f) {
        const int away = (dx >= 0.0f) ? -1 : 1;
        if (HasBackpedalRoom(world, self, away)) {
            decision.buttons |= (away > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            decision.buttons = MakeButtonsTeamSafe(world, s.actorIndex, decision.buttons);
            return decision;
        }
    }

    // 已到夹击位（或寻路不可达时的兜底）：八向瞄准目标并择机放技能。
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

    // 如果瞄准/靠近方向会让武器扫到夹在中间的队友，先换成安全方向（停止或绕开）。
    decision.buttons = MakeButtonsTeamSafe(world, s.actorIndex, decision.buttons);

    if (useSkills != 0) {
        decision.wantSmall =
            SmallSkillConditionMet(world, s.actorIndex, self, target, decision.buttons);
        decision.wantUlt =
            UltimateSkillConditionMet(world, s.actorIndex, self, target, decision.buttons);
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
        s.pathCount = 0;
        s.pathIndex = 0;
        s.goalTx = -1;
        s.goalTy = -1;
        s.combatMode = false;
        s.combatTarget = -1;
        ClearJumpPlan(s);
        return 0;
    }
    if (FindTarget(world, s.actorIndex) < 0) {
        // 没有可攻击目标（例如玩家阵亡且没有其他阵营）：彻底停手并取消跳跃/路径，
        // 避免残留动作误伤同阵营 Bot。
        s.queueCount = 0;
        s.queueHead = 0;
        s.activeBase = 0;
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
        s.stuckTicks = 0;
        s.retreatUntilTick = -1;
        s.pathCount = 0;
        s.pathIndex = 0;
        s.goalTx = -1;
        s.goalTy = -1;
        s.combatMode = false;
        s.combatTarget = -1;
        ClearJumpPlan(s);
        return MakeButtonsTeamSafe(world, s.actorIndex, 0);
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
                    SmallSkillConditionMet(world, s.actorIndex, self, target, s.activeBase)) {
                    bits |= sf::BTN_DASH;
                }
                if (pending.wantUlt && self.ultimateCooldown <= 2 &&
                    UltimateSkillConditionMet(world, s.actorIndex, self, target, s.activeBase)) {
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

    // 推进已规划路径的路点（到达后自动切到下一个路点/进入交战）。
    AdvancePathIndex(s, self);
    if (s.pathCount > 0 && s.pathIndex >= s.pathCount) {
        const int arrivedTarget = FindTarget(world, s.actorIndex);
        if (arrivedTarget >= 0) {
            const sf::Actor& target = world.actors[arrivedTarget];
            const float cdx = target.pos.x - self.pos.x;
            const float cdy = target.pos.y - self.pos.y;
            const float cdist = std::sqrt(cdx * cdx + cdy * cdy);
            const float hold = (s.holdDistance > 1.0f) ? s.holdDistance
                                                      : std::max(38.0f, PreferredRange(self));
            if (cdist <= hold + 60.0f && std::fabs(cdy) <= 95.0f) {
                s.combatMode = true;
                s.combatTarget = arrivedTarget;
                s.pathCount = 0;
                s.pathIndex = 0;
            }
        }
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
        if (s.jumpPlanKind == 3 && s.jumpPlanAirborne != 0) {
            // 寻路跳跃：若目标平台更高，先竖直上升到脚底高于平台顶再横移，
            // 避免还在地台下方时侧向撞进平台底面；同层跨越则可立即横移。
            const float targetFeet = s.pathJumpTargetY - sf::ACTOR_HALF_H;
            const float selfFeet = self.pos.y - sf::ACTOR_HALF_H;
            int dir = 0;
            if (selfFeet >= targetFeet + 4.0f) {
                const float dx = s.pathJumpTargetX - self.pos.x;
                if (dx > 3.0f) {
                    dir = 1;
                } else if (dx < -3.0f) {
                    dir = -1;
                }
                if (std::fabs(dx) < 18.0f) {
                    if (self.vel.x > 25.0f) {
                        dir = -1;
                    } else if (self.vel.x < -25.0f) {
                        dir = 1;
                    }
                }
            }
            s.jumpPlanDir = static_cast<int8_t>(dir);
        }
        if (s.jumpPlanKind != 0 && tick > s.jumpPlanUntilTick) {
            ClearJumpPlan(s);
        }
    }

    // 若下一个路点需要起跳且 Bot 已站到起跳格点中心、当前实际位置头顶净空，
    // 立即开始蓄力跳跃计划（防止在平台边缘/顶板下方误跳撞头）。
    if (s.jumpPlanKind == 0 && self.onGround != 0 && s.pathCount > 0 &&
        s.pathIndex < s.pathCount && s.path[s.pathIndex].edge == kPathEdgeJump) {
        const int prevIndex = s.pathIndex - 1;
        if (prevIndex >= 0) {
            const BotPathStep& prev = s.path[prevIndex];
            const float prevX = NavNodeX(prev.tx);
            const float prevY = NavNodeY(prev.ty);
            const BotPathStep& step = s.path[s.pathIndex];
            const sf::Vec2 targetPos{NavNodeX(step.tx), NavNodeY(step.ty)};
            const JumpArc arc = EstimateJumpArc(world);
            if (std::fabs(self.pos.x - prevX) <= kJumpPathStartTolerance &&
                std::fabs(self.pos.y - prevY) <= 14.0f &&
                JumpCorridorClear(world, self.pos, targetPos, arc.apex)) {
                const float dx = targetPos.x - self.pos.x;
                int dirX = (dx >= 0.0f) ? 1 : -1;
                if (std::fabs(dx) < 1.0f) {
                    dirX = (self.facing >= 0) ? 1 : -1;
                }
                if (!JumpAimThreatensTeammate(world, s.actorIndex, dirX)) {
                    StartJumpPlan(s, tick, dirX, 3);
                    s.pathJumpTargetX = targetPos.x;
                    s.pathJumpTargetY = targetPos.y;
                }
            }
        }
    }

    // 若路径前方被角色（玩家或排在前面的己方 Bot）挡住，且最终路点在其身后、
    // 跳跃通道净空，则跳过去换位/换到另一侧夹击（避免全员在同侧排队）。
    if (s.jumpPlanKind == 0 && self.onGround != 0 && s.pathCount > 0 &&
        s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        if (step.edge != kPathEdgeJump && step.edge != kPathEdgeDrop) {
            const float wpX = NavNodeX(step.tx);
            const float dx = wpX - self.pos.x;
            if (std::fabs(dx) > 4.0f) {
                const int dirX = (dx > 0.0f) ? 1 : -1;
                const float goalX = NavNodeX(s.goalTx);
                const int ti = FindTarget(world, s.actorIndex);
                int blockerIndex = -1;
                float blockerAlong = 1e30f;
                if (ti >= 0 && world.match.actorTeam[ti] != world.match.actorTeam[s.actorIndex]) {
                    const sf::Actor& other = world.actors[ti];
                    const float along = (other.pos.x - self.pos.x) * static_cast<float>(dirX);
                    if (other.active != 0 && other.dead == 0 && along > 4.0f && along < 64.0f &&
                        std::fabs(other.pos.y - self.pos.y) < 38.0f &&
                        (goalX - other.pos.x) * static_cast<float>(dirX) > 4.0f) {
                        blockerIndex = ti;
                        blockerAlong = along;
                    }
                }
                if (blockerIndex >= 0) {
                    const JumpArc arc = EstimateJumpArc(world);
                    const float jumpDx =
                        static_cast<float>(dirX) *
                        sf::Clamp(blockerAlong + 34.0f, 58.0f, 94.0f);
                    const sf::Vec2 landing{self.pos.x + jumpDx, self.pos.y};
                    bool teammateNearLane = false;
                    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                        if (!IsSameTeamAlive(world, s.actorIndex, j)) {
                            continue;
                        }
                        const sf::Actor& other = world.actors[j];
                        const float dsx = other.pos.x - self.pos.x;
                        const float dsy = other.pos.y - self.pos.y;
                        const float dlx = other.pos.x - landing.x;
                        const float dly = other.pos.y - landing.y;
                        if (dsx * dsx + dsy * dsy < 125.0f * 125.0f ||
                            dlx * dlx + dly * dly < 125.0f * 125.0f) {
                            teammateNearLane = true;
                            break;
                        }
                    }
                    if (!teammateNearLane &&
                        JumpCorridorClear(world, self.pos, landing, arc.apex) &&
                        !JumpAimThreatensTeammate(world, s.actorIndex, dirX)) {
                        StartJumpPlan(s, tick, dirX, 3);
                        s.pathJumpTargetX = landing.x;
                        s.pathJumpTargetY = landing.y;
                        s.pathIndex = s.pathCount; // 落地后从新位置重新规划/直接夹击
                    }
                }
            }
        }
    }

    uint8_t out = static_cast<uint8_t>(s.activeBase & ~(sf::BTN_DASH | sf::BTN_ULT));
    bool suppressSkill = false;

    if (s.jumpPlanKind != 0) {
        const int dir = static_cast<int>(s.jumpPlanDir);
        const uint8_t dirBit = (dir > 0) ? sf::BTN_RIGHT : ((dir < 0) ? sf::BTN_LEFT : 0);
        if (s.jumpPlanAirborne != 0) {
            // 空中只上升阶段按 W 降低重力；若贴墙开始重新蓄力（jumpCharge>0）
            // 则松开 W 取消，避免 Bot 贴着平台侧面无限蹬墙上升。
            const uint8_t holdW = (self.vel.y > 0.0f && self.jumpCharge == 0) ? sf::BTN_UP : 0;
            out = static_cast<uint8_t>(holdW | dirBit);
            // 空中若另一名队友移动到武器指向/挥动范围内，立即换安全方向/收 W。
            const uint8_t safeOut = MakeButtonsTeamSafe(world, s.actorIndex, out);
            if (safeOut != out) {
                out = safeOut;
            }
        } else {
            // 蓄力阶段武器竖直向上；若队友靠近上方则取消蓄力避免举武器误伤。
            const sf::Vec2 upAim{0.0f, 1.0f};
            if (WeaponAimThreatensTeammate(world, s.actorIndex, upAim) ||
                CurrentWeaponPoseThreatensTeammate(world, s.actorIndex)) {
                ClearJumpPlan(s);
                out = MakeButtonsTeamSafe(world, s.actorIndex, out);
            } else {
                // 蓄力阶段原地按 W；撞墙跳可以继续顶住方向，跳地刺时不能向前走入地刺。
                out = static_cast<uint8_t>(sf::BTN_UP | ((s.jumpPlanKind == 2) ? dirBit : 0));
            }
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
                if (CanJumpOverSpike(world, self, moveDir, reach) &&
                    !JumpAimThreatensTeammate(world, s.actorIndex, moveDir)) {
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
                    if (corridorClear &&
                        !JumpAimThreatensTeammate(world, s.actorIndex, moveDir)) {
                        StartJumpPlan(s, tick, moveDir, 2);
                        out = static_cast<uint8_t>(sf::BTN_UP |
                                                   ((moveDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT));
                        suppressSkill = true;
                    }
                    s.stuckTicks = 0;
                }
            }
        }
        if (s.jumpPlanKind == 0) {
            const uint8_t safeOut = MakeButtonsTeamSafe(world, s.actorIndex, out);
            if (safeOut != out) {
                out = safeOut;
                suppressSkill = true;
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
