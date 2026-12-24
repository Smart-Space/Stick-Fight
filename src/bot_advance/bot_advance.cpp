// D11 高级 Bot 模块 bot_advance：手写效用 AI（感知 → 决策 → 执行三层）。
//
// 设计目标：
// 1. 感知/世界模型：只读 sf::World，提取角色状态、技能冷却、实体弹道/毒区、
//    动态地形（移动平台、旋转板）的相位位置，以及按时间预测的可站立格点；
//    对玩家维护轻量观察模型（侵略性、闪避方向、上一轮技能命中率、冷却事件）。
// 2. 决策层：对候选意图（交战/绕侧夹击/拉扯走位/后撤/抓破绽/区域压制）计算连续
//    效用分，选最高分并带承诺时间与迟滞切换（避免每 tick 抽搐）；技能释放按
//    “命中率 × 收益 − 暴露风险 − 机会成本”估算，大招遵守确杀/确反/保命纪律。
// 3. 执行层：每 tick 把意图变成 1 字节按键；用时空调度 A*（格点 + 移动平台/
//    旋转板等待窗口）绕地形，处理地刺、跳跃蓄力、队友保护与技能边沿脉冲。
//
// 约束：只依赖模拟头文件中的 POD 类型与内联函数，不链接 raylib / 前端 / 模拟库；
// 不修改 World；随机只来自句柄内置 xorshift32，保证确定性、可复现。

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sim/bot_api.h"
#include "sim/types.h"

namespace {

// --- 基础常量 ---------------------------------------------------------------
constexpr int kActionQueueSize = 16;              // 延迟动作队列长度
constexpr float kAimAxisThreshold = 0.38268343f;  // sin(22.5°)，八向瞄准分界
constexpr float kSpikeLookahead = 26.0f;          // 水平方向提前发现地刺的距离
constexpr float kSpikePad = 1.0f;                 // 行走探针与地刺保持的额外间隙
constexpr float kSpikeLandingPad = 4.0f;          // 跳跃落点与地刺保持的额外间隙
constexpr int kJumpPlanTimeoutTicks = 280;        // 跳跃计划最长存活（含蓄力与滞空）
constexpr float kAimAxisStep = 6.28318530717958647692f / 8.0f; // 八向射线夹角

// 队形与寻路常量（世界单位 / tick，模拟坐标 Y 向上）。
constexpr int kNavMaxNodes = sf::MAP_MAX_W * sf::MAP_MAX_H + sf::MAX_MAP_ENTITIES;
constexpr int kNavMaxStaticNodes = sf::MAP_MAX_W * sf::MAP_MAX_H;
constexpr int kPathMaxSteps = 512;              // 单条寻路路径最大路点数量
constexpr float kPathWaypointTolerance = 12.0f; // 到达路点的水平/竖直容差
constexpr float kJumpPathStartTolerance = 9.0f; // 路径跳跃起跳点水平对齐容差
constexpr int kMaxPlatformWaitTicks = 420;      // 时空调度中在平台/静态点等待的最长 tick
constexpr int kPlatformScanStep = 4;            // 等待窗口扫描步长（tick）
constexpr uint8_t kPathEdgeNone = 0;            // 起点
constexpr uint8_t kPathEdgeWalk = 1;            // 同层行走
constexpr uint8_t kPathEdgeJump = 2;            // 起跳（跳上平台/跨沟/跨窄地刺）
constexpr uint8_t kPathEdgeDrop = 3;            // 走下平台边缘/落向低处

// 意图承诺与切换参数（设计文档：至少执行 0.3~0.6s，新意图需领先 15%~20%）。
constexpr float kIntentSwitchHysteresis = 1.18f; // 新意图分数必须超过当前意图 18%
constexpr float kIntentSwitchMargin = 0.04f;     // 额外绝对分数余量，避免低分抖动
constexpr float kRiskWeight = 1.15f;             // 技能期望收益里对暴露风险的权重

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

// --- 状态结构 -----------------------------------------------------------------
enum Intent : uint8_t {
    INTENT_HOLD = 0,    // 原地观察/等待时机
    INTENT_ENGAGE = 1,  // 贴近/维持交战距离并持续普通攻击
    INTENT_FLANK = 2,   // 绕侧/上方平台夹击站位
    INTENT_KITE = 3,    // 拉扯走位（远程保持距离/近战骗招）
    INTENT_RETREAT = 4, // 脱离危险/回撤
    INTENT_PUNISH = 5,  // 抓对手破绽/后摇确反
    INTENT_FINISH = 6,  // 残血收割/斩杀确认
    INTENT_ZONE = 7,    // 远程封锁/预判落点压制
    INTENT_COUNT = 8,
};

struct BotPathStep {
    int16_t tx = 0;
    int16_t ty = 0;
    int16_t dynEntity = -1;
    uint8_t kind = 0; // 0 = 静态格点，1 = 动态平台节点
    uint8_t edge = 0; // 从上一步到本步的移动类型 kPathEdge*
};

// 对一个敌方角色的轻量观察模型（自适应反制/读招用，全部确定性与 POD）。
struct EnemyModel {
    bool inited = false;
    int prevSmallCd = 0;
    int prevUltCd = 0;
    int smallCastTick = -100000;
    int ultCastTick = -100000;
    int landTick = -100000;
    uint8_t prevOnGround = 1;
    float aggression = 0.25f; // 0..1，近期朝我移动/压迫的强度（EMA）

    // 观察我方上一次技能后的目标位移：统计闪避习惯并作为下一次预判偏置。
    int castEvalTick = -1;
    int castTargetIndex = -1;
    sf::Vec2 castDir{};
    sf::Vec2 castOriginTargetPos{};
    int castTargetHp = 0;
    bool castIsUltimate = false;
    sf::Vec2 evadeVec{}; // 横向闪避习惯的累计方向（世界坐标，限幅）
    int evadeSamples = 0;

    // 命中率反馈：技能尝试/命中的滚动统计，用于调整偏好交战距离。
    int castCount = 0;
    int castHits = 0;
    float rangeBias = 1.0f;
};

struct PendingAction {
    int applyTick = -1;
    uint8_t buttons = 0;
    bool wantSmall = false;
    bool wantUlt = false;
    uint8_t intent = INTENT_HOLD;
};

struct BotState {
    int actorIndex = 0;
    uint32_t rng = 0x9E3779B9u;
    int defaultReactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    int nextDecisionTick = 0;

    PendingAction queue[kActionQueueSize];
    int queueHead = 0;
    int queueCount = 0;

    uint8_t activeBase = 0;
    uint8_t activeIntent = INTENT_HOLD;

    // 意图承诺（决策层防抽搐）：保证选定意图至少执行 0.3~0.6 秒。
    uint8_t commitIntent = INTENT_HOLD;
    int commitUntilTick = -1;

    // 技能边沿脉冲：延迟动作生效后的下一 tick 按一下 M / Space。
    int pendingSkillPressTick = -1;
    uint8_t pendingSkillPressBits = 0; // bit0 = 小技能(M)，bit1 = 大招(Space)

    // 跳跃计划：0 无 / 1 跳过地刺 / 2 撞墙起跳 / 3 寻路跳跃。
    int jumpPlanKind = 0;
    int jumpPlanStartTick = -1;
    int jumpPlanUntilTick = -1;
    int8_t jumpPlanDir = 0;
    uint8_t jumpPlanAirborne = 0;
    bool jumpTargetDynamic = false;
    int16_t jumpTargetEntity = -1;
    int16_t jumpPrevEntity = -1;
    float jumpTargetX = 0.0f;
    float jumpTargetY = 0.0f;

    // 卡墙检测。
    int stuckTicks = 0;

    // 寻路与站位状态（每个 Bot 独立维护，全部固定数组 POD）。
    int flankSide = 0; // -1 目标左侧 / +1 目标右侧
    int flankRank = 0;
    BotPathStep path[kPathMaxSteps];
    int pathCount = 0;
    int pathIndex = 0;
    int pathTarget = -1;
    int pathIntent = INTENT_HOLD;
    int pathPlannedTick = -1000;
    int pathReplanTick = -1000;
    int pathFinishTick = -1000;
    bool pathFinishNotified = false;
    int pathIndexTick = -1000;      // 最近一次推进路点索引/新路径的 tick（卡路监听）
    int pathGiveUpUntilTick = -1000; // 长时间无路点进展时暂缓寻路、改为正面交战
    float pathGoalX = 0.0f;
    float pathGoalY = 0.0f;
    float pathDesiredX = 0.0f;
    float pathDesiredY = 0.0f;

    // 后撤目标缓存（避免每次决策重新挑点导致来回摆）。
    bool retreatValid = false;
    int retreatRetryTick = -1;
    float retreatGoalX = 0.0f;
    float retreatGoalY = 0.0f;

    // 走位辅助。
    int strafeDir = 1;
    int strafeFlipTick = -1;
    int targetIndex = -1;
    float holdDistance = 0.0f;

    // 瞄准专注度（持续跟踪同一目标时缓慢提升，降低随机瞄准噪声）。
    float focusTicks = 0.0f;

    // 观察模型：按角色槽位保存敌方行为（玩家/其他阵营）。
    EnemyModel enemies[sf::MAX_ACTORS];
};

// --- 基础碰撞/地刺/跳跃辅助（只读 World，确定性） ---------------------------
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

bool ActorBodyBlockedAt(const sf::World& world, const sf::Actor& actor, float x, float y) {
    (void)actor;
    const float halfW = sf::ACTOR_HALF_W - 2.0f;
    const float halfH = sf::ACTOR_HALF_H - 2.0f;
    return RectOverlapsSolidTiles(world, x - halfW, y - halfH, x + halfW, y + halfH);
}

bool OnOneWaySupport(const sf::World& world, const sf::Actor& actor) {
    const float feet = actor.pos.y - sf::ACTOR_HALF_H;
    const int tx = static_cast<int>(std::floor(actor.pos.x / static_cast<float>(sf::TILE_SIZE)));
    const int ty = static_cast<int>(std::floor((feet - 1.0f) / static_cast<float>(sf::TILE_SIZE)));
    if (tx < 0 || tx >= world.map.width || ty < 0 || ty >= world.map.height) {
        return false;
    }
    return world.map.oneWay[ty][tx] != 0 && world.map.solid[ty][tx] == 0;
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

bool ActorBoxHitsSpringAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPRING) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(entity, sf::Vec2{cx, cy}, sf::Vec2{halfW, halfH})) {
            return true;
        }
    }
    return false;
}

bool ActorBoxHitsWormholeAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_WORMHOLE) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(entity, sf::Vec2{cx, cy}, sf::Vec2{halfW, halfH})) {
            return true;
        }
    }
    return false;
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

// 沿目标列向下找到最近可站立面的顶面高度（用于目标落点/预判封锁）。
float FindTopSupportBelow(const sf::World& world, float x, float fromY, float minY) {
    const int tx = std::max(
        0, std::min(world.map.width - 1,
                    static_cast<int>(std::floor(x / static_cast<float>(sf::TILE_SIZE)))));
    const int tyStart = std::min(
        world.map.height - 1,
        static_cast<int>(std::floor(fromY / static_cast<float>(sf::TILE_SIZE))));
    const int tyEnd =
        std::max(0, static_cast<int>(std::floor(minY / static_cast<float>(sf::TILE_SIZE))));
    for (int ty = tyStart; ty >= tyEnd; --ty) {
        if (world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0) {
            return static_cast<float>((ty + 1) * sf::TILE_SIZE);
        }
    }
    return -1e30f;
}

struct JumpArc {
    float reach = 0.0f;    // 按住 W + 方向键起跳后的保守水平位移
    float apex = 0.0f;     // 上升阶段最大高度
    float riseTicks = 0.0f;
    float fallTicks = 0.0f;
    float airTicks = 0.0f;
};

JumpArc EstimateJumpArc(const sf::World& world) {
    JumpArc arc{};
    const sf::Tuning& t = world.tune;
    const float gravity = std::max(50.0f, t.gravity);
    const float jumpVel = std::max(50.0f, t.jumpVel);
    const float holdMul = std::clamp(t.jumpHoldGravityMul, 0.1f, 1.0f);
    const float moveSpeed = std::max(10.0f, t.moveSpeed);
    const float airAccel = std::max(10.0f, t.airAccel);
    const float motion = sf::MotionScale(t);
    const float riseTime = jumpVel / (gravity * holdMul);
    arc.apex = 0.5f * jumpVel * riseTime;
    const float fallTime = std::sqrt(std::max(0.0f, 2.0f * arc.apex / gravity));
    const float airTime = riseTime + fallTime;
    const float accelTime = std::min(airTime, moveSpeed / airAccel);
    // 0.94 保留安全余量；实际起跳后会落到约 reach / 0.94 处。
    arc.reach = moveSpeed * std::max(0.0f, airTime - 0.5f * accelTime) * 0.94f;
    const float stepDt = std::max(1e-3f, sf::DT * motion);
    arc.riseTicks = riseTime / stepDt;
    arc.fallTicks = fallTime / stepDt;
    arc.airTicks = airTime / stepDt;
    return arc;
}

// 从高度差 dy 起跳（按住 W 可变跳高）的滞空 tick 估算。
float JumpAirTicksForHeight(const JumpArc& arc, float dy, const sf::Tuning& t) {
    const float gravity = std::max(50.0f, t.gravity);
    const float motion = sf::MotionScale(t);
    const float stepDt = std::max(1e-3f, sf::DT * motion);
    const float apex = std::max(0.0f, arc.apex);
    if (dy >= apex * 0.92f) {
        return 1e6f;
    }
    const float fallTime = std::sqrt(std::max(0.0f, 2.0f * (apex - dy) / gravity));
    const float riseTime = arc.riseTicks * stepDt;
    return (riseTime + fallTime) / stepDt;
}

bool WouldEnterWormholeAhead(const sf::World& world, const sf::Actor& actor, int dir,
                             float lookahead) {
    if (dir == 0) {
        return false;
    }
    for (float d = 0.0f; d <= lookahead; d += 4.0f) {
        if (ActorBoxHitsWormholeAt(world, actor.pos.x + static_cast<float>(dir) * d, actor.pos.y,
                                   2.0f)) {
            return true;
        }
    }
    return false;
}

bool CanJumpOverWormhole(const sf::World& world, const sf::Actor& actor, int dir,
                         float& outReach) {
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
    constexpr int kLandSamples = 8;
    for (int i = 0; i <= kLandSamples; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kLandSamples);
        const float x = nearLand + (farLand - nearLand) * u;
        if (ActorBoxHitsWormholeAt(world, x, actor.pos.y, 4.0f) ||
            ActorBoxHitsSpikeAt(world, x, actor.pos.y, kSpikeLandingPad)) {
            return false;
        }
        if (RectOverlapsSolidTiles(world, x - sf::ACTOR_HALF_W,
                                   actor.pos.y - sf::ACTOR_HALF_H + 1.0f,
                                   x + sf::ACTOR_HALF_W, actor.pos.y + sf::ACTOR_HALF_H)) {
            return false;
        }
    }
    const float minX = std::min(actor.pos.x, farLand) - sf::ACTOR_HALF_W;
    const float maxX = std::max(actor.pos.x, farLand) + sf::ACTOR_HALF_W;
    const float feet = actor.pos.y - sf::ACTOR_HALF_H;
    const float topY = feet + arc.apex + sf::ACTOR_HALF_H * 2.0f;
    if (RectOverlapsSolidTiles(world, minX, feet + 2.0f, maxX, topY)) {
        return false;
    }
    return true;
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

// --- 动态地形时间函数（移动平台/旋转板） -------------------------------------
sf::Vec2 EntityInitialCenter(const sf::MapEntity& entity) {
    return {(entity.baseMin.x + entity.baseMax.x) * 0.5f,
            (entity.baseMin.y + entity.baseMax.y) * 0.5f};
}

// 预测实体在绝对 tick 时刻的顶面中心与半宽（用于时空调度与落点引导）。
// 轨迹完全由实体当前相位/速度外推，确定性、只读。
struct DynamicSurface {
    sf::Vec2 topCenter{};
    float halfWidth = 0.0f;
    float velocityX = 0.0f;
};

void PredictDynamicSurface(const sf::World& world, const sf::MapEntity& entity, int absTick,
                           DynamicSurface& out) {
    const float dtSec = static_cast<float>(absTick - world.tick) * sf::DT;
    if (entity.type == sf::MAP_ENTITY_MOVING_PLATFORM) {
        const float len = sf::Length(entity.move);
        sf::Vec2 minPt = entity.baseMin;
        sf::Vec2 maxPt = entity.baseMax;
        sf::Vec2 prevMin = minPt;
        if (len > 1e-4f && entity.moveSpeed > 0.0f) {
            const float speed = entity.moveSpeed;
            const float distNow = entity.moveDist;
            const float dirSign = static_cast<float>(entity.moveDir >= 0 ? 1 : -1);
            auto Fold = [len](float d) {
                const float period = 2.0f * len;
                float m = std::fmod(d, period);
                if (m < 0.0f) {
                    m += period;
                }
                return (m <= len) ? m : (period - m);
            };
            const float distAt = Fold(distNow + dirSign * speed * dtSec);
            // 当前平台位移也用同一外推，保证与实体当前 min/max 对齐。
            const float distPrev = Fold(distNow);
            const sf::Vec2 unit = entity.move / len;
            const sf::Vec2 offsetAt = unit * distAt;
            const sf::Vec2 offsetPrev = unit * distPrev;
            minPt = entity.baseMin + offsetAt;
            maxPt = entity.baseMax + offsetAt;
            prevMin = entity.baseMin + offsetPrev;
            (void)prevMin;
        }
        out.topCenter = {(minPt.x + maxPt.x) * 0.5f, maxPt.y};
        out.halfWidth = (maxPt.x - minPt.x) * 0.5f;
        // 速度（供落点引导时参考平台运动方向）。
        if (len > 1e-4f && entity.moveSpeed > 0.0f) {
            const float period = 2.0f * len;
            const float dirSign = static_cast<float>(entity.moveDir >= 0 ? 1 : -1);
            const float d = entity.moveDist + dirSign * entity.moveSpeed * dtSec;
            float m = std::fmod(d, period);
            if (m < 0.0f) {
                m += period;
            }
            const bool back = m > len;
            const sf::Vec2 vel = entity.move * (entity.moveSpeed / len) * (back ? -dirSign : dirSign);
            out.velocityX = vel.x;
        } else {
            out.velocityX = 0.0f;
        }
        return;
    }
    if (entity.type == sf::MAP_ENTITY_ROTATING_BOARD) {
        const float angle = entity.angle + entity.angularSpeed * dtSec;
        const sf::Vec2 initCenter = EntityInitialCenter(entity);
        const sf::Vec2 rel = initCenter - entity.pivot;
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const sf::Vec2 center{entity.pivot.x + rel.x * c - rel.y * s,
                              entity.pivot.y + rel.x * s + rel.y * c};
        const sf::Vec2 axisY{-s, c};
        out.topCenter = center + axisY * entity.halfExtents.y;
        out.halfWidth = entity.halfExtents.x;
        // 顶面中心速度做数值差分（间隔 1 tick），只读且确定。
        const float angle2 = entity.angle + entity.angularSpeed * (dtSec + sf::DT);
        const float c2 = std::cos(angle2);
        const float s2 = std::sin(angle2);
        const sf::Vec2 center2{entity.pivot.x + rel.x * c2 - rel.y * s2,
                               entity.pivot.y + rel.x * s2 + rel.y * c2};
        const sf::Vec2 top2 = center2 + sf::Vec2{-s2, c2} * entity.halfExtents.y;
        out.velocityX = (top2.x - out.topCenter.x) / sf::DT;
        return;
    }
    out.topCenter = sf::MapEntityVisualCenter(entity);
    out.halfWidth = (entity.max.x - entity.min.x) * 0.5f;
    out.velocityX = 0.0f;
}

