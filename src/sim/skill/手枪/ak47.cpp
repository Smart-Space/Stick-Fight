#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/types.h"

namespace sf {

namespace {

// AK47 小技能与大招参数（世界单位、tick、rad）。
constexpr float kAkBulletSpeed = 1500.0f;   // 小技能子弹速度（世界单位/秒）
constexpr float kAkBulletRadius = 2.6f;     // 小技能子弹碰撞半径（世界单位）
constexpr int kAkBurstCount = 3;            // 三连发发数
constexpr int kAkBurstSpacingTicks = 4;     // 三连发相邻两发的出膛间隔（tick）
constexpr float kAkUltSpeed = 780.0f;       // 大招圆形子弹速度（世界单位/秒）
constexpr float kAkUltRadius = 3.6f;        // 大招圆形子弹碰撞半径（世界单位）
constexpr int kAkUltCount = 5;              // 大招子弹数量
constexpr float kAkUltSpreadRad = 0.14f;    // 大招相邻子弹夹角（rad，约 8°）
constexpr float kAkMuzzleOffset = 2.0f;     // 枪口越过武器长度的距离（世界单位）
constexpr int kAkBurstDamageFallback = 7;   // JSON 未配置时三连发单发伤害
constexpr int kAkSingleDamageFallback = 11; // JSON 未配置时单发黄铜弹伤害
constexpr int kAkUltDamageFallback = 20;    // JSON 未配置时大招单发伤害
constexpr float kAkBurstProbabilityFallback = 80.0f; // JSON 未配置时三连发概率（百分比）
constexpr float kAkBurstKnockback = 900.0f; // 三连发每发命中沿弹道方向施加的冲量
constexpr float kAkSingleKnockback = 1600.0f; // 单发黄铜弹命中沿弹道方向施加的冲量
constexpr float kAkUltKnockback = 560.0f;   // 大招每发反弹子弹命中沿弹道方向施加的冲量

float AkBurstProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kAkBurstProbabilityFallback;
}

int AkBurstDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kAkBurstDamageFallback;
}

int AkSingleDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kAkSingleDamageFallback;
}

int AkUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kAkUltDamageFallback;
}

// 枪口位置：手心沿枪管方向越过武器长度一点。方向取枪身（武器二级摆）的角度，
// 而不是小臂方向，保证子弹沿枪管指向射出。
Vec2 AkMuzzle(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    outDirection = {std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const float barrelLength = std::max(4.0f, actor.weaponTuning.length) + kAkMuzzleOffset;
    return hand + outDirection * barrelLength;
}

void InitAkBullet(SkillEntity& entity, int actorIndex, uint8_t kind, Vec2 origin, Vec2 direction,
                  float speed, float radius, int damage, float knockback) {
    entity.kind = kind;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::AK47);
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层按 AK47 复用手机枪打击特效
    entity.damage = damage;
    entity.knockback = knockback; // 命中沿弹道方向施加撞击冲量
    entity.knockbackScale = 1.0f;
    entity.lifeTicks = 0;    // 无限射程：不按时间/距离过期，飞出地图后才回收
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = direction;
    entity.vel = direction * speed;
    entity.angle = std::atan2(direction.y, direction.x);
    entity.prevAngle = entity.angle;
    entity.radius = radius;
}

int FreeSkillSlots(const World& world) {
    int freeCount = 0;
    for (const SkillEntity& entity : world.skillEntities) {
        freeCount += entity.active == 0 ? 1 : 0;
    }
    return freeCount;
}

} // namespace

namespace skill {

bool ActivateAk47Small(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = AkMuzzle(actor, skeleton, direction);
    const float roll = static_cast<float>(NextRandom(world.rngState) % 100u); // 确定性 0..99
    if (roll < AkBurstProbability(actor)) {
        // 80%：三连发直线子弹（无视地形、无限射程）。
        if (FreeSkillSlots(world) < kAkBurstCount) {
            return false;
        }
        for (int shot = 0; shot < kAkBurstCount; ++shot) {
            SkillEntity* entity = SpawnSkillEntity(world);
            if (entity == nullptr) {
                return false;
            }
            InitAkBullet(*entity, actorIndex, SKILL_ENTITY_AK47_BURST, origin, direction,
                         kAkBulletSpeed, kAkBulletRadius, AkBurstDamage(actor),
                         kAkBurstKnockback);
            entity->phase = static_cast<uint8_t>(shot * kAkBurstSpacingTicks); // 依次出膛
        }
        return true;
    }

    // 20%：单发黄铜色直线子弹（无视地形、无限射程）。
    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    InitAkBullet(*entity, actorIndex, SKILL_ENTITY_AK47_BULLET, origin, direction,
                 kAkBulletSpeed, kAkBulletRadius, AkSingleDamage(actor), kAkSingleKnockback);
    return true;
}

bool ActivateAk47Ultimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (FreeSkillSlots(world) < kAkUltCount) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = AkMuzzle(actor, skeleton, direction);
    const Vec2 base = (LengthSq(direction) > 1e-6f) ? Normalize(direction) : Vec2{1.0f, 0.0f};
    for (int i = 0; i < kAkUltCount; ++i) {
        // 五发以瞄准方向为中心对称展开。
        const float spread = (static_cast<float>(i) - 2.0f) * kAkUltSpreadRad;
        const float c = std::cos(spread);
        const float s = std::sin(spread);
        const Vec2 dir{base.x * c - base.y * s, base.x * s + base.y * c};
        SkillEntity* entity = SpawnSkillEntity(world);
        if (entity == nullptr) {
            return false;
        }
        InitAkBullet(*entity, actorIndex, SKILL_ENTITY_AK47_ULT_BULLET, origin, dir, kAkUltSpeed,
                     kAkUltRadius, AkUltDamage(actor), kAkUltKnockback);
        entity->isUltimate = 1;    // AK47 大招子弹：致命击杀会断头
        entity->restitution = 1.0f; // 大招子弹碰到实体/武器/地形时完全弹性反弹
        entity->bounceCount = 0;    // 反弹计数从零开始
    }
    return true;
}

} // namespace skill

} // namespace sf
