#include <algorithm>
#include <cmath>

#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/world.h"

namespace sf {

namespace {

// 解析 D11 对局出生点：正常多人按人数预留出生点并随机打乱顺序。
MatchInfo ResolveMatchInfo(uint32_t seed, const MatchSetup* setup) {
    MatchInfo info{};
    const MatchSetup req = setup != nullptr ? *setup : MatchSetup{};
    info.mode = (req.mode == MATCH_MULTIPLAYER) ? MATCH_MULTIPLAYER : MATCH_BOT_1V3;
    info.gameRule = (req.gameRule < kGameRuleCount) ? req.gameRule : GAME_RULE_NORMAL;
    const uint32_t rollSeed = (req.shuffleSeed != 0u) ? req.shuffleSeed : ((seed != 0u) ? seed : 1u);
    info.rollSeed = rollSeed;
    uint32_t rng = rollSeed;
    auto Next = [&rng]() { return NextRandom(rng); };

    for (int i = 0; i < MAX_ACTORS; ++i) {
        info.actorActive[i] = 0;
        info.actorTeam[i] = 0;
        info.actorSpawn[i] = 0;
        info.spawnSlotsUsed[i] = 0;
    }

    if (info.mode == MATCH_MULTIPLAYER) {
        const int players = std::clamp(static_cast<int>(req.playerCount), 2, MAX_ACTORS);
        info.playerCount = static_cast<uint8_t>(players);
        info.actorCount = static_cast<uint8_t>(players);

        // 预留规则：2 人 → 出生点 2、4；3 人 → 1、4 加随机 2 或 3；4 人 → 四个全用。
        int slots[MAX_ACTORS] = {0, 1, 2, 3};
        int slotCount = 0;
        if (players == 2) {
            slots[slotCount++] = 1; // spawn 2
            slots[slotCount++] = 3; // spawn 4
        } else if (players == 3) {
            slots[slotCount++] = 0; // spawn 1
            slots[slotCount++] = 3; // spawn 4
            slots[slotCount++] = (Next() & 1u) != 0u ? 1 : 2; // spawn 2 or 3
        } else {
            slotCount = 4;
            slots[0] = 0;
            slots[1] = 1;
            slots[2] = 2;
            slots[3] = 3;
        }

        // Fisher-Yates 打乱出生点，使参与者与出生点的对应顺序随机。
        for (int i = slotCount - 1; i > 0; --i) {
            const int j = static_cast<int>(Next() % static_cast<uint32_t>(i + 1));
            std::swap(slots[i], slots[j]);
        }

        for (int i = 0; i < players; ++i) {
            info.actorActive[i] = 1;
            info.actorTeam[i] = static_cast<uint8_t>(i); // 正常多人各自独立阵营
            info.actorSpawn[i] = static_cast<uint8_t>(slots[i]);
            info.spawnSlotsUsed[slots[i]] = 1;
        }
    } else {
        // 人机模式：默认玩家占出生点 1、Bot 占后续出生点；Release 请求随机时
        // 只在原可用出生点集合（spawn1..spawn(1+botCount)）内打乱分配。
        // freeForAll 时每个 Bot 各自独立阵营。
        const int bots = std::clamp(static_cast<int>(req.botCount), 1, MAX_ACTORS - 1);
        const int total = 1 + bots;
        info.botCount = static_cast<uint8_t>(bots);
        info.playerCount = static_cast<uint8_t>(total);
        info.actorCount = static_cast<uint8_t>(total);

        int slots[MAX_ACTORS] = {0, 1, 2, 3};
        if (req.shuffleBotSpawns != 0) {
            for (int i = total - 1; i > 0; --i) {
                const int j = static_cast<int>(Next() % static_cast<uint32_t>(i + 1));
                std::swap(slots[i], slots[j]);
            }
        }

        for (int i = 0; i < MAX_ACTORS; ++i) {
            const bool used = (i < total);
            info.actorActive[i] = used ? 1 : 0;
            info.actorTeam[i] = (i == 0) ? 0 : (req.freeForAll != 0 ? static_cast<uint8_t>(i) : 1);
            info.actorSpawn[i] = used ? static_cast<uint8_t>(slots[i]) : 0;
        }
        for (int i = 0; i < total; ++i) {
            info.spawnSlotsUsed[slots[i]] = 1;
        }
    }
    return info;
}

bool IsAliveActor(const World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    return actor.active != 0 && actor.dead == 0;
}

int AliveActorCount(const World& world) {
    int count = 0;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (IsAliveActor(world, i)) {
            ++count;
        }
    }
    return count;
}

// 从 current 之后按角色槽位循环查找下一个存活角色；current < 0 表示从头开始。
int NextAliveActorAfter(const World& world, int current) {
    for (int step = 1; step <= MAX_ACTORS; ++step) {
        const int idx = (current + step) % MAX_ACTORS;
        if (IsAliveActor(world, idx)) {
            return idx;
        }
    }
    return -1;
}

Vec2 DarkForestNormalizeOr(Vec2 value, Vec2 fallback) {
    const float lenSq = LengthSq(value);
    if (lenSq <= 1e-8f) {
        return fallback;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {value.x * invLen, value.y * invLen};
}

float DarkForestDistSqPointSegment(Vec2 point, Vec2 a, Vec2 b) {
    const Vec2 ab = b - a;
    const float lenSq = LengthSq(ab);
    if (lenSq <= 1e-8f) {
        return LengthSq(point - a);
    }
    const float t = std::clamp(Dot(point - a, ab) / lenSq, 0.0f, 1.0f);
    return LengthSq(point - (a + ab * t));
}

bool DarkForestSegmentTouchesVision(Vec2 a, Vec2 b, Vec2 center, float radius) {
    return DarkForestDistSqPointSegment(center, a, b) <= radius * radius;
}

bool SkillEntityVisibleInDarkForest(const SkillEntity& entity, Vec2 center) {
    const float visionRadius = DARK_FOREST_VISION_RADIUS;
    switch (entity.collisionShape) {
    case SCS_SPIN_CAPSULE: {
        const Vec2 axis{std::cos(entity.angle), std::sin(entity.angle)};
        const float halfLen = std::max(0.0f, entity.length) * 0.5f;
        return DarkForestSegmentTouchesVision(
            entity.pos - axis * halfLen, entity.pos + axis * halfLen, center,
            visionRadius + std::max(0.5f, entity.bladeRadius));
    }
    case SCS_SHARD_CAPSULE: {
        const Vec2 dir = DarkForestNormalizeOr(
            entity.dir, DarkForestNormalizeOr(entity.vel, {1.0f, 0.0f}));
        const float halfLen = std::max(0.0f, entity.length) * 0.5f;
        return DarkForestSegmentTouchesVision(
            entity.pos - dir * halfLen, entity.pos + dir * halfLen, center,
            visionRadius + std::max(1.0f, entity.radius));
    }
    case SCS_POLYLINE: {
        const int pointCount =
            ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
        const float pad = std::max(0.5f, entity.radius);
        if (pointCount <= 0) {
            return LengthSq(entity.pos - center) <=
                   (visionRadius + pad) * (visionRadius + pad);
        }
        if (pointCount == 1) {
            return LengthSq(entity.pathPoints[0] - center) <=
                   (visionRadius + pad) * (visionRadius + pad);
        }
        for (int i = 0; i + 1 < pointCount; ++i) {
            if (DarkForestSegmentTouchesVision(entity.pathPoints[i], entity.pathPoints[i + 1],
                                               center, visionRadius + pad)) {
                return true;
            }
        }
        return false;
    }
    case SCS_LINE_BEAM: {
        const Vec2 dir = DarkForestNormalizeOr(entity.dir, {1.0f, 0.0f});
        const float len = std::max(0.0f, entity.length);
        return DarkForestSegmentTouchesVision(
            entity.origin, entity.origin + dir * len, center,
            visionRadius + std::max(1.0f, entity.radius));
    }
    case SCS_LINE_BOLT: {
        const Vec2 dir = DarkForestNormalizeOr(entity.dir, {1.0f, 0.0f});
        const float len = std::max(0.0f, entity.maxDistance);
        return DarkForestSegmentTouchesVision(
            entity.origin, entity.origin + dir * len, center,
            visionRadius + std::max(1.0f, std::min(entity.radius, 3.0f)));
    }
    case SCS_POLYGON_OUTLINE:
    default: {
        const float pad = std::max(std::max(0.5f, entity.radius), entity.bladeRadius);
        return LengthSq(entity.pos - center) <= (visionRadius + pad) * (visionRadius + pad);
    }
    }
}

} // namespace

int CurrentInvisibleActor(const World& world) {
    if (world.match.gameRule != GAME_RULE_INVISIBLE || world.invisActor >= MAX_ACTORS) {
        return -1;
    }
    const int actorIndex = static_cast<int>(world.invisActor);
    return IsAliveActor(world, actorIndex) ? actorIndex : -1;
}

int NextInvisibleActor(const World& world) {
    if (world.match.gameRule != GAME_RULE_INVISIBLE || AliveActorCount(world) < 2) {
        return -1;
    }
    return NextAliveActorAfter(world, CurrentInvisibleActor(world));
}

bool IsActorInvisible(const World& world, int actorIndex) {
    if (world.match.gameRule != GAME_RULE_INVISIBLE) {
        return false;
    }
    return actorIndex == CurrentInvisibleActor(world);
}

void ApplyBotVisionRules(World& view, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    if (view.match.gameRule == GAME_RULE_INVISIBLE) {
        const int hiddenActor = CurrentInvisibleActor(view);
        if (hiddenActor >= 0 && hiddenActor != actorIndex) {
            view.actors[hiddenActor].active = 0;
        }
        return;
    }
    if (view.match.gameRule != GAME_RULE_DARK_FOREST || view.actors[actorIndex].active == 0) {
        return;
    }

    const Vec2 center = view.actors[actorIndex].pos;
    const float visionRadiusSq = DARK_FOREST_VISION_RADIUS * DARK_FOREST_VISION_RADIUS;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (i == actorIndex || view.actors[i].active == 0) {
            continue;
        }
        if (LengthSq(view.actors[i].pos - center) > visionRadiusSq) {
            view.actors[i].active = 0;
        }
    }

