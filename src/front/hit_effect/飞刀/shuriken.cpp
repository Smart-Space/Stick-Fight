#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 手里剑命中特效：普通攻击与所有技能统一复用打刀的红色血丝特效。
void SpawnShuriken(const HitEvent& event) {
    SpawnKatana(event);
}

} // namespace sf::front::hit_effect
