#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

constexpr float kRuyiStaffExtendProbabilityFallback = 70.0f; // 未配置时伸长技能概率（%）
constexpr int kRuyiStaffExtendDamageFallback = 12; // 未配置时伸长技能伤害
constexpr float kRuyiStaffExtendLengthScale = 3.0f; // 伸长期间的武器长度倍率
constexpr int kRuyiStaffExtendDurationTicks = 24; // 伸长持续时间（tick，0.4 秒）
constexpr float kRuyiStaffExtendKnockback = 900.0f; // 伸长攻击命中冲量

constexpr int kRuyiStaffOrbDamageFallback = 8; // 未配置时金色光球伤害
constexpr float kRuyiStaffOrbSpeed = 430.0f; // 光球飞行速度（世界单位/秒）
constexpr float kRuyiStaffOrbMaxDistance = 240.0f; // 光球最大飞行距离（世界单位）
constexpr float kRuyiStaffOrbRadius = 15.0f; // 光球碰撞半径（世界单位）
constexpr int kRuyiStaffOrbMaxLifeTicks = 600; // 光球最大存活时间（tick）
constexpr float kRuyiStaffOrbKnockback = 1000.0f; // 光球命中击退冲量

constexpr int kRuyiStaffUltDamageFallback = 20; // 未配置时刀剑通用大招伤害

float ResolveExtendProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].probability > 0.0f) {
        return actor.weaponSkills.small[0].probability;
    }
    return kRuyiStaffExtendProbabilityFallback;
}

int ResolveRuyiStaffExtendDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kRuyiStaffExtendDamageFallback;
}

int ResolveRuyiStaffOrbDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kRuyiStaffOrbDamageFallback;
}

int ResolveRuyiStaffUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kRuyiStaffUltDamageFallback;
}

} // namespace

namespace skill {

bool ActivateRuyiStaffSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0 || actor.ruyiStaffExtendTicks > 0) {
        return false;
    }

    const uint32_t roll = NextRandom(world.rngState) % 100u; // 确定性概率抽取（0..99）
    if (static_cast<float>(roll) < ResolveExtendProbability(actor)) {
        actor.ruyiStaffExtendLength = std::max(4.0f, actor.weaponTuning.length * kRuyiStaffExtendLengthScale);
        actor.ruyiStaffExtendTicks = kRuyiStaffExtendDurationTicks;
        actor.ruyiStaffExtendHitMask = 0;
        actor.weaponHitMask = 0; // 伸长技能可重新命中仍处于接触中的目标
        return true;
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const Vec2 staffDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const Vec2 orbSpawn = handPos + staffDir * std::max(4.0f, actor.weaponTuning.length);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->kind = SKILL_ENTITY_LIGHTSABER_ORB; // 复用光剑光球的模拟与碰撞规则
    ConfigureSkillCollision(*entity);
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::RuyiStaff);
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnHitEffect = 1; // 命中生成金箍棒金色火花
    entity->damage = ResolveRuyiStaffOrbDamage(actor);
    entity->knockback = kRuyiStaffOrbKnockback;
    entity->ageTicks = 0;
    entity->lifeTicks = kRuyiStaffOrbMaxLifeTicks;
    entity->pos = orbSpawn;
    entity->prevPos = entity->pos;
    entity->origin = entity->pos;
    entity->dir = handDir; // 发射方向取持武器手的小臂方向
    entity->vel = handDir * kRuyiStaffOrbSpeed;
    entity->angle = std::atan2(handDir.y, handDir.x);
    entity->prevAngle = entity->angle;
    entity->radius = kRuyiStaffOrbRadius;
    entity->maxDistance = kRuyiStaffOrbMaxDistance;
    return true;
}

void UpdateRuyiStaffExtension(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& attacker = world.actors[actorIndex];
    if (attacker.active == 0) {
        return;
    }
    if (attacker.dead != 0) {
        CancelRuyiStaffExtension(attacker);
        return;
    }

    const int damage = ResolveRuyiStaffExtendDamage(attacker);
    // 本 tick 未接触的目标重新武装：连续接触只结算一次，接触断开后再次接触可再次造成伤害。
    attacker.ruyiStaffExtendHitMask = static_cast<uint8_t>(
        attacker.ruyiStaffExtendHitMask & attacker.weaponContactMask);
    const uint8_t pending = static_cast<uint8_t>(
        attacker.weaponContactMask & ~attacker.ruyiStaffExtendHitMask);
    for (int targetIndex = 0; targetIndex < MAX_ACTORS; ++targetIndex) {
        const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
        if ((pending & bit) == 0 || targetIndex == actorIndex) {
            continue;
        }
        Actor& target = world.actors[targetIndex];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }

        attacker.ruyiStaffExtendHitMask =
            static_cast<uint8_t>(attacker.ruyiStaffExtendHitMask | bit);
        attacker.weaponHitMask = static_cast<uint8_t>(attacker.weaponHitMask | bit);
        const WeaponContact& contact = attacker.weaponContacts[targetIndex];
        const Vec2 point = (contact.valid != 0) ? contact.point : target.pos;
        const Vec2 normal = (contact.valid != 0)
                                ? contact.normal
                                : Vec2{static_cast<float>(attacker.facing), 0.0f};
        ApplyActorBodyImpulse(world, targetIndex, normal * kRuyiStaffExtendKnockback, point,
                              BODY_TORSO, LIMB_NONE, 0, 0.5f, normal);
        ApplySkillDamage(world, actorIndex, targetIndex, damage, point, normal,
                         static_cast<uint8_t>(WeaponKind::RuyiStaff),
                         true, false); // 小技能伸长击杀不断头
    }

    --attacker.ruyiStaffExtendTicks;
    if (attacker.ruyiStaffExtendTicks == 0) {
        CancelRuyiStaffExtension(attacker);
    }
}

void CancelRuyiStaffExtension(Actor& actor) {
    actor.ruyiStaffExtendTicks = 0;
    actor.ruyiStaffExtendLength = 0.0f;
    actor.ruyiStaffExtendHitMask = 0;
}

bool ActivateRuyiStaffUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    return SpawnCrescentUltimate(world, actorIndex, handPos, handDir,
                                 ResolveRuyiStaffUltDamage(actor),
                                 static_cast<uint8_t>(WeaponKind::RuyiStaff));
}

} // namespace skill

} // namespace sf
