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
// 返回 true 表示控制器结束后仍需在碰撞阶段末尾补一次地形解算。
bool StepController(World& world, int actorIndex, InputCmd cmd);

// 角色之间的完全弹性碰撞（质量相同，动量守恒）。
void ResolveActorCollisions(World& world, bool* needsTile = nullptr);

// map.cpp (D1 ASCII, D10 Tiled .tmj)
bool LoadMapAscii(TileMap& map, const char* path);
bool LoadMapTiled(TileMap& map, const char* path);
// 按扩展名选择 Tiled（.tmj / .json）或 ASCII（.txt）加载。
bool LoadMap(TileMap& map, const char* path);
void BuildFallbackMap(TileMap& map);
// 重新生成 TileMap 的列/移动平台派生索引；地图内容写入后调用一次即可。
void RebuildTileCaches(TileMap& map);

// D10 地图实体：移动平台推进与角色携带（每 tick 在控制器之前调用）。
void StepMapEntities(World& world);
// D10 地图实体触发：弹簧板 / 尖刺 onEnter / onStay（每 tick 在姿态与技能结算后调用）。
void StepMapTriggers(World& world);
// 查询一个轴对齐盒与滑冰/蜂蜜地形的接触位掩码（ActorTerrainFlag）。
uint8_t QueryTerrainContact(const World& world, Vec2 center, Vec2 halfExtents);

// 圆 vs 轴对齐矩形（法向从矩形指向圆心，depth 为穿透深度）。
bool CircleAABBContact(Vec2 center, float radius, Vec2 min, Vec2 max, Vec2& outNormal,
                       float& outDepth);
// 圆 vs 所有移动平台中最深的接触；outEntityIndex 返回实体下标。
bool CircleMovingPlatformContact(const World& world, Vec2 center, float radius, Vec2& outNormal,
                                 float& outDepth, int& outEntityIndex);
// 圆 vs 旋转板。oneWay=true 时只碰撞正面（单向平台语义，供武器技能使用）：
// motion 为本 tick 位移，朝正面外法向运动时可穿过。oneWay=false 时整块板不可穿过（角色/布娃娃）。
bool CircleRotatingBoardContact(const World& world, Vec2 center, float radius, Vec2 motion,
                                bool oneWay, Vec2& outNormal, float& outDepth,
                                int& outEntityIndex);

// ragdoll.cpp (D7)
void StepRagdoll(World& world, int actorIndex);

// combat.cpp (D6-D7)
void StepCombat(World& world);

// bot.cpp (D11)
InputCmd ThinkBot(const World& world, int actorIndex);

} // namespace sf
