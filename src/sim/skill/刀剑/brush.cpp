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

// 毛笔技能参数（世界单位、tick、rad）。
// 小技能 1（50%）：持有者颜色墨水球，无视地形、与所有实体碰撞、有限射程、带拖尾。
constexpr float kBrushInkProbabilityFallback = 50.0f; // JSON 未配置时墨水球分支概率（%）
constexpr int kBrushInkDamageFallback = 14;           // JSON 未配置时墨水球伤害
constexpr float kBrushInkSpeed = 720.0f;              // 墨水球飞行速度（世界单位/秒）
constexpr float kBrushInkRadius = 9.0f;               // 墨水球碰撞/渲染半径（世界单位）
constexpr float kBrushInkMaxDistance = 380.0f;        // 墨水球有限射程（世界单位）
constexpr float kBrushInkKnockback = 360.0f;          // 墨水球命中时沿飞行方向施加的撞击冲量
constexpr float kBrushInkMass = 0.6f;                 // 被手持武器格挡时的等效质量
constexpr int kBrushInkTrailMax = MAX_SKILL_ENTITY_PATH_POINTS; // 墨水球拖尾最多保存的位置点数
constexpr float kBrushInkWeaponPushSkin = 1.0f;       // 撞手持武器时压入深度（保证武器获得反作用）

// 小技能 2（50%）：随机 3~6 边形空心涂鸦轮廓，从小到大后持续一段时间，
// 持续期间接触轮廓造成伤害。
constexpr int kBrushGraffitiDamageFallback = 11;      // JSON 未配置时涂鸦轮廓伤害
constexpr int kBrushGraffitiMinSides = 3;             // 最少边数（三角形）
constexpr int kBrushGraffitiMaxSides = 6;             // 最多边数（六边形）
constexpr float kBrushGraffitiStartRadius = 8.0f;     // 轮廓初始外接半径（世界单位，从小到大）
constexpr float kBrushGraffitiFinalRadius = 62.0f;    // 轮廓最终外接半径（世界单位）
constexpr int kBrushGraffitiGrowTicks = 18;           // 从小到大成长时长（tick，约 0.3 秒）
constexpr int kBrushGraffitiPersistTicks = 150;       // 成长后持续时长（tick，约 2.5 秒）
constexpr int kBrushGraffitiLifeTicks = kBrushGraffitiGrowTicks + kBrushGraffitiPersistTicks;
constexpr float kBrushGraffitiStrokeRadius = 4.5f;    // 轮廓线宽碰撞半厚度（世界单位）
constexpr float kBrushGraffitiSpawnDistance = 120.0f; // 生成中心距笔尖的前方距离（世界单位）
constexpr float kBrushGraffitiMass = 4.5f;            // 轮廓物理重量（较重，与其他实体碰撞时不易被推动）
constexpr float kBrushGraffitiRestitution = 0.55f;    // 轮廓与角色/实体碰撞的恢复系数
constexpr float kBrushGraffitiGravity = 720.0f;       // 轮廓下落重力加速度（世界单位/秒²）
constexpr float kBrushGraffitiTerrainRestitution = 0.18f; // 轮廓撞地形的恢复系数（低速时不再弹起）
constexpr float kBrushGraffitiGroundFriction = 0.22f; // 轮廓接触地面/平台时每 tick 切向速度衰减比例
constexpr float kBrushGraffitiRestSpeed = 12.0f;      // 落地后低于该竖直速度直接归零，避免静止抖动
constexpr float kBrushGraffitiTerrainSampleStep = 10.0f; // 轮廓边线采样地形碰撞的间距（世界单位）
constexpr int kBrushGraffitiTerrainIterations = 4;    // 轮廓地形分离迭代次数
constexpr int kBrushGraffitiContactIntervalTicks = 30; // 持续贴住时每隔 30 tick（0.5 秒）再伤一次（参考毒液滩跳伤间隔）
constexpr float kBrushGraffitiEjectSpeed = 480.0f;    // 轮廓内部人物被弹开的目标外向速度（世界单位/秒）
constexpr float kBrushGraffitiBounceDepthPush = 8.0f; // 外部角色压入轮廓时的分离推力系数

// 通用参数。
constexpr float kBrushWeaponLengthMin = 4.0f;         // 武器长度下限（世界单位）
constexpr int kBrushWeaponClashSamples = 6;           // 手持武器格挡采样点数量
constexpr uint16_t kBrushAllSkillLayers = 0xFFFFu;    // 墨水球与“所有实体”碰撞时查询的全部碰撞层

// 毛笔大招（Space）：刀剑类通用三道新月冲击波，冷却与伤害由当前武器数据决定。
constexpr int kBrushUltDamageFallback = 11;           // JSON 未配置时大招伤害

Vec2 BrushNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

float BrushInkProbability(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0) {
        return Clamp(actor.weaponSkills.small[0].probability, 0.0f, 100.0f);
    }
    return kBrushInkProbabilityFallback;
}

int BrushInkDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 0 && actor.weaponSkills.small[0].damage > 0) {
        return actor.weaponSkills.small[0].damage;
    }
    return kBrushInkDamageFallback;
}

int BrushGraffitiDamage(const Actor& actor) {
    if (actor.weaponSkills.smallCount > 1 && actor.weaponSkills.small[1].damage > 0) {
        return actor.weaponSkills.small[1].damage;
    }
    return kBrushGraffitiDamageFallback;
}

int BrushUltDamage(const Actor& actor) {
    return actor.weaponSkills.ultimateDamage > 0 ? actor.weaponSkills.ultimateDamage
                                                : kBrushUltDamageFallback;
}

// 扫掠圆 vs 静态圆：返回最早接触的进度与接触法向（从静态圆指向弹道圆心）。
bool BrushSweptCircleVsCircle(Vec2 start, Vec2 end, float radius, Vec2 center,
                              float centerRadius, float& outFraction, Vec2& outNormal) {
    const float sumRadius = radius + centerRadius;
    const Vec2 motion = end - start;
    const Vec2 offset = start - center;
    const float a = LengthSq(motion);
    const float c = LengthSq(offset) - sumRadius * sumRadius;
    if (c <= 0.0f) {
        outFraction = 0.0f;
        if (a > 1e-10f) {
            outNormal = -motion / std::sqrt(a);
        } else if (LengthSq(offset) > 1e-8f) {
            outNormal = Normalize(offset);
        } else {
            outNormal = {1.0f, 0.0f};
        }
        return true;
    }
    if (a <= 1e-10f) {
        return false;
    }
    const float b = Dot(offset, motion);
    if (b >= 0.0f) {
        return false; // 正在远离
    }
    const float disc = b * b - a * c;
    if (disc < 0.0f) {
        return false;
    }
    const float t = (-b - std::sqrt(disc)) / a;
    if (t < 0.0f || t > 1.0f) {
        return false;
    }
    const Vec2 hit = start + motion * t;
    const Vec2 delta = hit - center;
    const float dist = Length(delta);
    outFraction = t;
    outNormal = (dist > 1e-4f) ? (delta / dist) : (-motion / std::sqrt(a));
    return true;
}

// 扫掠墨水球 vs 一个角色的身体节点：返回最早接触、体表接触点与从弹道指向身体的法向。
bool FindBrushActorHit(const World& world, const Actor& actor, Vec2 start, Vec2 end, float radius,
                       float& outFraction, Vec2& outPoint, Vec2& outNormal) {
    StickBody body{};
    BuildStickBody(world, actor, {0.0f, 0.0f}, body);
    bool found = false;
    float bestFraction = 1.0f;
    for (int i = 0; i < body.count; ++i) {
        const BodyNode& node = body.nodes[i];
        float fraction = 1.0f;
        Vec2 surfaceNormal{};
        if (!BrushSweptCircleVsCircle(start, end, radius, node.center, node.radius, fraction,
                                      surfaceNormal)) {
            continue;
        }
        if (found && fraction >= bestFraction) {
            continue;
        }
        found = true;
        bestFraction = fraction;
        // surfaceNormal 从身体指向弹道；对外输出的法向从弹道指向身体。
        outNormal = -surfaceNormal;
        outPoint = node.center + surfaceNormal * node.radius;
    }
    if (!found) {
        return false;
    }
    outFraction = bestFraction;
    return true;
}

enum BrushInkCollisionKind : uint8_t {
    BRUSH_INK_COLLISION_NONE = 0,
    BRUSH_INK_COLLISION_ACTOR = 1,
    BRUSH_INK_COLLISION_WEAPON = 2,
    BRUSH_INK_COLLISION_SKILL_ENTITY = 3,
};

struct BrushInkCollision {
    uint8_t kind = BRUSH_INK_COLLISION_NONE;
    int index = -1;
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{}; // 从被撞目标指向墨水球
};

// 扫掠墨水球 vs 其他角色的手持武器：与所有实体碰撞，因此可被任意手持武器格挡。
bool FindBrushHeldWeaponHit(const World& world, const SkillEntity& entity, Vec2 start, Vec2 end,
                            BrushInkCollision& result) {
    bool found = false;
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
        // 采样区间与 ResolveWeaponVsCircleEntity 完全一致（部分武器刃部不从握点开始），
        // 这样格挡命中点与武器反作用解算使用同一组采样点。
        float heldStart = 0.25f;
        float heldEnd = 1.0f;
        WeaponPhysicalSampleRange(heldStrike, heldStart, heldEnd);
        Vec2 heldPoints[kBrushWeaponClashSamples];
        float heldRadii[kBrushWeaponClashSamples];
        const int heldCount = SampleHeldWeaponBody(
            heldTuning, owner.weaponPose, heldStrike, heldStart, heldEnd,
            kBrushWeaponClashSamples, heldPoints, heldRadii, nullptr);
        for (int sample = 0; sample < heldCount; ++sample) {
            float fraction = 1.0f;
            Vec2 normal{};
            if (!BrushSweptCircleVsCircle(start, end, entity.radius, heldPoints[sample],
                                          heldRadii[sample], fraction, normal)) {
                continue;
            }
            if (found && fraction >= result.fraction) {
                continue;
            }
            found = true;
            result.kind = BRUSH_INK_COLLISION_WEAPON;
            result.index = ownerIndex;
            result.fraction = fraction;
            result.point = start + (end - start) * fraction;
            result.normal = normal; // 从武器指向墨水球
        }
    }
    return found;
}