    // 技能实体同样只能看到视野光圈内的部分，并同步重建活跃位图。
    uint64_t activeLo = 0;
    uint64_t activeHi = 0;
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        SkillEntity& entity = view.skillEntities[i];
        if (entity.active == 0) {
            continue;
        }
        if (!SkillEntityVisibleInDarkForest(entity, center)) {
            entity.active = 0;
            continue;
        }
        if (i < 64) {
            activeLo |= (uint64_t{1} << i);
        } else {
            activeHi |= (uint64_t{1} << (i - 64));
        }
    }
    view.skillActiveLo = activeLo;
    view.skillActiveHi = activeHi;
}

void StepGameRule(World& world) {
    if (world.match.gameRule != GAME_RULE_INVISIBLE) {
        world.invisActor = 0xFF;
        world.invisTicksLeft = 0;
        return;
    }
    if (AliveActorCount(world) <= 1) {
        world.invisActor = 0xFF;
        world.invisTicksLeft = 0;
        return;
    }
    if (CurrentInvisibleActor(world) < 0 || world.invisTicksLeft <= 0) {
        const int current = (world.invisActor < MAX_ACTORS) ? static_cast<int>(world.invisActor) : -1;
        const int next = NextAliveActorAfter(world, current);
        world.invisActor = (next >= 0) ? static_cast<uint8_t>(next) : 0xFF;
        world.invisTicksLeft = INVISIBLE_TURN_TICKS;
    }
    if (world.invisTicksLeft > 0) {
        --world.invisTicksLeft;
    }
}

