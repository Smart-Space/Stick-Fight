#include <cmath>

#include "sim/sim.h"

namespace sf {

// D11 内置兜底 Bot：主流程使用动态模块 bots/default_bot.dll（见 sim/bot_api.h），
// 这里保留一个无状态的简易版本，供无模块/无头测试时直接调用。
InputCmd ThinkBot(const World& world, int actorIndex) {
    InputCmd cmd{};
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return cmd;
    }
    const Actor& self = world.actors[actorIndex];
    if (self.active == 0 || self.dead != 0) {
        return cmd;
    }

    int targetIndex = -1;
    float bestDistSq = 1e30f;
    for (int j = 0; j < MAX_ACTORS; ++j) {
        const Actor& other = world.actors[j];
        if (j == actorIndex || other.active == 0 || other.dead != 0) {
            continue;
        }
        if (world.match.actorTeam[j] == world.match.actorTeam[actorIndex]) {
            continue;
        }
        const float dx = other.pos.x - self.pos.x;
        const float dy = other.pos.y - self.pos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            targetIndex = j;
        }
    }
    if (targetIndex < 0) {
        return cmd;
    }

    const Actor& target = world.actors[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    if (dx < -4.0f) {
        cmd.buttons |= BTN_LEFT;
    } else if (dx > 4.0f) {
        cmd.buttons |= BTN_RIGHT;
    }
    // 接近 + 瞄准：竖直方向偏差较大时用 W/S 调整八向指向。
    if (dy > 34.0f) {
        cmd.buttons |= BTN_UP;
    } else if (dy < -34.0f) {
        cmd.buttons |= BTN_DOWN;
    }

    const float dist = std::sqrt(dx * dx + dy * dy);
    if (self.skillCooldown == 0 && dist < 190.0f) {
        cmd.buttons |= BTN_DASH;
    }
    if (self.ultimateCooldown == 0 && dist < 260.0f) {
        cmd.buttons |= BTN_ULT;
    }
    return cmd;
}

} // namespace sf