// 墨水球综合碰撞：角色、手持武器与所有技能实体；不查询地形（无视地形）。
void TraceBrushInkCollision(const World& world, const SkillEntity& entity, int selfIndex,
                            Vec2 start, Vec2 end, BrushInkCollision& result) {
    result = BrushInkCollision{};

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
        if (!FindBrushActorHit(world, target, start, end, entity.radius, fraction, point,
                               normal)) {
            continue;
        }
        if (result.kind != BRUSH_INK_COLLISION_NONE && fraction >= result.fraction) {
            continue;
        }
        result.kind = BRUSH_INK_COLLISION_ACTOR;
        result.index = actorIndex;
        result.fraction = fraction;
        result.point = point;
        result.normal = normal;
    }

    BrushInkCollision weaponHit{};
    if (FindBrushHeldWeaponHit(world, entity, start, end, weaponHit) &&
        (result.kind == BRUSH_INK_COLLISION_NONE || weaponHit.fraction < result.fraction)) {
        result = weaponHit;
    }

    // “与所有实体碰撞”：查询全部碰撞层，包含区域效果、武器本体与各类技能实体。
    // 空心涂鸦轮廓在公共查询中按边线采样，不会被当成实心圆误撞。
    SkillEntityHit skillHit{};
    if (QuerySkillEntityHit(world, selfIndex, entity.ownerIndex, start, end, entity.radius,
                            kBrushAllSkillLayers, SSQ_CIRCLE_OR_SPIN, false, skillHit) &&
        (result.kind == BRUSH_INK_COLLISION_NONE || skillHit.fraction < result.fraction)) {
        result.kind = BRUSH_INK_COLLISION_SKILL_ENTITY;
        result.index = skillHit.entityIndex;
        result.fraction = skillHit.fraction;
        result.point = skillHit.point;
        result.normal = skillHit.normal;
    }
}

// 墨水球命中角色：结算伤害并沿飞行方向施加冲量。
void ApplyBrushInkHitDamage(World& world, SkillEntity& entity, int targetIndex, Vec2 point,
                            Vec2 normal) {
    const uint8_t bit = static_cast<uint8_t>(1u << targetIndex);
    entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
    skill::ApplySkillDamage(world, entity.ownerIndex, targetIndex, entity.damage, point, normal,
                            entity.weaponKind, entity.spawnHitEffect != 0,
                            entity.isUltimate != 0);
    if (entity.knockback > 0.0f) {
        const Vec2 dir = BrushNormalizeOr(entity.vel, normal);
        ApplyActorBodyImpulse(world, targetIndex, dir * (entity.knockback * entity.knockbackScale),
                              point, BODY_TORSO, LIMB_NONE, 0, 0.5f, dir);
    }
}

void AppendBrushInkTrail(SkillEntity& entity, Vec2 position) {
    const int count =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, kBrushInkTrailMax);
    const int nextCount = std::min(count + 1, kBrushInkTrailMax);
    for (int i = nextCount - 1; i > 0; --i) {
        entity.pathPoints[i] = entity.pathPoints[i - 1];
    }
    entity.pathPoints[0] = position;
    entity.pathPointCount = static_cast<uint8_t>(nextCount);
}

// 当前涂鸦轮廓的世界空间顶点（pathPoints 存的是绕中心旋转前的单位顶点）。
int BuildBrushGraffitiVertices(const SkillEntity& entity, Vec2* outVertices) {
    const int sides =
        ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
    const float rotC = std::cos(entity.angle);
    const float rotS = std::sin(entity.angle);
    for (int i = 0; i < sides; ++i) {
        const Vec2 local = entity.pathPoints[i];
        const Vec2 rotated{local.x * rotC - local.y * rotS, local.x * rotS + local.y * rotC};
        outVertices[i] = entity.pos + rotated * entity.radius;
    }
    return sides;
}

// 点是否在多边形内部（射线奇偶法）；轮廓边上的点由边线距离另行处理。
bool BrushPointInPolygon(Vec2 point, const Vec2* vertices, int sides) {
    bool inside = false;
    for (int i = 0, j = sides - 1; i < sides; j = i++) {
        const Vec2& a = vertices[i];
        const Vec2& b = vertices[j];
        if (((a.y > point.y) != (b.y > point.y)) &&
            (point.x < (b.x - a.x) * (point.y - a.y) / (b.y - a.y) + a.x)) {
            inside = !inside;
        }
    }
    return inside;
}