sf::Vec2 DynamicSurfaceTopAt(const sf::World& world, int entityIndex, int absTick) {
    if (entityIndex < 0 || entityIndex >= world.map.entityCount ||
        entityIndex >= sf::MAX_MAP_ENTITIES) {
        return {0.0f, 0.0f};
    }
    DynamicSurface surface{};
    PredictDynamicSurface(world, world.map.entities[entityIndex], absTick, surface);
    return surface.topCenter;
}

// 站在动态平台顶面上的角色中心位置（脚底在顶面，中心向上偏移 ACTOR_HALF_H）。
sf::Vec2 DynamicNodeCenterAt(const sf::World& world, int entityIndex, int absTick) {
    if (entityIndex < 0 || entityIndex >= world.map.entityCount ||
        entityIndex >= sf::MAX_MAP_ENTITIES) {
        return {0.0f, sf::ACTOR_HALF_H};
    }
    DynamicSurface surface{};
    PredictDynamicSurface(world, world.map.entities[entityIndex], absTick, surface);
    return {surface.topCenter.x, surface.topCenter.y + sf::ACTOR_HALF_H};
}

bool IsStandingOnDynamic(const sf::World& world, const sf::Actor& self, int entityIndex,
                         int tick) {
    if (self.onGround == 0 || entityIndex < 0 || entityIndex >= world.map.entityCount ||
        entityIndex >= sf::MAX_MAP_ENTITIES) {
        return false;
    }
    const sf::MapEntity& entity = world.map.entities[entityIndex];
    if (entity.active == 0) {
        return false;
    }
    if (entity.type != sf::MAP_ENTITY_MOVING_PLATFORM &&
        entity.type != sf::MAP_ENTITY_ROTATING_BOARD) {
        return false;
    }
    DynamicSurface surface{};
    PredictDynamicSurface(world, entity, tick, surface);
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    if (entity.type == sf::MAP_ENTITY_ROTATING_BOARD) {
        // 旋转板按局部坐标判断是否贴在板面（板可能已转到倾斜角度）。
        const float angle = entity.angle + entity.angularSpeed *
                                                (static_cast<float>(tick - world.tick) * sf::DT);
        const sf::Vec2 initCenter = EntityInitialCenter(entity);
        const sf::Vec2 rel = initCenter - entity.pivot;
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const sf::Vec2 center{entity.pivot.x + rel.x * c - rel.y * s,
                              entity.pivot.y + rel.x * s + rel.y * c};
        const sf::Vec2 footRel{self.pos.x - center.x, feet - center.y};
        const float localX = footRel.x * c + footRel.y * s;
        const float localY = -footRel.x * s + footRel.y * c;
        return std::fabs(localY - entity.halfExtents.y) <= 12.0f &&
               std::fabs(localX) <= entity.halfExtents.x + 10.0f;
    }
    return std::fabs(feet - surface.topCenter.y) <= 10.0f &&
           std::fabs(self.pos.x - surface.topCenter.x) <= surface.halfWidth + 10.0f;
}

// 检查某位置下方是否有静态/动态支撑（含容差）；用于边缘危险与落点判断。
bool HasGroundSupport(const sf::World& world, float x, float feetY, float tolerance, int tick,
                      bool includeDynamic) {
    const int tx = static_cast<int>(std::floor(x / static_cast<float>(sf::TILE_SIZE)));
    if (tx >= 0 && tx < world.map.width) {
        const int tyC = static_cast<int>(std::floor(feetY / static_cast<float>(sf::TILE_SIZE)));
        for (int ty = tyC - 1; ty <= tyC + 1; ++ty) {
            if (ty < 0 || ty >= world.map.height) {
                continue;
            }
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            const float top = static_cast<float>((ty + 1) * sf::TILE_SIZE);
            if (std::fabs(top - feetY) <= tolerance) {
                return true;
            }
        }
    }
    if (includeDynamic) {
        for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
            const sf::MapEntity& entity = world.map.entities[i];
            if (entity.active == 0) {
                continue;
            }
            if (entity.type != sf::MAP_ENTITY_MOVING_PLATFORM &&
                entity.type != sf::MAP_ENTITY_ROTATING_BOARD) {
                continue;
            }
            DynamicSurface surface{};
            PredictDynamicSurface(world, entity, tick, surface);
            if (std::fabs(surface.topCenter.y - feetY) <= tolerance + 6.0f &&
                std::fabs(x - surface.topCenter.x) <= surface.halfWidth + 10.0f) {
                return true;
            }
        }
    }
    return false;
}

// --- 时空调度寻路图 -----------------------------------------------------------
// 节点分两类：
// - 静态可站立格点：支撑方块（solid/oneWay）上方两格净空且远离地刺；
// - 动态平台节点（移动平台/旋转板顶面）：位置是时间的函数，等待即隐式时间窗。
// 时间依赖 Dijkstra/A*：节点标签保存“最早到达时刻”，等待通过扫描窗口实现。
struct NavGraph {
    int count = 0;
    int staticCount = 0;
    int16_t tx[kNavMaxNodes] = {};
    int16_t ty[kNavMaxNodes] = {};
    int16_t dynEntity[kNavMaxNodes] = {}; // -1 = 静态节点
    int16_t nodeAt[sf::MAP_MAX_H][sf::MAP_MAX_W] = {};
};

struct PathResult {
    int count = 0;
    int arriveTick = 0;
    BotPathStep steps[kPathMaxSteps] = {};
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
    // 弹簧会强制弹射角色：默认不把弹簧格本身作为寻路节点，避免路线被意外打断；
    // 需要时可从相邻节点跳过它（跳跃通道不受弹簧影响）。
    if (ActorBoxHitsSpringAt(world, x, y, 0.0f)) {
        return false;
    }
    // 虫洞会把角色瞬移走：留出身位安全余量，不把附近格作为落脚/途经点。
    if (ActorBoxHitsWormholeAt(world, x, y, 10.0f)) {
        return false;
    }
    return true;
}

void BuildNavGraph(const sf::World& world, NavGraph& graph) {
    graph.count = 0;
    graph.staticCount = 0;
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
            if (graph.count >= kNavMaxStaticNodes) {
                break;
            }
            const int index = graph.count++;
            graph.tx[index] = static_cast<int16_t>(tx);
            graph.ty[index] = static_cast<int16_t>(ty);
            graph.dynEntity[index] = -1;
            graph.nodeAt[ty][tx] = static_cast<int16_t>(index);
        }
    }
    graph.staticCount = graph.count;
    // 追加动态平台节点（顶面中心），它们的位置在 NodePosAt 中按时间求值。
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        if (entity.type != sf::MAP_ENTITY_MOVING_PLATFORM &&
            entity.type != sf::MAP_ENTITY_ROTATING_BOARD) {
            continue;
        }
        if (graph.count >= kNavMaxNodes) {
            break;
        }
        DynamicSurface surface{};
        PredictDynamicSurface(world, entity, world.tick, surface);
        // 过滤被静态方块占据/顶面贴天花板的异常平台。
        const float feet = surface.topCenter.y - sf::ACTOR_HALF_H;
        if (ActorBoxHitsSpikeAt(world, surface.topCenter.x, surface.topCenter.y - 4.0f, 1.0f)) {
            continue; // 顶面带地刺的移动平台不生成导航节点，避免寻路把 Bot 送到刺上
        }
        if (RectOverlapsSolidTiles(world, surface.topCenter.x - sf::ACTOR_HALF_W * 0.6f,
                                   feet, surface.topCenter.x + sf::ACTOR_HALF_W * 0.6f,
                                   feet + sf::ACTOR_HALF_H * 2.0f)) {
            // 让平台节点仍可用于经过（例如平台穿过通道），但顶部被实心压住时跳过。
        }
        const int index = graph.count++;
        graph.dynEntity[index] = static_cast<int16_t>(i);
        graph.tx[index] = -1;
        graph.ty[index] = -1;
    }
}

sf::Vec2 NodePosAt(const sf::World& world, const NavGraph& graph, int node, int absTick) {
    const int entity = graph.dynEntity[node];
    if (entity >= 0) {
        return DynamicNodeCenterAt(world, entity, absTick);
    }
    return {NavNodeX(graph.tx[node]), NavNodeY(graph.ty[node])};
}

bool NodeIsDynamic(const NavGraph& graph, int node) {
    return graph.dynEntity[node] >= 0;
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

// 时间依赖 A*：arrival[node] 为最早到达 tick；扫描等待窗口以让平台时间窗生效。
bool FindNavPathAStar(const sf::World& world, const NavGraph& graph, int start, int goal,
                      int selfIndex, const JumpArc& arc, int startTick, PathResult& out) {
    if (start < 0 || goal < 0 || start >= graph.count || goal >= graph.count) {
        return false;
    }
    const int n = graph.count;
    int arrival[kNavMaxNodes];
    int parent[kNavMaxNodes];
    uint8_t parentEdge[kNavMaxNodes];
    uint8_t closed[kNavMaxNodes];
    constexpr int kInf = 0x3FFFFFFF;
    for (int i = 0; i < n; ++i) {
        arrival[i] = kInf;
        parent[i] = -1;
        parentEdge[i] = 0;
        closed[i] = 0;
    }
    NavMinHeap heap{};
    heap.Init(n);

    const float motion = sf::MotionScale(world.tune);
    const float moveSpeed = std::max(10.0f, world.tune.moveSpeed);
    const float unitsPerTick = std::max(0.05f, moveSpeed * sf::DT * motion);
    const float gravity = std::max(50.0f, world.tune.gravity);
    const float maxReach = arc.reach * 0.90f;
    const float maxRise = arc.apex * 0.86f;
    const int maxTx = std::max(1, static_cast<int>(std::ceil(maxReach / sf::TILE_SIZE)) + 1);
    const int maxUpTy = std::max(1, static_cast<int>(std::ceil(maxRise / sf::TILE_SIZE)) + 1);
    const int maxDownTy = std::min(sf::MAP_MAX_H, world.map.height);
    const int dynBegin = graph.staticCount;

    auto heuristic = [&](int node, int arrTick) {
        const sf::Vec2 np = NodePosAt(world, graph, node, arrTick);
        const sf::Vec2 gp = NodePosAt(world, graph, goal, arrTick);
        const float dx = std::fabs(np.x - gp.x);
        const float dy = std::fabs(np.y - gp.y);
        return static_cast<int>(std::floor((dx + dy) * 0.82f / unitsPerTick));
    };
    auto relax = [&](int from, int to, uint8_t edgeKind, int arriveTick, int extraCost = 0) {
        if (closed[to] != 0) {
            return;
        }
        // 去往高处平台/绕行需要更多代价：目标在低处时优先地面路线，避免无谓攀爬平台
        // 与钻进窄平台上的虫洞/队友拥挤区。
        const sf::Vec2 nodePos = NodePosAt(world, graph, to, arriveTick);
        const float goalY = NodePosAt(world, graph, goal, arriveTick).y;
        if (nodePos.y > goalY + 40.0f) {
            arriveTick += static_cast<int>(std::lround((nodePos.y - goalY - 40.0f) * 0.35f));
        }
        arriveTick += extraCost;
        // 跳跃/下落落点附近有队友：模拟等待成本，促使选择不撞队友的落点，同时不诱导
        // 平地无故起跳跨越队友(步行经过不受该惩罚影响)。
        if (edgeKind == kPathEdgeJump || edgeKind == kPathEdgeDrop) {
            for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                if (j == selfIndex) {
                    continue;
                }
                const sf::Actor& other = world.actors[j];
                if (other.active == 0 || other.dead != 0 ||
                    world.match.actorTeam[j] != world.match.actorTeam[selfIndex]) {
                    continue;
                }
                const float ddx = other.pos.x - nodePos.x;
                const float ddy = other.pos.y - nodePos.y;
                if (ddx * ddx + ddy * ddy < 38.0f * 38.0f) {
                    arriveTick += 34;
                    break;
                }
            }
        }
        if (arriveTick >= arrival[to]) {
            return;
        }
        arrival[to] = arriveTick;
        parent[to] = from;
        parentEdge[to] = edgeKind;
        const int key = arriveTick + heuristic(to, arriveTick);
        heap.PushOrDecrease(to, key);
    };

    const int walkTicks =
        std::max(6, static_cast<int>(std::ceil(static_cast<float>(sf::TILE_SIZE) / unitsPerTick)));

    arrival[start] = startTick;
    heap.PushOrDecrease(start, startTick + heuristic(start, startTick));

    while (heap.size > 0) {
        const int cur = heap.Pop();
        if (closed[cur] != 0) {
            continue;
        }
        closed[cur] = 1;
        if (cur == goal) {
            break;
        }
        const int curArr = arrival[cur];
        const bool curDynamic = NodeIsDynamic(graph, cur);
        const sf::Vec2 curPos = NodePosAt(world, graph, cur, curArr);

        if (!curDynamic) {
            const int curTx = graph.tx[cur];
            const int curTy = graph.ty[cur];

            // 1) 同层左右相邻行走。
            for (int dir = -1; dir <= 1; dir += 2) {
                const int nx = curTx + dir;
                if (nx < 0 || nx >= world.map.width || curTy < 0 || curTy >= world.map.height) {
                    continue;
                }
                const int to = graph.nodeAt[curTy][nx];
                if (to >= 0) {
                    relax(cur, to, kPathEdgeWalk, curArr + walkTicks);
                }
            }

            // 2) 静态格点间的跳跃/下落边（跳跃包络 + 通道净空，成本换算为 tick）。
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
                    const sf::Vec2 toPos{NavNodeX(nx), NavNodeY(ny)};
                    const float dx = toPos.x - curPos.x;
                    const float dy = toPos.y - curPos.y;
                    const float absDx = std::fabs(dx);
                    if (dy > 4.0f) {
                        // 跳上更高平台：不能正上方直跳（会被平台底面挡住）。
                        if (absDx < sf::TILE_SIZE * 0.75f || absDx > maxReach ||
                            dy > maxRise) {
                            continue;
                        }
                        const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                        if (air > 1.0e5f ||
                            !JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                            continue;
                        }
                        const int arrive = curArr + sf::JUMP_CHARGE_TICKS +
                                           static_cast<int>(std::lround(air));
                        const int jumpTravel =
                            static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                        relax(cur, to, kPathEdgeJump, arrive, jumpTravel);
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
                        if (graph.nodeAt[curTy][outTx] >= 0) {
                            continue;
                        }
                        const float dropHeight = -dy;
                        const float fallScaled =
                            std::sqrt(2.0f * dropHeight / gravity) / motion;
                        const float naturalReach = moveSpeed * fallScaled * 0.82f;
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
                            const float maxJumpDropReach =
                                maxReach * 1.15f + std::min(180.0f, dropHeight * 0.45f);
                            if (absDx > maxJumpDropReach) {
                                continue;
                            }
                            const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                            if (air > 1.0e5f ||
                                !JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                                continue;
                            }
                            const int arrive = curArr + sf::JUMP_CHARGE_TICKS +
                                               static_cast<int>(std::lround(air));
                            const int jumpTravel =
                                static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                            relax(cur, to, kPathEdgeJump, arrive, jumpTravel);
                        } else {
                            const int fallTicks = static_cast<int>(std::lround(
                                std::sqrt(2.0f * dropHeight / gravity) / (sf::DT * motion)));
                            const int walkApproach =
                                static_cast<int>(std::lround(absDx / unitsPerTick * 0.3f));
                            relax(cur, to, kPathEdgeDrop,
                                  curArr + std::max(8, fallTicks + 8 + walkApproach));
                        }
                    } else {
                        // 同层跨沟/跨窄地刺：需要起跳越过。
                        if (absDx <= sf::TILE_SIZE * 1.1f || absDx > maxReach) {
                            continue;
                        }
                        const float air = JumpAirTicksForHeight(arc, 0.0f, world.tune);
                        if (air > 1.0e5f ||
                            !JumpCorridorClear(world, curPos, toPos, arc.apex)) {
                            continue;
                        }
                        const int arrive = curArr + sf::JUMP_CHARGE_TICKS +
                                           static_cast<int>(std::lround(air));
                        const int jumpTravel =
                            static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                        relax(cur, to, kPathEdgeJump, arrive, jumpTravel);
                    }
                }
            }

            // 3) 静态节点 -> 动态平台：扫描平台相位，找到最早可走上去/跳上去的时刻。
            for (int dn = dynBegin; dn < graph.count; ++dn) {
                bool edgeFound = false;
                for (int t = curArr + 8; t <= curArr + kMaxPlatformWaitTicks && !edgeFound;
                     t += kPlatformScanStep) {
                    const sf::Vec2 p = NodePosAt(world, graph, dn, t);
                    if (std::fabs(p.y - curPos.y) <= 14.0f &&
                        std::fabs(p.x - curPos.x) <= 58.0f) {
                        relax(cur, dn, kPathEdgeWalk, t + 8);
                        edgeFound = true;
                        break;
                    }
                    const float dy = p.y - curPos.y;
                    const float absDx = std::fabs(p.x - curPos.x);
                    if (absDx < 16.0f || absDx > maxReach || dy > maxRise || dy < -260.0f) {
                        continue;
                    }
                    if (dy > 4.0f && absDx < sf::TILE_SIZE * 0.75f) {
                        continue;
                    }
                    const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                    if (air > 1.0e5f) {
                        continue;
                    }
                    const int jumpTotal =
                        sf::JUMP_CHARGE_TICKS + static_cast<int>(std::lround(air));
                    if (t < curArr + jumpTotal) {
                        continue;
                    }
                    if (!JumpCorridorClear(world, curPos, p, arc.apex)) {
                        continue;
                    }
                    const int jumpTravel =
                        static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                    relax(cur, dn, kPathEdgeJump, t + 4, jumpTravel);
                    edgeFound = true;
                    break;
                }
            }
        } else {
            // 4) 动态平台 -> 静态节点：等平台带到附近走下来，或从平台边缘起跳。
            for (int t = curArr + 6; t <= curArr + kMaxPlatformWaitTicks; t += kPlatformScanStep) {
                const sf::Vec2 p = NodePosAt(world, graph, cur, t);
                const int tx0 = std::max(
                    0, static_cast<int>(std::floor((p.x - 58.0f) / sf::TILE_SIZE)));
                const int tx1 = std::min(
                    world.map.width - 1,
                    static_cast<int>(std::floor((p.x + 58.0f) / sf::TILE_SIZE)));
                const int ty0 = std::max(
                    0, static_cast<int>(std::floor((p.y - 26.0f) / sf::TILE_SIZE)));
                const int ty1 = std::min(
                    world.map.height - 1,
                    static_cast<int>(std::floor((p.y + 26.0f) / sf::TILE_SIZE)));
                bool found = false;
                for (int ty = ty0; ty <= ty1; ++ty) {
                    for (int tx = tx0; tx <= tx1; ++tx) {
                        const int to = graph.nodeAt[ty][tx];
                        if (to < 0) {
                            continue;
                        }
                        const sf::Vec2 toPos{NavNodeX(tx), NavNodeY(ty)};
                        if (std::fabs(toPos.y - p.y) <= 14.0f &&
                            std::fabs(toPos.x - p.x) <= 46.0f) {
                            relax(cur, to, kPathEdgeWalk, t + 6);
                            found = true;
                        }
                    }
                }
                if (found) {
                    break;
                }
            }

            // 5) 动态平台 -> 静态节点跳跃：在平台被携带的某个起飞时刻跃向静态落点。
            for (int tTake = curArr + sf::JUMP_CHARGE_TICKS;
                 tTake <= curArr + kMaxPlatformWaitTicks; tTake += 8) {
                const sf::Vec2 origin = NodePosAt(world, graph, cur, tTake);
                const int ox = static_cast<int>(std::floor(origin.x / sf::TILE_SIZE));
                const int oy = static_cast<int>(std::floor(origin.y / sf::TILE_SIZE));
                for (int dtx = -maxTx; dtx <= maxTx; ++dtx) {
                    const int nx = ox + dtx;
                    if (nx < 0 || nx >= world.map.width) {
                        continue;
                    }
                    for (int dty = -10; dty <= maxUpTy; ++dty) {
                        const int ny = oy + dty;
                        if (ny < 0 || ny >= world.map.height) {
                            continue;
                        }
                        const int to = graph.nodeAt[ny][nx];
                        if (to < 0) {
                            continue;
                        }
                        const sf::Vec2 toPos{NavNodeX(nx), NavNodeY(ny)};
                        const float dy = toPos.y - origin.y;
                        const float absDx = std::fabs(toPos.x - origin.x);
                        if (absDx < 16.0f || absDx > maxReach || dy > maxRise ||
                            dy < -260.0f) {
                            continue;
                        }
                        if (dy > 4.0f && absDx < sf::TILE_SIZE * 0.75f) {
                            continue;
                        }
                        if (std::fabs(dy) <= 4.0f && absDx < 24.0f) {
                            continue;
                        }
                        const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                        if (air > 1.0e5f) {
                            continue;
                        }
                        if (!JumpCorridorClear(world, origin, toPos, arc.apex)) {
                            continue;
                        }
                        const int arrive =
                            tTake + static_cast<int>(std::lround(air)) + 4;
                        const int jumpTravel =
                            static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                        relax(cur, to, kPathEdgeJump, arrive, jumpTravel);
                    }
                }
            }

            // 6) 动态平台 -> 动态平台：同时外推起跳与落点相位。
            for (int other = dynBegin; other < graph.count; ++other) {
                if (other == cur) {
                    continue;
                }
                bool done = false;
                const int firstLand = curArr + sf::JUMP_CHARGE_TICKS +
                                      static_cast<int>(std::lround(arc.airTicks * 0.5f));
                for (int tLand = firstLand;
                     tLand <= curArr + kMaxPlatformWaitTicks && !done; tLand += 8) {
                    const sf::Vec2 targetPos = NodePosAt(world, graph, other, tLand);
                    int airInt = static_cast<int>(std::lround(arc.airTicks));
                    int tTake = tLand - airInt;
                    for (int iter = 0; iter < 2 && !done; ++iter) {
                        if (tTake < curArr + sf::JUMP_CHARGE_TICKS) {
                            break;
                        }
                        const sf::Vec2 origin = NodePosAt(world, graph, cur, tTake);
                        const float dy = targetPos.y - origin.y;
                        const float absDx = std::fabs(targetPos.x - origin.x);
                        if (absDx < 16.0f || absDx > maxReach || dy > maxRise ||
                            dy < -260.0f || (dy > 4.0f && absDx < sf::TILE_SIZE * 0.75f)) {
                            break;
                        }
                        const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                        if (air > 1.0e5f) {
                            break;
                        }
                        const int newAir = static_cast<int>(std::lround(air));
                        if (newAir == airInt || iter == 1) {
                            if (JumpCorridorClear(world, origin, targetPos, arc.apex)) {
                                const int jumpTravel =
                                    static_cast<int>(std::ceil(absDx / unitsPerTick * 0.55f));
                                relax(cur, other, kPathEdgeJump, tLand + 4, jumpTravel);
                                done = true;
                            }
                            break;
                        }
                        airInt = newAir;
                        tTake = tLand - airInt;
                    }
                }
            }
        }
    }

    if (closed[goal] == 0 || arrival[goal] >= kInf) {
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
    out.arriveTick = arrival[goal];
    for (int i = 0; i < revCount; ++i) {
        const int srcIndex = revCount - 1 - i;
        const int nodeIndex = revNode[srcIndex];
        BotPathStep& step = out.steps[i];
        step.tx = graph.tx[nodeIndex];
        step.ty = graph.ty[nodeIndex];
        step.dynEntity = graph.dynEntity[nodeIndex];
        step.kind = (step.dynEntity >= 0) ? 1 : 0;
        step.edge = (i == 0) ? kPathEdgeNone : revEdge[srcIndex];
    }
    return true;
}

