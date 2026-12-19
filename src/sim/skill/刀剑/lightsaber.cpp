#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 光剑小技能：40% 大光球（E）。
constexpr float kLightsaberOrbProbabilityFallback = 40.0f; // JSON 未配置概率时的光球概率（%）
constexpr int kLightsaberOrbDamageFallback = 10;           // JSON 未配置时的光球伤害
constexpr float kLightsaberOrbSpeed = 430.0f;              // 光球飞行速度（世界单位/秒）
constexpr float kLightsaberOrbMaxDistance = 240.0f;        // 光球飞行最大距离（世界单位）
constexpr float kLightsaberOrbRadius = 17.0f;              // 大光球碰撞/渲染半径（世界单位）
constexpr int kLightsaberOrbHitstopTicks = 4;              // 光球命中停帧 tick
constexpr int kLightsaberOrbMaxLifeTicks = 600;            // 光球安全存活上限（10 秒）
constexpr float kLightsaberOrbKnockback = 1000.0f;          // 光球命中击退冲量

// 光剑小技能：60% 掷出光剑并飞回（E）。
constexpr int kLightsaberThrowDamageFallback = 7;       // JSON 未配置时的飞剑伤害
constexpr float kLightsaberThrowSpeed = 520.0f;         // 掷出初速度（世界单位/秒）
constexpr float kLightsaberThrowMaxDistance = 340.0f;   // 掷出最大距离（世界单位）
constexpr float kLightsaberThrowReturnSpeed = 600.0f;   // 飞回速度（世界单位/秒）
constexpr float kLightsaberThrowCatchRadius = 16.0f;    // 回到手心的捕获半径（世界单位）
constexpr int kLightsaberThrowHitstopTicks = 3;         // 飞剑命中停帧 tick
constexpr int kLightsaberThrowMaxLifeTicks = 450;       // 飞出+飞回总存活上限（）
constexpr float kLightsaberThrowBladeRadiusMin = 2.0f;  // 刃部碰撞半径下限（世界单位）
constexpr float kLightsaberWeaponLengthMin = 4.0f;      // 武器长度下限（世界单位）

// 投掷光剑物理模拟参数（不设固定旋转/固定角速度，全部由出手状态与碰撞驱动）。
constexpr float kLightsaberThrowAngularInherit = 1.0f;     // 出手角速度继承倍率（1=继承当前光剑角速度，0=不旋转）
constexpr float kLightsaberThrowAngularDamping = 0.25f;    // 飞行角速度阻尼（1/s）
constexpr float kLightsaberThrowAngularSpeedLimit = 24.0f; // 投掷光剑角速度上限（rad/s）
constexpr float kLightsaberThrowReturnSteerAccel = 2600.0f; // 飞回阶段追手转向加速度（世界单位/秒²）
constexpr float kLightsaberThrowRestitution = 0.45f;       // 撞角色/武器时的速度恢复系数（0..1）
constexpr float kLightsaberThrowCollisionSpin = 0.0025f;   // 碰撞接触力转旋转的响应系数（rad/s per impulse）
constexpr float kLightsaberThrowKnockMass = 4.0f;          // 动量定理击退用的等效质量（角色总质量记为 1）

// 光剑大招：三个新月冲击波（Space），基础参数共用 skill.cpp。
constexpr int kLightsaberUltDamageFallback = 20; // JSON 未配置 ultimate_dmg 时的默认大招伤害
constexpr uint32_t kProbabilityRollRange = 100u; // 概率随机数取模范围（0..99）
constexpr float kLightsaberSwordTipLengthRatio = 1.0f; // 剑尖距离 = 光剑长度 * 该比例（1=剑尖，光球与大招共用）

