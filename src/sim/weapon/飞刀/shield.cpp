#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 盾牌：圆形盘面质量集中在盾面，挥动惯量略大于同长度长条；重量与力道仍由
// 该武器 JSON 的 pendulum 参数微调。
WeaponPhysicsProfile ShieldPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.25f; // 圆盾质量分布比细长杆更集中
    profile.impactScale = 1.15f;                         // 盾击冲击略强
    profile.gravityTorque = 0.70f;                       // 单手持盾，自然下垂力矩较小
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 盾牌普通攻击：盾面法向附近整块盾体接触其他角色时造成普通伤害。
// 盾面沿武器指向（法向）展开，0..1 都视为有效撞击区，不区分握柄。
// 本体碰撞是以握点（盾面中心）为圆心的圆盘，与抛掷飞盾的圆形盾体一致，
// 而不是沿武器方向的长条。
WeaponStrikeProfile ShieldStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.0f;
    profile.bladeEnd = 1.0f;
    profile.damageScale = 1.0f;
    profile.hitstopTicks = 3;
    profile.bodyShape = WeaponBodyShape::Disc;
    profile.bodyRadiusScale = 0.72f; // 与飞盾实体半径同源（长度 * 该比例）
    return profile;
}

} // namespace sf::weapon_combat
