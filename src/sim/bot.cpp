#include <cmath>

#include "sim/sim.h"

namespace sf {

namespace {

// 无模块兜底版的最小地刺检测（与默认模块一致：只读 World，确定性）。
bool FallbackSpikeAt(const sf::World& world, float cx, float cy, float pad) {
    const float halfW = sf::ACTOR_HALF_W + pad;
    const float halfH = sf::ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (cx + halfW > entity.min.x && cx - halfW < entity.max.x &&
            cy + halfH > entity.min.y && cy - halfH < entity.max.y) {
            return true;
        }
    }
    return false;
}

bool FallbackSpikeAhead(const sf::World& world, const sf::Actor& actor, int dir, float lookahead) {
    if (dir == 0) {
        return false;
    }
    for (float d = 0.0f; d <= lookahead; d += 4.0f) {
        if (FallbackSpikeAt(world, actor.pos.x + static_cast<float>(dir) * d, actor.pos.y, 1.0f)) {
            return true;
        }
    }
    return false;
}

bool FallbackSpikeBelow(const sf::World& world, const sf::Actor& actor) {
    const float halfW = sf::ACTOR_HALF_W + 72.0f;
    const float feet = actor.pos.y - sf::ACTOR_HALF_H;
    for (int i = 0; i < world.map.entityCount && i < sf::MAX_MAP_ENTITIES; ++i) {
        const sf::MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != sf::MAP_ENTITY_SPIKE) {
            continue;
        }
        if (actor.pos.x + halfW > entity.min.x && actor.pos.x - halfW < entity.max.x &&
            entity.max.y <= feet + 1.0f) {
            return true;
        }
    }
    return false;
}

int FallbackTarget(const sf::World& world, int actorIndex) {
    if (actorIndex != 0) {
        const sf::Actor& player = world.actors[0];
        if (player.active != 0 && player.dead == 0) {
            return 0;
        }
    }
    const uint8_t selfTeam = world.match.actorTeam[actorIndex];
    const sf::Vec2 selfPos = world.actors[actorIndex].pos;
    int enemyIndex = -1;
    float enemyDistSq = 1e30f;
    int anyIndex = -1;
    float anyDistSq = 1e30f;
    for (int j = 0; j < sf::MAX_ACTORS; ++j) {
        if (j == actorIndex) {
            continue;
        }
        const sf::Actor& other = world.actors[j];
        if (other.active == 0 || other.dead != 0) {
            continue;
        }
        const float dx = other.pos.x - selfPos.x;
        const float dy = other.pos.y - selfPos.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < anyDistSq) {
            anyDistSq = d2;
            anyIndex = j;
        }
        if (world.match.actorTeam[j] != selfTeam && d2 < enemyDistSq) {
            enemyDistSq = d2;
            enemyIndex = j;
        }
    }
    return (enemyIndex >= 0) ? enemyIndex : anyIndex;
}

} // namespace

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

    const int targetIndex = FallbackTarget(world, actorIndex);
    if (targetIndex < 0) {
        return cmd;
    }
    const Actor& target = world.actors[targetIndex];
    const float dx = target.pos.x - self.pos.x;
    const float dy = target.pos.y - self.pos.y;
    const int dirX = (dx > 4.0f) ? 1 : ((dx < -4.0f) ? -1 : 0);

    // 前方有地刺：先原地按住 W 蓄力起跳，空中再按住方向 + W 越过，避免直线送死。
    if (self.jumpCharge > 0) {
        cmd.buttons |= BTN_UP;
        if (self.onGround == 0 && dirX != 0) {
            cmd.buttons |= (dirX > 0) ? BTN_RIGHT : BTN_LEFT;
        }
        return cmd;
    }
    if (dirX != 0 && FallbackSpikeAhead(world, self, dirX, 26.0f)) {
        cmd.buttons |= BTN_UP;
        if (self.onGround == 0) {
            cmd.buttons |= (dirX > 0) ? BTN_RIGHT : BTN_LEFT;
        }
        return cmd;
    }

    if (dirX < 0) {
        cmd.buttons |= BTN_LEFT;
    } else if (dirX > 0) {
        cmd.buttons |= BTN_RIGHT;
    }
    // 接近 + 瞄准：竖直方向偏差较大时用 W/S 调整八向指向。
    if (dy > 34.0f && std::fabs(dx) <= 12.0f) {
        cmd.buttons &= static_cast<uint8_t>(~(BTN_LEFT | BTN_RIGHT));
        cmd.buttons |= BTN_UP;
    } else if (dy < -34.0f && std::fabs(dx) <= 12.0f) {
        if (!(self.onGround != 0 && FallbackSpikeBelow(world, self))) {
            cmd.buttons &= static_cast<uint8_t>(~(BTN_LEFT | BTN_RIGHT));
            cmd.buttons |= BTN_DOWN;
        }
    }

    const float dist = std::sqrt(dx * dx + dy * dy);
    if (self.skillCooldown == 0 && dist < 220.0f) {
        cmd.buttons |= BTN_DASH;
    }
    if (self.ultimateCooldown == 0 && dist < 260.0f) {
        cmd.buttons |= BTN_ULT;
    }
    return cmd;
}

} // namespace sf
