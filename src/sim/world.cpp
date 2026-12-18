#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/world.h"

namespace sf {

void WorldInit(World& world, uint32_t seed, const Tuning& tune, const char* mapPath) {
    world = World{};
    world.seed = seed;
    world.rngState = (seed != 0u) ? seed : 0x9E3779B9u; // xorshift32 must not be zero
    world.tune = tune;
    world.tick = 0;
    world.freezeTicks = 0;

    if (!(mapPath != nullptr && mapPath[0] != '\0' && LoadMap(world.map, mapPath))) {
        world.map = TileMap{};
        BuildFallbackMap(world.map);
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        a = Actor{};
        a.active = 1;
        if (world.map.spawnValid[i] != 0) {
            a.pos = world.map.spawns[i];
        } else {
            const float maxX = std::max(ACTOR_HALF_W,
                                       static_cast<float>(world.map.width * TILE_SIZE) - ACTOR_HALF_W);
            const float maxY = std::max(ACTOR_HALF_H,
                                       static_cast<float>(world.map.height * TILE_SIZE) - ACTOR_HALF_H);
            a.pos.x = Clamp(4.0f * static_cast<float>(TILE_SIZE) +
                                static_cast<float>(i) * 3.0f * static_cast<float>(TILE_SIZE),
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

void SimStep(World& world, const InputCmd (&cmds)[MAX_ACTORS]) {
    // Hitstop: sim time stops, render time keeps going (camera/particles later).
    if (world.freezeTicks > 0) {
        --world.freezeTicks;
        for (Actor& a : world.actors) {
            if (a.active != 0) {
                a.prevPos = a.pos;
                if (a.dead != 0) {
                    HoldRagdollPose(a);
                } else {
                    HoldStickPose(a);
                }
                HoldWeaponPose(a);
            }
        }
        HoldSkillEntities(world); // 技能实体同样在停帧期间保持上一/当前插值位置
        ++world.tick;
        return;
    }

    // D10 地图元素：移动平台先推进并携带站立的角色，再处理角色控制与碰撞。
    StepMapEntities(world);

    // D9 武器技能输入与高速冲击速度在角色控制器之前更新。
    StepSkillInput(world, cmds);

    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active == 0 || a.dead != 0) {
            continue;
        }
        a.prevPos = a.pos;
        StepController(world, i, cmds[i]);
    }

    // D7：死亡布娃娃先积分并约束到地形，再参与角色/武器碰撞。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active != 0 && a.dead != 0) {
            StepRagdoll(world, i);
        }
    }

    ResolveActorCollisions(world);

    // 武器二级摆先用上一 tick 的手臂姿态推进，并在子步内与其他角色身体交换冲量，
    // 然后统一推进 StickPose（使所有根位移和冲量在姿态中同步生效）。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        StepWeapon(world, i);
    }

    for (int i = 0; i < MAX_ACTORS; ++i) {
        StepStickPose(world, i);
    }
    // 武器/角色碰撞后再次让布娃娃收敛到地形约束内。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        Actor& a = world.actors[i];
        if (a.active != 0 && a.dead != 0) {
            ResolveRagdollTiles(world, a);
        }
    }

    // 技能实体命中与高速冲击结算在姿态更新后、普通攻击结算前完成；
    // 这样技能击杀也能使用当前 tick 的姿态初始化死亡布娃娃。
    StepSkillEntities(world);
    StepCombat(world);
    StepMapTriggers(world); // D10 弹簧板/尖刺触发（使用本 tick 更新后的姿态与位置）
    ++world.tick;
}

} // namespace sf
