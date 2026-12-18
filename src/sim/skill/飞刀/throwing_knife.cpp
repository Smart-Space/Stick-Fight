#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/types.h"

namespace sf {

namespace {

// 飞刀小技能：掷出后飞回（E）。
constexpr int kThrowingKnifeThrowDamageFallback = 10;     // JSON 未配置时的飞刀投掷伤害
constexpr float kThrowingKnifeThrowSpeed = 560.0f;        // 掷出初速度（世界单位/秒）
constexpr float kThrowingKnifeThrowMaxDistance = 460.0f; // 掷出最大距离（世界单位）
constexpr float kThrowingKnifeThrowReturnSpeed = 640.0f; // 飞回速度（世界单位/秒）
constexpr float kThrowingKnifeThrowCatchRadius = 15.0f;  // 回到手心的捕获半径（世界单位）
constexpr int kThrowingKnifeThrowHitstopTicks = 2;       // 飞刀命中停帧 tick
constexpr int kThrowingKnifeThrowMaxLifeTicks = 720;     // 飞出+飞回总存活上限
constexpr float kThrowingKnifeBladeRadiusMin = 2.0f;      // 刃部碰撞半径下限（世界单位）
constexpr float kThrowingKnifeWeaponLengthMin = 4.0f;     // 武器长度下限（世界单位）

// 投掷飞刀物理参数（与光剑抛掷共用同一套投掷武器实体推进逻辑）。
constexpr float kThrowingKnifeThrowAngularInherit = 1.0f;      // 出手角速度继承倍率
constexpr float kThrowingKnifeThrowAngularDamping = 0.35f;     // 飞行角速度阻尼（1/s）
constexpr float kThrowingKnifeThrowAngularSpeedLimit = 30.0f;  // 角速度上限（rad/s）
constexpr float kThrowingKnifeThrowReturnSteerAccel = 2800.0f; // 飞回阶段追手转向加速度（世界单位/秒²）
constexpr float kThrowingKnifeThrowRestitution = 0.5f;         // 撞角色/武器时的速度恢复系数（0..1）
constexpr float kThrowingKnifeThrowCollisionSpin = 0.003f;     // 碰撞接触力转旋转的响应系数（rad/s per impulse）
constexpr float kThrowingKnifeThrowKnockMass = 2.0f;           // 动量定理击退用的等效质量（轻刃，弱于光剑）

// 飞刀大招：五把单色飞刀按 15° 间隔扇形展开（Space），无视地形。
constexpr int kThrowingKnifeFanCount = 5;                 // 飞刀数量
constexpr float kThrowingKnifeFanAngleStep = kPi / 12.0f; // 相邻飞刀夹角 15°（π/12）
constexpr float kThrowingKnifeFanSpeed = 640.0f;          // 飞刀飞行速度（世界单位/秒）
constexpr float kThrowingKnifeFanRadius = 2.5f;           // 飞刀碰撞半径（世界单位）
constexpr float kThrowingKnifeFanMaxDistance = 520.0f;    // 最大飞行距离（世界单位）
constexpr int kThrowingKnifeFanLifeTicks = 240;           // 安全存活上限（4 秒）
constexpr int kThrowingKnifeFanHitstopTicks = 2;          // 命中停帧 tick
constexpr int kThrowingKnifeFanDamageFallback = 15;       // JSON 未配置 ultimate_dmg 时的单把飞刀伤害

int ResolveKnifeThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kThrowingKnifeThrowDamageFallback;
}

int ResolveKnifeFanDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kThrowingKnifeFanDamageFallback;
}

} // namespace

