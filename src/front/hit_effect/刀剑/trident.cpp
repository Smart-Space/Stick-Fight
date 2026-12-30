#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// 三叉戟命中特效：普通攻击与所有技能命中统一复用打刀的红色血丝特效。
void SpawnTrident(const HitEvent& event) {
    SpawnKatana(event);
}

} // namespace sf::front::hit_effect
