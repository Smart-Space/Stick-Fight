#include "sim/weapon/weapon_combat.h"
#include "sim/weapon/weapon_physics.h"

namespace sf::weapon_physics {

// 流星锤：锤头质量集中在链条末端，转动惯量明显大于同长度长条；
// 锤头甩击力道较强、自然下垂趋势也更明显。具体数值由该武器 JSON 的 pendulum 微调。
WeaponPhysicsProfile MeteorHammerPhysics(const WeaponTuning& tuning) {
    WeaponPhysicsProfile profile{};
    profile.inertia = WeaponBaseInertia(tuning) * 1.22f; // 末端球体集中质量，惯量偏大
    profile.impactScale = 0.95f;                         // 链锤甩击冲量
    profile.gravityTorque = 1.10f;                       // 球体较重，自然下垂更明显
    return profile;
}

} // namespace sf::weapon_physics

namespace sf::weapon_combat {

// 流星锤普通攻击：只有前端球形锤头造成伤害，握手与链条不参与。
// 设计长度 42 中锤头球体约从 54% 处开始（与 front 渲染轮廓一致），到尖端结束。
WeaponStrikeProfile MeteorHammerStrike(const WeaponTuning& tuning) {
    (void)tuning;
    WeaponStrikeProfile profile{};
    profile.enabled = true;
    profile.bladeStart = 0.54f; // 球体前缘起始位置（链条不造成伤害）
    profile.bladeEnd = 1.0f;    // 球体外缘
    profile.damageScale = 1.0f;
    return profile;
}

} // namespace sf::weapon_combat
