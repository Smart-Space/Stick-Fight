#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 扑克牌：轻薄的纸牌，质量集中在牌面，转动惯量略低于同长度长条；
// 纸牌打击冲量很弱，自然下垂趋势也较小。具体数值仍由 JSON 的 pendulum 微调。
WeaponPhysicsProfile PlayingCardPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.88f;
    profile.impactScale = 0.80f;
    profile.gravityTorque = 0.85f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 扑克牌普通攻击：整张牌从握点到边缘都参与接触（纸牌没有手柄）。
WeaponStrikeProfile PlayingCardStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace sf::weapon_combat