// --- 瞄准与队友保护（同阵营不误伤，只读 World） ------------------------------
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
        // 禁止两个 Bot 同时跳向同一落点：只和位于落点同一侧(起跳侧)的队友排队，
        // 已经越过落点/在落点另一侧战斗的队友不算竞争者。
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
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (!IsSameTeamAlive(world, selfIndex, j)) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (ActorBoxHitsWormholeAt(world, other.pos.x, other.pos.y, margin)) {
            return true;
        }
    }
    return false;
}

bool SegmentCrossesWormhole(const sf::World& world, sf::Vec2 a, sf::Vec2 b, float pad) {
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_WORMHOLE) {
            continue;
        }
        const float len = sf::Length(b - a);
        const int steps = std::max(1, static_cast<int>(std::ceil(len / 8.0f)));
        for (int s = 0; s <= steps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(steps);
            const sf::Vec2 p{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            if (sf::MapEntityOverlapsBox(entity, p, sf::Vec2{pad, pad})) {
                return true;
            }
        }
    }
    return false;
}

// 当前瞄准/移动方向是否会让手持武器扫到队友（手臂 + 武器胶囊 vs 队友身体胶囊）。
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
    const sf::Vec2 origin{self.pos.x, self.pos.y + 18.0f};
    const sf::Vec2 a{origin.x + aimDir.x * startAlong, origin.y + aimDir.y * startAlong};
    const sf::Vec2 b{origin.x + aimDir.x * endAlong, origin.y + aimDir.y * endAlong};
    const float bodyRadius = 10.5f;
    // 留出挥砍弧线/姿态延迟余量：武器实际扫过的扇形比当前瞄准胶囊略宽。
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
    // 队友正在虫洞附近（可能被传送到出口）：武器别横在虫洞/出口上，避免队友瞬移出来撞刃。
    if (TeammateNearAnyWormhole(world, selfIndex, 70.0f) &&
        SegmentCrossesWormhole(world, a, b, 26.0f)) {
        return true;
    }
    return false;
}

struct SkillRangeProfile {
    bool valid = false;
    bool ring = false; // 以自身为圆心的范围技能（盾牌大招）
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
    default:
        p.valid = false;
        return p;
    }
}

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
    if (TeammateNearAnyWormhole(world, selfIndex, 70.0f) &&
        SegmentCrossesWormhole(world, a, b, 26.0f)) {
        return true;
    }
    return false;
}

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

// 把会导致武器扫到队友/贴近队友的瞄准与移动方向换成安全方向（硬约束）。
uint8_t MakeButtonsTeamSafe(const sf::World& world, int selfIndex, uint8_t buttons,
                            bool preserveSafeMotion = false) {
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
    const bool currentPoseThreat = CurrentWeaponPoseThreatensTeammate(world, selfIndex);
    const bool anyAllyClose = closeAllyCount > 0 || currentPoseThreat;
    // 平时队友贴近时主动选分离方向保持间距；跳跃蓄力/空中阶段使用 preserveSafeMotion，
    // 只要当前按键本身安全(不朝向/靠近队友)就保持，避免蓄力 UP 被横移替换。
    if ((preserveSafeMotion || !anyAllyClose) && !currentPoseThreat &&
        !WeaponAimThreatensTeammate(world, selfIndex, desiredAim) &&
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
        // 所有候选都会靠近/瞄准队友：退而求其次，选分离得分最高（最远离队友）的方向。
        bool hasFallback = false;
        float bestSepAll = -1.0e30f;
        uint8_t fallback = 0;
        for (int i = 0; i < count; ++i) {
            const uint8_t candidate = candidates[i];
            const float sep = separationScore(candidate);
            const float towardPenalty = movesTowardCloseAlly(candidate) ? 4.0f : 0.0f;
            const float value = sep - towardPenalty;
            if (!hasFallback || value > bestSepAll) {
                hasFallback = true;
                bestSepAll = value;
                fallback = candidate;
            }
        }
        best = fallback;
    }
    return static_cast<uint8_t>((buttons & ~kDirMask) | best);
}

// --- 武器定位、偏好距离与目标选择 --------------------------------------------
float PreferredRange(const sf::Actor& actor) {
    switch (actor.weaponKind) {
    case sf::WeaponKind::Pistol:
    case sf::WeaponKind::AK47:
    case sf::WeaponKind::Laser:
    case sf::WeaponKind::PoisonJar:
    case sf::WeaponKind::Magnet:
        return 140.0f;
    case sf::WeaponKind::Bow:
        return 165.0f;
    case sf::WeaponKind::ThrowingKnife:
    case sf::WeaponKind::Boomerang:
    case sf::WeaponKind::PlayingCard:
        return 140.0f;
    case sf::WeaponKind::RuyiStaff:
        return 62.0f;
    case sf::WeaponKind::MagicWand:
        return 58.0f;
    case sf::WeaponKind::IceCone:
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
        return true;
    default:
        return false;
    }
}

// Bot 优先攻击玩家（Actor 0）；玩家阵亡后再找最近的异阵营存活角色，
// 没有异阵营目标就停手（不会把同阵营 Bot 当成目标互相残杀）。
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

// --- 技能剖面、释放条件与收益估算 --------------------------------------------
bool SmallSkillConditionMet(const sf::World& world, const sf::Actor& self,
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
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, false);
    if (!prof.valid) {
        return false;
    }
    const sf::Vec2 aim = ButtonsAimDir(buttons, self.facing);
    if (!TargetInAimCone(self, target, aim, prof.minAlong, prof.maxAlong, prof.tol, prof.spread)) {
        return false;
    }
    if (self.weaponKind == sf::WeaponKind::Katana &&
        SpikeAlongPath(world, self, aim, 140.0f)) {
        return false;
    }
    return true;
}

bool UltimateSkillConditionMet(const sf::Actor& self, const sf::Actor& target, uint8_t buttons) {
    if (self.weaponThrown != 0) {
        return false;
    }
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, true);
    if (!prof.valid) {
        return false;
    }
    const sf::Vec2 aim = ButtonsAimDir(buttons, self.facing);
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    if (prof.ring) {
        return dist >= prof.ringMin && dist <= prof.ringMax;
    }
    if (self.weaponKind == sf::WeaponKind::Laser || self.weaponKind == sf::WeaponKind::Hammer) {
        if ((std::fabs(target.vel.x) > 160.0f && dist > 260.0f) ||
            (std::fabs(target.vel.y) > 220.0f && dist > 160.0f)) {
            return false; // 预警期间目标高速远离才留手
        }
    }
    return TargetInAimCone(self, target, aim, prof.minAlong, prof.maxAlong, prof.tol, prof.spread);
}

int SmallSkillDamageEstimate(const sf::Actor& self) {
    int best = 0;
    for (int i = 0; i < self.weaponSkills.smallCount && i < sf::MAX_WEAPON_SMALL_SKILLS; ++i) {
        if (self.weaponSkills.small[i].damage > best) {
            best = self.weaponSkills.small[i].damage;
        }
    }
    return (best > 0) ? best : 8;
}

int UltimateSkillDamageEstimate(const sf::Actor& self) {
    return (self.weaponSkills.ultimateDamage > 0) ? self.weaponSkills.ultimateDamage : 12;
}

// 技能弹丸/波/投掷物到达目标的近似飞行 tick（用于预判与命中率估计）。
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
    default:
        return 4.0f;
    }
}

// --- 世界模型：危险度 / 控制度 / 目标预判 ------------------------------------
float DangerAt(const sf::World& world, int selfIndex, sf::Vec2 pos, int tick) {
    const uint8_t selfTeam = world.match.actorTeam[selfIndex];
    float danger = 0.0f;
    const float feet = pos.y - sf::ACTOR_HALF_H;

    // 1) 地刺：身体盒扩大一点，提前避开刺区。
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(entity, pos,
                                     sf::Vec2{sf::ACTOR_HALF_W + 22.0f,
                                              sf::ACTOR_HALF_H + 10.0f})) {
            danger += 1.3f;
        }
    }

    // 2) 技能实体：敌方弹道/区域/预警光束；同阵营队友的技能也尽量绕开。
    for (int ei = 0; ei < sf::MAX_SKILL_ENTITIES; ++ei) {
        const sf::SkillEntity& e = world.skillEntities[ei];
        if (e.active == 0 || e.ownerIndex == static_cast<uint8_t>(selfIndex)) {
            continue;
        }
        const bool enemyOwned = world.match.actorTeam[e.ownerIndex] != selfTeam;
        const bool area = e.kind == sf::SKILL_ENTITY_POISON_PUDDLE ||
                          e.kind == sf::SKILL_ENTITY_POISON_CLOUD ||
                          e.kind == sf::SKILL_ENTITY_MAGIC_WAND_STARS ||
                          e.kind == sf::SKILL_ENTITY_SHIELD_RING;
        // 队友的范围技能同样会伤到己方，规避权重接近敌方；普通队友弹道权重稍低。
        const float ownerScale = enemyOwned ? 1.0f : (area ? 0.90f : 0.50f);
        const float radius = std::max(0.0f, e.radius);
        const bool beam = e.kind == sf::SKILL_ENTITY_LASER_ULT ||
                          e.kind == sf::SKILL_ENTITY_HAMMER_ULT ||
                          e.kind == sf::SKILL_ENTITY_LASER_THIN ||
                          e.kind == sf::SKILL_ENTITY_POISON_RAY;
        float closeness = 0.0f;
        if (beam) {
            const float dirLen = sf::Length(e.dir);
            sf::Vec2 dir{(dirLen > 1e-4f) ? e.dir.x / dirLen : 1.0f,
                         (dirLen > 1e-4f) ? e.dir.y / dirLen : 0.0f};
            const sf::Vec2 a = e.origin;
            const sf::Vec2 b{a.x + dir.x * 900.0f, a.y + dir.y * 900.0f};
            const float pad = radius + 30.0f;
            const float d2 = PointSegmentDistanceSq(pos, a, b);
            if (d2 < pad * pad) {
                closeness = 1.0f - sf::Clamp((std::sqrt(d2) - radius) / 30.0f, 0.0f, 1.0f);
            }
        } else {
            const sf::Vec2 pred{e.pos.x + e.vel.x * (8.0f * sf::DT),
                                e.pos.y + e.vel.y * (8.0f * sf::DT)};
            const float pad = radius + (area ? 36.0f : 26.0f);
            const float d2 = PointSegmentDistanceSq(pos, e.pos, pred);
            if (d2 < pad * pad) {
                closeness = 1.0f - sf::Clamp((std::sqrt(d2) - radius) / (area ? 36.0f : 26.0f),
                                             0.0f, 1.0f);
            }
        }
        if (closeness > 0.0f) {
            const float scale = sf::Clamp(static_cast<float>(e.damage) / 12.0f, 0.35f, 2.0f) *
                                (e.isUltimate != 0 ? 1.25f : 1.0f) * ownerScale;
            danger += closeness * scale * (area ? 0.95f : 0.75f);
        }
    }

    // 3) 敌方角色的近身威胁圈。
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0 ||
            world.match.actorTeam[j] == selfTeam) {
            continue;
        }
        const float dx = pos.x - other.pos.x;
        const float dy = pos.y - other.pos.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        float reach = 58.0f;
        if (!IsRangedKind(other.weaponKind)) {
            const float armReach = std::max(4.0f, world.tune.armLen) *
                                   sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
            reach = armReach + std::max(4.0f, sf::EffectiveWeaponTuning(other).length) + 18.0f;
            reach = std::min(reach, 150.0f);
        }
        if (dist < reach) {
            danger += 0.55f * (1.0f - dist / reach);
        }
    }

    // 4) 弹簧/虫洞：非计划内踩上会被强制弹射/传送，按高危险度规避。
    if (ActorBoxHitsSpringAt(world, pos.x, pos.y, 6.0f)) {
        danger += 0.55f;
    }
    if (ActorBoxHitsWormholeAt(world, pos.x, pos.y, 0.0f)) {
        danger += 1.10f;
    }
    // 5) 悬空/边缘：候选位置没有支撑时视为危险（避免从平台边缘滑落）。
    if (!HasGroundSupport(world, pos.x, feet, 10.0f, tick, true)) {
        danger += 0.45f;
    }
    return danger;
}

float ControlAt(const sf::World& world, int selfIndex, sf::Vec2 pos, const sf::Actor& target,
                float preferredRange, int tick) {
    const float dx = target.pos.x - pos.x;
    const float dy = target.pos.y - pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float ideal = std::max(24.0f, preferredRange);
    const float rangeErr = (dist - ideal) / (ideal * 0.7f + 30.0f);
    const float rangeScore = std::exp(-rangeErr * rangeErr);
    const float highGround = (pos.y > target.pos.y + 24.0f) ? 0.12f : 0.0f;
    // 八向射线与目标的贴合度：站位尽量让目标落在某条按键射线上。
    float bestPerp = 1.0e9f;
    const float baseAngle = std::atan2(target.pos.y - pos.y, target.pos.x - pos.x);
    const sf::Vec2 toTarget = sf::Normalize(sf::Vec2{dx, dy});
    (void)baseAngle;
    for (int k = 0; k < 8; ++k) {
        const float a = static_cast<float>(k) * kAimAxisStep;
        const sf::Vec2 ray{std::cos(a), std::sin(a)};
        const float perp = std::fabs(toTarget.x * ray.y - toTarget.y * ray.x) * dist;
        bestPerp = std::min(bestPerp, perp);
    }
    const float align = 1.0f - sf::Clamp(bestPerp / (dist * 0.382f + 18.0f), 0.0f, 1.0f);
    float escape = 0.0f;
    const float feet = pos.y - sf::ACTOR_HALF_H;
    for (int dir = -1; dir <= 1; dir += 2) {
        const float nx = pos.x + static_cast<float>(dir) * 22.0f;
        if (HasGroundSupport(world, nx, feet, 12.0f, tick, true) &&
            !ActorBoxHitsSpikeAt(world, nx, pos.y, 2.0f)) {
            escape += 0.06f;
        }
    }
    (void)selfIndex;
    return 0.55f * rangeScore + highGround + 0.20f * align + escape;
}

// 预判目标位置：速度外推 + 平台落点高度钳制 + 从闪避习惯学到的横向偏置。
sf::Vec2 PredictTargetPos(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                          float leadTicks, const EnemyModel* model) {
    const float sec = std::max(0.0f, leadTicks) * sf::DT;
    sf::Vec2 p{target.pos.x + target.vel.x * sec, target.pos.y + target.vel.y * sec};
    if (target.onGround == 0) {
        const float g = std::max(50.0f, world.tune.gravity);
        p.y -= 0.5f * g * sec * sec;
    } else {
        p.y = target.pos.y;
    }
    if (model != nullptr) {
        const float mag = sf::Length(model->evadeVec);
        if (mag > 0.5f) {
            const sf::Vec2 biasDir = sf::Normalize(model->evadeVec);
            const float weight = sf::Clamp(leadTicks / 12.0f, 0.0f, 1.0f);
            p += biasDir * (std::min(18.0f, mag * 0.6f) * weight);
        }
    }
    const float minX = sf::ACTOR_HALF_W;
    const float maxX = static_cast<float>(world.map.width * sf::TILE_SIZE) - sf::ACTOR_HALF_W;
    const float maxY = static_cast<float>(world.map.height * sf::TILE_SIZE) - sf::ACTOR_HALF_H;
    p.x = sf::Clamp(p.x, minX, maxX);
    // 用目标当前位置下方最近支撑面估算可达域，避免被假动作引出地图/地层。
    // 注意从目标中心高度向下找，不能从头顶以上找，否则会把头顶平台当成脚下地面
    // 把预判点错误抬到上层平台。
    const float supportTop =
        FindTopSupportBelow(world, p.x, target.pos.y, target.pos.y - 560.0f);
    if (supportTop > -1.0e20f) {
        const float minCenterY = supportTop + sf::ACTOR_HALF_H;
        if (p.y < minCenterY) {
            p.y = minCenterY;
        }
    }
    p.y = sf::Clamp(p.y, sf::ACTOR_HALF_H, maxY);
    (void)self;
    return p;
}