int ApplyGameRuleDamage(World& world, int attackerIndex, int targetIndex, int damage) {
    if (targetIndex < 0 || targetIndex >= MAX_ACTORS || damage <= 0) {
        return 0;
    }
    Actor& target = world.actors[targetIndex];
    if (target.active == 0) {
        return 0;
    }
    const int before = target.hp;
    target.hp = std::max(0, before - damage);
    const int dealt = before - target.hp;
    if (world.match.gameRule == GAME_RULE_LIFESTEAL && dealt > 0 &&
        attackerIndex >= 0 && attackerIndex < MAX_ACTORS && attackerIndex != targetIndex) {
        Actor& attacker = world.actors[attackerIndex];
        if (attacker.active != 0 && attacker.dead == 0 && attacker.hp > 0) {
            const int heal = (dealt * LIFESTEAL_PERCENT) / 100;
            if (heal > 0) {
                attacker.hp = std::min(attacker.maxHp, attacker.hp + heal);
            }
        }
    }
    return dealt;
}

void WorldInit(World& world, uint32_t seed, const Tuning& tune, const char* mapPath,
               const MatchSetup* setup) {
    world = World{};
    world.seed = seed;
    world.rngState = (seed != 0u) ? seed : 0x9E3779B9u; // xorshift32 must not be zero
    world.tune = tune;
    world.tick = 0;
    world.match = ResolveMatchInfo(seed, setup);

    if (!(mapPath != nullptr && mapPath[0] != '\0' && LoadMap(world.map, mapPath))) {
        world.map = TileMap{};
        BuildFallbackMap(world.map);
    }
    RebuildTileCaches(world.map);

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        a = Actor{};
        if (world.match.actorActive[i] == 0) {
            a.active = 0;
            continue;
        }
        a.active = 1;
        const int spawnSlot = std::clamp(static_cast<int>(world.match.actorSpawn[i]), 0,
                                         MAX_ACTORS - 1);
        if (world.map.spawnValid[spawnSlot] != 0) {
            a.pos = world.map.spawns[spawnSlot];
        } else {
            const float maxX = std::max(ACTOR_HALF_W,
                                       static_cast<float>(world.map.width * TILE_SIZE) - ACTOR_HALF_W);
            const float maxY = std::max(ACTOR_HALF_H,
                                       static_cast<float>(world.map.height * TILE_SIZE) - ACTOR_HALF_H);
            a.pos.x = Clamp(4.0f * static_cast<float>(TILE_SIZE) +
                                static_cast<float>(spawnSlot) * 3.0f * static_cast<float>(TILE_SIZE),
                            ACTOR_HALF_W, maxX);
            a.pos.y = Clamp(5.0f * static_cast<float>(TILE_SIZE) + ACTOR_HALF_H, ACTOR_HALF_H, maxY);
        }
        a.prevPos = a.pos;
        a.facing = 1;
        InitStickPose(world, a);
        InitWeaponPose(world, a);
        ResetActorSkillState(a); // 技能冷却初始状态：小技能可用，大招从开局开始冷却
    }
}

