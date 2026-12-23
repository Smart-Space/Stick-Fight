#include <algorithm>

#include "sim/skill/skill.h"
#include "sim/types.h"

namespace sf {

namespace {

// 打刀小技能：高速冲击（M）。
constexpr int kKatanaRushDurationTicks = 12;   // 高速冲击持续时间（tick，约 0.2 秒）
constexpr float kKatanaRushSpeed = 560.0f;     // 高速冲击速度（沿人物指向方向，世界单位/秒）
constexpr int kKatanaRushDamageFallback = 10;  // 武器 JSON 未配置技能伤害时的默认伤害

// 打刀大招：三个新月冲击波（Space），速度/夹角等共用参数在 skill.cpp。
constexpr int kKatanaUltDamageFallback = 20;   // 武器 JSON 未配置 ultimate_dmg 时的默认大招伤害

int ResolveKatanaRushDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kKatanaRushDamageFallback;
}

int ResolveKatanaUltDamage(const Actor& actor) {
    if (actor.weaponSkills.ultimateDamage > 0) {
        return actor.weaponSkills.ultimateDamage;
    }
    return kKatanaUltDamageFallback;
}

} // namespace

namespace skill {

bool ActivateKatanaSmall(World& world, int actorIndex, const StickSkeleton& skeleton,
                         Vec2 aimDir) {
    (void)skeleton; // 打刀高速冲击沿人物指向方向，不依赖手臂当前摆动角度
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    if (actor.katanaRushTicks > 0) {
        return false; // 冲击进行中不叠加（冷却之外再防同一段冲击被刷新）
    }

    if (LengthSq(aimDir) < 1e-6f) {
        aimDir = {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f}; // 无指向输入时退回水平朝向
    }
    aimDir = Normalize(aimDir);
    actor.katanaRushDirX = aimDir.x;
    actor.katanaRushDirY = aimDir.y;
    actor.katanaRushTicks = kKatanaRushDurationTicks;
    actor.katanaRushHitMask = 0;
    actor.rushContactMask = 0;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        actor.rushContacts[i] = WeaponContact{};
    }
    if (aimDir.x > 0.01f) {
        actor.facing = 1;
    } else if (aimDir.x < -0.01f) {
        actor.facing = -1;
    }
    ApplyKatanaRushVelocity(actor);
    return true;
}

void ApplyKatanaRushVelocity(Actor& actor) {
    if (actor.katanaRushTicks <= 0) {
        return;
    }
    actor.vel = {actor.katanaRushDirX * kKatanaRushSpeed,
                 actor.katanaRushDirY * kKatanaRushSpeed};
}

void RecordKatanaRushContact(World& world, int attackerIndex, int targetIndex, Vec2 point,
                             Vec2 normal) {
    if (attackerIndex < 0 || attackerIndex >= MAX_ACTORS || targetIndex < 0 ||
        targetIndex >= MAX_ACTORS || attackerIndex == targetIndex) {
        return;
    }
    Actor& attacker = world.actors[attackerIndex];
    if (attacker.active == 0 || attacker.dead != 0 || attacker.katanaRushTicks <= 0) {
        return;
    }
    const Actor& target = world.actors[targetIndex];
    if (target.active == 0 || target.dead != 0) {
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    attacker.rushContactMask = static_cast<uint8_t>(attacker.rushContactMask | bit);
    WeaponContact& contact = attacker.rushContacts[targetIndex];
    if (contact.valid == 0) {
        contact.valid = 1;
        contact.point = point;
        contact.normal = normal;
    }
}

void UpdateKatanaRush(World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    Actor& attacker = world.actors[actorIndex];
    if (attacker.active == 0 || attacker.dead != 0) {
        attacker.katanaRushTicks = 0;
        attacker.rushContactMask = 0;
        return;
    }

    const int damage = ResolveKatanaRushDamage(attacker);
    // 本 tick 未接触的目标重新武装：连续接触只结算一次，接触断开后再次接触可再次造成伤害。
    attacker.katanaRushHitMask =
        static_cast<uint8_t>(attacker.katanaRushHitMask & attacker.rushContactMask);
    const uint8_t pending =
        static_cast<uint8_t>(attacker.rushContactMask & ~attacker.katanaRushHitMask);
    for (int targetIndex = 0; targetIndex < MAX_ACTORS; ++targetIndex) {
        const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
        if ((pending & bit) == 0) {
            continue;
        }
        attacker.katanaRushHitMask = static_cast<uint8_t>(attacker.katanaRushHitMask | bit);
        if (targetIndex == actorIndex) {
            continue;
        }
        Actor& target = world.actors[targetIndex];
        if (target.active == 0 || target.dead != 0) {
            continue;
        }

        // 同 tick 后续普通刃部接触对同一目标不再重复结算（武器技能命中 10 即为本次伤害）。
        attacker.weaponHitMask = static_cast<uint8_t>(attacker.weaponHitMask | bit);

        const WeaponContact& contact = attacker.rushContacts[targetIndex];
        const Vec2 point = (contact.valid != 0) ? contact.point : target.pos;
        const Vec2 normal =
            (contact.valid != 0) ? contact.normal
                                 : Vec2{attacker.katanaRushDirX, attacker.katanaRushDirY};
        ApplySkillDamage(world, actorIndex, targetIndex, damage, point, normal,
                         static_cast<uint8_t>(WeaponKind::Katana),
                         true, false); // 小技能高速冲击击杀不断头
    }

    attacker.rushContactMask = 0;
    for (int i = 0; i < MAX_ACTORS; ++i) {
        attacker.rushContacts[i] = WeaponContact{};
    }
    if (attacker.katanaRushTicks > 0) {
        --attacker.katanaRushTicks; // 持续一段时间后结束冲击
    }
}

bool ActivateKatanaUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    const int damage = ResolveKatanaUltDamage(actor);
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir); // 打刀大招：以持武器手为起点与基准方向
    return SpawnCrescentUltimate(world, actorIndex, handPos, handDir, damage,
                                 static_cast<uint8_t>(WeaponKind::Katana));
}

} // namespace skill

} // namespace sf
