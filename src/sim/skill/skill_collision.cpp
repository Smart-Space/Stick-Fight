#include <algorithm>
#include <cmath>

#include "sim/sim.h"
#include "sim/skill/skill_collision.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf {

namespace {

// 形状采样参数与迁移前各系统保持一致。
constexpr int kSkillCollisionPistolSpinSamples = 6;   // 通用子弹：投掷武器刃部采样点
constexpr int kSkillCollisionPhysicalSpinSamples = 5; // 冰锥物理：投掷武器刃部采样点
constexpr int kSkillCollisionPhysicalShardSamples = 4; // 冰锥物理：冰刺带胶囊采样点
constexpr int kSkillCollisionLaserCapsuleSamples = 4; // 激光反射：线性/刃部实体采样点
constexpr float kSkillCollisionLaserReflectSampleStep = 12.0f; // 持续激光反射面采样间距
constexpr int kSkillCollisionLaserReflectMinSamples = 2;       // 持续激光每段至少采样点数
constexpr float kSkillCollisionTerrainBounceSkin = 0.15f;      // 撞地形反弹后的额外分离间隙
constexpr float kSkillCollisionOutlineSampleStep = 8.0f;       // 空心多边形轮廓采样间距（世界单位）
constexpr int kSkillCollisionOutlineMinSamples = 2;            // 空心多边形每条边至少采样点数

Vec2 SkillCollisionNormalizeOr(Vec2 v, Vec2 fallback) {
    if (LengthSq(v) > 1e-8f) {
        return Normalize(v);
    }
    return fallback;
}

} // namespace