// 技能命中概率估算：预测落点是否落在八向按键射线的命中宽度内 + 移动不确定性。
float EstimateSkillConnect(const sf::World& world, const sf::Actor& self, const sf::Actor& target,
                           sf::Vec2 aimDir, const SkillRangeProfile& prof, float leadTicks,
                           const EnemyModel* model) {
    if (!prof.valid) {
        return 0.0f;
    }
    const sf::Vec2 pred = PredictTargetPos(world, self, target, leadTicks, model);
    const sf::Vec2 rel{pred.x - self.pos.x, pred.y - self.pos.y};
    const float dist = sf::Length(rel);
    if (prof.ring) {
        return (dist >= prof.ringMin && dist <= prof.ringMax * 0.96f) ? 0.94f : 0.0f;
    }
    const float along = rel.x * aimDir.x + rel.y * aimDir.y;
    if (along < prof.minAlong * 0.70f || along > prof.maxAlong * 1.05f + 20.0f) {
        return 0.0f;
    }
    const float perp = std::fabs(rel.x * aimDir.y - rel.y * aimDir.x);
    const float tol = prof.tol + prof.spread * std::max(0.0f, along) + 16.0f;
    if (perp > tol) {
        return 0.0f;
    }
    float p = 1.0f - 0.55f * sf::Clamp(perp / tol, 0.0f, 1.0f);
    const float speed = sf::Length(target.vel);
    const float leadSec = std::max(0.0f, leadTicks) * sf::DT;
    float uncertainty = sf::Clamp(speed / 300.0f, 0.0f, 1.0f) * 0.18f *
                        sf::Clamp(leadSec * 4.0f, 0.0f, 1.0f);
    if (target.onGround == 0) {
        uncertainty += 0.08f;
    }
    p = sf::Clamp(p - uncertainty, 0.15f, 1.0f);
    (void)dist;
    return p;
}

// 观察模型更新：冷却事件、侵略性、闪避统计、落地/技能后摇计时。
void UpdateEnemyModels(const sf::World& world, BotState& s, int tick) {
    const sf::Actor& self = world.actors[s.actorIndex];
    const uint8_t selfTeam = world.match.actorTeam[s.actorIndex];
    const sf::Vec2 selfPos = self.pos;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == s.actorIndex) {
            continue;
        }
        const sf::Actor& e = world.actors[j];
        EnemyModel& em = s.enemies[j];
        if (e.active == 0 || e.dead != 0 || world.match.actorTeam[j] == selfTeam) {
            em.inited = false;
            em.castEvalTick = -1;
            em.castTargetIndex = -1;
            continue;
        }
        if (!em.inited) {
            em = EnemyModel{};
            em.inited = true;
            em.prevSmallCd = e.skillCooldown;
            em.prevUltCd = e.ultimateCooldown;
            em.prevOnGround = e.onGround;
            em.aggression = 0.25f;
        } else {
            if (e.skillCooldown > em.prevSmallCd + 3) {
                em.smallCastTick = tick;
            }
            if (e.ultimateCooldown > em.prevUltCd + 3) {
                em.ultCastTick = tick;
            }
            if (e.onGround != 0 && em.prevOnGround == 0) {
                em.landTick = tick;
            }
            // 侵略性：朝我接近的速度 + 突进/蓄力跳等压迫动作的 EMA。
            float closing = 0.0f;
            const sf::Vec2 toSelf{selfPos.x - e.pos.x, selfPos.y - e.pos.y};
            const float d = sf::Length(toSelf);
            if (d > 1.0f && d < 700.0f) {
                const sf::Vec2 dir = toSelf / d;
                closing = sf::Dot(e.vel, dir);
            }
            float targetAgg = sf::Clamp((closing + 30.0f) / 180.0f, 0.0f, 1.0f);
            if (e.katanaRushTicks > 0 || e.jumpCharge > 0) {
                targetAgg = std::min(1.0f, targetAgg + 0.2f);
            }
            em.aggression += (targetAgg - em.aggression) * 0.02f;
            em.aggression = sf::Clamp(em.aggression, 0.0f, 1.0f);
            em.prevSmallCd = e.skillCooldown;
            em.prevUltCd = e.ultimateCooldown;
            em.prevOnGround = e.onGround;
        }
        // 我方上一次技能后的目标位移：判定命中或横向闪避习惯。
        if (em.castEvalTick >= 0 && tick >= em.castEvalTick) {
            const int ti = em.castTargetIndex;
            if (ti >= 0 && ti < sf::MAX_ACTORS) {
                const sf::Actor& victim = world.actors[ti];
                if (victim.active != 0 && victim.dead == 0) {
                    if (victim.hp < em.castTargetHp) {
                        ++em.castHits;
                    } else {
                        const sf::Vec2 disp{victim.pos.x - em.castOriginTargetPos.x,
                                            victim.pos.y - em.castOriginTargetPos.y};
                        const float lateral = disp.x * em.castDir.y - disp.y * em.castDir.x;
                        if (std::fabs(lateral) > 5.0f) {
                            const sf::Vec2 latDir{-em.castDir.y, em.castDir.x};
                            em.evadeVec += latDir * (lateral * 0.5f);
                            const float mag = sf::Length(em.evadeVec);
                            if (mag > 28.0f) {
                                em.evadeVec = em.evadeVec * (28.0f / mag);
                            }
                            ++em.evadeSamples;
                        }
                    }
                    ++em.castCount;
                    if (em.castCount >= 4) {
                        const float rate = static_cast<float>(em.castHits) /
                                           static_cast<float>(em.castCount);
                        if (rate < 0.25f) {
                            em.rangeBias = std::max(0.78f, em.rangeBias - 0.04f);
                        } else if (rate > 0.5f) {
                            em.rangeBias = std::min(1.08f, em.rangeBias + 0.02f);
                        }
                        if (em.castCount >= 12) {
                            em.castCount /= 2;
                            em.castHits /= 2;
                        }
                    }
                }
            }
            em.castEvalTick = -1;
            em.castTargetIndex = -1;
        }
    }
}

// --- 寻路入口、夹击队形与后撤选点 --------------------------------------------
float ComputeHoldDistance(const sf::World& world, const sf::Actor& self,
                          const EnemyModel* model) {
    float pref = std::max(38.0f, PreferredRange(self));
    if (IsRangedKind(self.weaponKind) && model != nullptr) {
        pref *= model->rangeBias;
    }
    float hold = pref;
    if (!IsRangedKind(self.weaponKind)) {
        const float armReach = std::max(4.0f, world.tune.armLen) *
                               sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f);
        const float wt = std::max(4.0f, sf::EffectiveWeaponTuning(self).length);
        float weaponLen = wt;
        if (self.ruyiStaffExtendTicks > 0) {
            weaponLen = std::max(weaponLen, self.ruyiStaffExtendLength);
        }
        hold = std::max(hold, (armReach + weaponLen) * 0.72f + 13.0f);
    }
    return hold;
}

int StandingDynamicEntity(const sf::World& world, const sf::Actor& self, int tick) {
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        if (entity.type != sf::MAP_ENTITY_MOVING_PLATFORM &&
            entity.type != sf::MAP_ENTITY_ROTATING_BOARD) {
            continue;
        }
        if (IsStandingOnDynamic(world, self, i, tick)) {
            return i;
        }
    }
    return -1;
}

int FindStartNavNode(const sf::World& world, const NavGraph& graph, const sf::Actor& self,
                     int tick) {
    int best = -1;
    if (self.onGround != 0) {
        // 先看是否站在动态平台上（移动平台/旋转板）。
        const int standingEntity = StandingDynamicEntity(world, self, tick);
        if (standingEntity >= 0) {
            for (int i = graph.staticCount; i < graph.count; ++i) {
                if (graph.dynEntity[i] == standingEntity) {
                    return i;
                }
            }
        }
        float bestScore = 1.0e30f;
        for (int i = 0; i < graph.staticCount; ++i) {
            const float cy = NavNodeY(graph.ty[i]);
            const float cx = NavNodeX(graph.tx[i]);
            const float dy = std::fabs(cy - self.pos.y);
            const float dx = std::fabs(cx - self.pos.x);
            if (dy > 20.0f || dx > 42.0f) {
                continue;
            }
            const float score = dx + dy * 0.5f;
            if (score < bestScore) {
                bestScore = score;
                best = i;
            }
        }
        return best;
    }
    // 空中：选择当前位置下方/附近最近的节点（含动态平台当前相位位置）。
    float bestDistSq = 1.0e30f;
    for (int i = 0; i < graph.count; ++i) {
        const sf::Vec2 p = NodePosAt(world, graph, i, tick);
        if (p.y > self.pos.y + 12.0f) {
            continue;
        }
        const float dx = p.x - self.pos.x;
        const float dy = p.y - self.pos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            best = i;
        }
    }
    return best;
}

// 在目标点附近挑选效用最高的若干落点（位置控制度 - 危险度 - 拥挤度），
// 依次尝试 A*，返回第一条可达路径（包含起点作为 steps[0]）。
bool PlanRouteToDesired(const sf::World& world, const NavGraph& graph, int startNode,
                        int selfIndex, const sf::Actor& self, const sf::Actor& target,
                        sf::Vec2 desired, float preferredRange, PathResult& out) {
    struct GoalCandidate {
        int node = -1;
        float score = 1.0e30f;
    };
    constexpr int kGoalCandidates = 6;
    GoalCandidate candidates[kGoalCandidates];
    const float feetY = 0.0f;
    (void)feetY;
    for (int i = 0; i < graph.staticCount; ++i) {
        const sf::Vec2 nodePos{NavNodeX(graph.tx[i]), NavNodeY(graph.ty[i])};
        const float dx = nodePos.x - desired.x;
        const float dy = nodePos.y - desired.y;
        float score = dx * dx + dy * dy * 1.15f;
        const float danger = DangerAt(world, selfIndex, nodePos, world.tick);
        score += danger * 3400.0f;
        const float control =
            ControlAt(world, selfIndex, nodePos, target, preferredRange, world.tick);
        score -= control * 1800.0f;
        // 不与玩家/队友站位重合，避免多 Bot 叠在同一格。
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (j == selfIndex) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            if (other.active == 0 || other.dead != 0) {
                continue;
            }
            if (std::fabs(nodePos.x - other.pos.x) < 28.0f &&
                std::fabs(nodePos.y - other.pos.y) < 28.0f) {
                score += 120.0f * 120.0f;
            }
        }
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
        if (FindNavPathAStar(world, graph, startNode, candidates[k].node, selfIndex, arc,
                             world.tick, out)) {
            return true;
        }
    }
    (void)self;
    return false;
}

bool PlanRouteToPoints(const sf::World& world, const NavGraph& graph, int startNode,
                       int selfIndex, const sf::Actor& self, const sf::Actor& target,
                       const sf::Vec2* desiredPoints, int desiredCount, float preferredRange,
                       PathResult& out) {
    for (int i = 0; i < desiredCount; ++i) {
        if (PlanRouteToDesired(world, graph, startNode, selfIndex, self, target,
                               desiredPoints[i], preferredRange, out)) {
            return true;
        }
    }
    return false;
}

struct FormationInfo {
    int side = 1;
    int rank = 0;
    int total = 1;
    bool isCrosser = false;
    bool hasUpper = false;
    bool upperAssigned = false;
    sf::Vec2 desired[2] = {};
    int desiredCount = 0;
    sf::Vec2 primaryGoal{};
    float holdDist = 40.0f;
    bool atFlank = false;
};

// 夹击侧分配与站位：同侧聚集时只让最靠近目标的 Bot 跨到空侧；3 个 Bot 时
// 第三个优先去目标上方平台。侧位点再由寻路候选（控制度 - 危险度）优化。
void ComputeFormation(const sf::World& world, const NavGraph& graph, BotState& s,
                      int selfIndex, int targetIndex, const sf::Actor& self,
                      const sf::Actor& target, FormationInfo& info) {
    info = FormationInfo{};
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS || targetIndex < 0 ||
        targetIndex >= sf::MAX_ACTORS) {
        return;
    }
    const EnemyModel* targetModel = &s.enemies[targetIndex];
    info.holdDist = ComputeHoldDistance(world, self, targetModel);
    s.holdDistance = info.holdDist;

    // 同阵营存活角色名次（按槽位固定顺序，所有 Bot 视角一致）。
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
    info.rank = rank;
    info.total = total;
    s.flankRank = rank;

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
        float bestDist = 1.0e30f;
        for (int k = 0; k < rosterCount; ++k) {
            if (rawSide[k] == emptySide || rawSide[k] == 0) {
                continue;
            }
            const float dist = std::fabs(world.actors[roster[k]].pos.x - target.pos.x);
            if (dist < bestDist || (dist == bestDist && roster[k] < roster[crosserIndex])) {
                bestDist = dist;
                crosserIndex = k;
            }
        }
        if (crosserIndex < 0) {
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
                side = ((rank % 2) == 0) ? -1 : 1;
            }
        }
    }
    if (side == 0) {
        side = 1;
    }
    s.flankSide = side;
    info.side = side;
    info.isCrosser = isCrosser;

    float dist = info.holdDist;
    if (total >= 3 && rank >= 2) {
        dist *= 1.35f;
    }
    const float marginX = sf::ACTOR_HALF_W + 8.0f;
    const float maxX = std::max(marginX, static_cast<float>(world.map.width * sf::TILE_SIZE) - marginX);
    const float sideX = sf::Clamp(target.pos.x + static_cast<float>(side) * dist, marginX, maxX);
    const sf::Vec2 fallbackDesired{sideX, target.pos.y};

    if (total >= 3 && rank >= 2 && !isCrosser) {
        // 第三个 Bot 优先寻找目标上方的高台格点（上方夹击位）。
        int upper = -1;
        float upperScore = 1.0e30f;
        for (int i = 0; i < graph.staticCount; ++i) {
            const sf::Vec2 nodePos{NavNodeX(graph.tx[i]), NavNodeY(graph.ty[i])};
            const float dx = nodePos.x - target.pos.x;
            const float dy = nodePos.y - target.pos.y;
            if (dy < 48.0f || dy > 165.0f || std::fabs(dx) > 150.0f) {
                continue;
            }
            float score = dx * dx + (dy - 96.0f) * (dy - 96.0f);
            score += DangerAt(world, selfIndex, nodePos, world.tick) * 2200.0f;
            score -= ControlAt(world, selfIndex, nodePos, target, info.holdDist, world.tick) * 1200.0f;
            for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                if (j == selfIndex) {
                    continue;
                }
                const sf::Actor& other = world.actors[j];
                if (other.active == 0 || other.dead != 0) {
                    continue;
                }
                if (std::fabs(nodePos.x - other.pos.x) < 28.0f &&
                    std::fabs(nodePos.y - other.pos.y) < 28.0f) {
                    score += 120.0f * 120.0f;
                }
            }
            if (score < upperScore) {
                upperScore = score;
                upper = i;
            }
        }
        if (upper >= 0) {
            const sf::Vec2 upperPos{NavNodeX(graph.tx[upper]), NavNodeY(graph.ty[upper])};
            info.hasUpper = true;
            info.upperAssigned = true;
            info.desired[info.desiredCount++] = upperPos;
            s.flankSide = (upperPos.x < target.pos.x - 4.0f)
                              ? -1
                              : ((upperPos.x > target.pos.x + 4.0f) ? 1 : side);
            info.desired[info.desiredCount++] = fallbackDesired;
        } else {
            info.desired[info.desiredCount++] = fallbackDesired;
        }
    } else {
        info.desired[info.desiredCount++] = fallbackDesired;
    }
    info.primaryGoal = info.desired[0];
    s.pathDesiredX = info.primaryGoal.x;
    s.pathDesiredY = info.primaryGoal.y;

    // 是否已经在分配的侧翼/上方位附近：用于 Flank 与交战意图的效用权衡。
    const float dxT = self.pos.x - target.pos.x;
    const float dyT = self.pos.y - target.pos.y;
    const float distT = std::sqrt(dxT * dxT + dyT * dyT);
    const bool onSide = (dxT * static_cast<float>(info.side)) >= info.holdDist * 0.35f;
    const bool nearGoal = sf::Length(sf::Vec2{self.pos.x - info.primaryGoal.x,
                                              self.pos.y - info.primaryGoal.y}) <= 80.0f;
    const bool nearCombat = onSide && distT <= info.holdDist + 70.0f && std::fabs(dyT) <= 75.0f;
    if (info.upperAssigned) {
        info.atFlank = nearGoal ||
                       (self.pos.y > target.pos.y + 34.0f && std::fabs(dxT) <= 170.0f);
    } else {
        info.atFlank = onSide && (nearGoal || nearCombat);
    }
}

bool PickRetreatPoint(const sf::World& world, const NavGraph& graph, const BotState& s,
                      int selfIndex, const sf::Actor& self, const sf::Actor& target, int tick,
                      sf::Vec2& outPoint) {
    float bestScore = -1.0e30f;
    bool found = false;
    const sf::Vec2 away = sf::Normalize(self.pos - target.pos);
    const float distSelfTarget = sf::Length(self.pos - target.pos);
    for (int i = 0; i < graph.staticCount; ++i) {
        const sf::Vec2 nodePos{NavNodeX(graph.tx[i]), NavNodeY(graph.ty[i])};
        const sf::Vec2 toNode = nodePos - self.pos;
        const float dSelf = sf::Length(toNode);
        if (dSelf < 44.0f || dSelf > 340.0f) {
            continue;
        }
        const float danger = DangerAt(world, selfIndex, nodePos, tick);
        float score = -1.55f * danger;
        score -= (dSelf / 340.0f) * 0.35f;
        const float dTarget = sf::Length(nodePos - target.pos);
        if (dTarget < 42.0f) {
            continue;
        }
        if (dSelf > 1e-3f) {
            score += sf::Dot(toNode / dSelf, away) * 0.35f;
        }
        score += sf::Clamp((dTarget - distSelfTarget) / 200.0f, -0.2f, 0.4f) * 0.20f;
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) {
                continue;
            }
            const sf::Actor& mate = world.actors[j];
            if (std::fabs(mate.pos.x - nodePos.x) < 64.0f &&
                std::fabs(mate.pos.y - nodePos.y) < 64.0f) {
                score -= 0.45f;
            }
        }
        if (score > bestScore) {
            bestScore = score;
            outPoint = nodePos;
            found = true;
        }
    }
    (void)s;
    return found;
}

void AdvancePathIndex(const sf::World& world, BotState& s, int tick, const sf::Actor& self) {
    bool arrivedAny = false;
    while (s.pathCount > 0 && s.pathIndex < s.pathCount) {
        const BotPathStep& step = s.path[s.pathIndex];
        bool arrived = false;
        if (step.kind == 0) {
            const float nx = NavNodeX(step.tx);
            const float ny = NavNodeY(step.ty);
            arrived = self.onGround != 0 &&
                      std::fabs(self.pos.x - nx) <= kPathWaypointTolerance &&
                      std::fabs(self.pos.y - ny) <= kPathWaypointTolerance + 4.0f;
        } else {
            arrived = IsStandingOnDynamic(world, self, step.dynEntity, tick);
        }
        if (arrived) {
            ++s.pathIndex;
            arrivedAny = true;
        } else {
            break;
        }
    }
    if (arrivedAny) {
        s.pathIndexTick = tick;
    }
}

