#include <algorithm>
#include <cmath>

#include "sim/skill/skill.h"
#include "sim/stickman/body_collision.h"
#include "sim/stickman/stickman.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/world.h"

namespace sf {

namespace {

// 扑克牌技能参数（世界单位、tick、rad）。
// 普通纸牌（60%）：有限射程，考虑地形与实体碰撞。
constexpr float kCardThrownSpeed = 780.0f;       // 普通纸牌初速度（世界单位/秒）
constexpr float kCardThrownMaxDistance = 420.0f; // 普通纸牌最大射程（世界单位）
constexpr float kCardThrownRadius = 3.0f;        // 普通纸牌碰撞半径（世界单位）
constexpr float kCardThrownKnockback = 480.0f;   // 普通纸牌命中冲量
constexpr float kCardThrownMass = 0.3f;          // 被手持武器格挡时的等效质量
constexpr int kCardThrownDamageFallback = 18;    // JSON 未配置时普通纸牌伤害

// 魔法牌（40% / 大招）：无限射程，无视地形，考虑实体碰撞，会被盾牌大招消除。
constexpr float kCardMagicSpeed = 900.0f;        // 魔法牌初速度（世界单位/秒）
constexpr float kCardMagicRadius = 3.0f;         // 魔法牌碰撞半径（世界单位）
constexpr float kCardMagicKnockback = 560.0f;    // 魔法牌命中冲量
constexpr float kCardMagicMass = 0.3f;           // 被手持武器格挡时的等效质量
constexpr int kCardMagicDamageFallback = 15;     // JSON 未配置时魔法牌伤害
constexpr int kCardUltDamageFallback = 20;       // JSON 未配置时大招单张魔法牌伤害
constexpr float kCardOutOfBoundsMargin = 160.0f; // 无限射程飞出地图后的回收边距（世界单位）

// 普通纸牌的地形扫掠采样间距。
constexpr float kCardTerrainSweepStep = 1.5f;

// 大招：三张魔法牌按 15° 间隔扇形展开。
constexpr int kCardUltCount = 3;                 // 魔法牌数量
constexpr float kCardUltAngleStep = kPi / 12.0f; // 相邻魔法牌夹角 15°

float CardThrowProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return 60.0f;
}

int CardThrownDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kCardThrownDamageFallback;
}

int CardMagicDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kCardMagicDamageFallback;
}

int CardUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kCardUltDamageFallback;
}

Vec2 CardNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

// 出牌点：持武器手的手心；方向取小臂指向（与飞刀/回旋镖一致）。
Vec2 CardOrigin(const Actor& actor, const StickSkeleton& skeleton, Vec2& outDirection) {
    Vec2 hand{};
    Vec2 handDir{};
    skill::SolveWeaponHandAim(actor, skeleton, hand, handDir);
    outDirection = CardNormalizeOr(handDir,
                                   {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return hand;
}

// 扫掠圆 vs 静态圆：返回最早接触的进度、法向（从静态圆指向弹道圆心）与穿透深度。
bool CardSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center, float centerRadius,
                             float& outFraction, Vec2& outNormal, float& outDepth,
                             Vec2& outHitPos) {
    const Vec2 segment = end - start;
    const float lenSq = LengthSq(segment);
    const float fraction =
        (lenSq > 1e-10f) ? Clamp(Dot(center - start, segment) / lenSq, 0.0f, 1.0f) : 0.0f;
    const Vec2 hit = start + segment * fraction;
    const Vec2 delta = hit - center;
    const float sumRadius = radius + centerRadius;
    const float distSq = LengthSq(delta);
    if (distSq >= sumRadius * sumRadius) {
        return false;
    }
    const float dist = std::sqrt(distSq);
    outFraction = fraction;
    outNormal = (dist > 1e-4f)
                    ? (delta / dist)
                    : ((lenSq > 1e-10f) ? (-segment / std::sqrt(lenSq)) : Vec2{0.0f, 1.0f});
    outDepth = sumRadius - dist;
    outHitPos = hit;
    return true;
}

// 扫掠圆 vs 角色身体节点：返回最早接触、体表接触点与从弹道指向身体的法向。
bool FindCardActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                      float& outFraction, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestFraction = 1.0f;
    float bestDepth = 0.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        float fraction = 1.0f;
        Vec2 surfaceNormal{};
        Vec2 hitPos{};
        float depth = 0.0f;
        if (!CardSweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
                                    surfaceNormal, depth, hitPos)) {
            continue;
        }
        if (found && (fraction > bestFraction ||
                      (fraction == bestFraction && depth <= bestDepth))) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        bestDepth = depth;
        // CardSweptCircleVsCircle 的法向指向弹道；角色命中需要从弹道指向身体的法向。
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    return true;
}