// 计算当前手持光剑的剑尖世界坐标，同时输出小臂方向（手方向）与光剑自身指向。
// 光球发射中心与光剑大招起点都取光剑剑尖；光球飞行方向仍取小臂方向。
Vec2 SolveHeldLightsaberTip(const Actor& actor, const StickSkeleton& skeleton, Vec2& outHandDir,
                            Vec2& outSwordDir) {
    Vec2 handPos{};
    skill::SolveWeaponHandAim(actor, skeleton, handPos, outHandDir);
    const float swordAngle = actor.weaponPose.angle; // 光剑当前指向（二级摆逻辑角度）
    outSwordDir = {std::cos(swordAngle), std::sin(swordAngle)};
    const float swordLength =
        std::max(kLightsaberWeaponLengthMin, actor.weaponTuning.length) *
        kLightsaberSwordTipLengthRatio; // 握点到剑尖长度
    return handPos + outSwordDir * swordLength; // 剑尖 = 手位置 + 光剑方向 * 长度
}

float ResolveOrbProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].probability > 0.0f) {
        return actor.weaponSkills.small[0].probability;
    }
    return kLightsaberOrbProbabilityFallback;
}

int ResolveOrbDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kLightsaberOrbDamageFallback;
}

int ResolveThrowDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kLightsaberThrowDamageFallback;
}

int ResolveUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kLightsaberUltDamageFallback;
}

} // namespace

namespace skill {

bool ActivateLightsaberSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.weaponThrown != 0) {
        return false; // 光剑离手飞行期间不重复触发，等飞回手中后再按 E
    }

    // 施放方向取持武器手的小臂指向（elbow -> hand），不是光剑的二级摆方向。
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);

    const float orbProbability = ResolveOrbProbability(actor);
    const uint32_t roll = NextRandom(world.rngState) % kProbabilityRollRange; // 确定性 0..99
    const bool launchOrb = static_cast<float>(roll) < orbProbability;

    if (launchOrb) {
        // 40% 分支：用光剑剑尖作为发射中心，沿手方向发射带透明度的大光球；
        // 不碰武器/地形，命中角色造成伤害。
        Vec2 swordDir{};
        const Vec2 orbSpawn = SolveHeldLightsaberTip(actor, skeleton, handDir, swordDir);
        (void)swordDir;
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        entity->kind = SKILL_ENTITY_LIGHTSABER_ORB;
        entity->ownerIndex = static_cast<uint8_t>(actorIndex);
        entity->weaponKind = static_cast<uint8_t>(WeaponKind::Lightsaber);
        entity->phase = 0;
        entity->hitMask = 0;
        entity->weaponHitMask = 0;
        entity->spawnHitEffect = 1; // 命中沿用光剑白色火花特效（特效不变）
        entity->hitstopTicks = kLightsaberOrbHitstopTicks;
        entity->damage = ResolveOrbDamage(actor);
        entity->knockback = kLightsaberOrbKnockback; // 光球命中击退目标
        entity->knockbackScale = 1.5f; // 刀剑类技能击退冲量
        entity->ageTicks = 0;
        entity->lifeTicks = kLightsaberOrbMaxLifeTicks;
        entity->pos = orbSpawn; // 发射中心：光剑剑尖（不是手心）
        entity->prevPos = entity->pos;
        entity->origin = entity->pos;
        entity->dir = handDir; // 飞行方向：持武器手的小臂方向（不是光剑方向）
        entity->vel = handDir * kLightsaberOrbSpeed;
        entity->angle = std::atan2(handDir.y, handDir.x);
        entity->prevAngle = entity->angle;
        entity->angularVel = 0.0f;
        entity->radius = kLightsaberOrbRadius;
        entity->length = 0.0f;
        entity->bladeRadius = 0.0f;
        entity->traveled = 0.0f;
        entity->maxDistance = kLightsaberOrbMaxDistance;
        entity->returnSpeed = 0.0f;
        entity->catchRadius = 0.0f;
        return true;
    }

    // 60% 分支：把光剑本身沿手方向掷出去，飞出一段距离后再飞回手里。
    // 初始旋转取出手时的光剑角度/角速度，不强制旋转；途中碰撞会改变速度和角速度。
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    const Vec2 initialDir = handDir;
    const float throwLength = std::max(kLightsaberWeaponLengthMin, actor.weaponTuning.length);
    const float releaseSwordAngle = WrapAngle(actor.weaponPose.angle); // 出手时的光剑角度
    const Vec2 releaseSwordDir = {std::cos(releaseSwordAngle), std::sin(releaseSwordAngle)};
    entity->kind = SKILL_ENTITY_THROWN_WEAPON;
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Lightsaber);
    entity->phase = 0; // 0 = 飞出
    entity->hitMask = 0;
    entity->weaponHitMask = 0;
    entity->spawnHitEffect = 1; // 命中沿用光剑白色火花特效（特效不变）
    entity->hitstopTicks = kLightsaberThrowHitstopTicks;
    entity->damage = ResolveThrowDamage(actor);
    entity->ageTicks = 0;
    entity->lifeTicks = kLightsaberThrowMaxLifeTicks;
    // 起点取光剑当前中点（手位置沿光剑方向半长），线速度方向取手的小臂方向。
    entity->pos = handPos + releaseSwordDir * (throwLength * 0.5f);
    entity->prevPos = entity->pos;
    entity->origin = entity->pos;
    entity->dir = initialDir;
    entity->vel = initialDir * kLightsaberThrowSpeed;
    entity->angle = releaseSwordAngle;
    entity->prevAngle = entity->angle;
    entity->angularVel = Clamp(
        actor.weaponPose.angularVel * kLightsaberThrowAngularInherit,
        -kLightsaberThrowAngularSpeedLimit, kLightsaberThrowAngularSpeedLimit);
    entity->angularDamping = kLightsaberThrowAngularDamping;
    entity->angularSpeedLimit = kLightsaberThrowAngularSpeedLimit;
    entity->returnSteerAccel = kLightsaberThrowReturnSteerAccel;
    entity->restitution = kLightsaberThrowRestitution;
    entity->collisionSpin = kLightsaberThrowCollisionSpin;
    entity->knockMass = kLightsaberThrowKnockMass;
    entity->knockbackScale = 1.5f; // 刀剑类技能击退冲量
    entity->radius = 0.0f;
    entity->length = throwLength;
    entity->bladeRadius = std::max(kLightsaberThrowBladeRadiusMin, actor.weaponTuning.collisionRadius);
    entity->traveled = 0.0f;
    entity->maxDistance = kLightsaberThrowMaxDistance;
    entity->returnSpeed = kLightsaberThrowReturnSpeed;
    entity->catchRadius = kLightsaberThrowCatchRadius;
    actor.weaponThrown = 1; // 离手期间隐藏手持武器并禁用普通刃部接触
    return true;
}