// 目标破绽窗口（惩罚窗口）评分：用于抓后摇/确反/大招纪律。
float ComputeVulnerability(const sf::World& world, const sf::Actor& self,
                           const sf::Actor& target, const EnemyModel& em, int tick) {
    float v = 0.0f;
    if (target.jumpCharge > 0) {
        v += 0.35f; // 蓄力跳期间原地不动
    }
    if (target.weaponThrown != 0) {
        v += 0.25f; // 武器离手，近身/技能空窗
    }
    if (target.onGround == 0) {
        if (target.vel.y < 10.0f) {
            v += 0.18f; // 下落阶段落点可预测
        }
        v += 0.08f;
    }
    if (target.onGround != 0 && tick - em.landTick >= 0 && tick - em.landTick <= 16) {
        const float remain = 1.0f - static_cast<float>(tick - em.landTick) / 16.0f;
        v += 0.30f * sf::Clamp(remain, 0.0f, 1.0f);
    }
    if (target.pose.bodyTipping != 0 || std::fabs(target.pose.bodyAngle) > 0.35f) {
        v += 0.25f; // 重心失衡/翻滚边缘
    }
    if (tick - em.smallCastTick <= 16) {
        v += 0.16f;
    }
    if (tick - em.ultCastTick <= 26) {
        v += 0.20f;
    }
    // 踩弹簧被弹射：抛物线确定，是远程预判的必中窗口。
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPRING) {
            continue;
        }
        if (sf::MapEntityOverlapsBox(entity, target.pos,
                                     sf::Vec2{sf::ACTOR_HALF_W + 4.0f, sf::ACTOR_HALF_H + 4.0f}) &&
            sf::Length(target.vel) > 180.0f) {
            v += 0.25f;
            break;
        }
    }
    // 前摇/空挥/发呆/背对：根据可观察的按键与武器姿态近似“没在防我”。
    const sf::Vec2 toSelf = sf::Normalize(self.pos - target.pos);
    const uint8_t dirMask = static_cast<uint8_t>(
        sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
    const bool directionalHeld = (target.prevButtons & dirMask) != 0;
    const sf::Vec2 aim = ButtonsAimDir(target.prevButtons, target.facing);
    const bool aimingAtUs = directionalHeld && sf::Dot(aim, toSelf) > 0.5f;
    if (!aimingAtUs) {
        v += 0.20f;
    }
    const sf::Vec2 poseDir{std::cos(target.weaponPose.angle), std::sin(target.weaponPose.angle)};
    const bool weaponPointsAtUs = sf::Dot(poseDir, toSelf) > 0.3f;
    if (!weaponPointsAtUs && target.weaponThrown == 0) {
        v += 0.08f;
    }
    if (!directionalHeld && target.onGround != 0) {
        v += 0.18f;
    }
    if (tick - target.lastHurtTick >= 0 && tick - target.lastHurtTick <= 10) {
        v += 0.12f;
    }
    if ((self.pos.x - target.pos.x) * static_cast<float>(target.facing) < -6.0f) {
        v += 0.10f;
    }
    return sf::Clamp(v, 0.0f, 1.2f);
}

struct SkillEvalResult {
    bool available = false;
    bool conditionOk = false;
    bool lethal = false;
    float connectProb = 0.0f;
    float utility = -1.0e9f;
};

// 单个技能期望效用：P(命中) × 收益 − 暴露风险 − 机会成本（含大招纪律）。
SkillEvalResult EvaluateOneSkill(const sf::World& world, const BotState& s, int tick,
                                 const sf::Actor& self, const sf::Actor& target,
                                 int targetIndex, uint8_t buttons, uint8_t intent,
                                 bool ultimate, bool useSkills) {
    SkillEvalResult res{};
    if (!useSkills) {
        return res;
    }
    const int cooldown = ultimate ? self.ultimateCooldown : self.skillCooldown;
    res.available = cooldown <= 2 && self.weaponThrown == 0;
    if (!res.available) {
        return res;
    }
    res.conditionOk = ultimate ? UltimateSkillConditionMet(self, target, buttons)
                               : SmallSkillConditionMet(world, self, target, buttons);
    if (!res.conditionOk) {
        return res;
    }
    const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, ultimate);
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const sf::Vec2 aimDir = ButtonsAimDir(buttons, self.facing);
    float leadTicks = SkillTravelTicks(self.weaponKind, ultimate, dist);
    if (intent == INTENT_ZONE) {
        leadTicks += 2.0f;
    }
    const EnemyModel& em = s.enemies[targetIndex];
    const float p = EstimateSkillConnect(world, self, target, aimDir, prof, leadTicks, &em);
    res.connectProb = p;
    if (p <= 0.01f) {
        return res;
    }
    const int dmg = ultimate ? UltimateSkillDamageEstimate(self) : SmallSkillDamageEstimate(self);
    const bool lethal = target.hp <= dmg;
    res.lethal = lethal;
    float value = static_cast<float>(dmg);
    if (lethal) {
        value += 15.0f; // 确杀价值远高于普通消耗
    }
    // 击退到地刺/平台边缘的额外收益（把地形当武器）。
    float hazardBonus = 0.0f;
    {
        const sf::Vec2 ahead{target.pos.x + aimDir.x * 44.0f, target.pos.y + aimDir.y * 44.0f};
        if (ActorBoxHitsSpikeAt(world, ahead.x, ahead.y, 2.0f)) {
            hazardBonus += 3.5f;
        } else {
            const float feet = target.pos.y - sf::ACTOR_HALF_H;
            if (!HasGroundSupport(world, target.pos.x + aimDir.x * 48.0f, feet, 18.0f, tick,
                                  true)) {
                hazardBonus += 1.8f;
            }
        }
    }
    const float hpFrac = sf::Clamp(static_cast<float>(self.hp) /
                                       static_cast<float>(std::max(1, self.maxHp)),
                                   0.0f, 1.0f);
    const float lowSelf = sf::Clamp((0.50f - hpFrac) / 0.50f, 0.0f, 1.0f);
    const bool selfDefense = lowSelf >= 0.15f && dist < 280.0f;
    float opportunityCost = 0.0f;
    if (!ultimate) {
        const int cd = std::max(1, self.weaponSkills.skillCooldownTicks);
        opportunityCost = 0.30f + 0.0015f * static_cast<float>(std::max(0, cd - 60));
    } else {
        if (intent == INTENT_RETREAT && !selfDefense && !lethal) {
            return res;
        }
        opportunityCost = lethal ? 0.20f : (selfDefense ? 0.30f : 0.35f);
    }
    float exposure = (1.0f - hpFrac) * (ultimate ? 0.70f : 0.60f);
    if (target.ultimateCooldown <= 6 && dist < 240.0f) {
        exposure += 0.45f;
    }
    if (target.skillCooldown <= 6 && dist < 90.0f) {
        exposure += 0.25f;
    }
    if (intent == INTENT_RETREAT && !ultimate) {
        exposure += 1.20f;
    }
    res.utility = p * value + hazardBonus - exposure * kRiskWeight - opportunityCost;
    return res;
}

void EvaluateSkillCasts(const sf::World& world, const BotState& s, int tick, int selfIndex,
                        int targetIndex, uint8_t intent, uint8_t buttons, bool useSkills,
                        bool* outSmall, bool* outUlt) {
    *outSmall = false;
    *outUlt = false;
    if (!useSkills || targetIndex < 0 || targetIndex >= sf::MAX_ACTORS) {
        return;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    if (self.active == 0 || self.dead != 0 || target.active == 0 || target.dead != 0) {
        return;
    }
    const SkillEvalResult small =
        EvaluateOneSkill(world, s, tick, self, target, targetIndex, buttons, intent,
                         false, useSkills);
    const SkillEvalResult ult =
        EvaluateOneSkill(world, s, tick, self, target, targetIndex, buttons, intent,
                         true, useSkills);
    constexpr float kSmallCastThreshold = 0.20f;
    constexpr float kUltCastThreshold = 0.05f;
    *outSmall = small.available && small.conditionOk && small.utility >= kSmallCastThreshold;
    *outUlt = ult.available && ult.conditionOk && ult.utility >= kUltCastThreshold;
}

// --- 路径规划缓存与每 tick 移动按键选择 ----------------------------------------
// 复用未过期且目标未大幅移动的路径；否则从起点重新跑时空调度 A*。
bool EnsureRoute(const sf::World& world, const NavGraph& graph, BotState& s, int tick,
                 int selfIndex, int intent, int targetIndex, const sf::Vec2* desiredPoints,
                 int desiredCount, float preferredRange) {
    if (desiredCount <= 0) {
        return false;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    const sf::Vec2 desired = desiredPoints[0];

    if (s.pathCount > 0 && s.pathIndex < s.pathCount && s.pathTarget == targetIndex &&
        s.pathIntent == intent && tick < s.pathReplanTick) {
        const float ddx = desired.x - s.pathDesiredX;
        const float ddy = desired.y - s.pathDesiredY;
        if (ddx * ddx + ddy * ddy <= 68.0f * 68.0f) {
            return true;
        }
    }
    // 已经到达同一目标且目标未明显移动：不再重复寻路，让执行层切换为交战/走位。
    if (s.pathCount > 0 && s.pathIndex >= s.pathCount && s.pathTarget == targetIndex &&
        s.pathIntent == intent && tick - s.pathFinishTick <= 110) {
        const float ddx = desired.x - s.pathDesiredX;
        const float ddy = desired.y - s.pathDesiredY;
        if (ddx * ddx + ddy * ddy <= 75.0f * 75.0f) {
            return false;
        }
    }

    const int startNode = FindStartNavNode(world, graph, self, tick);
    s.pathDesiredX = desired.x;
    s.pathDesiredY = desired.y;
    s.pathTarget = targetIndex;
    s.pathIntent = intent;
    if (startNode < 0) {
        s.pathCount = 0;
        s.pathIndex = 0;
        s.pathPlannedTick = tick;
        s.pathReplanTick = tick + 24;
        return false;
    }
    PathResult result{};
    if (!PlanRouteToPoints(world, graph, startNode, selfIndex, self, target, desiredPoints,
                           desiredCount, preferredRange, result)) {
        s.pathCount = 0;
        s.pathIndex = 0;
        s.pathPlannedTick = tick;
        s.pathReplanTick = tick + 30;
        return false;
    }
    const int count = std::min(result.count, kPathMaxSteps);
    s.pathCount = count;
    for (int i = 0; i < count; ++i) {
        s.path[i] = result.steps[i];
    }
    s.pathPlannedTick = tick;
    s.pathIndexTick = tick;
    s.pathReplanTick = tick + 24 + static_cast<int>(NextRandom(s.rng) % 13u);
    s.pathFinishNotified = false;
    if (count > 0) {
        const BotPathStep& last = s.path[count - 1];
        if (last.kind == 0) {
            s.pathGoalX = NavNodeX(last.tx);
            s.pathGoalY = NavNodeY(last.ty);
        } else {
            const sf::Vec2 goalPos =
                DynamicNodeCenterAt(world, last.dynEntity, result.arriveTick);
            s.pathGoalX = goalPos.x;
            s.pathGoalY = goalPos.y;
        }
    }
    s.pathIndex = (count > 1) ? 1 : count;
    AdvancePathIndex(world, s, tick, self);
    if (s.pathIndex >= s.pathCount) {
        s.pathFinishTick = tick;
        return false;
    }
    return true;
}

struct ButtonGoal {
    sf::Vec2 moveDir{}; // 期望移动方向（世界坐标，归一化）
    float moveWeight = 0.0f;
    sf::Vec2 aimDir{}; // 期望瞄准方向（世界坐标，归一化）
    float aimWeight = 0.85f;
    bool castPriority = false; // 技能可用且在射程内时，候选按键额外奖励对准目标
};

// 对 9 个候选按键（含原地）做轻量效用打分：瞄准贴合度 + 移动贴合度 + 施法对准
// − 地刺/边缘/撞墙/危险区域 − 队友安全，选出本决策的基础方向键。
uint8_t ChooseBaseButtons(const sf::World& world, BotState& s, int tick, int selfIndex,
                          const sf::Actor& target, const ButtonGoal& goal) {
    const sf::Actor& self = world.actors[selfIndex];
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
    const float dxT = target.pos.x - self.pos.x;
    const float dyT = target.pos.y - self.pos.y;
    const float distT = std::sqrt(dxT * dxT + dyT * dyT);
    bool skillReadyInRange = false;
    if ((self.skillCooldown <= 2 || self.ultimateCooldown <= 2) && self.weaponThrown == 0) {
        float maxRange = 0.0f;
        if (self.skillCooldown <= 2) {
            const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, false);
            if (prof.valid) {
                maxRange = std::max(maxRange, prof.ring ? prof.ringMax : prof.maxAlong);
            }
        }
        if (self.ultimateCooldown <= 2) {
            const SkillRangeProfile prof = GetSkillProfile(self.weaponKind, true);
            if (prof.valid) {
                maxRange = std::max(maxRange, prof.ring ? prof.ringMax : prof.maxAlong);
            }
        }
        skillReadyInRange = distT <= maxRange + 30.0f;
    }
    const float dangerHere = DangerAt(world, selfIndex, self.pos, tick);
    const float feet = self.pos.y - sf::ACTOR_HALF_H;
    const bool oneWaySupport = OnOneWaySupport(world, self);
    const bool spikeBelow = SpikeBelowActor(world, self);
    const float allySpacing =
        std::min(245.0f, std::max(4.0f, world.tune.armLen) *
                                 sf::Clamp(world.tune.armAimReach, 0.2f, 1.2f) +
                             std::max(4.0f, sf::EffectiveWeaponTuning(self).length) +
                             std::max(0.0f, self.weaponTuning.collisionRadius) + 60.0f);
    const sf::Vec2 facingDir{static_cast<float>(self.facing >= 0 ? 1 : -1), 0.0f};

    uint8_t bestButtons = 0;
    float bestScore = -1.0e30f;
    for (uint8_t bits : kCandidates) {
        // 地面按 W 是蓄力跳/向上瞄准：仅当目标明显高于自己(需要抬枪/仰射)时才允许 UP，
        // 且队友贴近时不抬臂朝上挥砍(摆动弧线会刮到身边队友)。
        if (self.onGround != 0 && (bits & sf::BTN_UP) != 0) {
            if (target.pos.y <= self.pos.y + 24.0f) {
                continue;
            }
            bool closeAllyForUp = false;
            for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                if (!IsSameTeamAlive(world, selfIndex, j)) {
                    continue;
                }
                const sf::Actor& other = world.actors[j];
                const float ddx = other.pos.x - self.pos.x;
                const float ddy = other.pos.y - self.pos.y;
                if (ddx * ddx + ddy * ddy < allySpacing * allySpacing) {
                    closeAllyForUp = true;
                    break;
                }
            }
            if (closeAllyForUp) {
                continue;
            }
        }
        const int axisX = ((bits & sf::BTN_RIGHT) != 0 ? 1 : 0) -
                          ((bits & sf::BTN_LEFT) != 0 ? 1 : 0);
        const int axisY = ((bits & sf::BTN_UP) != 0 ? 1 : 0) -
                          ((bits & sf::BTN_DOWN) != 0 ? 1 : 0);
        const bool hasDir = (axisX != 0 || axisY != 0);
        const sf::Vec2 aim = ButtonsAimDir(bits, self.facing);
        float aimDot = 0.0f;
        if (hasDir) {
            aimDot = sf::Dot(aim, goal.aimDir);
        } else {
            aimDot = sf::Dot(facingDir, goal.aimDir) * 0.35f;
        }
        float score = goal.aimWeight * aimDot;
        if (hasDir) {
            sf::Vec2 moveVec{};
            if (self.onGround != 0) {
                moveVec = {static_cast<float>(axisX), 0.0f};
            } else {
                moveVec = aim;
            }
            score += goal.moveWeight * sf::Dot(moveVec, goal.moveDir);
            if (goal.castPriority && skillReadyInRange) {
                score += 0.52f * std::max(0.0f, aimDot);
            }
        } else {
            score -= 0.04f;
        }

        // 地面危险：按 S 在单向平台上会下落；下方有地刺时禁止。
        if (self.onGround != 0 && axisY < 0) {
            if (spikeBelow) {
                score -= 100.0f;
            } else if (oneWaySupport) {
                score -= 35.0f;
            }
        }
        // 前方撞墙/踏入地刺/离开安全地面。
        if (self.onGround != 0 && axisX != 0) {
            const float nextX = self.pos.x + static_cast<float>(axisX) * 18.0f;
            if (ActorBodyBlockedAt(world, self, nextX, self.pos.y)) {
                score -= 1.4f * std::max(0.25f, goal.moveWeight + 0.15f);
            }
            if (ActorBoxHitsSpikeAt(world, nextX, self.pos.y, 2.0f)) {
                score -= 100.0f;
            }
            if (ActorBoxHitsSpringAt(world, nextX, self.pos.y, 2.0f)) {
                score -= 8.0f;
            }
            if (!HasGroundSupport(world, nextX, feet, 12.0f, tick, true)) {
                const float supportTop =
                    FindTopSupportBelow(world, nextX, feet - 2.0f, feet - 260.0f);
                if (supportTop <= -1.0e20f) {
                    score -= 30.0f;
                } else {
                    const float drop = feet - supportTop;
                    if (drop > 16.0f) {
                        // 不允许随意走下平台；路径下落由执行层专门处理。
                        score -= 1.6f;
                    }
                    if (ActorBoxHitsSpikeAt(world, nextX, supportTop + sf::ACTOR_HALF_H, 1.0f)) {
                        score -= 100.0f;
                    }
                }
            }
            // 虫洞可以在执行层跳过去，候选评分不再把它当墙（否则会在虫洞前原地停住）。
            float nextDanger = DangerAt(world, selfIndex,
                                        sf::Vec2{nextX, self.pos.y}, tick);
            if (ActorBoxHitsWormholeAt(world, nextX, self.pos.y, 0.0f)) {
                nextDanger -= 1.10f;
            }
            if (nextDanger > dangerHere + 0.08f) {
                score -= (nextDanger - dangerHere) * 1.9f;
            }
        }

        // 队友保护：不让候选瞄准/移动扫到或贴近队友（执行层还会做硬兜底）。
        if (WeaponAimThreatensTeammate(world, selfIndex, aim)) {
            score -= 20.0f;
        }
        sf::Vec2 moveVecForAlly{};
        if (hasDir) {
            if (self.onGround != 0) {
                moveVecForAlly = {static_cast<float>(axisX), 0.0f};
            } else {
                moveVecForAlly = aim;
            }
        }
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, selfIndex, j)) {
                continue;
            }
            const sf::Actor& other = world.actors[j];
            const float ddx = other.pos.x - self.pos.x;
            const float ddy = other.pos.y - self.pos.y;
            const float d2 = ddx * ddx + ddy * ddy;
            if (d2 >= allySpacing * allySpacing || d2 < 1e-4f) {
                continue;
            }
            const float d = std::sqrt(d2);
            const float dot = sf::Dot(moveVecForAlly, sf::Vec2{ddx / d, ddy / d});
            if (dot > 0.12f) {
                score -= (0.8f + 0.5f * goal.moveWeight) * dot;
            }
        }
        if (score > bestScore + 1.0e-4f) {
            bestScore = score;
            bestButtons = bits;
        }
    }
    (void)s;
    return bestButtons;
}

// 路径跟随时的基础方向（供队列动作占位；真正每 tick 修正由执行层 PathSteer 完成）。
uint8_t PathBaseButtons(const sf::World& world, const BotState& s, int tick,
                        const sf::Actor& self) {
    if (s.pathCount <= 0 || s.pathIndex >= s.pathCount) {
        return 0;
    }
    const BotPathStep& step = s.path[s.pathIndex];
    float targetX = 0.0f;
    if (step.edge == kPathEdgeJump && s.pathIndex > 0) {
        const BotPathStep& prev = s.path[s.pathIndex - 1];
        const sf::Vec2 p = prev.kind == 0
                               ? sf::Vec2{NavNodeX(prev.tx), NavNodeY(prev.ty)}
                               : DynamicNodeCenterAt(world, prev.dynEntity, tick);
        targetX = p.x;
    } else if (step.kind == 0) {
        targetX = NavNodeX(step.tx);
    } else {
        targetX = DynamicNodeCenterAt(world, step.dynEntity, tick).x;
    }
    const float dx = targetX - self.pos.x;
    if (dx > 4.0f) {
        return sf::BTN_RIGHT;
    }
    if (dx < -4.0f) {
        return sf::BTN_LEFT;
    }
    return 0;
}

