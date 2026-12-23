#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/types.h"

namespace sf {

namespace {

constexpr float kPistolBulletSpeed = 520.0f; // 普通抛物线子弹初速度（世界单位/秒）
constexpr float kPistolBulletGravity = 420.0f; // 普通子弹重力加速度（世界单位/秒²）
constexpr float kPistolBulletRadius = 3.5f; // 普通子弹碰撞半径（世界单位）
constexpr int kPistolBulletLifeTicks = 600; // 普通子弹安全存活上限（tick）
constexpr float kPistolRaySpeed = 1800.0f; // 射线子弹飞行速度（世界单位/秒）
constexpr float kPistolRayRadius = 2.8f; // 射线子弹碰撞半径（世界单位）
constexpr int kPistolRayLifeTicks = 1200; // 射线子弹安全存活上限（tick）
constexpr int kPistolRaySpacingTicks = 4; // 三连射相邻射线的发射间隔（tick）
constexpr float kPistolGrenadeSpeed = 390.0f; // 榴弹初速度（世界单位/秒）
constexpr float kPistolGrenadeGravity = 260.0f; // 榴弹重力加速度（世界单位/秒²）
constexpr float kPistolGrenadeRadius = 4.0f; // 榴弹碰撞半径（世界单位）
constexpr float kPistolExplosionRadius = 42.0f; // 榴弹爆炸伤害半径（世界单位）
constexpr int kPistolBulletDamageFallback = 8; // JSON 未配置时普通子弹的伤害
constexpr int kPistolRayDamageFallback = 5; // JSON 未配置时射线子弹单发伤害
constexpr int kPistolGrenadeDamageFallback = 25; // JSON 未配置时榴弹伤害
constexpr float kPistolBulletProbabilityFallback = 70.0f; // 普通子弹分支概率（百分比）
constexpr float kPistolMuzzleOffset = 2.0f; // 枪口越过武器长度的距离（世界单位）
constexpr float kPistolBulletKnockback = 360.0f; // 普通子弹命中击退冲量
constexpr float kPistolRayKnockback = 750.0f; // 射线子弹单发击退冲量（三连射可叠加）
constexpr float kPistolGrenadeKnockback = 900.0f; // 榴弹爆炸击退冲量（明显大于子弹）

float PistolBulletProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return actor.weaponSkills.small[0].probability;
    }
    return kPistolBulletProbabilityFallback;
}

int PistolBulletDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kPistolBulletDamageFallback;
}

int PistolRayDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kPistolRayDamageFallback;
}

int PistolGrenadeDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                 : kPistolGrenadeDamageFallback;
}

// 枪口位置：手心沿枪管方向越过武器长度一点。方向取枪身（武器二级摆）的角度，
// 而不是小臂方向，保证子弹沿枪管指向射出。
Vec2 PistolMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    outDirection = {std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const float barrelLength = std::max(4.0f, actor.weaponTuning.length) + kPistolMuzzleOffset;
    return hand + outDirection * barrelLength;
}

void InitializePistolEntity(SkillEntity& entity, int actorIndex, WeaponKind weaponKind,
                            uint8_t entityKind, Vec2 origin, Vec2 direction, float speed,
                            float radius, int damage, float knockback, int lifeTicks) {
    entity.kind = entityKind;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(weaponKind);
    entity.spawnHitEffect = 1; // 子弹命中产生通用血丝
    entity.damage = damage;
    entity.knockback = knockback;
    entity.lifeTicks = lifeTicks;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = direction;
    entity.vel = direction * speed;
    entity.angle = std::atan2(direction.y, direction.x);
    entity.prevAngle = entity.angle;
    entity.radius = radius;
}

} // namespace

namespace skill {

bool ActivatePistolSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = PistolMuzzle(actor, skeleton, direction);
    const float roll = static_cast<float>(NextRandom(world.rngState) % 100u); // 确定性 0..99
    const bool fireArcBullet = roll < PistolBulletProbability(actor);
    if (fireArcBullet) {
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        InitializePistolEntity(*entity, actorIndex, WeaponKind::Pistol,
                               SKILL_ENTITY_PISTOL_BULLET, origin, direction,
                               kPistolBulletSpeed, kPistolBulletRadius,
                               PistolBulletDamage(actor), kPistolBulletKnockback,
                               kPistolBulletLifeTicks);
        return true;
    }

    int freeCount = 0;
    for (const SkillEntity& entity : world.skillEntities) {
        freeCount += entity.active == 0 ? 1 : 0;
    }
    if (freeCount < 3) {
        return false;
    }
    for (int shot = 0; shot < 3; ++shot) {
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        InitializePistolEntity(*entity, actorIndex, WeaponKind::Pistol,
                               SKILL_ENTITY_PISTOL_RAY, origin, direction,
                               kPistolRaySpeed, kPistolRayRadius, PistolRayDamage(actor),
                               kPistolRayKnockback, kPistolRayLifeTicks);
        entity->phase = static_cast<uint8_t>(shot * kPistolRaySpacingTicks); // 连续三发依次射出
    }
    return true;
}

bool ActivatePistolUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    Vec2 direction{};
    const Vec2 origin = PistolMuzzle(actor, skeleton, direction);
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    InitializePistolEntity(*entity, actorIndex, WeaponKind::Pistol,
                           SKILL_ENTITY_PISTOL_GRENADE, origin, direction,
                           kPistolGrenadeSpeed, kPistolGrenadeRadius,
                           PistolGrenadeDamage(actor), kPistolGrenadeKnockback, 0);
    entity->isUltimate = 1;
    return true;
}

} // namespace skill

} // namespace sf