struct BrushGraffitiNearestEdge {
    float distance = 0.0f;  // 点到最近边线的距离
    Vec2 point{};           // 最近边上的点
    Vec2 outward{0.0f, 1.0f}; // 该边指向多边形外侧的单位法向
};

BrushGraffitiNearestEdge FindBrushGraffitiNearestEdge(const Vec2* vertices, int sides,
                                                      Vec2 point) {
    bool found = false;
    float bestDistSq = 0.0f;
    Vec2 bestPoint{};
    Vec2 bestA{};
    Vec2 bestB{};
    float area2 = 0.0f;
    for (int i = 0; i < sides; ++i) {
        const Vec2 a = vertices[i];
        const Vec2 b = vertices[(i + 1) % sides];
        area2 += a.x * b.y - b.x * a.y;
        const Vec2 edge = b - a;
        const float lenSq = LengthSq(edge);
        const float u =
            (lenSq > 1e-10f) ? Clamp(Dot(point - a, edge) / lenSq, 0.0f, 1.0f) : 0.0f;
        const Vec2 q = a + edge * u;
        const float distSq = LengthSq(point - q);
        if (!found || distSq < bestDistSq) {
            found = true;
            bestDistSq = distSq;
            bestPoint = q;
            bestA = a;
            bestB = b;
        }
    }
    const float orient = (area2 >= 0.0f) ? 1.0f : -1.0f;
    const Vec2 edge = bestB - bestA;
    const Vec2 outward = (LengthSq(edge) > 1e-8f)
                             ? Normalize(Vec2{edge.y * orient, -edge.x * orient})
                             : Vec2{0.0f, 1.0f};
    BrushGraffitiNearestEdge result{};
    result.distance = std::sqrt(bestDistSq);
    result.point = bestPoint;
    result.outward = outward;
    return result;
}

// 圆与涂鸦轮廓的物理接触：圆在轮廓内部时也需要被推到外部（depth 为完全离开轮廓的推出量），
// 圆在外部则按“边线半厚度 + 圆半径”做常规外推。
// outNormal 始终从轮廓指向外部（即推离轮廓的方向）。
bool FindBrushGraffitiCircleContact(const Vec2* vertices, int sides, float strokeRadius,
                                    Vec2 center, float circleRadius, Vec2& outNormal,
                                    float& outDepth) {
    const BrushGraffitiNearestEdge nearest = FindBrushGraffitiNearestEdge(vertices, sides, center);
    const bool inside = BrushPointInPolygon(center, vertices, sides);
    if (inside) {
        outNormal = (nearest.distance > 1e-5f) ? Normalize(nearest.point - center)
                                               : nearest.outward;
        outDepth = nearest.distance + circleRadius + strokeRadius;
        return true;
    }
    const float contactDist = circleRadius + strokeRadius;
    if (nearest.distance >= contactDist) {
        return false;
    }
    outNormal = (nearest.distance > 1e-5f) ? Normalize(center - nearest.point)
                                           : nearest.outward;
    outDepth = contactDist - nearest.distance;
    return true;
}

void SyncBrushGraffitiOtherDirection(SkillEntity& other) {
    const float speed = Length(other.vel);
    if (speed <= 1e-4f) {
        return;
    }
    other.dir = other.vel / speed;
    if ((other.collisionFlags & SCF_SYNC_ANGLE_ON_PUSH) != 0) {
        other.angle = std::atan2(other.dir.y, other.dir.x);
    }
}

// 涂鸦轮廓作为有重量的物理实体与其他技能实体碰撞：按质量反比分离位置并交换动量。
// 轮廓质量较重，会被轻的投射物轻微推动；恢复系数让投射物从轮廓表面弹开。
bool ResolveBrushGraffitiSkillCollision(SkillEntity& graffiti, SkillEntity& other) {
    if (graffiti.kind != SKILL_ENTITY_BRUSH_GRAFFITI || other.active == 0 ||
        other.kind == SKILL_ENTITY_BRUSH_GRAFFITI) {
        return false;
    }
    // 仅与实体化的技能（投射物/投掷武器/技能本体）做物理碰撞；纯区域效果不参与。
    if ((other.collisionLayer & (SCOL_PHYSICAL | SCOL_SHOT_BLOCKER | SCOL_WEAPON_BODY)) == 0) {
        return false;
    }
    Vec2 vertices[MAX_SKILL_ENTITY_PATH_POINTS];
    const int sides = BuildBrushGraffitiVertices(graffiti, vertices);
    if (sides < 3) {
        return false;
    }
    const float strokeRadius = std::max(1.0f, graffiti.bladeRadius);
    const float otherRadius = std::max(0.5f, SkillApproxRadius(other, 0.5f, 0.35f));
    Vec2 normal{};
    float depth = 0.0f;
    if (!FindBrushGraffitiCircleContact(vertices, sides, strokeRadius, other.pos, otherRadius,
                                        normal, depth)) {
        return false;
    }

    const bool immovable = (other.collisionFlags & SCF_IMMOVABLE) != 0;
    const float graffitiMass = std::max(0.05f, SkillEntityMass(graffiti));
    const float otherMass = std::max(0.05f, SkillEntityMass(other));
    const float invGraffiti = 1.0f / graffitiMass;
    const float invOther = immovable ? 0.0f : 1.0f / otherMass;
    const float invSum = invGraffiti + invOther;
    if (invSum <= 1e-8f) {
        return true;
    }

    // 位置分离：重的一方移动更少。
    graffiti.pos -= normal * (depth * (invGraffiti / invSum));
    if (invOther > 0.0f) {
        other.pos += normal * (depth * (invOther / invSum));
    }

    // 速度冲量：沿接触法向交换动量并让对方弹开。
    const float rest = Clamp(graffiti.restitution > 0.0f ? graffiti.restitution
                                                          : kBrushGraffitiRestitution,
                             0.0f, 1.0f);
    const float vn = Dot(other.vel - graffiti.vel, normal);
    if (vn < 0.0f) {
        const float impulse = -(1.0f + rest) * vn / invSum;
        if (invOther > 0.0f) {
            other.vel += normal * (impulse * invOther);
            SyncBrushGraffitiOtherDirection(other);
        }
        graffiti.vel -= normal * (impulse * invGraffiti);
    }
    return true;
}