enum CardCollisionKind : uint8_t {
    CARD_COLLISION_NONE = 0,
    CARD_COLLISION_ACTOR = 1,
    CARD_COLLISION_WEAPON = 2,
    CARD_COLLISION_SKILL_ENTITY = 3,
    CARD_COLLISION_TERRAIN = 4,
};

struct CardCollision {
    uint8_t kind = CARD_COLLISION_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};  // 角色为体表接触点，武器为弹体圆心接触点
    Vec2 normal{}; // 从被撞目标指向纸牌
};

// 扫掠纸牌 vs 其他角色的手持武器：可被任意手持武器格挡，返回最早接触。
bool FindCardHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                           CardCollision& result) {
    bool found = false;
    float bestDepth = 0.0f;
    constexpr int kCardWeaponClashSamples = 6; // 手持武器格挡采样点数量
    for (int ownerIndex = 0; ownerIndex < MAX_ACTORS; ++ownerIndex) {
        if (ownerIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& owner = world.actors[ownerIndex];
        if (owner.active == 0 || owner.dead != 0 || owner.weaponThrown != 0) {
            continue;
        }
        const WeaponTuning heldTuning = EffectiveWeaponTuning(owner);
        const WeaponStrikeProfile heldStrike = ResolveWeaponStrike(owner.weaponKind, heldTuning);
        float heldStart = 0.25f;
        float heldEnd = 1.0f;
        WeaponPhysicalSampleRange(heldStrike, heldStart, heldEnd);
        Vec2 heldPoints[kCardWeaponClashSamples];
        float heldRadii[kCardWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kCardWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int sample = 0; sample < heldCount; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            float depth = 0.0f;
            Vec2 hitPos{};
            if (!CardSweptCircleVsCircle(start, end, entity.radius, heldPoints[sample],
                                        heldRadii[sample], fraction, normal, depth, hitPos)) {
                continue;
            }
            if (found && (fraction > result.fraction ||
                          (fraction == result.fraction && depth <= bestDepth))) {
                continue;
            }
            found = true;
            bestDepth = depth;
            result.kind = CARD_COLLISION_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = hitPos;
            result.normal = normal;
        }
    }
    return found;
}

// 纸牌综合碰撞：角色、手持武器、武器类技能实体；普通纸牌额外查询地形（魔法牌无视地形）。
void TraceCardCollision(const World& world, const SkillEntity& entity, int selfIndex, Vec2 start,
                        Vec2 end, bool checkTerrain, CardCollision& result) {
    result = CardCollision{};

    for (int actorIndex = 0; actorIndex < MAX_ACTORS; ++actorIndex) {
        if (actorIndex == entity.ownerIndex) {
            continue;
        }
        const Actor& target = world.actors[actorIndex];
        if (target.active == 0) {
            continue;
        }
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        if (!FindCardActorHit(world, target, start, end, entity.radius, fraction, point, normal)) {
            continue;
        }
        if (result.kind != CARD_COLLISION_NONE && fraction >= result.fraction) {
            continue;
        }
        result.kind = CARD_COLLISION_ACTOR;
        result.index = actorIndex;
        result.fraction = fraction;
        result.point = point;
        result.normal = normal;
    }

    CardCollision weaponHit{};
    if (FindCardHeldWeaponHit(world, entity, start, end, weaponHit) &&
        (result.kind == CARD_COLLISION_NONE || weaponHit.fraction < result.fraction)) {
        result = weaponHit;
    }

    // 武器类技能实体（投掷武器/飞盾/流星锤等，公共层 SCOL_WEAPON_BODY）同样能格挡纸牌。
    SkillEntityHit skillHit{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            SCOL_WEAPON_BODY, SSQ_CIRCLE_OR_SPIN, false, skillHit) &&
        (result.kind == CARD_COLLISION_NONE || skillHit.fraction < result.fraction)) {
        result.kind = CARD_COLLISION_SKILL_ENTITY;
        result.index = skillHit.entityIndex;
        result.fraction = skillHit.fraction;
        result.point = skillHit.point;
        result.normal = skillHit.normal;
    }

    if (checkTerrain) {
        float fraction = 1.0f;
        Vec2 point{};
        Vec2 normal{};
        float depth = 0.0f;
        if (FindSweptTerrainHit(world, start, end, entity.radius, TCOL_MASK_WEAPON_BOUNCE,
                                kCardTerrainSweepStep, false, fraction, point, normal, depth) &&
            (result.kind == CARD_COLLISION_NONE || fraction < result.fraction)) {
            result.kind = CARD_COLLISION_TERRAIN;
            result.index = -1;
            result.fraction = fraction;
            result.point = point;
            result.normal = normal;
        }
    }
}

