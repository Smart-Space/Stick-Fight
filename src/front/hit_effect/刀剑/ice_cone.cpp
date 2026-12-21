#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 冰锥命中特效：复用打刀的红色血丝特效（4 条弯曲细血丝）。
void SpawnIceCone(const HitEvent& event) {
    SpawnKatana(event);
}

} // namespace sf::front::hit_effect
