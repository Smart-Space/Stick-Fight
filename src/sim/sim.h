#pragma once

#include <cstdint>
#include <string_view>

#include "sim/ability.h"
#include "sim/pose.h"
#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf {

// --- Module function declarations (implemented in src/sim/*.cpp) ---

// controller.cpp (D1-D2)
void StepController(World& world, int actorIndex, InputCmd cmd);

// 角色之间的完全弹性碰撞（质量相同，动量守恒）。
void ResolveActorCollisions(World& world);

// map.cpp (D1 ASCII, D10 Tiled .tmj)
bool LoadMapAscii(TileMap& map, const char* path);
void BuildFallbackMap(TileMap& map);

// ragdoll.cpp (D7)
void StepRagdoll(World& world, int actorIndex);

// combat.cpp (D6-D7)
void StepCombat(World& world);

// bot.cpp (D11)
InputCmd ThinkBot(const World& world, int actorIndex);

} // namespace sf