SkillCollisionDesc ResolveSkillCollisionDesc(uint8_t kind) {
    SkillCollisionDesc d{};
    constexpr uint16_t kOrbLayer =
        SCOL_SHOT_BLOCKER | SCOL_PHYSICAL | SCOL_LASER_REFLECT | SCOL_CRESCENT_PUSH;
    constexpr uint16_t kThrownWeaponLayer =
        SCOL_SHOT_BLOCKER | SCOL_WEAPON_BODY | SCOL_PHYSICAL | SCOL_LASER_REFLECT |
        SCOL_THROW_WEAPON;
    constexpr uint16_t kProjectileLayer =
        SCOL_SHOT_BLOCKER | SCOL_PHYSICAL | SCOL_LASER_REFLECT;
    constexpr uint16_t kWeaponBodyLayer =
        SCOL_SHOT_BLOCKER | SCOL_WEAPON_BODY | SCOL_PHYSICAL | SCOL_LASER_REFLECT;
    constexpr uint16_t kAreaReflectLayer = SCOL_AREA | SCOL_LASER_REFLECT;

    switch (kind) {
    // --- 共用技能实体（skill.cpp 推进） ---
    case SKILL_ENTITY_LIGHTSABER_ORB:
        d.layer = kOrbLayer;
        d.mass = 1.8f;
        break;
    case SKILL_ENTITY_THROWN_WEAPON:
    case SKILL_ENTITY_LIGHTSABER_BATON:
        d.layer = kThrownWeaponLayer;
        d.shape = SCS_SPIN_CAPSULE;
        d.flags = SCF_THROWN_WEAPON | SCF_RING_BOUNCE;
        d.mass = 2.0f;
        break;
    case SKILL_ENTITY_CRESCENT_WAVE:
        d.layer = kOrbLayer;
        d.mask = SCOL_CRESCENT_PUSH;
        d.flags = SCF_IMMOVABLE;
        d.mass = 1.0f;
        break;

    // --- 手枪 / AK47 ---
    case SKILL_ENTITY_PISTOL_BULLET:
    case SKILL_ENTITY_PISTOL_RAY:
    case SKILL_ENTITY_AK47_BURST:
    case SKILL_ENTITY_AK47_BULLET:
    case SKILL_ENTITY_AK47_ULT_BULLET:
    case SKILL_ENTITY_KNIFE_FAN:
    case SKILL_ENTITY_BOOMERANG_FAN:
        d.layer = kProjectileLayer;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_PISTOL_GRENADE:
        d.layer = kProjectileLayer | SCOL_THROW_GRENADE;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 1.4f;
        break;

    // --- 飞刀：飞盾 / 锤子 / 流星锤 ---
    case SKILL_ENTITY_SHIELD_THROWN:
        d.layer = kWeaponBodyLayer | SCOL_THROW_SHIELD;
        d.mask = SCOL_MASK_SHIELD_THROW;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 2.0f;
        break;
    case SKILL_ENTITY_METEOR_HAMMER_FAR:
    case SKILL_ENTITY_METEOR_HAMMER_ANCHOR:
        d.layer = kWeaponBodyLayer | SCOL_THROW_METEOR;
        d.mask = SCOL_MASK_METEOR_THROW;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 2.0f;
        break;
    case SKILL_ENTITY_METEOR_HAMMER_FAN:
        d.layer = kProjectileLayer | SCOL_THROW_METEOR;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 2.0f;
        break;
    case SKILL_ENTITY_SHIELD_RING:
        // 光圈可挡普通弹道、可反射细小激光；不参与冰锥物理与抛掷物碰撞。
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.mass = 1.0f;
        break;

    // --- 回旋镖 ---
    case SKILL_ENTITY_BOOMERANG_THROWN:
    case SKILL_ENTITY_BOOMERANG_WAVE:
        d.layer = kProjectileLayer | SCOL_THROW_BOOMERANG;
        d.mask = SCOL_MASK_BOOMERANG_THROW;
        d.mass = 2.0f;
        break;

    // --- 激光枪（闪电也被魔法棒/锤子复用） ---
    case SKILL_ENTITY_LASER_LIGHTNING:
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.shape = SCS_LINE_BOLT;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_LASER_THIN:
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.shape = SCS_POLYLINE;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_LASER_ULT:
        // 预警阶段只阻挡普通弹道；发射阶段在 UpdateLaserEntity 中清空碰撞层（无视碰撞）。
        d.layer = SCOL_SHOT_BLOCKER;
        d.shape = SCS_LINE_BEAM;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_HAMMER_ULT:
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.mass = 1.0f;
        break;

    // --- 毒药罐 ---
    case SKILL_ENTITY_POISON_DROP:
    case SKILL_ENTITY_POISON_RAY:
        d.layer = kProjectileLayer;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_POISON_PUDDLE:
    case SKILL_ENTITY_POISON_CLOUD:
        d.layer = kAreaReflectLayer;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_POISON_JAR:
        d.layer = kProjectileLayer | SCOL_THROW_POISON;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 1.4f;
        break;

    // --- 魔法棒 / 冰锥 ---
    case SKILL_ENTITY_MAGIC_WAND_STARS:
        d.layer = SCOL_AREA;
        d.mass = 1.0f;
        break;
    case SKILL_ENTITY_ICE_CONE_SHARD:
        d.layer = kProjectileLayer;
        d.shape = SCS_SHARD_CAPSULE;
        d.flags = SCF_SYNC_ANGLE_ON_PUSH;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_ICE_CONE_BIG:
        d.layer = kProjectileLayer;
        d.mask = SCOL_PHYSICAL;
        d.flags = SCF_SYNC_ANGLE_ON_PUSH;
        d.mass = 1.0f;
        break;

    // --- 弓箭 ---
    case SKILL_ENTITY_BOW_ARROW:
        // 弓矢是普通抛射物：阻挡普通弹道/细小激光，也会被手持武器与武器本体格挡。
        d.layer = kProjectileLayer;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_BOW_LASER_ARROW:
        // 激光箭复用持续细小激光的折线形态；自身更新只查询地形，因此不可被武器/技能实体阻挡。
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.shape = SCS_POLYLINE;
        d.mass = 1.0f;
        break;

    // --- 扑克牌 ---
    case SKILL_ENTITY_PLAYING_CARD_THROWN:
    case SKILL_ENTITY_PLAYING_CARD_MAGIC:
        // 普通纸牌与魔法牌都是普通弹道：阻挡普通弹道/细小激光，也会被手持武器与武器本体格挡。
        // 不带 SCF_RING_BOUNCE：盾牌大招光圈会把它们直接消除。
        d.layer = kProjectileLayer;
        d.mass = 0.5f;
        break;

    // --- 毛笔 ---
    case SKILL_ENTITY_BRUSH_INK_BALL:
        // 墨水球：普通弹道层，自身更新会与角色/手持武器/所有技能实体碰撞，无视地形。
        d.layer = kProjectileLayer;
        d.mass = 0.6f;
        break;
    case SKILL_ENTITY_BRUSH_GRAFFITI:
        // 空心涂鸦轮廓：有重量的物理实体（参与物理碰撞），碰撞查询按多边形边线采样。
        d.layer = SCOL_AREA | SCOL_PHYSICAL;
        d.shape = SCS_POLYGON_OUTLINE;
        d.mass = 4.5f;
        break;

    // --- U型磁铁 ---
    case SKILL_ENTITY_MAGNET_ORB_BOUNCE:
        // 反弹小光球：普通弹道层；自身更新查询角色/地形/武器/所有技能实体并反弹。
        // 不带 SCF_RING_BOUNCE：盾牌大招光圈会直接消除它。
        d.layer = kProjectileLayer;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_MAGNET_ORB_HOMING:
        // 追踪小光球：能量球层（无视地形与实体移动，但可被新月波推开等）。
        // 不带 SCF_RING_BOUNCE：盾牌大招光圈会直接消除它。
        d.layer = kOrbLayer;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_MAGNET_FIELD:
        // 磁感线流：无限射程直线光束，无视地形与实体；与激光枪光束一致。
        d.layer = SCOL_SHOT_BLOCKER | SCOL_LASER_REFLECT;
        d.shape = SCS_LINE_BEAM;
        d.mass = 1.0f;
        break;

    // --- 手里剑 ---
    case SKILL_ENTITY_SHURIKEN_THROWN:
        // 扔出返回的手里剑：投掷武器本体，考虑地形/角色/手持武器/技能实体碰撞，
        // 被盾牌大招光圈弹开（与飞刀/回旋镖投掷一致）。
        d.layer = kThrownWeaponLayer;
        d.mask = SCOL_MASK_BOOMERANG_THROW;
        d.flags = SCF_THROWN_WEAPON | SCF_RING_BOUNCE;
        d.mass = 1.4f;
        break;
    case SKILL_ENTITY_SHURIKEN_SPIN:
        // 渐变变大定身旋转的手里剑：普通弹道层，盾牌大招光圈直接消除。
        d.layer = kProjectileLayer;
        d.mass = 1.4f;
        break;
    case SKILL_ENTITY_SHURIKEN_ULT:
        // 大招拟色手里剑：普通弹道层；无视地形，会被盾牌大招消除。
        d.layer = kProjectileLayer;
        d.mass = 1.2f;
        break;

    // --- 炸弹 ---
    case SKILL_ENTITY_BOMB:
        // 可碰撞的抛物炸弹：普通弹道层 + 抛掷榴弹分类；自身查询全部技能实体层，
        // 撞地形/角色/手持武器/技能实体均参与碰撞，盾牌大招光圈将它弹开。
        d.layer = kProjectileLayer | SCOL_THROW_GRENADE;
        d.mask = 0xFFFFu;
        d.flags = SCF_RING_BOUNCE;
        d.mass = 1.4f;
        break;
    case SKILL_ENTITY_BOMB_SPARK:
        // 火花：普通弹道层；自身更新无视地形与其他阻挡，途中直接撞到的角色会受到伤害，
        // 火花继续飞行固定距离后爆炸。
        d.layer = kProjectileLayer;
        d.mass = 0.5f;
        break;
    case SKILL_ENTITY_BOMB_EXPLOSION:
        // 爆炸视觉实体：不参与任何碰撞，仅存活若干 tick 供渲染层绘制。
        d.layer = SCOL_NONE;
        d.mass = 1.0f;
        break;

    // --- 三叉戟 ---
    case SKILL_ENTITY_TRIDENT_PHANTOM:
        // 戟刃幻影：普通弹道层；自身更新无视地形与阻挡，沿冲刺路径结算伤害。
        d.layer = kProjectileLayer;
        d.mass = 1.2f;
        break;
    case SKILL_ENTITY_TRIDENT_WATER_TORNADO:
        // 水龙卷：普通弹道层；自身更新无视地形与阻挡，有限射程内沿路径结算伤害。
        d.layer = kProjectileLayer;
        d.mass = 2.0f;
        break;

    default:
        break;
    }
    return d;
}

