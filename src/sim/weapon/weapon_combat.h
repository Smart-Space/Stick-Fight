#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/weapon/weapons.h"

namespace sf {

// 手持武器本体的碰撞形状：所有“武器本体 vs 身体/武器/技能实体”的碰撞采样共用。
// - Line：沿握点(0)到尖端(Length)的胶囊长条（刀剑/飞刀等默认长条武器）；
// - Disc：以握点为圆心的圆盘（盾牌：盾面中心与握点重合，抛掷时也是圆形盾体）。
// - PerpendicularLine：沿握点局部 +Y/-Y 展开的横向线段胶囊（弯弓：弓臂垂直于瞄准方向），
//   半长 = Length * bodyRadiusScale；各采样点半径取 pendulum.collisionRadius。
enum class WeaponBodyShape : uint8_t {
    Line = 0,
    Disc = 1,
    PerpendicularLine = 2,
};

// 单把武器的普通攻击接触剖面（POD）：由 sim/weapon/<武器类型>/<武器名>.cpp 实现。
// - enabled：是否启用普通攻击的刃部接触伤害；刀剑类与飞刀开启。
// - bladeStart / bladeEnd：沿武器从握点(0)到尖端(Length)的比例区间，只有刃部接触
//   其他角色才会造成伤害；手柄/柄帽/护手不参与伤害，也不作为刃部碰撞采样区。
// - fullLengthBodyCollision：物理碰撞采样覆盖整把武器（含杆/柄），但只有刃部区间造成伤害；
//   毛笔、魔法棒等细杆武器启用，避免杆身穿过身体/武器导致穿模与持续冲量。
// - damageScale：对武器 JSON 中 dmg 的倍率。
// - bodyShape / bodyRadiusScale：手持武器本体的碰撞形状；Disc 时圆盘半径 = Length * 比例。
struct WeaponStrikeProfile {
    bool enabled = false;
    float bladeStart = 0.25f;
    float bladeEnd = 1.0f;
    float damageScale = 1.0f;
    bool fullLengthBodyCollision = false;
    WeaponBodyShape bodyShape = WeaponBodyShape::Line;
    float bodyRadiusScale = 0.72f;
};
static_assert(std::is_trivially_copyable_v<WeaponStrikeProfile>,
              "WeaponStrikeProfile must stay trivially copyable");

// 按武器类型解析普通攻击接触剖面；未实现的武器返回禁用剖面（不造成普通伤害）。
WeaponStrikeProfile ResolveWeaponStrike(WeaponKind kind, const WeaponTuning& tuning);

// 各武器在 <武器类型>/<武器名>.cpp 中实现自己的普通攻击接触剖面。
namespace weapon_combat {

WeaponStrikeProfile KatanaStrike(const WeaponTuning& tuning);
WeaponStrikeProfile LightsaberStrike(const WeaponTuning& tuning);
WeaponStrikeProfile RuyiStaffStrike(const WeaponTuning& tuning);
WeaponStrikeProfile MagicWandStrike(const WeaponTuning& tuning);
WeaponStrikeProfile ThrowingKnifeStrike(const WeaponTuning& tuning);
WeaponStrikeProfile BoomerangStrike(const WeaponTuning& tuning);
WeaponStrikeProfile ShieldStrike(const WeaponTuning& tuning);
WeaponStrikeProfile HammerStrike(const WeaponTuning& tuning);
WeaponStrikeProfile MeteorHammerStrike(const WeaponTuning& tuning);
WeaponStrikeProfile IceConeStrike(const WeaponTuning& tuning);
WeaponStrikeProfile BowStrike(const WeaponTuning& tuning);
WeaponStrikeProfile PlayingCardStrike(const WeaponTuning& tuning);
WeaponStrikeProfile BrushStrike(const WeaponTuning& tuning);
WeaponStrikeProfile MagnetStrike(const WeaponTuning& tuning);
WeaponStrikeProfile ShurikenStrike(const WeaponTuning& tuning);
WeaponStrikeProfile BombStrike(const WeaponTuning& tuning);
WeaponStrikeProfile TridentStrike(const WeaponTuning& tuning);

} // namespace weapon_combat

} // namespace sf
