#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 三叉戟：长柄配三叉戟刃，质量分布接近标准长条武器，戟刃略重于普通刀剑。
WeaponPhysicsProfile TridentPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.02f;
    profile.impactScale = 1.05f;
    profile.gravityTorque = 1.0f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 三叉戟普通攻击：设计基准长度 56；长柄前段与戟刃（x 36..56）造成普通伤害，
// 握柄与杆身本体仍参与物理碰撞但不会造成伤害。
WeaponStrikeProfile TridentStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 36.0f / 56.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.fullLengthBodyCollision = true; // 长柄整段参与物理碰撞，只有戟刃结算伤害
    return profile;
}

} // namespace sf::weapon_combat