// 纸牌命中角色：结算伤害并沿飞行方向施加冲量。
void ApplyCardHitDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                        Vec2 normal) {
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f) {
        const Vec2 dir = CardNormalizeOr(entity.vel, normal);
        ApplyActorBodyImpulse(world, targetIndex, dir * (entity.knockback * entity.knockbackScale),
                              point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
    }
}

void UpdateCardProjectile(World& world, SkillEntity& entity, int selfIndex) {
    const bool magic = entity.kind == SKILL_ENTITY_PLAYING_CARD_MAGIC;
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;

    CardCollision collision{};
    TraceCardCollision(world, entity, selfIndex, start, end, !magic, collision);
    if (collision.kind != CARD_COLLISION_NONE) {
        entity.pos = start + (end - start) * collision.fraction;
        if (collision.kind == CARD_COLLISION_ACTOR && collision.index >= 0 &&
            collision.index < MAX_ACTORS) {
            ApplyCardHitDamage(world, entity, collision.index, collision.point,
                               collision.normal);
        } else if (collision.kind == CARD_COLLISION_WEAPON && collision.index >= 0 &&
                   collision.index < MAX_ACTORS) {
            // 被手持武器格挡：给武器反作用，纸牌停在接触点后消散。
            Vec2 posCopy = entity.pos;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, collision.index, posCopy, entity.radius,
                                              velCopy, magic ? kCardMagicMass : kCardThrownMass);
        }
        entity.active = 0;
        return;
    }

    entity.pos = end;
    entity.angle = std::atan2(entity.vel.y, entity.vel.x);
    entity.traveled += Length(end - start);

    if (magic) {
        // 无限射程：不按时间/距离过期，只在飞出地图足够远后回收。
        const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
        const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
        if (entity.pos.x < -kCardOutOfBoundsMargin ||
            entity.pos.x > worldW + kCardOutOfBoundsMargin ||
            entity.pos.y < -kCardOutOfBoundsMargin ||
            entity.pos.y > worldH + kCardOutOfBoundsMargin) {
            entity.active = 0;
        }
        return;
    }
    if (entity.traveled >= entity.maxDistance ||
        (entity.lifeTicks > 0 && entity.ageTicks >= entity.lifeTicks)) {
        entity.active = 0;
    }
}