namespace skill {

bool ActivateThrowingKnifeSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 飞刀离手飞行期间不重复触发，等飞回手中后再按 E
    }

    // 施放方向取持武器手的小臂指向（elbow -> hand）。
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    const float throwLength = std::max(kThrowingKnifeWeaponLengthMin, actor.weaponTuning.length);
    const float releaseAngle = WrapAngle(actor.weaponPose.angle); // 出手时的飞刀角度
    const Vec2 releaseDir{std::cos(releaseAngle), std::sin(releaseAngle)};
    entity->kind = SKILL_ENTITY_THROWN_WEAPON;
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::ThrowingKnife);
    entity->phase = 0; // 0 = 飞出
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnHitEffect = 1; // 命中沿用飞刀专属打击特效
    entity->hitstopTicks = kThrowingKnifeThrowHitstopTicks;
    entity->damage = ResolveKnifeThrowDamage(actor);
    entity->ageTicks = 0;
    entity->lifeTicks = kThrowingKnifeThrowMaxLifeTicks;
    // 起点取飞刀当前中点（手位置沿飞刀方向半长），线速度方向取手的小臂方向。
    entity->pos = handPos + releaseDir * (throwLength * 0.5f);
    entity->prevPos = entity->pos;
    entity->origin = entity->pos;
    entity->dir = handDir;
    entity->vel = handDir * kThrowingKnifeThrowSpeed;
    entity->angle = releaseAngle;
    entity->prevAngle = entity->angle;
    entity->angularVel =
        Clamp(actor.weaponPose.angularVel * kThrowingKnifeThrowAngularInherit,
              -kThrowingKnifeThrowAngularSpeedLimit, kThrowingKnifeThrowAngularSpeedLimit);
    entity->angularDamping = kThrowingKnifeThrowAngularDamping;
    entity->angularSpeedLimit = kThrowingKnifeThrowAngularSpeedLimit;
    entity->returnSteerAccel = kThrowingKnifeThrowReturnSteerAccel;
    entity->restitution = kThrowingKnifeThrowRestitution;
    entity->collisionSpin = kThrowingKnifeThrowCollisionSpin;
    entity->knockMass = kThrowingKnifeThrowKnockMass;
    entity->radius = 0.0f;
    entity->length = throwLength;
    entity->bladeRadius = std::max(kThrowingKnifeBladeRadiusMin, actor.weaponTuning.collisionRadius);
    entity->traveled = 0.0f;
    entity->maxDistance = kThrowingKnifeThrowMaxDistance;
    entity->returnSpeed = kThrowingKnifeThrowReturnSpeed;
    entity->catchRadius = kThrowingKnifeThrowCatchRadius;
    actor.weaponThrown = 1; // 离手期间隐藏手持飞刀并禁用普通刃部接触
    return true;
}

bool ActivateThrowingKnifeUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const int damage = ResolveKnifeFanDamage(actor);

    Vec2 handPos{};
    Vec2 baseDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, baseDir);
    if (LengthSq(baseDir) < 1e-6f) {
        baseDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f}; // 退化兜底：朝向前方
    }
    baseDir = Normalize(baseDir);

    // 起点始终为飞刀本身：掷出时取飞行中的飞刀实体位置（与光剑大招一致），
    // 在手时取刀身中点；方向始终取持有者的小臂指向（与飞刀位置平行即可）。
    Vec2 origin = handPos;
    bool resolved = false;
    if (actor.weaponThrown != 0) {
        for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
            const SkillEntity& entity = world.skillEntities[i];
            if (entity.active != 0 && entity.kind == SKILL_ENTITY_THROWN_WEAPON &&
                entity.ownerIndex == static_cast<uint8_t>(actorIndex)) {
                origin = entity.pos; // 起点：飞行中的飞刀位置
                resolved = true;
                break;
            }
        }
    }
    if (!resolved) {
        const float knifeLength =
            std::max(kThrowingKnifeWeaponLengthMin, actor.weaponTuning.length);
        const Vec2 knifeDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
        origin = handPos + knifeDir * (knifeLength * 0.5f); // 起点：刀身中点
    }

    int spawned = 0; // 本次大招实际生成的飞刀数量
    for (int i = 0; i < kThrowingKnifeFanCount; ++i) {
        // 以基准方向为中心对称展开：-30°、-15°、0°、+15°、+30°。
        const float offset =
            (static_cast<float>(i) - static_cast<float>(kThrowingKnifeFanCount - 1) * 0.5f) *
            kThrowingKnifeFanAngleStep;
        const float c = std::cos(offset);
        const float s = std::sin(offset);
        const Vec2 dir = {baseDir.x * c - baseDir.y * s, baseDir.x * s + baseDir.y * c};
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            break;
        }
        entity->kind = SKILL_ENTITY_KNIFE_FAN;
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::ThrowingKnife);
        entity->hitMask = 0;
        entity->spawnHitEffect = 1;
        entity->hitstopTicks = kThrowingKnifeFanHitstopTicks;
        entity->damage = damage;
        entity->lifeTicks = kThrowingKnifeFanLifeTicks;
        entity->pos = origin;
        entity->prevPos = origin;
        entity->origin = origin;
        entity->dir = dir;
        entity->vel = dir * kThrowingKnifeFanSpeed;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->radius = kThrowingKnifeFanRadius;
        entity->traveled = 0.0f;
        entity->maxDistance = kThrowingKnifeFanMaxDistance;
        ++spawned;
    }
    return spawned > 0;
}

} // namespace skill

} // namespace sf