void UpdateBrushInkBall(World& world, SkillEntity& entity, int selfIndex) {
    const Vec2 start = entity.pos;
    const Vec2 end = start + entity.vel * DT;

    BrushInkCollision collision{};
    TraceBrushInkCollision(world, entity, selfIndex, start, end, collision);
    if (collision.kind != BRUSH_INK_COLLISION_NONE) {
        entity.pos = start + (end - start) * collision.fraction;
        if (collision.kind == BRUSH_INK_COLLISION_SKILL_ENTITY && collision.index >= 0 &&
            collision.index < MAX_SKILL_ENTITIES) {
            SkillEntity& other = world.skillEntities[collision.index];
            if (other.active != 0 && other.kind == SKILL_ENTITY_BRUSH_GRAFFITI &&
                ResolveBrushGraffitiSkillCollision(other, entity)) {
                // 墨水球撞上涂鸦轮廓：与有重量的轮廓发生物理碰撞并反弹，不直接消失。
                AppendBrushInkTrail(entity, entity.pos);
                entity.angle = std::atan2(entity.vel.y, entity.vel.x);
                entity.traveled += Length(entity.pos - start);
                return;
            }
        }
        AppendBrushInkTrail(entity, entity.pos);
        if (collision.kind == BRUSH_INK_COLLISION_ACTOR && collision.index >= 0 &&
            collision.index < MAX_ACTORS) {
            ApplyBrushInkHitDamage(world, entity, collision.index, collision.point,
                                   collision.normal);
        } else if (collision.kind == BRUSH_INK_COLLISION_WEAPON && collision.index >= 0 &&
                   collision.index < MAX_ACTORS) {
            // 被手持武器格挡：给武器反作用并向内压入一点确保重叠判定成立，墨水球随后消散。
            Vec2 posCopy = collision.point - collision.normal * kBrushInkWeaponPushSkin;
            Vec2 velCopy = entity.vel;
            (void)ResolveWeaponVsCircleEntity(world, collision.index, posCopy, entity.radius,
                                              velCopy, kBrushInkMass);
        }
        entity.active = 0;
        return;
    }

    entity.pos = end;
    entity.angle = std::atan2(entity.vel.y, entity.vel.x);
    entity.traveled += Length(end - start);
    AppendBrushInkTrail(entity, entity.pos);
    if (entity.traveled >= entity.maxDistance) {
        entity.active = 0;
    }
}