void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS],
             const AimInput (&aims)[MAX_ACTORS]) {
    // 将本 tick 的可选模拟指向写入角色；aims 为全 0 时沿用按钮位八向指向。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        a.aimAnalog = (aims[i].active != 0) ? 1 : 0;
        a.aimIgnoreButtons = (aims[i].ignoreButtons != 0) ? 1 : 0;
        a.aimAngle = aims[i].angle;
    }

    // D10 地图元素：移动平台先推进并携带站立的角色，再处理角色控制与碰撞。
    StepMapEntities(world);

    // D9 武器技能输入与高速冲击速度在角色控制器之前更新。
    StepSkillInput(world, cmds);

    bool tileNeedsResolve[MAX_ACTORS] = {};
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active == 0 || a.dead != 0) {
            continue;
        }
        a.prevPos = a.pos;
        tileNeedsResolve[i] = StepController(world, i, cmds[i]);
    }
    // 死亡布娃娃先积分并约束到地形，再参与角色/武器碰撞。
    // 记录本 tick 结算后的根位置：仅当后续角色/武器碰撞真正移动了布娃娃时
    // 才需要在末尾再次收敛到地形约束，避免静止尸体每 tick 重复多次约束求解。
    Vec2 ragdollAnchors[MAX_ACTORS] = {};
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active != 0 && a.dead != 0) {
            StepRagdoll(world, i);
            ragdollAnchors[i] = a.pos;
        }
    }

    ResolveActorCollisions(world, tileNeedsResolve);

    // 武器二级摆先用上一 tick 的手臂姿态推进，并在子步内与其他角色身体交换冲量，
    // 然后统一推进 StickPose（使所有根位移和冲量在姿态中同步生效）。
    StepWeapons(world);

    for (int i = 0; i < MAX_ACTORS; ++i) {
        StepStickPose(world, i);
    }
    // 姿态更新后立即修正活人身体与地形的穿插（强击退把髋部弹簧压进墙角/低顶时，
    // 若拖到下一 tick 才解算，节点会从格子内部按最近面弹出，可能穿墙）。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active != 0 && a.dead == 0) {
            ResolveActorBodyTilesCurrentPose(world, a);
        }
    }
    // 武器/角色碰撞后若布娃娃被整体/节点推动，再让其收敛到地形约束内。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active != 0 && a.dead != 0 &&
            (a.pos.x != ragdollAnchors[i].x || a.pos.y != ragdollAnchors[i].y)) {
            ResolveRagdollTiles(world, a);
        }
    }

    // 技能实体命中与高速冲击结算在姿态更新后、普通攻击结算前完成；
    // 这样技能击杀也能使用当前 tick 的姿态初始化死亡布娃娃。
    StepSkillEntities(world);
    // 毒滩/毒气团的保底残留毒素：技能实体结算后逐角色推进离场跳伤。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        skill::UpdatePoisonLinger(world, i);
    }
    StepCombat(world);
    StepMapTriggers(world); // D10 弹簧板/尖刺触发（使用本 tick 更新后的姿态与位置）
    StepGameRule(world);    // Release 规则推进：在伤害/死亡结算之后轮换隐身角色
    ++world.tick;
}

void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]) {
    AimInput noAim[MAX_ACTORS] = {};
    SimStep(world, cmds, noAim);
}

} // namespace sf
