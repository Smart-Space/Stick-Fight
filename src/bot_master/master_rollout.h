#pragma once

#include <cstdint>

#include "bot_master/master_driver.h"
#include "bot_master/master_intent.h"
#include "sim/bot_api.h"
#include "sim/types.h"

namespace sf {
namespace bot_master_rollout {

inline constexpr int kRolloutDecisionTicks = 6;

inline int ChooseHeuristicAction(const sf::World& world, int selfIndex, int enemyIndex) {
    if (selfIndex < 0 || selfIndex >= sf::MAX_ACTORS ||
        enemyIndex < 0 || enemyIndex >= sf::MAX_ACTORS) {
        return sf::MASTER_COMBO_NEUTRAL_ACTION;
    }
    const sf::Actor& self = world.actors[selfIndex];
    const sf::Actor& enemy = world.actors[enemyIndex];
    if (self.active == 0 || self.dead != 0 || enemy.active == 0 || enemy.dead != 0) {
        return sf::MASTER_COMBO_NEUTRAL_ACTION;
    }

    const float dx = enemy.pos.x - self.pos.x;
    const float dy = enemy.pos.y - self.pos.y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float preferred = bot_master_driver::PreferredRange(self.weaponKind);
    const bool ranged = bot_master_driver::IsRangedWeaponKind(self.weaponKind);
    const bool enemyMelee = bot_master_driver::IsMeleeContactKind(enemy.weaponKind);
    const float danger = bot_master_driver::DangerAt(world, selfIndex, self.pos);

    uint8_t move = sf::kMasterMoveHold;
    if (ranged) {
        float safeDist = preferred * 0.78f;
        float holdDist = preferred * 1.30f;
        if (enemyMelee) {
            const float reach = bot_master_driver::ActorWeaponReach(world, enemy);
            safeDist = std::max(preferred * 0.45f, reach + 5.0f);
            holdDist = std::max(preferred * 0.90f, reach + 45.0f) * 1.18f;
        }
        if (danger > 0.85f || dist < safeDist) {
            move = sf::kMasterMoveRetreat;
        } else if (dist > holdDist) {
            move = sf::kMasterMoveApproach;
        } else if (dy > 36.0f && enemy.pos.y > self.pos.y + 20.0f) {
            move = sf::kMasterMoveVertical;
        } else if (danger > 0.35f) {
            move = sf::kMasterMoveStrafe;
        } else {
            move = ((world.tick / 30) & 1) != 0 ? sf::kMasterMoveStrafe
                                                : sf::kMasterMoveHold;
        }
    } else {
        const float reach = bot_master_driver::ActorWeaponReach(world, self);
        if (danger > 0.95f && self.hp <= enemy.hp) {
            move = sf::kMasterMoveRetreat;
        } else if (dy > 30.0f && enemy.pos.y > self.pos.y + 18.0f) {
            move = sf::kMasterMoveVertical;
        } else if (dist > reach * 0.72f) {
            move = sf::kMasterMoveApproach;
        } else if (danger > 0.55f) {
            move = sf::kMasterMoveStrafe;
        } else {
            move = sf::kMasterMoveApproach;
        }
    }

    uint8_t combat = sf::kMasterCombatPressure;
    const bool smallReady =
        self.weaponThrown == 0 && self.skillCooldown <= 1 &&
        !((self.weaponKind == sf::WeaponKind::Katana && self.katanaRushTicks > 0) ||
          (self.weaponKind == sf::WeaponKind::RuyiStaff &&
           self.ruyiStaffExtendTicks > 0));
    const bool ultReady = self.weaponThrown == 0 && self.ultimateCooldown <= 1;
    sf::Vec2 dir{};
    if (ultReady &&
        bot_master_driver::IdealSkillFeasible(world, self, enemy, true, dir)) {
        combat = sf::kMasterCombatUltimate;
    } else if (smallReady &&
               bot_master_driver::IdealSkillFeasible(world, self, enemy, false, dir)) {
        combat = sf::kMasterCombatSmallSkill;
    }
    return static_cast<int>(move) * sf::MASTER_COMBO_COMBAT_COUNT +
           static_cast<int>(combat);
}

struct State {
    bot_master_driver::BotState exec{};
    int actorIndex = 0;
    uint32_t seed = 1u;
    int lastDecisionTick = -1;
    uint8_t currentActionId = sf::MASTER_COMBO_NEUTRAL_ACTION;
    bool initialized = false;

    void Reset(uint32_t seedValue, int actor) {
        bot_master_driver::ResetState(exec, seedValue, actor);
        actorIndex = actor;
        seed = seedValue;
        lastDecisionTick = -1;
        currentActionId = sf::MASTER_COMBO_NEUTRAL_ACTION;
        initialized = true;
    }

    uint8_t Think(const sf::World& world, const SfBotParams* params) {
        if (!initialized || actorIndex < 0 || actorIndex >= sf::MAX_ACTORS) {
            return 0;
        }
        const sf::Actor& self = world.actors[actorIndex];
        if (self.active == 0 || self.dead != 0) {
            return 0;
        }
        const int tick = world.tick;
        if (lastDecisionTick >= 0 && tick < lastDecisionTick) {
            Reset(seed, actorIndex);
        }
        if (lastDecisionTick < 0 || tick - lastDecisionTick >= kRolloutDecisionTicks) {
            const int enemy = bot_master_driver::FindTarget(world, actorIndex);
            if (enemy >= 0) {
                currentActionId = static_cast<uint8_t>(
                    ChooseHeuristicAction(world, actorIndex, enemy) %
                    sf::MASTER_COMBO_ACTION_COUNT);
            }
            lastDecisionTick = tick;
        }
        const sf::MasterIntent intent = sf::DecodeMasterComboAction(currentActionId);
        return bot_master_driver::ThinkMaster(exec, world, params, &intent);
    }
};

} // namespace bot_master_rollout
} // namespace sf