// 涂鸦轮廓与地形碰撞：用轮廓边线采样点（顶点 + 每段边线等距采样）与地形做圆接触，
// 迭代推出并消除撞入法向的速度；落到地面/平台时施加摩擦。轮廓是有重量的刚体，会下落并停在地形上。
void ResolveBrushGraffitiTerrain(World& world, SkillEntity& entity) {
    const float strokeRadius = std::max(1.0f, entity.bladeRadius);
    Vec2 vertices[MAX_SKILL_ENTITY_PATH_POINTS];
    bool onGround = false;
    for (int iter = 0; iter < kBrushGraffitiTerrainIterations; ++iter) {
        const int sides = BuildBrushGraffitiVertices(entity, vertices);
        if (sides < 3) {
            return;
        }
        bool found = false;
        float bestDepth = 0.0f;
        Vec2 bestNormal{0.0f, 1.0f};
        for (int ei = 0; ei < sides; ++ei) {
            const Vec2 a = vertices[ei];
            const Vec2 b = vertices[(ei + 1) % sides];
            const float edgeLen = Length(b - a);
            const int samples = std::max(
                2, static_cast<int>(std::ceil(edgeLen / kBrushGraffitiTerrainSampleStep)) + 1);
            for (int si = 0; si < samples; ++si) {
                const float u = static_cast<float>(si) / static_cast<float>(samples - 1);
                const Vec2 sample = a + (b - a) * u;
                Vec2 normal{};
                float depth = 0.0f;
                if (!TerrainPointContact(world, sample, strokeRadius, entity.vel * DT,
                                         TCOL_MASK_WEAPON_BOUNCE_ALL, normal, depth)) {
                    continue;
                }
                if (!found || depth > bestDepth) {
                    found = true;
                    bestDepth = depth;
                    bestNormal = normal;
                }
            }
        }
        if (!found) {
            break;
        }
        entity.pos += bestNormal * (bestDepth + 0.05f);
        if (bestNormal.y > 0.5f) {
            onGround = true;
        }
        const float vn = Dot(entity.vel, bestNormal);
        if (vn < 0.0f) {
            const float rest =
                (std::fabs(vn) > 80.0f) ? kBrushGraffitiTerrainRestitution : 0.0f;
            entity.vel -= bestNormal * ((1.0f + rest) * vn);
            if (bestNormal.y > 0.5f) {
                const Vec2 tangent = entity.vel - bestNormal * Dot(entity.vel, bestNormal);
                entity.vel -= tangent * kBrushGraffitiGroundFriction;
            }
        }
    }
    if (onGround) {
        if (std::fabs(entity.vel.y) < kBrushGraffitiRestSpeed) {
            entity.vel.y = 0.0f;
        }
        if (std::fabs(entity.vel.x) < 4.0f) {
            entity.vel.x = 0.0f;
        }
    }
}

// 涂鸦轮廓与角色的物理接触/伤害：
// - 轮廓内外两侧都作为有效碰撞面：内部角色被向外弹开并计一次伤害，外部接触同样弹开并计伤害；
// - 每次新的接触立即结算一次伤害；持续贴住时参考毒液滩，每隔 30 tick（0.5 秒）再次结算伤害，
//   离开接触后清除状态，下次重新接触又立即伤害。
void ApplyBrushGraffitiActorContacts(World& world, SkillEntity& entity, const Vec2* vertices,
                                     int sides) {
    const float strokeRadius = std::max(1.0f, entity.bladeRadius);
    const float torsoShare = Clamp(world.tune.torsoMassRatio, 0.05f, 0.8f);

    for (int ti = 0; ti < MAX_ACTORS; ++ti) {
        if (ti == entity.ownerIndex) {
            continue;
        }
        Actor& target = world.actors[ti];
        const uint8_t bit = static_cast<uint8_t>(1u << ti);
        uint8_t& intervalTimer = entity.hitIntervalTimers[ti];
        if (target.active == 0 || target.dead != 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            intervalTimer = 0;
            continue;
        }

        // 1) 身体节点与轮廓边线的接触检测。
        StickBody body{};
        BuildStickBody(world, target, {0.0f, 0.0f}, body);
        bool touching = false;
        float bestDepth = 0.0f;
        Vec2 bestPoint{};
        Vec2 bestNormal{0.0f, 1.0f};
        for (int ni = 0; ni < body.count; ++ni) {
            const BodyNode& node = body.nodes[ni];
            for (int ei = 0; ei < sides; ++ei) {
                const Vec2 a = vertices[ei];
                const Vec2 b = vertices[(ei + 1) % sides];
                const Vec2 edge = b - a;
                const float lenSq = LengthSq(edge);
                const float u =
                    (lenSq > 1e-10f) ? Clamp(Dot(node.center - a, edge) / lenSq, 0.0f, 1.0f)
                                     : 0.0f;
                const Vec2 closest = a + edge * u;
                const Vec2 delta = node.center - closest;
                const float rSum = strokeRadius + node.radius;
                const float distSq = LengthSq(delta);
                if (distSq >= rSum * rSum) {
                    continue;
                }
                const float dist = std::sqrt(distSq);
                const float depth = rSum - dist;
                if (!touching || depth > bestDepth) {
                    touching = true;
                    bestDepth = depth;
                    const Vec2 normal = (dist > 1e-4f) ? (delta / dist) : Vec2{0.0f, 1.0f};
                    bestNormal = normal; // 从轮廓线指向身体
                    bestPoint = node.center - normal * node.radius;
                }
            }
        }

        // 2) 角色中心在多边形内部：会被向外弹开（内侧碰撞面）；身体节点接触边线（外侧碰撞面）。
        const bool inside = BrushPointInPolygon(target.pos, vertices, sides);
        if (!inside && !touching) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask & ~bit);
            intervalTimer = 0;
            continue;
        }

        // 3) 伤害：新接触立即结算一次；持续接触期间按毒液滩式间隔（30 tick）周期性再结算。
        bool dealDamage = false;
        if ((entity.hitMask & bit) == 0) {
            entity.hitMask = static_cast<uint8_t>(entity.hitMask | bit);
            intervalTimer = static_cast<uint8_t>(kBrushGraffitiContactIntervalTicks);
            dealDamage = true;
        } else if (intervalTimer > 0) {
            --intervalTimer;
            if (intervalTimer == 0) {
                intervalTimer = static_cast<uint8_t>(kBrushGraffitiContactIntervalTicks);
                dealDamage = true;
            }
        }
        if (dealDamage) {
            Vec2 point = bestPoint;
            Vec2 normal = bestNormal;
            if (inside) {
                const BrushGraffitiNearestEdge nearest =
                    FindBrushGraffitiNearestEdge(vertices, sides, target.pos);
                point = nearest.point;
                normal = nearest.outward;
            }
            skill::ApplySkillDamage(world, entity.ownerIndex, ti, entity.damage, point, normal,
                                    entity.weaponKind, entity.spawnHitEffect != 0,
                                    entity.isUltimate != 0);
        }

        if (inside) {
            // 轮廓内部人物被弹开：朝远离轮廓中心的方向施加外向冲量（避免正下方贴地被卡住），
            // 轮廓本身受到与质量成反比的小反作用速度。
            Vec2 out = target.pos - entity.pos;
            if (LengthSq(out) < 1e-4f) {
                out = {0.0f, 1.0f};
            }
            out = Normalize(out);
            if (out.y < 0.2f) {
                out = Normalize(Vec2{out.x, 0.6f});
            }
            const Vec2 comVel = target.vel + target.pose.hipVel * torsoShare;
            const float vn = Dot(comVel - entity.vel, out);
            if (vn < kBrushGraffitiEjectSpeed) {
                const float add = kBrushGraffitiEjectSpeed - vn;
                ApplyActorBodyImpulse(world, ti, out * add, target.pos, BODY_TORSO, LIMB_NONE, 0,
                                      0.5f, out);
                entity.vel -= out * (add / kBrushGraffitiMass);
            }
        } else if (touching) {
            // 外部接触轮廓：把角色弹离轮廓，并给轮廓反向推动（考虑轮廓自身的下落/移动速度）。
            const Vec2 comVel = target.vel + target.pose.hipVel * torsoShare;
            const float rel = Dot(comVel - entity.vel, bestNormal);
            float add = 0.0f;
            if (rel < 0.0f) {
                add = -(1.0f + kBrushGraffitiRestitution) * rel;
            } else if (bestDepth > 0.01f) {
                add = bestDepth * kBrushGraffitiBounceDepthPush;
            }
            if (add > 0.0f) {
                ApplyActorBodyImpulse(world, ti, bestNormal * add, bestPoint, BODY_TORSO,
                                      LIMB_NONE, 0, 0.5f, bestNormal);
                entity.vel -= bestNormal * (add / kBrushGraffitiMass);
            }
        }
    }
}