void InitCardEntity(SkillEntity& entity, int actorIndex, uint8_t kind, Vec2 origin, Vec2 dir,
                    float speed, float radius, int damage, float maxDistance, float knockback) {
    entity.kind = kind;
    ConfigureSkillCollision(entity);
    entity.ownerIndex = static_cast<uint8_t>(actorIndex);
    entity.weaponKind = static_cast<uint8_t>(WeaponKind::PlayingCard);
    entity.spawnHitEffect = 1; // 命中写入 HitEvent，渲染层播放纸牌（复用血丝）特效
    entity.hitMask = 0;
    entity.damage = damage;
    entity.knockback = knockback;
    entity.knockbackScale = 1.0f;
    entity.lifeTicks = 0; // 不按时间过期
    entity.maxDistance = maxDistance;
    entity.pos = origin;
    entity.prevPos = origin;
    entity.origin = origin;
    entity.dir = dir;
    entity.vel = dir * speed;
    entity.angle = std::atan2(dir.y, dir.x);
    entity.prevAngle = entity.angle;
    entity.radius = radius;
    entity.traveled = 0.0f;
}

} // namespace

namespace skill {

bool ActivatePlayingCardSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 direction{};
    const Vec2 origin = CardOrigin(actor, skeleton, direction);
    const uint32_t roll = NextRandom(world.rngState) % 100u; // 确定性 0..99
    const bool thrownCard = static_cast<float>(roll) < CardThrowProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    if (thrownCard) {
        // 60%：普通纸牌，有限射程，考虑地形与实体碰撞。
        InitCardEntity(*entity, actorIndex, SKILL_ENTITY_PLAYING_CARD_THROWN, origin, direction,
                       kCardThrownSpeed, kCardThrownRadius, CardThrownDamage(actor),
                       kCardThrownMaxDistance, kCardThrownKnockback);
    } else {
        // 40%：魔法牌，无限射程、无视地形、持有者主题色；手上的牌不消失。
        InitCardEntity(*entity, actorIndex, SKILL_ENTITY_PLAYING_CARD_MAGIC, origin, direction,
                       kCardMagicSpeed, kCardMagicRadius, CardMagicDamage(actor), 0.0f,
                       kCardMagicKnockback);
    }
    return true;
}

bool ActivatePlayingCardUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 base{};
    const Vec2 origin = CardOrigin(actor, skeleton, base);
    const int damage = CardUltDamage(actor);

    SkillEntity* spawned[kCardUltCount] = {};
    for (int i = 0; i < kCardUltCount; ++i) {
        spawned[i] = SpawnSkillEntity(world);
        if (spawned[i] == nullptr) {
            for (int j = 0; j < i; ++j) {
                spawned[j]->active = 0;
            }
            return false;
        }
    }
    for (int i = 0; i < kCardUltCount; ++i) {
        // 以瞄准方向为中心对称展开：-15° / 0° / +15°。
        const float offset = (static_cast<float>(i) - 1.0f) * kCardUltAngleStep;
        const float c = std::cos(offset);
        const float s = std::sin(offset);
        const Vec2 dir{base.x * c - base.y * s, base.x * s + base.y * c};
        InitCardEntity(*spawned[i], actorIndex, SKILL_ENTITY_PLAYING_CARD_MAGIC, origin, dir,
                       kCardMagicSpeed, kCardMagicRadius, damage, 0.0f, kCardMagicKnockback);
        spawned[i]->isUltimate = 1; // 扑克牌大招魔法牌：致命击杀会断头
    }
    return true;
}

void UpdatePlayingCardSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_PLAYING_CARD_THROWN ||
        entity.kind == SKILL_ENTITY_PLAYING_CARD_MAGIC) {
        UpdateCardProjectile(world, entity, entityIndex);
    }
}

} // namespace skill

} // namespace sf