bool ActivateLightsaberUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const int damage = ResolveUltDamage(actor);

    // 光剑大招不因光剑离手而被拦：始终以光剑为中心发射。
    // 起点：光剑掷出时取飞行中的光剑实体位置；在手时取剑身中点。
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const float swordLength = std::max(kLightsaberWeaponLengthMin, actor.weaponTuning.length);
    Vec2 origin{};
    bool resolved = false;
    if (actor.weaponThrown != 0) {
        for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
            const SkillEntity& entity = world.skillEntities[i];
            if (entity.active != 0 && entity.kind == SKILL_ENTITY_THROWN_WEAPON &&
                entity.ownerIndex == static_cast<uint8_t>(actorIndex)) {
                origin = entity.pos; // 起点：飞行中的光剑位置
                resolved = true;
                break;
            }
        }
    }
    if (!resolved) {
        const Vec2 swordDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
        origin = handPos + swordDir * (swordLength * 0.5f); // 起点：剑身中点
    }

    // 方向：持有者的小臂指向（不跟光剑的飞行/旋转方向），与光剑位置平行即可。
    const Vec2 baseDir =
        (LengthSq(handDir) > 1e-6f) ? handDir : Vec2{static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f};

    return SpawnCrescentUltimate(world, actorIndex, origin, baseDir, damage,
                                 static_cast<uint8_t>(WeaponKind::Lightsaber));
}

} // namespace skill

} // namespace sf