void UpdateBrushGraffiti(World& world, SkillEntity& entity, int selfIndex) {
    const float t = (kBrushGraffitiGrowTicks > 0)
                        ? Clamp(static_cast<float>(entity.ageTicks) /
                                    static_cast<float>(kBrushGraffitiGrowTicks),
                                0.0f, 1.0f)
                        : 1.0f;
    const float eased = 1.0f - (1.0f - t) * (1.0f - t); // 先快后慢地长大
    entity.radius =
        kBrushGraffitiStartRadius +
        (kBrushGraffitiFinalRadius - kBrushGraffitiStartRadius) * eased;

    // 有重量的刚体：受重力下落，并与地形、实体、角色发生物理碰撞。
    entity.vel.y -= kBrushGraffitiGravity * DT;
    entity.pos += entity.vel * DT;
    ResolveBrushGraffitiTerrain(world, entity);

    // 成长完成后进入持续阶段：既是其他实体的物理碰撞体，也会接触伤害/弹开内部角色。
    if (entity.ageTicks >= kBrushGraffitiGrowTicks) {
        Vec2 vertices[MAX_SKILL_ENTITY_PATH_POINTS];
        int sides = BuildBrushGraffitiVertices(entity, vertices);
        if (sides >= 3) {
            // 其他实体的物理碰撞（按重量交换动量，重物轮廓推动轻实体并弹开投射物）。
            for (int ei = 0; ei < MAX_SKILL_ENTITIES; ++ei) {
                if (ei == selfIndex) {
                    continue;
                }
                SkillEntity& other = world.skillEntities[ei];
                if (other.active == 0 || other.ownerIndex == entity.ownerIndex) {
                    continue;
                }
                (void)ResolveBrushGraffitiSkillCollision(entity, other);
            }
            ResolveBrushGraffitiTerrain(world, entity); // 实体碰撞反作用后再次贴地校正
            sides = BuildBrushGraffitiVertices(entity, vertices);
            ApplyBrushGraffitiActorContacts(world, entity, vertices, sides);
        }
    }
    if (entity.ageTicks >= entity.lifeTicks) {
        entity.active = 0;
    }
}

} // namespace