// --- 效用决策：候选意图打分 + 承诺/迟滞切换 -----------------------------------
void EnqueueAction(BotState& s, const PendingAction& action) {
    if (s.queueCount >= kActionQueueSize) {
        s.queueHead = (s.queueHead + 1) % kActionQueueSize;
        --s.queueCount;
    }
    const int tail = (s.queueHead + s.queueCount) % kActionQueueSize;
    s.queue[tail] = action;
    ++s.queueCount;
}

void BuildAction(const sf::World& world, const NavGraph& graph, BotState& s, int tick,
                 int selfIndex, int targetIndex, int intent, const FormationInfo& form,
                 float dangerNow, float vulnerability, bool ranged, float aimNoise, int useSkills,
                 uint8_t* outButtons, bool* outSmall, bool* outUlt) {
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& target = world.actors[targetIndex];
    const EnemyModel& em = s.enemies[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    *outButtons = 0;
    *outSmall = false;
    *outUlt = false;
    (void)dangerNow;
    (void)vulnerability;

    // 八向按键同时控制普通攻击和其他攻击：技能可用时按飞行时间预判瞄准，
    // 技能在冷却中给一个适中的前摇提前量。
    auto AimAtTarget = [&]() -> sf::Vec2 {
        float leadTicks = 5.0f;
        if (self.skillCooldown <= 2) {
            leadTicks = SkillTravelTicks(self.weaponKind, false, dist);
        } else if (self.ultimateCooldown <= 2) {
            leadTicks = SkillTravelTicks(self.weaponKind, true, dist);
        }
        if (intent == INTENT_ZONE) {
            leadTicks += 2.0f;
        }
        const sf::Vec2 aimPoint = PredictTargetPos(world, self, target, leadTicks, &em);
        float angle = std::atan2(aimPoint.y - self.pos.y, aimPoint.x - self.pos.x);
        const float noiseMag =
            aimNoise * (0.70f + 0.55f * sf::Clamp(dist / 360.0f, 0.0f, 1.0f)) *
            (1.0f - 0.45f * sf::Clamp(s.focusTicks / 90.0f, 0.0f, 1.0f));
        if (noiseMag > 1.0e-4f) {
            angle += (Random01(s.rng) * 2.0f - 1.0f) * noiseMag;
        }
        return {std::cos(angle), std::sin(angle)};
    };

    ButtonGoal goal{};
    goal.aimDir = AimAtTarget();
    goal.aimWeight = 0.85f;
    bool followPath = false;

    // 直接交战/缠斗走位（Engage/Punish/Finish 以及 Flank 已经到位时的兜底）。
    auto SetupDirectCombat = [&]() {
        const float desiredHold = form.holdDist * ((intent == INTENT_PUNISH || intent == INTENT_FINISH)
                                                      ? 0.86f
                                                      : 1.0f);
        const sf::Vec2 radial = sf::Normalize(target.pos - self.pos);
        // 远程保持一定安全距离，但不一进入射程就频繁后撤转向导致无法瞄准：
        // 只有贴得过近时才退，其余距离站稳八向瞄准输出。
        const float minHold =
            ranged ? std::max(46.0f, desiredHold * 0.62f) : (desiredHold - 14.0f);
        if (dist > desiredHold + 8.0f) {
            goal.moveDir = radial;
            goal.moveWeight = 1.0f;
            goal.aimWeight = 0.90f;
        } else if (dist < minHold) {
            const sf::Vec2 back{-radial.x, -radial.y};
            const int backDirX = (back.x >= 0.0f) ? 1 : -1;
            if (!ranged && self.onGround != 0 && !HasBackpedalRoom(world, self, backDirX)) {
                goal.moveDir = {0.0f, 0.0f};
                goal.moveWeight = 0.12f;
                goal.aimWeight = 1.0f;
            } else {
                goal.moveDir = back;
                goal.moveWeight = ranged ? 1.15f : 1.0f;
                goal.aimWeight = ranged ? 0.50f : 0.78f;
            }
        } else {
            // 在射程内站稳瞄准（地面按键同时决定移动和瞄准，横移会让枪口偏离目标）。
            goal.moveDir = {0.0f, 0.0f};
            goal.moveWeight = 0.05f;
            goal.aimWeight = 1.05f;
        }
        goal.castPriority = true;
    };

    const bool closeForDirect =
        dist <= form.holdDist + 95.0f && std::fabs(dy) <= 92.0f;
    // 前方有挡路且跳不过去的宽地刺/顶板时，不绕平台长途跋涉，直接走过去停在安全距离
    // 用普通射击/技能打（和默认 Bot 的宽刺规则一致）。
    bool wideSpikeBlocks = false;
    if (self.onGround != 0 && std::fabs(dx) > 8.0f) {
        const int dirToTarget = (dx > 0.0f) ? 1 : -1;
        const float maxScan = std::min(520.0f, std::fabs(dx) + 48.0f);
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        float spanMin = 1.0e9f;
        float spanMax = -1.0e9f;
        for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
            const sf::MapEntity& entity = world.map.entities[i];
            if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
                continue;
            }
            if (entity.max.y <= feet + 2.0f || entity.min.y >= self.pos.y + sf::ACTOR_HALF_H) {
                continue; // 只考虑与角色站立高度重叠的贴地/挡路地刺
            }
            const float aheadNear = (dirToTarget > 0)
                                        ? (entity.min.x - self.pos.x)
                                        : (self.pos.x - entity.max.x);
            const float aheadFar = (dirToTarget > 0)
                                       ? (entity.max.x - self.pos.x)
                                       : (self.pos.x - entity.min.x);
            if (aheadFar < 4.0f || aheadNear > maxScan) {
                continue;
            }
            spanMin = std::min(spanMin, std::min(aheadNear, aheadFar));
            spanMax = std::max(spanMax, std::max(aheadNear, aheadFar));
        }
        if (spanMax > spanMin) {
            const float maxJumpSpan = EstimateJumpArc(world).reach * 0.75f;
            if (spanMax - spanMin > maxJumpSpan) {
                wideSpikeBlocks = true; // 太宽的贴地刺不绕平台硬闯，停安全距离输出
            }
        }
    }
    const bool routeDisabled = tick < s.pathGiveUpUntilTick || wideSpikeBlocks;
    if (intent == INTENT_FLANK) {
        if (!routeDisabled && !form.atFlank && !closeForDirect && form.desiredCount > 0 &&
            EnsureRoute(world, graph, s, tick, selfIndex, INTENT_FLANK, targetIndex,
                        form.desired, form.desiredCount, form.holdDist)) {
            followPath = true;
        } else {
            SetupDirectCombat();
        }
    } else if (intent == INTENT_RETREAT) {
        if (!s.retreatValid || tick >= s.retreatRetryTick) {
            sf::Vec2 point{};
            if (PickRetreatPoint(world, graph, s, selfIndex, self, target, tick, point)) {
                s.retreatGoalX = point.x;
                s.retreatGoalY = point.y;
                s.retreatValid = true;
                s.retreatRetryTick = tick + 55 + static_cast<int>(NextRandom(s.rng) % 30u);
            }
        }
        if (!routeDisabled && s.retreatValid) {
            const sf::Vec2 desired{s.retreatGoalX, s.retreatGoalY};
            if (EnsureRoute(world, graph, s, tick, selfIndex, INTENT_RETREAT, targetIndex,
                            &desired, 1, form.holdDist)) {
                followPath = true;
            }
        }
        if (!followPath) {
            // 无安全落点/无路径：直接远离目标与邻近技能实体。
            sf::Vec2 esc{self.pos.x - target.pos.x, self.pos.y - target.pos.y};
            esc = sf::Normalize(esc);
            for (int ei = 0; ei < sf::MAX_SKILL_ENTITIES; ++ei) {
                const sf::SkillEntity& e = world.skillEntities[ei];
                if (e.active == 0 || e.ownerIndex == static_cast<uint8_t>(selfIndex)) {
                    continue;
                }
                const float ex = self.pos.x - e.pos.x;
                const float ey = self.pos.y - e.pos.y;
                const float d = std::sqrt(ex * ex + ey * ey);
                if (d > 1.0f && d < 200.0f) {
                    const float w = 1.8f * (1.0f - d / 200.0f);
                    esc.x += (ex / d) * w;
                    esc.y += (ey / d) * w;
                }
            }
            if (ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f)) {
                esc = {static_cast<float>(SpikeEscapeDir(world, self)), 0.0f};
            }
            esc = sf::Normalize(esc);
            if (sf::LengthSq(esc) < 0.25f) {
                esc = {static_cast<float>(self.facing >= 0 ? 1 : -1), 0.0f};
            }
            goal.moveDir = esc;
            goal.moveWeight = 1.3f;
            goal.aimDir = esc;
            goal.aimWeight = 0.25f;
            goal.castPriority = false;
        }
    } else if (intent == INTENT_ENGAGE || intent == INTENT_PUNISH || intent == INTENT_FINISH) {
        // 已经处在可正面交战的距离/高度就直接打，不再为了绕侧翼横穿整张图；
        // 只有高度差明显或距离过远时才让时空调度 A* 寻路。
        const bool needRoute =
            !routeDisabled && !closeForDirect &&
            (std::fabs(dy) > 92.0f || dist > std::max(260.0f, form.holdDist * 2.4f));
        if (needRoute && form.desiredCount > 0 &&
            EnsureRoute(world, graph, s, tick, selfIndex, intent, targetIndex, form.desired,
                        form.desiredCount, form.holdDist)) {
            followPath = true;
        } else {
            SetupDirectCombat();
        }
    } else if (intent == INTENT_KITE || intent == INTENT_ZONE) {
        const bool needRoute =
            !routeDisabled && !closeForDirect && std::fabs(dy) > 64.0f && dist > 120.0f;
        if (needRoute && form.desiredCount > 0 &&
            EnsureRoute(world, graph, s, tick, selfIndex, intent, targetIndex, form.desired,
                        form.desiredCount, form.holdDist)) {
            followPath = true;
        } else {
            const float pref = form.holdDist;
            const sf::Vec2 radial = sf::Normalize(target.pos - self.pos);
            if (dist < pref * 0.72f) {
                goal.moveDir = {-radial.x, -radial.y};
                goal.moveWeight = 1.15f;
                goal.aimWeight = 0.45f;
            } else if (dist > pref * 1.38f) {
                goal.moveDir = radial;
                goal.moveWeight = 0.85f;
                goal.aimWeight = 0.90f;
            } else {
                // 射程内同样站稳瞄准，避免地面横移把枪口带离目标。
                goal.moveDir = {0.0f, 0.0f};
                goal.moveWeight = 0.06f;
                goal.aimWeight = 1.05f;
            }
            goal.castPriority = true;
        }
    } else { // INTENT_HOLD
        goal.moveDir = {0.0f, 0.0f};
        goal.moveWeight = 0.05f;
        goal.aimWeight = 0.70f;
        goal.castPriority = true;
    }

    if (followPath) {
        // 赶路途中也按当前行进方向评估技能：目标就在行进射线内时直接开火，
        // 不再长时间“只会跑路不放技能”。
        const uint8_t pathButtons = PathBaseButtons(world, s, tick, self);
        *outButtons = pathButtons;
        if (useSkills != 0) {
            bool wantS = false;
            bool wantU = false;
            EvaluateSkillCasts(world, s, tick, selfIndex, targetIndex, static_cast<uint8_t>(intent),
                               pathButtons, true, &wantS, &wantU);
            *outSmall = wantS;
            *outUlt = wantU;
        }
        return;
    }
    // 走出寻路分支后清空旧路径，避免执行层继续被过期路点驱动而覆盖正面交战/技能。
    s.pathCount = 0;
    s.pathIndex = 0;
    s.pathFinishNotified = true;
    if (sf::LengthSq(goal.aimDir) < 0.25f) {
        goal.aimDir = (self.facing >= 0) ? sf::Vec2{1.0f, 0.0f} : sf::Vec2{-1.0f, 0.0f};
    }
    const uint8_t buttons = ChooseBaseButtons(world, s, tick, selfIndex, target, goal);
    *outButtons = buttons;
    if (useSkills != 0) {
        bool wantS = false;
        bool wantU = false;
        EvaluateSkillCasts(world, s, tick, selfIndex, targetIndex, static_cast<uint8_t>(intent),
                           buttons, true, &wantS, &wantU);
        *outSmall = wantS;
        *outUlt = wantU;
    }
}