void ConfigureSkillCollision(SkillEntity& entity) {
    const SkillCollisionDesc desc = ResolveSkillCollisionDesc(entity.kind);
    entity.collisionLayer = desc.layer;
    entity.collisionMask = desc.mask;
    entity.collisionShape = desc.shape;
    entity.collisionFlags = desc.flags;
}

float SkillEntityMass(const SkillEntity& entity) {
    if (entity.knockMass > 0.01f) {
        return entity.knockMass;
    }
    return ResolveSkillCollisionDesc(entity.kind).mass;
}

float SkillApproxRadius(const SkillEntity& entity, float minRadius, float spinScale) {
    if (entity.collisionShape == SCS_SPIN_CAPSULE) {
        return std::max(minRadius, std::max(entity.bladeRadius, entity.length * spinScale));
    }
    return std::max(minRadius, entity.radius);
}

bool QuerySkillEntityHit(const World& world, int selfIndex, uint8_t selfOwner, Vec2 start,
                         Vec2 end, float radius, uint16_t queryMask, uint8_t shapeMode,
                         bool preferDeeperOnTie, SkillEntityHit& outHit) {
    outHit = SkillEntityHit{};
    const Vec2 segment = end - start;
    const float segmentLenSq = LengthSq(segment);
    const float segMinX = std::min(start.x, end.x) - radius;
    const float segMaxX = std::max(start.x, end.x) + radius;
    const float segMinY = std::min(start.y, end.y) - radius;
    const float segMaxY = std::max(start.y, end.y) + radius;
    bool found = false;

    // 只遍历活跃技能实体位图，避免每次弹道查询扫描全部 96 个槽位。
    for (int half = 0; half < 2; ++half) {
        uint64_t bits = (half == 0) ? world.skillActiveLo : world.skillActiveHi;
        while (bits != 0ull) {
            const int bit = std::countr_zero(bits);
            bits &= bits - 1ull;
            const int i = half * 64 + bit;
            if (i >= MAX_SKILL_ENTITIES || i == selfIndex) {
                continue;
            }
            const SkillEntity& other = world.skillEntities[i];
            if (other.active == 0 || other.ownerIndex == selfOwner) {
                continue;
            }
            if ((queryMask & other.collisionLayer) == 0) {
                continue;
            }

        auto consider = [&](Vec2 sample, float sampleRadius) {
            const float r = std::max(0.5f, sampleRadius);
            const float sumRadius = radius + r;
            const float fraction =
                (segmentLenSq > 1e-10f)
                    ? Clamp(Dot(sample - start, segment) / segmentLenSq, 0.0f, 1.0f)
                    : 0.0f;
            const Vec2 hit = start + segment * fraction;
            const Vec2 delta = hit - sample;
            const float distSq = LengthSq(delta);
            if (distSq >= sumRadius * sumRadius) {
                return;
            }
            const float dist = std::sqrt(distSq);
            const float depth = sumRadius - dist;
            if (found) {
                if (preferDeeperOnTie) {
                    if (fraction > outHit.fraction ||
                        (fraction == outHit.fraction && depth <= outHit.depth)) {
                        return;
                    }
                } else if (fraction >= outHit.fraction) {
                    return;
                }
            }
            found = true;
            outHit.entityIndex = i;
            outHit.fraction = fraction;
            outHit.point = hit;
            outHit.depth = depth;
            outHit.normal = (dist > 1e-4f)
                                ? (delta / dist)
                                : ((segmentLenSq > 1e-10f) ? (-segment / std::sqrt(segmentLenSq))
                                                          : Vec2{0.0f, 1.0f});
        };

        const uint8_t shape = other.collisionShape;
        if (shape == SCS_POLYGON_OUTLINE) {
            // 空心多边形轮廓：pathPoints 为单位顶点，按 pos + Rotate(vertex, angle) * radius 生成
            // 当前世界顶点，只沿各条边线采样（内部空心不参与碰撞）；线宽取 bladeRadius。
            const int sides =
                ClampInt(static_cast<int>(other.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
            if (sides < 3) {
                continue;
            }
            const float strokeRadius = std::max(0.5f, other.bladeRadius);
            const float rotC = std::cos(other.angle);
            const float rotS = std::sin(other.angle);
            auto worldVertex = [&](int index) -> Vec2 {
                const Vec2 local = other.pathPoints[index];
                const Vec2 rotated{local.x * rotC - local.y * rotS, local.x * rotS + local.y * rotC};
                return other.pos + rotated * other.radius;
            };
            for (int pi = 0; pi < sides; ++pi) {
                const Vec2 a = worldVertex(pi);
                const Vec2 b = worldVertex((pi + 1) % sides);
                const float segLen = Length(b - a);
                const int samples = std::max(
                    kSkillCollisionOutlineMinSamples,
                    CeilToInt(segLen / kSkillCollisionOutlineSampleStep) + 1);
                for (int si = 0; si < samples; ++si) {
                    const float u = static_cast<float>(si) / static_cast<float>(samples - 1);
                    consider(a + (b - a) * u, strokeRadius);
                }
            }
            continue;
        }
        const bool spinCapsule = shape == SCS_SPIN_CAPSULE;
        if (spinCapsule) {
            const float halfLen = std::max(0.0f, other.length) * 0.5f;
            const float bladeRadius = std::max(0.5f, other.bladeRadius);
            const float extent = halfLen + bladeRadius;
            if (other.pos.x + extent < segMinX || other.pos.x - extent > segMaxX ||
                other.pos.y + extent < segMinY || other.pos.y - extent > segMaxY) {
                continue;
            }
            int samples = kSkillCollisionPistolSpinSamples;
            if (shapeMode == SSQ_PHYSICAL) {
                samples = kSkillCollisionPhysicalSpinSamples;
            } else if (shapeMode == SSQ_EXTENDED) {
                samples = kSkillCollisionLaserCapsuleSamples;
            }
            float angleSin = 0.0f, angleCos = 1.0f;
            CachedSinCos(other.angle, angleSin, angleCos);
            const Vec2 bladeDir{angleCos, angleSin};
            for (int si = 0; si < samples; ++si) {
                const float u = static_cast<float>(si) / static_cast<float>(samples - 1);
                consider(other.pos + bladeDir * ((-1.0f + 2.0f * u) * halfLen), bladeRadius);
            }
            continue;
        }

        if (shapeMode == SSQ_PHYSICAL && shape == SCS_SHARD_CAPSULE) {
            const Vec2 shardDir =
                SkillCollisionNormalizeOr(other.dir,
                                          SkillCollisionNormalizeOr(other.vel, {1.0f, 0.0f}));
            const float halfLen = std::max(0.0f, other.length) * 0.5f;
            const float shardRadius = std::max(1.0f, other.radius);
            for (int si = 0; si < kSkillCollisionPhysicalShardSamples; ++si) {
                const float u = static_cast<float>(si) /
                                static_cast<float>(kSkillCollisionPhysicalShardSamples - 1);
                consider(other.pos + shardDir * ((-1.0f + 2.0f * u) * halfLen), shardRadius);
            }
            continue;
        }

        if (shapeMode == SSQ_EXTENDED && shape == SCS_POLYLINE) {
            const int pointCount =
                ClampInt(static_cast<int>(other.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
            for (int pi = 0; pi + 1 < pointCount; ++pi) {
                const Vec2 a = other.pathPoints[pi];
                const Vec2 b = other.pathPoints[pi + 1];
                const float segLen = Length(b - a);
                const int samples = std::max(
                    kSkillCollisionLaserReflectMinSamples,
                    CeilToInt(segLen / kSkillCollisionLaserReflectSampleStep) +
                        1);
                for (int si = 0; si < samples; ++si) {
                    const float u = static_cast<float>(si) / static_cast<float>(samples - 1);
                    consider(a + (b - a) * u, other.radius);
                }
            }
            continue;
        }

        if (shapeMode == SSQ_EXTENDED && shape == SCS_LINE_BEAM) {
            const Vec2 beamDir = SkillCollisionNormalizeOr(other.dir, {1.0f, 0.0f});
            const float beamLen = std::max(0.0f, other.length);
            const float beamRadius = std::max(1.0f, other.radius);
            for (int si = 0; si < kSkillCollisionLaserCapsuleSamples; ++si) {
                const float u =
                    static_cast<float>(si) / static_cast<float>(kSkillCollisionLaserCapsuleSamples - 1);
                consider(other.origin + beamDir * (beamLen * u), beamRadius);
            }
            continue;
        }

        if (shapeMode == SSQ_EXTENDED && shape == SCS_LINE_BOLT) {
            const Vec2 boltDir = SkillCollisionNormalizeOr(other.dir, {1.0f, 0.0f});
            const float boltLen = std::max(0.0f, other.maxDistance);
            const float boltRadius = std::max(1.0f, std::min(other.radius, 3.0f));
            for (int si = 0; si < kSkillCollisionLaserCapsuleSamples; ++si) {
                const float u =
                    static_cast<float>(si) / static_cast<float>(kSkillCollisionLaserCapsuleSamples - 1);
                consider(other.origin + boltDir * (boltLen * u), boltRadius);
            }
            continue;
        }

        const float otherRadius =
            std::max(0.5f, other.radius > 0.0f ? other.radius : other.bladeRadius);
        if (other.pos.x + otherRadius < segMinX || other.pos.x - otherRadius > segMaxX ||
            other.pos.y + otherRadius < segMinY || other.pos.y - otherRadius > segMaxY) {
            continue;
        }
        consider(other.pos, otherRadius);
        }
    }
    return found;
}

bool TerrainCircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal,
                              float& outDepth) {
    const float minX = static_cast<float>(tx * TILE_SIZE);
    const float maxX = static_cast<float>((tx + 1) * TILE_SIZE);
    const float minY = static_cast<float>(ty * TILE_SIZE);
    const float maxY = static_cast<float>((ty + 1) * TILE_SIZE);
    const float qx = Clamp(center.x, minX, maxX);
    const float qy = Clamp(center.y, minY, maxY);
    const Vec2 delta{center.x - qx, center.y - qy};
    const float distSq = LengthSq(delta);
    if (distSq >= radius * radius) {
        return false;
    }
    if (distSq > 1e-10f) {
        const float dist = std::sqrt(distSq);
        outNormal = delta / dist;
        outDepth = radius - dist;
        return true;
    }
    // 圆心落在块内：取最近的一面作为法向。
    const float dl = center.x - minX;
    const float dr = maxX - center.x;
    const float db = center.y - minY;
    const float dt = maxY - center.y;
    const float m = std::min(std::min(dl, dr), std::min(db, dt));
    if (m == dt) {
        outNormal = {0.0f, 1.0f};
        outDepth = radius + dt;
    } else if (m == db) {
        outNormal = {0.0f, -1.0f};
        outDepth = radius + db;
    } else if (m == dl) {
        outNormal = {-1.0f, 0.0f};
        outDepth = radius + dl;
    } else {
        outNormal = {1.0f, 0.0f};
        outDepth = radius + dr;
    }
    return true;
}

bool TerrainPointContact(const World& world, Vec2 center, float radius, Vec2 motion, uint8_t mask,
                         Vec2& outNormal, float& outDepth) {
    bool found = false;
    float bestDepth = 0.0f;
    Vec2 bestNormal{};
    auto consider = [&](Vec2 normal, float depth) {
        if (depth <= 0.0f) {
            return;
        }
        if (!found || depth > bestDepth) {
            found = true;
            bestDepth = depth;
            bestNormal = normal;
        }
    };

    const float worldW = static_cast<float>(world.map.width * TILE_SIZE);
    const float worldH = static_cast<float>(world.map.height * TILE_SIZE);
    if ((mask & TCOL_BOUNDS_LEFT_RIGHT_BOTTOM) != 0) {
        if (center.x - radius < 0.0f) {
            consider({1.0f, 0.0f}, radius - center.x);
        }
        if (center.x + radius > worldW) {
            consider({-1.0f, 0.0f}, center.x + radius - worldW);
        }
        if (center.y - radius < 0.0f) {
            consider({0.0f, 1.0f}, radius - center.y);
        }
    }
    if ((mask & TCOL_BOUNDS_TOP) != 0 && center.y + radius > worldH) {
        consider({0.0f, -1.0f}, center.y + radius - worldH);
    }

    if ((mask & (TCOL_SOLID_TILE | TCOL_ONE_WAY_FULL)) != 0) {
        const int tx0 = std::max(0, TileFloor((center.x - radius)));
        const int tx1 = std::min(
            world.map.width - 1, TileFloor((center.x + radius)));
        const int ty0 = std::max(0, TileFloor((center.y - radius)));
        const int ty1 = std::min(
            world.map.height - 1, TileFloor((center.y + radius)));
        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                const bool solid = (mask & TCOL_SOLID_TILE) != 0 && world.map.solid[ty][tx] != 0;
                const bool oneWay =
                    (mask & TCOL_ONE_WAY_FULL) != 0 && world.map.oneWay[ty][tx] != 0;
                if (!solid && !oneWay) {
                    continue;
                }
                Vec2 normal{};
                float depth = 0.0f;
                if (TerrainCircleTileContact(center, radius, tx, ty, normal, depth)) {
                    consider(normal, depth);
                }
            }
        }
    }

    if ((mask & (TCOL_BOARD_ONE_WAY | TCOL_BOARD_FULL)) != 0) {
        Vec2 boardNormal{};
        float boardDepth = 0.0f;
        int boardIndex = -1;
        const bool oneWay = (mask & TCOL_BOARD_ONE_WAY) != 0;
        if (CircleRotatingBoardContact(world, center, radius, motion, oneWay, boardNormal,
                                       boardDepth, boardIndex)) {
            consider(boardNormal, boardDepth);
        }
    }

    if (!found) {
        return false;
    }
    outNormal = bestNormal;
    outDepth = bestDepth;
    return true;
}

bool ResolveCircleTerrainBounce(World& world, SkillEntity& entity, float radius, uint8_t mask) {
    Vec2 normal{};
    float depth = 0.0f;
    if (!TerrainPointContact(world, entity.pos, radius, entity.vel * DT, mask, normal, depth)) {
        return false;
    }
    entity.pos += normal * (depth + kSkillCollisionTerrainBounceSkin);
    const float vn = Dot(entity.vel, normal);
    if (vn < 0.0f) {
        const float rest = Clamp(entity.restitution, 0.0f, 0.98f);
        entity.vel -= normal * ((1.0f + rest) * vn);
        ++entity.bounceCount;
    }
    return true;
}

namespace {

// 线段与扩张 AABB 的连续相交参数区间（保守用于地形扫掠宽相，不影响命中精度）。
bool SegmentTouchesExpandedRect(Vec2 start, Vec2 end, double minX, double maxX, double minY,
                                double maxY, double& outT0, double& outT1) {
    const double x0 = static_cast<double>(start.x);
    const double y0 = static_cast<double>(start.y);
    const double dx = static_cast<double>(end.x) - x0;
    const double dy = static_cast<double>(end.y) - y0;
    double t0 = 0.0;
    double t1 = 1.0;
    auto slab = [&](double origin, double delta, double lo, double hi) {
        if (std::fabs(delta) < 1e-12) {
            return origin >= lo && origin <= hi;
        }
        double a = (lo - origin) / delta;
        double b = (hi - origin) / delta;
        if (a > b) {
            std::swap(a, b);
        }
        if (a > t0) {
            t0 = a;
        }
        if (b < t1) {
            t1 = b;
        }
        return t0 <= t1;
    };
    if (!slab(x0, dx, minX, maxX) || !slab(y0, dy, minY, maxY)) {
        return false;
    }
    if (t1 < 0.0 || t0 > 1.0) {
        return false;
    }
    outT0 = t0;
    outT1 = t1;
    return true;
}

float WorldWidthOf(const World& world) {
    return static_cast<float>(world.map.width * TILE_SIZE);
}

float WorldHeightOf(const World& world) {
    return static_cast<float>(world.map.height * TILE_SIZE);
}

} // namespace

bool FindSweptTerrainHit(const World& world, Vec2 start, Vec2 end, float radius, uint8_t mask,
                         float stepSize, bool includeStart, float& outFraction, Vec2& outPoint,
                         Vec2& outNormal, float& outDepth) {
    const Vec2 segment = end - start;
    const float distance = Length(segment);
    const int steps = std::max(1, CeilToInt(distance / stepSize));
    const Vec2 stepMotion = segment / static_cast<float>(steps);
    const int firstStep = includeStart ? 0 : 1;

    // 宽相：长扫掠先求线段可能接触地形/旋转板/边界的采样步区间，避免逐 1.5px 空扫。
    // 只跳过数学上不可能产生 TerrainPointContact 的采样点，命中的步与法向仍由原函数计算。
    int candidateMin = firstStep;
    int candidateMax = steps;
    if (steps >= 64) {
        const float minX = std::min(start.x, end.x);
        const float maxX = std::max(start.x, end.x);
        const float minY = std::min(start.y, end.y);
        const float maxY = std::max(start.y, end.y);
        const float worldW = WorldWidthOf(world);
        const float worldH = WorldHeightOf(world);
        bool boundsMayHit = false;
        if ((mask & TCOL_BOUNDS_LEFT_RIGHT_BOTTOM) != 0) {
            if (minX - radius < 0.0f || maxX + radius > worldW || minY - radius < 0.0f) {
                boundsMayHit = true;
            }
        }
        if ((mask & TCOL_BOUNDS_TOP) != 0 && maxY + radius > worldH) {
            boundsMayHit = true;
        }
        if (!boundsMayHit) {
            candidateMin = steps + 1;
            candidateMax = firstStep - 1;
            const bool checkTiles =
                (mask & (TCOL_SOLID_TILE | TCOL_ONE_WAY_FULL)) != 0 && world.map.width > 0 &&
                world.map.height > 0;
            if (checkTiles) {
                const bool needSolid = (mask & TCOL_SOLID_TILE) != 0;
                const bool needOneWay = (mask & TCOL_ONE_WAY_FULL) != 0;
                const double expand = static_cast<double>(radius) + 1.0;
                const double boxMinX = static_cast<double>(minX) - expand;
                const double boxMaxX = static_cast<double>(maxX) + expand;
                const double boxMinY = static_cast<double>(minY) - expand;
                const double boxMaxY = static_cast<double>(maxY) + expand;
                int tx0 = static_cast<int>(std::floor(boxMinX / static_cast<double>(TILE_SIZE)));
                int tx1 = static_cast<int>(std::floor(boxMaxX / static_cast<double>(TILE_SIZE)));
                int ty0 = static_cast<int>(std::floor(boxMinY / static_cast<double>(TILE_SIZE)));
                int ty1 = static_cast<int>(std::floor(boxMaxY / static_cast<double>(TILE_SIZE)));
                tx0 = std::max(tx0, 0);
                tx1 = std::min(tx1, world.map.width - 1);
                ty0 = std::max(ty0, 0);
                ty1 = std::min(ty1, world.map.height - 1);
                if (tx0 <= tx1 && ty0 <= ty1) {
                    const int rowCount = ty1 - ty0 + 1;
                    const uint32_t rowRange =
                        (rowCount >= 32) ? 0xFFFFFFFFu
                                         : (((1u << static_cast<unsigned>(rowCount)) - 1u)
                                            << static_cast<unsigned>(ty0));
                    for (int tx = tx0; tx <= tx1; ++tx) {
                        uint32_t colMask = 0u;
                        if (needSolid) {
                            colMask |= world.map.solidRowsByColumn[tx];
                        }
                        if (needOneWay) {
                            colMask |= world.map.oneWayRowsByColumn[tx];
                        }
                        colMask &= rowRange;
                        while (colMask != 0u) {
                            const int ty = static_cast<int>(std::countr_zero(colMask));
                            colMask &= colMask - 1u;
                            const double tileMinX = static_cast<double>(tx * TILE_SIZE) - expand;
                            const double tileMaxX =
                                static_cast<double>((tx + 1) * TILE_SIZE) + expand;
                            const double tileMinY = static_cast<double>(ty * TILE_SIZE) - expand;
                            const double tileMaxY =
                                static_cast<double>((ty + 1) * TILE_SIZE) + expand;
                            double t0 = 0.0;
                            double t1 = 0.0;
                            if (!SegmentTouchesExpandedRect(start, end, tileMinX, tileMaxX,
                                                            tileMinY, tileMaxY, t0, t1)) {
                                continue;
                            }
                            const int s0 =
                                static_cast<int>(std::floor(t0 * static_cast<double>(steps))) - 2;
                            const int s1 =
                                static_cast<int>(std::ceil(t1 * static_cast<double>(steps))) + 2;
                            candidateMin = std::min(candidateMin, s0);
                            candidateMax = std::max(candidateMax, s1);
                        }
                    }
                }
            }
            if ((mask & (TCOL_BOARD_ONE_WAY | TCOL_BOARD_FULL)) != 0 &&
                world.map.rotatingBoardMask != 0u) {
                const bool oneWay = (mask & TCOL_BOARD_ONE_WAY) != 0;
                const double broadRadius =
                    static_cast<double>(oneWay ? radius * 1.4142136f : radius) + 1.0;
                uint32_t boardMask = world.map.rotatingBoardMask;
                while (boardMask != 0u) {
                    const int i = std::countr_zero(boardMask);
                    boardMask &= boardMask - 1u;
                    const MapEntity& entity = world.map.entities[i];
                    if (entity.active == 0) {
                        continue;
                    }
                    double t0 = 0.0;
                    double t1 = 0.0;
                    if (!SegmentTouchesExpandedRect(
                            start, end, static_cast<double>(entity.min.x) - broadRadius,
                            static_cast<double>(entity.max.x) + broadRadius,
                            static_cast<double>(entity.min.y) - broadRadius,
                            static_cast<double>(entity.max.y) + broadRadius, t0, t1)) {
                        continue;
                    }
                    const int s0 =
                        static_cast<int>(std::floor(t0 * static_cast<double>(steps))) - 2;
                    const int s1 =
                        static_cast<int>(std::ceil(t1 * static_cast<double>(steps))) + 2;
                    candidateMin = std::min(candidateMin, s0);
                    candidateMax = std::max(candidateMax, s1);
                }
            }
            candidateMin = std::max(candidateMin, firstStep);
            candidateMax = std::min(candidateMax, steps);
            if (candidateMin > candidateMax) {
                return false;
            }
        }
    }
    for (int step = candidateMin; step <= candidateMax; ++step) {
        const float fraction = static_cast<float>(step) / static_cast<float>(steps);
        const Vec2 pos = start + (end - start) * fraction;
        Vec2 normal{};
        float depth = 0.0f;
        if (!TerrainPointContact(world, pos, radius, stepMotion, mask, normal, depth)) {
            continue;
        }
        outFraction = fraction;
        outPoint = pos;
        outNormal = normal;
        outDepth = depth;
        return true;
    }
    return false;
}

} // namespace sf