namespace skill {

bool ActivateBrushSmall(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }

    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const Vec2 dir =
        BrushNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    const float weaponLength = std::max(kBrushWeaponLengthMin, actor.weaponTuning.length);
    const Vec2 weaponDir{std::cos(actor.weaponPose.angle), std::sin(actor.weaponPose.angle)};
    const Vec2 tip = handPos + weaponDir * weaponLength;

    const uint32_t roll = NextRandom(world.rngState) % 100u; // 确定性 0..99
    const bool spawnInk = static_cast<float>(roll) < BrushInkProbability(actor);

    SkillEntity* entity = SpawnSkillEntity(world);
    if (entity == nullptr) {
        return false;
    }
    entity->ownerIndex = static_cast<uint8_t>(actorIndex);
    entity->weaponKind = static_cast<uint8_t>(WeaponKind::Brush);
    entity->spawnHitEffect = 1; // 所有毛笔技能命中均写入涂鸦打击特效事件
    entity->ageTicks = 0;
    entity->spawnTick = world.tick;

    if (spawnInk) {
        // 50%：持有者颜色墨水球，从笔尖沿小臂方向飞出，无视地形，与所有实体碰撞，有限射程。
        entity->kind = SKILL_ENTITY_BRUSH_INK_BALL;
        ConfigureSkillCollision(*entity);
        entity->hitMask = 0;
        entity->damage = BrushInkDamage(actor);
        entity->knockback = kBrushInkKnockback;
        entity->knockbackScale = 1.0f;
        entity->knockMass = kBrushInkMass;
        entity->lifeTicks = 0;
        entity->pos = tip;
        entity->prevPos = tip;
        entity->origin = tip;
        entity->dir = dir;
        entity->vel = dir * kBrushInkSpeed;
        entity->angle = std::atan2(dir.y, dir.x);
        entity->prevAngle = entity->angle;
        entity->radius = kBrushInkRadius;
        entity->traveled = 0.0f;
        entity->maxDistance = kBrushInkMaxDistance;
        entity->pathPointCount = 1;
        entity->pathPoints[0] = tip;
        return true;
    }

    // 50%：在笔尖前方生成随机 3~6 边形空心涂鸦轮廓，从小到大后持续接触伤害。
    const Vec2 center = tip + dir * kBrushGraffitiSpawnDistance;
    entity->kind = SKILL_ENTITY_BRUSH_GRAFFITI;
    ConfigureSkillCollision(*entity);
    entity->hitMask = 0;
    entity->damage = BrushGraffitiDamage(actor);
    entity->knockback = 0.0f; // 轮廓物理弹开由自身接触碰撞处理，不使用通用击退字段
    entity->knockMass = kBrushGraffitiMass;
    entity->restitution = kBrushGraffitiRestitution;
    entity->lifeTicks = kBrushGraffitiLifeTicks;
    entity->pos = center;
    entity->prevPos = center;
    entity->origin = center;
    entity->dir = dir;
    entity->vel = {};
    const int sides = kBrushGraffitiMinSides +
                      static_cast<int>(NextRandom(world.rngState) %
                                       static_cast<uint32_t>(kBrushGraffitiMaxSides -
                                                              kBrushGraffitiMinSides + 1));
    const float baseAngle =
        static_cast<float>(NextRandom(world.rngState) % 360u) * (kPi / 180.0f);
    entity->angle = 0.0f;
    entity->prevAngle = 0.0f;
    entity->radius = kBrushGraffitiStartRadius;
    entity->bladeRadius = kBrushGraffitiStrokeRadius;
    entity->pathPointCount = static_cast<uint8_t>(sides);
    for (int i = 0; i < sides; ++i) {
        const float theta = baseAngle + (2.0f * kPi * static_cast<float>(i)) /
                                            static_cast<float>(sides);
        entity->pathPoints[i] = {std::cos(theta), std::sin(theta)};
    }
    return true;
}

bool ActivateBrushUltimate(World& world, int actorIndex, const StickSkeleton& skeleton) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return false;
    }
    Vec2 handPos{};
    Vec2 handDir{};
    SolveWeaponHandAim(actor, skeleton, handPos, handDir);
    const Vec2 dir =
        BrushNormalizeOr(handDir, {static_cast<float>(actor.facing >= 0 ? 1 : -1), 0.0f});
    return SpawnCrescentUltimate(world, actorIndex, handPos, dir, BrushUltDamage(actor),
                                 static_cast<uint8_t>(WeaponKind::Brush));
}

void UpdateBrushSkillEntity(World& world, int entityIndex) {
    if (entityIndex < 0 || entityIndex >= MAX_SKILL_ENTITIES) {
        return;
    }
    SkillEntity& entity = world.skillEntities[entityIndex];
    if (entity.active == 0) {
        return;
    }
    if (entity.kind == SKILL_ENTITY_BRUSH_INK_BALL) {
        UpdateBrushInkBall(world, entity, entityIndex);
    } else if (entity.kind == SKILL_ENTITY_BRUSH_GRAFFITI) {
        UpdateBrushGraffiti(world, entity, entityIndex);
    }
}

} // namespace skill

} // namespace sf
