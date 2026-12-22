#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 扑克牌命中特效：所有命中（普通牌 / 魔法牌 / 大招）统一复用打刀的红色血丝特效。
void SpawnPlayingCard(const HitEvent& event) {
    SpawnKatana(event);
}

} // namespace sf::front::hit_effect
