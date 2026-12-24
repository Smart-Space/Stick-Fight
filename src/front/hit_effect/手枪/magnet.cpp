#include "front/hit_effect/hit_effect.h"

namespace sf::front::hit_effect {

// U型磁铁命中特效：复用打刀的红色弯曲血丝特效（所有小技能/大招命中通用）。
void SpawnMagnet(const HitEvent& event) {
    SpawnKatana(event);
}

} // namespace sf::front::hit_effect
