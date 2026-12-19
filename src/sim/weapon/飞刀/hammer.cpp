#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 锤子：双头锤面质量集中在长柄末端，转动惯量明显大于同长度长条；
// 锤头打击力道强、自然下垂趋势也更明显。具体数值仍由该武器 JSON 的 pendulum 微调。
WeaponPhysicsProfile HammerPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.35f; // 锤头集中质量，惯量偏大
    profile.impactScale = 0.90f;                          // 钝器打击冲量（削弱，避免过于猛烈）
    profile.gravityTorque = 1.15f;                        // 锤头重，自然下垂更明显
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 锤子普通攻击：只有锤头造成伤害，手柄不参与。
// 设计长度 42 中锤头约从 62% 处开始（与 front 渲染的锤头轮廓一致），到尖端结束。
WeaponStrikeProfile HammerStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.62f; // 锤头起始位置（手柄末端）
    profile.bladeEnd = 1.0f;    // 锤头外缘
    profile.damageScale = 1.0f;
    profile.hitstopTicks = 4;   // 重锤命中停帧略长
    return profile;
}

} // namespace sf::weapon_combat
