#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 魔法棒：轻巧的短杖，质量集中在星头与护手，转动惯量比标准长条略低，
// 挥舞更灵巧；重量感略弱于普通刀剑。
WeaponPhysicsProfile MagicWandPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 0.88f;
    profile.impactScale = 1.0f;
    profile.gravityTorque = 0.85f;
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 魔法棒普通攻击：设计基准长度 40；黑色手柄与黄色护手（x <= 23.4）不造成伤害，
// 护手前端的连接段与星头（x 23.5..40）接触其他角色时结算普通伤害。
WeaponStrikeProfile MagicWandStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 23.5f / 40.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.fullLengthBodyCollision = true; // 手柄/杖杆全程参与物理碰撞，仅星头段造成伤害
    return profile;
}

} // namespace sf::weapon_combat
