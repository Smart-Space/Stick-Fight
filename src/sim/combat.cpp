#include <algorithm>
#include <cmath>

#include "sim/sim.h"
#include "sim/types.h"
#include "sim/weapon/weapon_combat.h"

namespace sf {

// D6 普通攻击结算：StepWeapon 在武器二级摆子步中只要刃部接触其他角色身体，
// 就会把目标记入该角色的 weaponContactMask（同时保存接触点/法向）。
// 这里按“每次连续接触只结算一次”应用伤害与 hitstop，并写入命中事件供渲染层
// 播放各武器专属打击特效；接触断开后由 weaponHitMask 自动清除，下一次实际接触
// 才能再次造成伤害。不额外施加击退/位移（避免命中后人物滑动）。
void StepCombat(World& world) {
    for (int attackerIndex = 0; attackerIndex < MAX_ACTORS; ++attackerIndex) {
        Actor& attacker = world.actors[attackerIndex];
        if (attacker.active == 0 || attacker.dead != 0) {
            continue;
        }

        const uint8_t contactMask = attacker.weaponContactMask;
        // 本 tick 未接触的目标重新武装，允许之后的新接触再次命中。
        attacker.weaponHitMask = static_cast<uint8_t>(attacker.weaponHitMask & contactMask);

        // D9：打刀高速冲击期间由技能结算 10 点冲击伤害，普通刃部接触不另行扣血/重复命中。
        if (attacker.katanaRushTicks > 0) {
            continue;
        }
        if (attacker.ruyiStaffExtendTicks > 0) {
            continue; // 金箍棒伸长期间的接触伤害由技能模块结算
        }

        const WeaponStrikeProfile strike = ResolveWeaponStrike(attacker.weaponKind, attacker.weaponTuning);
        if (!strike.enabled || attacker.weaponDmg <= 0) {
            continue;
        }
        const int damage = static_cast<int>(
            std::lround(static_cast<float>(attacker.weaponDmg) * std::max(0.0f, strike.damageScale)));
        if (damage <= 0) {
            continue;
        }

        const uint8_t pending = static_cast<uint8_t>(contactMask & ~attacker.weaponHitMask);
        for (int targetIndex = 0; targetIndex < MAX_ACTORS; ++targetIndex) {
            const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
            if ((pending & bit) == 0) {
                continue;
            }
            Actor& target = world.actors[targetIndex];
            if (targetIndex == attackerIndex || target.active == 0 || target.dead != 0) {
                attacker.weaponHitMask = static_cast<uint8_t>(attacker.weaponHitMask | bit);
                continue;
            }

            // 标记本次接触已命中：只要刃部持续贴着目标就不会每 tick 重复扣血。
            attacker.weaponHitMask = static_cast<uint8_t>(attacker.weaponHitMask | bit);
            target.hp = std::max(0, target.hp - damage);
            target.lastHurtTick = world.tick;
            target.lastAttacker = static_cast<uint8_t>(attackerIndex);

            if (strike.hitstopTicks > 0) {
                world.freezeTicks = std::max(world.freezeTicks, strike.hitstopTicks);
            }

            // 写入渲染层命中事件（固定环形缓冲 + 递增序号），不改模拟状态。
            const uint32_t serial = world.hitSerial + 1;
            world.hitSerial = serial;
            HitEvent& event = world.hitEvents[world.hitEventHead];
            event = HitEvent{};
            event.serial = serial;
            event.weaponKind = static_cast<uint8_t>(attacker.weaponKind);
            event.attackerIndex = static_cast<uint8_t>(attackerIndex);
            event.targetIndex = static_cast<uint8_t>(targetIndex);
            const WeaponContact& contact = attacker.weaponContacts[targetIndex];
            if (contact.valid != 0) {
                event.point = contact.point;
                event.normal = contact.normal;
            } else {
                event.point = target.pos;
                event.normal = {static_cast<float>(attacker.facing), 0.0f};
            }
            event.valid = 1;
            world.hitEventHead = (world.hitEventHead + 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS);

            // 血量归零：一局内不再复活，切入死亡布娃娃（继承当前姿态/速度）。
            if (target.hp <= 0 && target.dead == 0) {
                Vec2 fallDir = event.normal;
                if (LengthSq(fallDir) < 1e-6f) {
                    fallDir = {static_cast<float>(attacker.facing), 0.0f};
                }
                InitRagdoll(world, targetIndex, fallDir);
            }
        }
    }
}

} // namespace sf