void DecideUtility(const sf::World& world, BotState& s, int tick, float aimNoise, int useSkills,
                   int reactionTicks, int decisionTicks) {
    const int selfIndex = s.actorIndex;
    const sf::Actor& self = world.actors[selfIndex];
    const int targetIndex = FindTarget(world, selfIndex);
    if (targetIndex < 0) {
        return;
    }
    const sf::Actor& target = world.actors[targetIndex];
    const EnemyModel& em = s.enemies[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);

    NavGraph graph{};
    BuildNavGraph(world, graph);
    FormationInfo form{};
    ComputeFormation(world, graph, s, selfIndex, targetIndex, self, target, form);

    const float dangerNow = DangerAt(world, selfIndex, self.pos, tick);
    const float hpSelf = sf::Clamp(static_cast<float>(self.hp) /
                                       static_cast<float>(std::max(1, self.maxHp)),
                                   0.0f, 1.0f);
    const float hpTarget = sf::Clamp(static_cast<float>(target.hp) /
                                         static_cast<float>(std::max(1, target.maxHp)),
                                     0.0f, 1.0f);
    const float lowSelf = sf::Clamp((0.50f - hpSelf) / 0.50f, 0.0f, 1.0f);
    const float lowTarget = sf::Clamp((0.45f - hpTarget) / 0.45f, 0.0f, 1.0f);
    const float vulnerability = ComputeVulnerability(world, self, target, em, tick);
    const bool ranged = IsRangedKind(self.weaponKind);
    const bool ourSmallReady = self.skillCooldown <= 2;
    const bool ourUltReady = self.ultimateCooldown <= 2;
    const bool targetUltReady = target.ultimateCooldown <= 6;
    const bool targetUltSpent = (em.ultCastTick >= 0) && (tick - em.ultCastTick < 360);
    const bool targetSkillReady = target.skillCooldown <= 6;
    const float hold = form.holdDist;

    float scores[INTENT_COUNT] = {};
    scores[INTENT_HOLD] = 0.05f;

    // Retreat：只在真正近身受压/危险区域内短暂脱离，低血但远离对手时继续交战，
    // 避免残血后一路逃跑导致完全放弃输出或拖到超时。
    {
        const float nearThreat = sf::Clamp(1.0f - dist / 300.0f, 0.0f, 1.0f);
        float v = 0.02f;
        if (dangerNow > 0.25f) {
            v += 0.35f + 1.05f * sf::Clamp(dangerNow - 0.25f, 0.0f, 1.75f);
        }
        if (lowSelf > 0.0f && dist < 300.0f) {
            v += 0.55f * lowSelf * nearThreat;
            if (lowSelf > 0.55f && dist < 160.0f) {
                v += 0.25f * ((lowSelf - 0.55f) / 0.45f) * nearThreat;
            }
        }
        if (targetUltReady && dist < 240.0f) {
            v += 0.18f + 0.24f * lowSelf;
        }
        if (targetSkillReady && dist < 110.0f) {
            v += 0.08f;
        }
        if (ranged) {
            v += 0.03f;
        }
        if (em.aggression > 0.70f && lowSelf > 0.25f && dist < 180.0f) {
            v += 0.10f;
        }
        if (!ranged && dist < 80.0f && target.hp > self.hp) {
            v += 0.04f;
        }
        v -= 0.18f * sf::Clamp((hpSelf - hpTarget) * 2.0f, 0.0f, 0.5f);
        scores[INTENT_RETREAT] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Punish：抓破绽/后摇/落地/技能后摇。
    {
        float v = 0.06f + 1.30f * sf::Clamp(vulnerability, 0.0f, 1.1f);
        if (vulnerability > 0.38f) {
            v += 0.12f;
        }
        if (ourSmallReady || ourUltReady) {
            v += 0.14f + ((ourUltReady && targetUltSpent) ? 0.08f : 0.0f);
        }
        if (dist < hold * 1.9f + 70.0f) {
            v += 0.12f;
        } else {
            v -= 0.10f;
        }
        if (lowSelf > 0.60f) {
            v -= 0.24f;
        }
        if (target.hp <= 28) {
            v += 0.12f;
        }
        scores[INTENT_PUNISH] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Finish：残血收割。
    {
        float v = 0.0f;
        if (lowTarget > 0.0f || target.hp <= 28) {
            v = 0.12f + 1.30f * lowTarget + 0.16f * ((ourSmallReady || ourUltReady) ? 1.0f : 0.0f);
            if (target.hp <= 20) {
                v += 0.22f;
            }
            if (dist <= hold * 2.4f + 100.0f) {
                v += 0.12f;
            } else {
                v -= 0.18f;
            }
            v -= 0.22f * lowSelf;
        }
        scores[INTENT_FINISH] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Zone：远程压制/封锁落点/区域技能威慑。
    {
        float v = ranged ? 0.26f : 0.08f;
        v += (ourSmallReady ? 0.10f : 0.0f) + (ourUltReady ? 0.05f : 0.0f);
        if (dist >= hold * 0.65f && dist <= hold * 1.45f + 60.0f) {
            v += 0.15f;
        }
        if (target.onGround == 0 || target.jumpCharge > 0 || target.pose.bodyTipping != 0) {
            v += 0.14f;
        }
        if (targetUltSpent) {
            v += 0.09f;
        }
        if (targetSkillReady && dist < 160.0f) {
            v -= 0.08f;
        }
        v -= 0.35f * lowSelf + 0.32f * sf::Clamp(dangerNow, 0.0f, 1.5f);
        if (em.aggression > 0.70f) {
            v += 0.05f;
        }
        scores[INTENT_ZONE] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Kite：拉扯走位/保持距离/近战绕边。
    {
        float v = ranged ? 0.24f : 0.23f;
        if (em.aggression > 0.50f) {
            v += 0.09f;
        }
        if (dist < hold * 0.95f) {
            v += 0.12f;
        }
        if (targetSkillReady) {
            v += 0.04f;
        }
        v += 0.05f * sf::Clamp(dist / (hold * 2.0f + 60.0f), 0.0f, 1.0f);
        v -= 0.25f * lowSelf + 0.25f * sf::Clamp(dangerNow, 0.0f, 1.5f);
        if (vulnerability > 0.5f) {
            v -= 0.15f;
        }
        scores[INTENT_KITE] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Flank：占侧翼/上方平台夹击位。
    {
        float v = 0.15f + (ranged ? 0.10f : 0.08f);
        v += form.atFlank ? -0.06f : 0.24f;
        if (form.isCrosser && !form.atFlank) {
            v += 0.16f;
        }
        if (!form.atFlank && dist > hold * 1.5f + 50.0f) {
            v += 0.16f;
        }
        if (dist < hold * 1.05f && form.atFlank) {
            v -= 0.20f;
        }
        v -= 0.30f * lowSelf + 0.35f * sf::Clamp(dangerNow, 0.0f, 1.5f);
        if (ourUltReady && vulnerability > 0.40f) {
            v -= 0.10f;
        }
        if (form.total <= 1) {
            v -= 0.22f; // 单挑不需要绕侧，直接正面交战效率更高
        }
        scores[INTENT_FLANK] = sf::Clamp(v, 0.0f, 4.0f);
    }
    // Engage：正面压制/贴近普通攻击。
    {
        float v = 0.34f + (ranged ? 0.07f : 0.20f);
        if (form.atFlank) {
            v += 0.04f;
        }
        if (dist <= hold + 70.0f && dist >= hold * 0.55f) {
            v += 0.07f;
        }
        if (ourSmallReady && dist < hold * 2.2f + 60.0f) {
            v += 0.07f;
        }
        if (targetUltSpent) {
            v += 0.12f;
        }
        if (vulnerability > 0.40f) {
            v += 0.06f;
        }
        v += 0.06f * sf::Clamp((hpSelf - hpTarget), -0.5f, 0.5f);
        v -= 0.25f * lowSelf + 0.35f * sf::Clamp(dangerNow, 0.0f, 1.5f);
        scores[INTENT_ENGAGE] = sf::Clamp(v, 0.0f, 4.0f);
    }

    int bestIntent = INTENT_HOLD;
    float bestScore = scores[INTENT_HOLD];
    for (int i = 1; i < INTENT_COUNT; ++i) {
        if (scores[i] > bestScore + 1.0e-4f) {
            bestScore = scores[i];
            bestIntent = i;
        }
    }
    int chosen = bestIntent;
    const bool committed = s.commitIntent < INTENT_COUNT && tick < s.commitUntilTick;
    if (committed && bestIntent != static_cast<int>(s.commitIntent)) {
        const float curScore = scores[s.commitIntent];
        if (!(bestScore > curScore * kIntentSwitchHysteresis + kIntentSwitchMargin)) {
            chosen = static_cast<int>(s.commitIntent);
        }
    }
    if (chosen != static_cast<int>(s.commitIntent) || tick >= s.commitUntilTick) {
        s.commitIntent = static_cast<uint8_t>(chosen);
        int commitTicks = 22 + static_cast<int>(NextRandom(s.rng) % 14u); // 0.37~0.58s
        if (chosen == INTENT_RETREAT || chosen == INTENT_PUNISH) {
            commitTicks = 18 + static_cast<int>(NextRandom(s.rng) % 10u);
        }
        s.commitUntilTick = tick + commitTicks;
    }
    if (chosen != INTENT_RETREAT) {
        s.retreatValid = false;
    }

    uint8_t buttons = 0;
    bool wantSmall = false;
    bool wantUlt = false;
    BuildAction(world, graph, s, tick, selfIndex, targetIndex, chosen, form, dangerNow,
                vulnerability, ranged, aimNoise, useSkills, &buttons, &wantSmall, &wantUlt);

    constexpr uint8_t kDirMask = static_cast<uint8_t>(
        sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
    PendingAction action{};
    action.applyTick = tick + std::max(1, reactionTicks);
    action.buttons = static_cast<uint8_t>(buttons & kDirMask);
    action.wantSmall = wantSmall;
    action.wantUlt = wantUlt;
    action.intent = static_cast<uint8_t>(chosen);
    EnqueueAction(s, action);
    s.nextDecisionTick = tick + std::max(2, decisionTicks);
    s.targetIndex = targetIndex;
}

// --- 生命周期、跳跃计划与施法记录 ---------------------------------------------
void ClearJumpPlan(BotState& s) {
    s.jumpPlanKind = 0;
    s.jumpPlanStartTick = -1;
    s.jumpPlanUntilTick = -1;
    s.jumpPlanDir = 0;
    s.jumpPlanAirborne = 0;
    s.jumpTargetDynamic = false;
    s.jumpTargetEntity = -1;
    s.jumpPrevEntity = -1;
    s.jumpTargetX = 0.0f;
    s.jumpTargetY = 0.0f;
}

void StartJumpPlan(BotState& s, int tick, int dir, uint8_t kind) {
    ClearJumpPlan(s);
    s.jumpPlanKind = kind;
    s.jumpPlanStartTick = tick;
    s.jumpPlanUntilTick = tick + kJumpPlanTimeoutTicks;
    s.jumpPlanDir = static_cast<int8_t>((dir > 0) ? 1 : ((dir < 0) ? -1 : 0));
    s.jumpPlanAirborne = 0;
}

void ResetTransient(BotState& s) {
    s.queueCount = 0;
    s.queueHead = 0;
    s.activeBase = 0;
    s.activeIntent = INTENT_HOLD;
    s.pendingSkillPressTick = -1;
    s.pendingSkillPressBits = 0;
    s.stuckTicks = 0;
    s.pathCount = 0;
    s.pathIndex = 0;
    s.pathTarget = -1;
    s.pathIntent = INTENT_HOLD;
    s.pathFinishNotified = true;
    s.pathIndexTick = -1000;
    s.pathGiveUpUntilTick = -1000;
    s.retreatValid = false;
    s.commitIntent = INTENT_HOLD;
    s.commitUntilTick = -1;
    ClearJumpPlan(s);
}

void ResetState(BotState& s, uint32_t seed, int actorIndex) {
    const int index = actorIndex;
    s = BotState{};
    s.actorIndex = index;
    s.rng = (seed != 0u) ? seed : (0x9E3779B9u ^ (static_cast<uint32_t>(index) * 0x85EBCA6Bu));
    if (s.rng == 0u) {
        s.rng = 1u;
    }
    s.defaultReactionTicks = 10 + static_cast<int>(NextRandom(s.rng) % 7u);
    s.nextDecisionTick = (index * 2) % 6;
    s.commitIntent = INTENT_HOLD;
    s.commitUntilTick = -1;
    s.pendingSkillPressTick = -1;
    s.strafeDir = 1;
    s.strafeFlipTick = -1;
    s.pathPlannedTick = -1000;
    s.pathReplanTick = -1000;
    s.pathFinishTick = -1000;
    s.pathFinishNotified = true;
    ClearJumpPlan(s);
}

void RecordCast(const sf::World& world, BotState& s, int tick, int selfIndex, uint8_t out,
                uint8_t fireBits) {
    const int ti = FindTarget(world, selfIndex);
    if (ti < 0 || ti >= sf::MAX_ACTORS) {
        return;
    }
    const sf::Actor& target = world.actors[ti];
    if (target.active == 0 || target.dead != 0) {
        return;
    }
    EnemyModel& em = s.enemies[ti];
    em.castEvalTick = tick + 14;
    em.castTargetIndex = ti;
    em.castDir = ButtonsAimDir(out, world.actors[selfIndex].facing);
    em.castOriginTargetPos = target.pos;
    em.castTargetHp = target.hp;
    em.castIsUltimate = (fireBits & sf::BTN_ULT) != 0;
}

// --- 寻路跳跃、动态平台登离与每 tick 执行层 --------------------------------
bool TryStartPathJump(const sf::World& world, BotState& s, int tick, const sf::Actor& self) {
    if (s.pathCount <= 0 || s.pathIndex >= s.pathCount || s.jumpPlanKind != 0 ||
        self.onGround == 0 || s.pathIndex <= 0) {
        return false;
    }
    const BotPathStep& step = s.path[s.pathIndex];
    if (step.edge != kPathEdgeJump) {
        return false;
    }
    const BotPathStep& prev = s.path[s.pathIndex - 1];
    if (prev.kind == 0) {
        const sf::Vec2 prevPos{NavNodeX(prev.tx), NavNodeY(prev.ty)};
        if (std::fabs(self.pos.x - prevPos.x) > kJumpPathStartTolerance ||
            std::fabs(self.pos.y - prevPos.y) > 14.0f) {
            return false;
        }
    } else if (!IsStandingOnDynamic(world, self, prev.dynEntity, tick)) {
        return false;
    }
    const JumpArc arc = EstimateJumpArc(world);
    int airTicks = static_cast<int>(std::lround(arc.airTicks));
    sf::Vec2 origin{};
    sf::Vec2 land{};
    for (int iter = 0; iter < 2; ++iter) {
        const int landTick = tick + sf::JUMP_CHARGE_TICKS + airTicks;
        if (prev.kind == 0) {
            origin = self.pos;
        } else {
            const sf::Vec2 now = DynamicNodeCenterAt(world, prev.dynEntity, tick);
            const sf::Vec2 future =
                DynamicNodeCenterAt(world, prev.dynEntity, tick + sf::JUMP_CHARGE_TICKS);
            origin = self.pos + (future - now);
        }
        land = (step.kind == 1)
                   ? DynamicNodeCenterAt(world, step.dynEntity, landTick)
                   : sf::Vec2{NavNodeX(step.tx), NavNodeY(step.ty)};
        const float dy = land.y - origin.y;
        const float absDx = std::fabs(land.x - origin.x);
        if (absDx < 16.0f || absDx > arc.reach * 0.92f || dy > arc.apex * 0.86f ||
            dy < -260.0f) {
            return false;
        }
        if (dy > 4.0f && absDx < sf::TILE_SIZE * 0.75f) {
            return false;
        }
        if (std::fabs(dy) <= 4.0f && absDx < 24.0f) {
            return false;
        }
        const float air = JumpAirTicksForHeight(arc, dy, world.tune);
        if (air > 1.0e5f) {
            return false;
        }
        const int newAir = static_cast<int>(std::lround(air));
        if (iter == 1 || newAir == airTicks) {
            airTicks = newAir;
            break;
        }
        airTicks = newAir;
    }
    if (!JumpCorridorClear(world, origin, land, arc.apex)) {
        return false;
    }
    if (TeammateBlocksLanding(world, s.actorIndex, self, land.x, land.y,
                              ActorWeaponReach(world, self) + 26.0f)) {
        return false; // 落点附近/更优先的队友要跳：排队等待，避免空中/落地武器刮到队友
    }
    int dirX = (land.x >= origin.x) ? 1 : -1;
    if (std::fabs(land.x - origin.x) < 1.0f) {
        dirX = (self.facing >= 0) ? 1 : -1;
    }
    if (JumpAimThreatensTeammate(world, s.actorIndex, dirX)) {
        return false;
    }
    StartJumpPlan(s, tick, dirX, 3);
    s.pathIndexTick = tick;
    s.jumpTargetDynamic = (step.kind == 1);
    s.jumpTargetEntity = (step.kind == 1) ? step.dynEntity : -1;
    s.jumpPrevEntity = (prev.kind == 1) ? prev.dynEntity : -1;
    s.jumpTargetX = land.x;
    s.jumpTargetY = land.y;
    return true;
}

// 推进跳跃计划状态；返回 true 表示计划被清除（落地/取消/超时）。
bool StepJumpPlanState(const sf::World& world, BotState& s, int tick, const sf::Actor& self) {
    if (s.jumpPlanKind == 0) {
        return false;
    }
    if (s.jumpPlanAirborne == 0) {
        if (self.onGround == 0) {
            s.jumpPlanAirborne = 1;
        } else {
            if (tick - s.jumpPlanStartTick > 55) {
                ClearJumpPlan(s);
                return true;
            }
            // 动态目标/从动态平台起跳：蓄力期间平台继续移动，逐 tick 复核落点可行性。
            if (s.jumpPlanKind == 3 && (s.jumpTargetDynamic || s.jumpPrevEntity >= 0)) {
                const int rem = std::max(0, sf::JUMP_CHARGE_TICKS - self.jumpCharge);
                sf::Vec2 origin = self.pos;
                if (s.jumpPrevEntity >= 0) {
                    const sf::Vec2 now = DynamicNodeCenterAt(world, s.jumpPrevEntity, tick);
                    const sf::Vec2 future =
                        DynamicNodeCenterAt(world, s.jumpPrevEntity, tick + rem);
                    origin += future - now;
                }
                const JumpArc arc = EstimateJumpArc(world);
                int airTicks = static_cast<int>(std::lround(arc.airTicks));
                bool feasible = false;
                sf::Vec2 land{};
                for (int iter = 0; iter < 2; ++iter) {
                    const int landTick = tick + rem + airTicks;
                    land = (s.jumpTargetDynamic && s.jumpTargetEntity >= 0)
                               ? DynamicNodeCenterAt(world, s.jumpTargetEntity, landTick)
                               : sf::Vec2{s.jumpTargetX, s.jumpTargetY};
                    const float dy = land.y - origin.y;
                    const float absDx = std::fabs(land.x - origin.x);
                    if (absDx > arc.reach * 0.98f || dy > arc.apex * 0.90f || dy < -270.0f ||
                        (absDx < 10.0f && std::fabs(dy) < 8.0f)) {
                        feasible = false;
                        break;
                    }
                    const float air = JumpAirTicksForHeight(arc, dy, world.tune);
                    if (air > 1.0e5f) {
                        feasible = false;
                        break;
                    }
                    const int newAir = static_cast<int>(std::lround(air));
                    if (iter == 1 || newAir == airTicks) {
                        feasible = JumpCorridorClear(world, origin, land, arc.apex);
                        break;
                    }
                    airTicks = newAir;
                }
                if (!feasible) {
                    ClearJumpPlan(s);
                    return true;
                }
                if (s.jumpTargetDynamic) {
                    s.jumpTargetX = land.x;
                    s.jumpTargetY = land.y;
                }
            }
            return false; // 继续蓄力
        }
    }
    // 空中状态
    if (self.onGround != 0) {
        ClearJumpPlan(s);
        return true; // 已落地
    }
    if (tick > s.jumpPlanUntilTick) {
        ClearJumpPlan(s);
        return true;
    }
    if (s.jumpPlanKind == 3 && s.jumpPlanAirborne != 0) {
        sf::Vec2 targetPos{s.jumpTargetX, s.jumpTargetY};
        if (s.jumpTargetDynamic && s.jumpTargetEntity >= 0) {
            targetPos = DynamicNodeCenterAt(world, s.jumpTargetEntity, tick + 10);
            s.jumpTargetX = targetPos.x;
            s.jumpTargetY = targetPos.y;
        }
        const float targetFeet = targetPos.y - sf::ACTOR_HALF_H;
        const float selfFeet = self.pos.y - sf::ACTOR_HALF_H;
        int dir = 0;
        if (selfFeet >= targetFeet + 4.0f) {
            const float dx = targetPos.x - self.pos.x;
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
    return false;
}

void PathSteer(const sf::World& world, BotState& s, int tick, const sf::Actor& self,
               uint8_t& outButtons) {
    outButtons = 0;
    if (s.pathCount <= 0 || s.pathIndex >= s.pathCount) {
        return;
    }
    const BotPathStep& step = s.path[s.pathIndex];
    const BotPathStep& prev = s.path[(s.pathIndex > 0) ? (s.pathIndex - 1) : 0];
    if (step.edge == kPathEdgeJump) {
        if (TryStartPathJump(world, s, tick, self)) {
            return;
        }
        // 尚未满足起跳条件：先精确站到起跳格点中心（静态起跳点）；动态平台上原地等待相位。
        if (prev.kind == 0) {
            const float prevX = NavNodeX(prev.tx);
            const float dx = prevX - self.pos.x;
            if (std::fabs(dx) > 2.0f) {
                const float speed = self.vel.x;
                const bool movingToward = (dx > 0.0f && speed > 8.0f) || (dx < 0.0f && speed < -8.0f);
                if (movingToward) {
                    // 提前松开方向键，用地面摩擦滑行停在节点中心，避免惯性冲进弹簧/地刺。
                    const float decel = std::max(1.0f, world.tune.groundFriction) *
                                        sf::MotionScale(world.tune);
                    const float stopDist = (speed * speed) / (2.0f * decel);
                    if (std::fabs(dx) > stopDist + 1.5f) {
                        outButtons = (dx > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
                    }
                } else {
                    outButtons = (dx > 0.0f) ? sf::BTN_RIGHT : sf::BTN_LEFT;
                }
            }
        }
        return;
    }
    if (step.kind == 1) {
        // 下一步是动态平台节点：等平台进入可踏上的范围再移动上去（跳跃由 TryStartPathJump 触发）。
        if (step.dynEntity >= 0 && step.dynEntity < world.map.entityCount) {
            DynamicSurface surface{};
            PredictDynamicSurface(world, world.map.entities[step.dynEntity], tick, surface);
            const float feet = self.pos.y - sf::ACTOR_HALF_H;
            const float dx = surface.topCenter.x - self.pos.x;
            if (std::fabs(feet - surface.topCenter.y) <= 14.0f && std::fabs(dx) <= 68.0f) {
                if (dx > 3.0f) {
                    outButtons = sf::BTN_RIGHT;
                } else if (dx < -3.0f) {
                    outButtons = sf::BTN_LEFT;
                }
            }
        }
        return;
    }
    const float targetX = NavNodeX(step.tx);
    const float targetY = NavNodeY(step.ty);
    const float dx = targetX - self.pos.x;
    if (prev.kind == 1) {
        // 站在动态平台上前往静态节点：等平台相位带到可跳/可走范围。
        const float feet = self.pos.y - sf::ACTOR_HALF_H;
        const float targetFeet = targetY - sf::ACTOR_HALF_H;
        if (std::fabs(feet - targetFeet) <= 16.0f && std::fabs(dx) <= 50.0f) {
            if (dx > 3.0f) {
                outButtons = sf::BTN_RIGHT;
            } else if (dx < -3.0f) {
                outButtons = sf::BTN_LEFT;
            }
        }
        return;
    }
    if (step.edge == kPathEdgeWalk || step.edge == kPathEdgeDrop) {
        // 路径被目标挡住且最终路点在目标身后：跳过去跨到另一侧夹击（同默认 Bot 的策略）。
        if (std::fabs(dx) > 4.0f) {
            const int dirX = (dx >= 0.0f) ? 1 : -1;
            const int ti = FindTarget(world, s.actorIndex);
            int blockerIndex = -1;
            float blockerAlong = 1.0e30f;
            if (ti >= 0 && ti != s.actorIndex &&
                world.match.actorTeam[ti] != world.match.actorTeam[s.actorIndex]) {
                const sf::Actor& other = world.actors[ti];
                const float along = (other.pos.x - self.pos.x) * static_cast<float>(dirX);
                if (other.active != 0 && other.dead == 0 && along > 4.0f && along < 64.0f &&
                    std::fabs(other.pos.y - self.pos.y) < 38.0f &&
                    (s.pathGoalX - other.pos.x) * static_cast<float>(dirX) > 4.0f) {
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
                    if (dsx * dsx + dsy * dsy < 220.0f * 220.0f ||
                        dlx * dlx + dly * dly < 220.0f * 220.0f) {
                        teammateNearLane = true;
                        break;
                    }
                }
                if (!teammateNearLane &&
                    JumpCorridorClear(world, self.pos, landing, arc.apex) &&
                    !JumpAimThreatensTeammate(world, s.actorIndex, dirX)) {
                    StartJumpPlan(s, tick, dirX, 3);
                    s.jumpTargetDynamic = false;
                    s.jumpTargetEntity = -1;
                    s.jumpPrevEntity = -1;
                    s.jumpTargetX = landing.x;
                    s.jumpTargetY = landing.y;
                    s.pathIndex = s.pathCount; // 落地后重新规划/回到交战
                    s.pathFinishNotified = false;
                    return;
                }
            }
        }
        const float tol = (step.edge == kPathEdgeDrop) ? 2.0f : 4.0f;
        if (dx > tol) {
            outButtons = sf::BTN_RIGHT;
        } else if (dx < -tol) {
            outButtons = sf::BTN_LEFT;
        }
    }
}

uint8_t ThinkAdvance(BotState& s, const sf::World& world, const SfBotParams* params) {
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
        ResetTransient(s);
        return 0;
    }
    const int targetIndex = FindTarget(world, s.actorIndex);
    if (targetIndex < 0) {
        ResetTransient(s);
        return MakeButtonsTeamSafe(world, s.actorIndex, 0);
    }
    if (targetIndex != s.targetIndex) {
        s.queueCount = 0;
        s.queueHead = 0;
        s.pathCount = 0;
        s.pathIndex = 0;
        s.pathFinishNotified = true;
        s.retreatValid = false;
        if (s.nextDecisionTick > tick) {
            s.nextDecisionTick = tick;
        }
        s.targetIndex = targetIndex;
    }

    UpdateEnemyModels(world, s, tick);
    // 瞄准专注度：持续跟踪同一目标时噪声缓慢收敛，丢失视野后恢复。
    {
        const sf::Actor& target = world.actors[targetIndex];
        const float dx = target.pos.x - self.pos.x;
        const float dy = target.pos.y - self.pos.y;
        if (dx * dx + dy * dy <= 360.0f * 360.0f) {
            s.focusTicks = std::min(180.0f, s.focusTicks + 1.0f);
        } else {
            s.focusTicks = std::max(0.0f, s.focusTicks - 2.0f);
        }
    }

    if (s.pendingSkillPressTick >= 0 && tick > s.pendingSkillPressTick) {
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
    }

    // 1) 到期的延迟动作生效：更新基础按键/意图；重新校验技能条件并预约边沿脉冲。
    while (s.queueCount > 0 && s.queue[s.queueHead].applyTick <= tick) {
        const PendingAction pending = s.queue[s.queueHead];
        s.queueHead = (s.queueHead + 1) % kActionQueueSize;
        --s.queueCount;
        s.activeBase = static_cast<uint8_t>(pending.buttons & ~(sf::BTN_DASH | sf::BTN_ULT));
        s.activeIntent = pending.intent;
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
        if (useSkills != 0 && s.jumpPlanKind == 0) {
            const int ti = FindTarget(world, s.actorIndex);
            if (ti >= 0) {
                bool curSmall = false;
                bool curUlt = false;
                EvaluateSkillCasts(world, s, tick, s.actorIndex, ti, pending.intent,
                                   s.activeBase, true, &curSmall, &curUlt);
                const sf::Actor& selfNow = world.actors[s.actorIndex];
                uint8_t bits = 0;
                if (pending.wantSmall && curSmall && selfNow.skillCooldown <= 2) {
                    bits |= 0x1u;
                }
                if (pending.wantUlt && curUlt && selfNow.ultimateCooldown <= 2) {
                    bits |= 0x2u;
                }
                if (bits != 0) {
                    s.pendingSkillPressBits = bits;
                    s.pendingSkillPressTick = tick + 1;
                }
            }
        }
    }

    // 2) 推进路点索引并检测路径完成（立刻触发下一次决策，不等决策周期）。
    AdvancePathIndex(world, s, tick, self);
    // 路点长时间没有进展（常见于移动平台/电梯等待或动态跳点循环）：暂缓寻路一段
    // 时间改为正面走位/射击，避免整局卡在坐平台或反复跳格点上输出为零。
    if (s.jumpPlanKind == 0 && s.pathCount > 0 && s.pathIndex < s.pathCount &&
        s.activeIntent != INTENT_RETREAT && self.onGround != 0 &&
        tick - s.pathIndexTick > 55 && tick >= s.pathGiveUpUntilTick) {
        s.pathGiveUpUntilTick = tick + 90;
        s.pathCount = 0;
        s.pathIndex = 0;
        s.pathFinishNotified = true;
        if (s.nextDecisionTick > tick) {
            s.nextDecisionTick = tick;
        }
    }
    bool pathActive = s.pathCount > 0 && s.pathIndex < s.pathCount;
    if (pathActive && s.jumpPlanKind == 0 && self.onGround != 0) {
        // 跳跃步骤的起跳格点与当前站立面不一致（如从平台/高处意外掉到地面）：
        // 旧路径已无法执行，立即作废并重新规划。
        if (s.pathIndex > 0) {
            const BotPathStep& jumpStep = s.path[s.pathIndex];
            if (jumpStep.edge == kPathEdgeJump) {
                const BotPathStep& prevStep = s.path[s.pathIndex - 1];
                bool startMismatch = false;
                if (prevStep.kind == 0) {
                    if (std::fabs(self.pos.y - NavNodeY(prevStep.ty)) > 22.0f) {
                        startMismatch = true;
                    }
                } else if (prevStep.dynEntity < 0 ||
                           !IsStandingOnDynamic(world, self, prevStep.dynEntity, tick)) {
                    startMismatch = true;
                }
                if (startMismatch) {
                    s.pathCount = 0;
                    s.pathIndex = 0;
                    s.pathFinishNotified = true;
                    s.pathReplanTick = 0;
                    if (s.nextDecisionTick > tick) {
                        s.nextDecisionTick = tick;
                    }
                    pathActive = false;
                }
            }
        }
        // 半空/下落时意外落到移动平台/旋转板上：旧路径的静态落点假设已失效，
        // 立即从当前位置（动态节点）重新规划，避免困在平台上等一个不存在的相位。
        const int dynUnder = pathActive ? StandingDynamicEntity(world, self, tick) : -1;
        if (dynUnder >= 0) {
            const BotPathStep& curStep = s.path[s.pathIndex];
            const bool onExpectedDyn = curStep.kind == 1 && curStep.dynEntity == dynUnder;
            bool prevExpectedDyn = false;
            if (s.pathIndex > 0) {
                const BotPathStep& prevStep = s.path[s.pathIndex - 1];
                prevExpectedDyn = prevStep.kind == 1 && prevStep.dynEntity == dynUnder;
            }
            if (!onExpectedDyn && !prevExpectedDyn) {
                s.pathCount = 0;
                s.pathIndex = 0;
                s.pathFinishNotified = true;
                s.pathReplanTick = 0;
                if (s.nextDecisionTick > tick) {
                    s.nextDecisionTick = tick;
                }
                pathActive = false;
            }
        }
    }
    if (!pathActive && s.pathCount > 0 && s.pathIndex >= s.pathCount &&
        !s.pathFinishNotified && s.jumpPlanKind == 0) {
        s.pathFinishNotified = true;
        s.pathFinishTick = tick;
        if (s.nextDecisionTick > tick) {
            s.nextDecisionTick = tick;
        }
    }

    // 3) 效用决策（跳跃进行中暂缓重规划，避免空中把路径/站位算错）。
    if (s.jumpPlanKind == 0 && tick >= s.nextDecisionTick) {
        DecideUtility(world, s, tick, aimNoise, useSkills, reactionTicks, decisionTicks);
    }

    pathActive = s.pathCount > 0 && s.pathIndex < s.pathCount;
    uint8_t pathOut = 0;
    bool pathDriving = false;
    if (s.jumpPlanKind == 0 && pathActive) {
        PathSteer(world, s, tick, self, pathOut);
        pathDriving = true;
    }

    // 4) 跳跃计划状态推进。
    const bool jumpExisted = s.jumpPlanKind != 0;
    const bool jumpCleared = StepJumpPlanState(world, s, tick, self);
    if (jumpExisted && jumpCleared) {
        // 落地/取消：本 tick 松开按键并立即安排下一次决策，避免旧动作惯性冲进危险。
        s.activeBase = 0;
        s.pendingSkillPressTick = -1;
        s.pendingSkillPressBits = 0;
        s.nextDecisionTick = std::min(s.nextDecisionTick, tick);
        return MakeButtonsTeamSafe(world, s.actorIndex, 0);
    }

    uint8_t out = pathDriving ? pathOut : s.activeBase;
    bool suppressSkill = false;

    if (s.jumpPlanKind != 0) {
        const int dir = static_cast<int>(s.jumpPlanDir);
        const uint8_t dirBit =
            (dir > 0) ? sf::BTN_RIGHT : ((dir < 0) ? sf::BTN_LEFT : 0);
        if (s.jumpPlanAirborne != 0) {
            // 空中只上升阶段按 W 降低重力；贴墙开始重新蓄力（jumpCharge>0）则松开 W。
            const uint8_t holdW = (self.vel.y > 0.0f && self.jumpCharge == 0) ? sf::BTN_UP : 0;
            out = static_cast<uint8_t>(holdW | dirBit);
            out = MakeButtonsTeamSafe(world, s.actorIndex, out, true);
        } else {
            // 蓄力阶段武器竖直向上：队友靠近上方则取消蓄力避免举武器误伤。
            const sf::Vec2 upAim{0.0f, 1.0f};
            if (WeaponAimThreatensTeammate(world, s.actorIndex, upAim) ||
                CurrentWeaponPoseThreatensTeammate(world, s.actorIndex)) {
                ClearJumpPlan(s);
                out = 0;
            } else {
                out = static_cast<uint8_t>(sf::BTN_UP |
                                           ((s.jumpPlanKind == 2) ? dirBit : 0));
                uint8_t safeOut = MakeButtonsTeamSafe(world, s.actorIndex, out, true);
                if (safeOut != out) {
                    out = safeOut;
                }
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
            const bool castTick =
                s.pendingSkillPressTick == tick && s.pendingSkillPressBits != 0;
            bool handled = false;
            if (moveDir != 0 && !WouldEnterSpikeAhead(world, self, moveDir, kSpikeLookahead) &&
                WouldEnterWormholeAhead(world, self, moveDir, 22.0f)) {
                float reach = 0.0f;
                if (CanJumpOverWormhole(world, self, moveDir, reach) &&
                    !JumpAimThreatensTeammate(world, s.actorIndex, moveDir)) {
                    StartJumpPlan(s, tick, moveDir, 1);
                    out = sf::BTN_UP;
                    suppressSkill = true;
                    s.stuckTicks = 0;
                    handled = true;
                } else {
                    if (!castTick) {
                        out = 0;
                        suppressSkill = true;
                    }
                    s.stuckTicks = 0;
                    handled = true;
                }
            }
            if (!handled && moveDir != 0 &&
                WouldEnterSpikeAhead(world, self, moveDir, kSpikeLookahead)) {
                float reach = 0.0f;
                bool canJump = CanJumpOverSpike(world, self, moveDir, reach);
                if (canJump) {
                    const float safeLandX =
                        self.pos.x + static_cast<float>(moveDir) * reach * 1.05f;
                    if (TeammateBlocksLanding(world, s.actorIndex, self, safeLandX,
                                              self.pos.y,
                                              ActorWeaponReach(world, self) + 26.0f)) {
                        canJump = false;
                    }
                }
                if (canJump && !JumpAimThreatensTeammate(world, s.actorIndex, moveDir)) {
                    StartJumpPlan(s, tick, moveDir, 1);
                    out = sf::BTN_UP;
                    suppressSkill = true;
                    s.stuckTicks = 0;
                    handled = true;
                } else {
                    // 地刺太宽/无法安全落地/落点有队友：停在安全距离，不硬闯。
                    // 但在技能发射 tick 保留本 tick 的方向键用于瞄准，从安全距离出招收尾。
                    if (!castTick) {
                        out = 0;
                        suppressSkill = true;
                    }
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
                    // 附近有角色(尤其队友/目标贴脸)时不靠起跳解卡：空中挥武器容易刮到队友。
                    bool actorNearLane = false;
                    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
                        if (j == s.actorIndex) {
                            continue;
                        }
                        const sf::Actor& other = world.actors[j];
                        if (other.active == 0 || other.dead != 0) {
                            continue;
                        }
                        const float odx = other.pos.x - self.pos.x;
                        const float ody = other.pos.y - self.pos.y;
                        if (std::fabs(ody) < 120.0f && odx * static_cast<float>(moveDir) > -40.0f &&
                            odx * static_cast<float>(moveDir) < 180.0f) {
                            actorNearLane = true;
                            break;
                        }
                    }
                    const bool corridorClear =
                        !actorNearLane && !SpikeInGroundCorridor(world, self, moveDir, 200.0f) &&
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
        // 靠近地刺时不长时间按住 W 误触发蓄力跳；其余情况允许抬臂向上瞄准。
        if ((out & sf::BTN_UP) != 0 && self.onGround != 0 && self.jumpCharge >= 24 &&
            (SpikeInGroundCorridor(world, self, 1, 150.0f) ||
             SpikeInGroundCorridor(world, self, -1, 150.0f))) {
            out = static_cast<uint8_t>(out & ~sf::BTN_UP);
            suppressSkill = true;
        }
        const uint8_t safeOut = MakeButtonsTeamSafe(world, s.actorIndex, out);
        if (safeOut != out) {
            out = safeOut;
            suppressSkill = true;
        }
    }

    // 6) 队友范围技能（毒滩/毒气/星光场/光圈）执行层强规避：踩到立刻横向离开。
    if (s.jumpPlanKind == 0 &&
        !ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f)) {
        const uint8_t selfTeam = world.match.actorTeam[s.actorIndex];
        for (int ei = 0; ei < sf::MAX_SKILL_ENTITIES; ++ei) {
            const sf::SkillEntity& e = world.skillEntities[ei];
            if (e.active == 0 || e.ownerIndex == static_cast<uint8_t>(s.actorIndex)) {
                continue;
            }
            if (world.match.actorTeam[e.ownerIndex] != selfTeam) {
                continue;
            }
            const bool area = e.kind == sf::SKILL_ENTITY_POISON_PUDDLE ||
                              e.kind == sf::SKILL_ENTITY_POISON_CLOUD ||
                              e.kind == sf::SKILL_ENTITY_MAGIC_WAND_STARS ||
                              e.kind == sf::SKILL_ENTITY_SHIELD_RING;
            if (!area) {
                continue;
            }
            const float dx = self.pos.x - e.pos.x;
            const float dy = self.pos.y - e.pos.y;
            const float dangerRadius = std::max(24.0f, e.radius) + sf::ACTOR_HALF_W + 8.0f;
            if (dx * dx + dy * dy >= dangerRadius * dangerRadius) {
                continue;
            }
            int awayDir = (dx >= 0.0f) ? 1 : -1;
            if (std::fabs(dx) < 2.0f) {
                awayDir = (self.facing >= 0) ? 1 : -1;
            }
            const float feet = self.pos.y - sf::ACTOR_HALF_H;
            auto AreaStepSafe = [&](int dir) {
                const float nx = self.pos.x + static_cast<float>(dir) * 16.0f;
                if (ActorBodyBlockedAt(world, self, nx, self.pos.y)) {
                    return false;
                }
                if (ActorBoxHitsSpikeAt(world, nx, self.pos.y, 2.0f)) {
                    return false;
                }
                if (!HasGroundSupport(world, nx, feet, 12.0f, tick, true)) {
                    return false;
                }
                return std::fabs(nx - e.pos.x) > std::fabs(self.pos.x - e.pos.x);
            };
            if (AreaStepSafe(awayDir)) {
                out = (awayDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else if (AreaStepSafe(-awayDir)) {
                out = (-awayDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else {
                out = 0;
            }
            suppressSkill = true;
            break;
        }
    }

    // 6) 个人空间硬约束：与队友贴得过近时优先拉开，避免摆动/转身/落地时武器刮到队友。
    if (s.jumpPlanKind == 0 && !ActorBoxHitsSpikeAt(world, self.pos.x, self.pos.y, 0.0f)) {
        const float keepOut = ActorWeaponReach(world, self) + 24.0f;
        int nearestMate = -1;
        float nearestSq = keepOut * keepOut;
        for (int j = 0; j < sf::MAX_ACTORS; ++j) {
            if (!IsSameTeamAlive(world, s.actorIndex, j)) {
                continue;
            }
            const sf::Actor& mate = world.actors[j];
            const float ddx = mate.pos.x - self.pos.x;
            const float ddy = mate.pos.y - self.pos.y;
            if (std::fabs(ddy) > 52.0f) {
                continue;
            }
            const float d2 = ddx * ddx + ddy * ddy;
            if (d2 < nearestSq) {
                nearestSq = d2;
                nearestMate = j;
            }
        }
        if (nearestMate >= 0) {
            const sf::Actor& mate = world.actors[nearestMate];
            const int awayDir = (self.pos.x >= mate.pos.x) ? 1 : -1;
            const float feet = self.pos.y - sf::ACTOR_HALF_H;
            auto CanSeparateStep = [&](int dir) {
                const float nx = self.pos.x + static_cast<float>(dir) * 16.0f;
                if (std::fabs(nx - mate.pos.x) <= std::fabs(self.pos.x - mate.pos.x)) {
                    return false;
                }
                if (ActorBodyBlockedAt(world, self, nx, self.pos.y)) {
                    return false;
                }
                if (ActorBoxHitsSpikeAt(world, nx, self.pos.y, 2.0f)) {
                    return false;
                }
                if (ActorBoxHitsSpringAt(world, nx, self.pos.y, 2.0f)) {
                    return false;
                }
                if (ActorBoxHitsWormholeAt(world, nx, self.pos.y, 2.0f)) {
                    return false;
                }
                if (!HasGroundSupport(world, nx, feet, 12.0f, tick, true)) {
                    return false;
                }
                // 两侧都有队友时不要被“远离最近队友”推着撞进另一个队友。
                for (int k = 0; k < sf::MAX_ACTORS; ++k) {
                    if (!IsSameTeamAlive(world, s.actorIndex, k)) {
                        continue;
                    }
                    const sf::Actor& other = world.actors[k];
                    if (std::fabs(other.pos.y - self.pos.y) > 52.0f) {
                        continue;
                    }
                    if (std::fabs(nx - other.pos.x) < std::fabs(self.pos.x - other.pos.x) - 0.5f) {
                        return false;
                    }
                }
                return true;
            };
            if (CanSeparateStep(awayDir)) {
                out = (awayDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else if (CanSeparateStep(-awayDir)) {
                out = (-awayDir > 0) ? sf::BTN_RIGHT : sf::BTN_LEFT;
            } else {
                out = 0;
            }
            suppressSkill = true;
        }
    }

    // 地面用 UP 键瞄准上方目标时，别让 W 持续按住意外蓄满 40 帧起跳：
    // 蓄力接近满值且没有计划跳跃时主动松开一帧重置，只保留瞄准效果。
    if (s.jumpPlanKind == 0 && self.onGround != 0 && self.jumpCharge >= 38 &&
        (out & sf::BTN_UP) != 0) {
        out = static_cast<uint8_t>(out & ~sf::BTN_UP);
        suppressSkill = true;
    }

    // 队友安全硬约束最后再兜底一次：个人空间/范围技能规避等覆盖后的方向也不能扫到/贴近队友。
    {
        const uint8_t safeFinal =
            MakeButtonsTeamSafe(world, s.actorIndex, out, s.jumpPlanKind != 0);
        if (safeFinal != out) {
            out = safeFinal;
            suppressSkill = true;
        }
    }

    // 6) 技能边沿脉冲：确保发射 tick 的基方向与决策一致，避免安全覆盖后打偏/打队友。
    if (s.pendingSkillPressTick == tick && s.pendingSkillPressBits != 0) {
        constexpr uint8_t kDirMask = static_cast<uint8_t>(
            sf::BTN_LEFT | sf::BTN_RIGHT | sf::BTN_UP | sf::BTN_DOWN);
        const uint8_t outBase = static_cast<uint8_t>(out & kDirMask);
        const uint8_t expectedBase = static_cast<uint8_t>(s.activeBase & kDirMask);
        if (!suppressSkill && outBase == expectedBase && s.jumpPlanKind == 0) {
            uint8_t fire = 0;
            const sf::Actor& selfNow = world.actors[s.actorIndex];
            if ((s.pendingSkillPressBits & 0x1u) != 0 && selfNow.skillCooldown <= 1) {
                fire |= sf::BTN_DASH;
            }
            if ((s.pendingSkillPressBits & 0x2u) != 0 && selfNow.ultimateCooldown <= 1) {
                fire |= sf::BTN_ULT;
            }
            if (fire != 0) {
                out = static_cast<uint8_t>(out | fire);
                RecordCast(world, s, tick, s.actorIndex, out, fire);
            }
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
    return "bot_advance";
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
    return ThinkAdvance(*state, *world, params);
}

} // extern "C"
