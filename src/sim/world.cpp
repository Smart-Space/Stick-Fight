#include <algorithm>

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

} // namespace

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
    ++world.tick;
}

void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]) {
    AimInput noAim[MAX_ACTORS] = {};
    SimStep(world, cmds, noAim);
}

} // namespace sf
