#pragma once

#include <cstdint>

#include "sim/math.h"
#include "sim/skill/skill_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"

namespace sf {

struct StickBodyCache;

// D9 武器技能总入口（sim/skill/skill.cpp）。
// 输入触发与技能运行状态在 StepSkillInput 中处理（位于控制器移动之前）；
// 技能实体移动/命中与打刀冲击结算在 StepSkillEntities 中处理（位于姿态更新之后、
// 普通攻击 StepCombat 之前）。
void StepSkillInput(World& world, const InputCmd (&cmds)[MAX_ACTORS]);
void StepSkillEntities(World& world);
void ResetActorSkillState(Actor& actor); // 切换预览武器/重置时清空技能运行状态并恢复开局冷却

namespace skill {

// 从固定池里取一个空技能实体槽并复位；池满返回 nullptr。
SkillEntity* SpawnSkillEntity(World& world);

// 取持武器手的手心世界坐标与小臂（手）指向；用于“沿手的方向”而非剑的方向施放。
// 方向来自 elbow -> hand，不使用 weaponPose.angle（剑的二级摆可能滞后/偏离）。
void SolveWeaponHandAim(const Actor& actor, const StickSkeleton& skeleton, Vec2& outHandPos,
                        Vec2& outHandDir);

// 统一技能伤害结算：扣血、更新 lastHurtTick、可选写入 HitEvent（既有武器特效）、
// 血量归零时切入死亡布娃娃（一局内不复活）。跳过自身/已死亡目标。
// isUltimate=true 表示本次伤害来自大招；若该伤害击杀目标，目标会断头且头部作为独立刚体被击飞。
// 小技能（isUltimate=false）击杀时按接触点所在部位断开对应手臂/腿，断肢作为独立刚体飞出。
void ApplySkillDamage(World& world, int attackerIndex, int targetIndex, int damage, Vec2 point,
                      Vec2 normal, uint8_t weaponKind, bool spawnHitEffect, bool isUltimate);

// 刀剑类大招通用：从 origin 沿 baseDir 生成三个新月形冲击波，
// 方向相对 baseDir 为 -30°/0°/+30°（相邻夹角 30°）。
// 返回是否至少生成了一个冲击波（技能池满时失败，不进入冷却）。
// 打刀传持武器手位置与手方向；光剑传光剑剑尖与光剑指向（见 lightsaber.cpp）。
bool SpawnCrescentUltimate(World& world, int actorIndex, Vec2 origin, Vec2 baseDir, int damage,
                           uint8_t weaponKind, bool spawnHitEffect = false);

// 打刀 M 高速冲击：碰撞对记录接触点/法向（由 body_collision.cpp 在角色碰撞时调用），
// 随后在 StepSkillEntities 中按“同一连续接触每目标一次、断开后可再次命中”结算伤害。
void RecordKatanaRushContact(World& world, int attackerIndex, int targetIndex, Vec2 point,
                             Vec2 normal);

// 各武器专属技能实现（位于 sim/skill/<武器类型>/<武器名>.cpp）。
// 返回是否成功施放；成功才由 StepSkillInput 写入冷却。
bool ActivateKatanaSmall(World& world, int actorIndex, const StickSkeleton& skeleton,
                         Vec2 aimDir);
bool ActivateKatanaUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void ApplyKatanaRushVelocity(Actor& actor);
void UpdateKatanaRush(World& world, int actorIndex);

bool ActivateLightsaberSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateLightsaberUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateRuyiStaffSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateRuyiStaffUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateRuyiStaffExtension(World& world, int actorIndex);
void CancelRuyiStaffExtension(Actor& actor);
bool ActivateMagicWandSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateMagicWandUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateMagicWandSkillEntity(World& world, int entityIndex);
bool ActivateIceConeSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateIceConeUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateIceConeSkillEntity(World& world, int entityIndex);
bool ActivateBowSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateBowUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateBowSkillEntity(World& world, int entityIndex);
bool ActivatePistolSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivatePistolUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateAk47Small(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateAk47Ultimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateLaserSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateLaserUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateLaserSkillEntity(World& world, int entityIndex);
bool ActivateThrowingKnifeSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateThrowingKnifeUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateBoomerangSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateBoomerangUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateShieldSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateShieldUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateHammerSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateHammerUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateMeteorHammerSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateMeteorHammerUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivatePoisonJarSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivatePoisonJarUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivatePlayingCardSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivatePlayingCardUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdatePlayingCardSkillEntity(World& world, int entityIndex);
bool ActivateBrushSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateBrushUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateBrushSkillEntity(World& world, int entityIndex);
bool ActivateMagnetSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateMagnetUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateMagnetSkillEntity(World& world, int entityIndex);
bool ActivateShurikenSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateShurikenUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateShurikenSkillEntity(World& world, int entityIndex);
bool ActivateBombSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateBombUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateBombSkillEntity(World& world, int entityIndex, StickBodyCache* actorBodies = nullptr);
bool ActivateTridentSmall(World& world, int actorIndex, const StickSkeleton& skeleton);
bool ActivateTridentUltimate(World& world, int actorIndex, const StickSkeleton& skeleton);
void UpdateTridentSkillEntity(World& world, int entityIndex);

// 回旋镖抛掷实体逐 tick 推进与碰撞结算（实现位于 sim/skill/飞刀/boomerang.cpp）。
void UpdateBoomerangThrown(World& world, int entityIndex);

// 盾牌技能实体逐 tick 推进与碰撞结算（实现位于 sim/skill/飞刀/shield.cpp）。
void UpdateShieldThrown(World& world, int entityIndex);
void UpdateShieldRing(World& world, int entityIndex);

// 锤子大招实体推进（实现位于 sim/skill/飞刀/hammer.cpp）。
void UpdateHammerUlt(World& world, int entityIndex);

// 流星锤远掷/定身实体推进（实现位于 sim/skill/飞刀/meteor_hammer.cpp）。
void UpdateMeteorHammerThrown(World& world, int entityIndex);

// 毒药罐技能实体推进（毒液滴/射线毒液/毒液滩/毒气罐/毒物气团，位于 sim/skill/手枪/poison_jar.cpp）。
// actorBodies 为 StepSkillEntities 内共享的角色身体缓存（可空）。
void UpdatePoisonJarSkillEntity(World& world, int entityIndex,
                                StickBodyCache* actorBodies = nullptr);
// 残留毒素保底：毒滩/毒气团命中后逐 tick 结算的离场持续伤害。
void UpdatePoisonLinger(World& world, int actorIndex);

} // namespace skill

} // namespace sf
