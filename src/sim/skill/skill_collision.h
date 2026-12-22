#pragma once

#include <cstdint>

#include "sim/math.h"

namespace sf {

struct World;
struct SkillEntity;

// 技能实体碰撞层/特征位：每个实体在生成时由自己的 kind 描述表写入
// SkillEntity::collisionLayer / collisionMask / collisionShape / collisionFlags，
// 运行时逻辑也可以直接修改这些字段表达动态阶段（如激光大招预警/发射）。
// 这些位只描述“我是什么、我愿意和什么碰”，具体碰撞后的响应仍由各技能自己的
// 更新逻辑处理。
enum SkillCollisionLayer : uint16_t {
    SCOL_NONE = 0,
    SCOL_AREA = 1u << 0,           // 区域效果：毒液滩/毒气团/星光场
    SCOL_SHOT_BLOCKER = 1u << 1,   // 阻挡手枪射线/AK 子弹等普通弹道
    SCOL_WEAPON_BODY = 1u << 2,    // 武器本体：阻挡 weaponsOnly 弹道（投掷武器/飞盾/流星锤）
    SCOL_PHYSICAL = 1u << 3,       // 参与物理碰撞（如大冰锥、涂鸦轮廓等有重量的实体）
    SCOL_LASER_REFLECT = 1u << 4,  // 可作为细小激光的反射面
    SCOL_CRESCENT_PUSH = 1u << 5,  // 可被新月冲击波推挤（光球/新月波）
    SCOL_THROW_WEAPON = 1u << 6,   // 投掷武器本体（光剑/飞刀）
    SCOL_THROW_SHIELD = 1u << 7,   // 飞盾/飞锤本体
    SCOL_THROW_GRENADE = 1u << 8,  // 手枪榴弹
    SCOL_THROW_POISON = 1u << 9,   // 毒气罐
    SCOL_THROW_BOOMERANG = 1u << 10, // 回旋镖本体（飞盾不与之碰撞）
    SCOL_THROW_METEOR = 1u << 11,  // 流星锤系列（远掷/定身/大招扇形）
};

// 抛掷物碰撞掩码：回旋镖/飞盾/流星锤各自按原有白名单组合，避免互相“认识”所有 kind。
constexpr uint16_t SCOL_MASK_SHIELD_THROW =
    SCOL_THROW_WEAPON | SCOL_THROW_SHIELD | SCOL_THROW_GRENADE | SCOL_THROW_POISON |
    SCOL_THROW_METEOR;
constexpr uint16_t SCOL_MASK_BOOMERANG_THROW =
    SCOL_MASK_SHIELD_THROW | SCOL_THROW_BOOMERANG;
constexpr uint16_t SCOL_MASK_METEOR_THROW =
    SCOL_THROW_WEAPON | SCOL_THROW_SHIELD | SCOL_THROW_GRENADE | SCOL_THROW_BOOMERANG |
    SCOL_THROW_METEOR;

// 技能实体的碰撞形状。部分实体在不同查询里使用不同近似：
// - 投掷武器（SCS_SPIN_CAPSULE）在通用子弹/物理/激光查询里按旋转刃部胶囊，
//   在抛掷物/光圈按圆形近似；
// - 冰刺带（SCS_SHARD_CAPSULE）只在大冰锥物理查询里按胶囊；
// - 激光（SCS_POLYLINE/SCS_LINE_BEAM/SCS_LINE_BOLT）只在激光反射查询里按线性形状，
//   其他查询仍按圆形半径。
enum SkillCollisionShape : uint8_t {
    SCS_CIRCLE = 0,
    SCS_SPIN_CAPSULE = 1, // pos + angle + length + bladeRadius
    SCS_SHARD_CAPSULE = 2, // pos + dir + length + radius（冰刺带）
    SCS_POLYLINE = 3,      // pathPoints + radius（持续细小激光）
    SCS_LINE_BEAM = 4,     // origin + dir * length + radius（粗激光）
    SCS_LINE_BOLT = 5,     // origin + dir * maxDistance + radius（闪电）
    SCS_POLYGON_OUTLINE = 6, // pos + pathPoints(单位顶点) * radius 的空心多边形轮廓，
                             // 线宽/碰撞半厚度取 bladeRadius（毛笔涂鸦轮廓）
};

enum SkillCollisionFlags : uint8_t {
    SCF_NONE = 0,
    SCF_IMMOVABLE = 1u << 0,          // 无限质量：不会被其他技能实体推动（新月冲击波）
    SCF_THROWN_WEAPON = 1u << 1,      // 投掷武器本体（新月波推开投掷武器用）
    SCF_RING_BOUNCE = 1u << 2,        // 盾牌大招光圈命中时弹开而非消除
    SCF_SYNC_ANGLE_ON_PUSH = 1u << 3, // 被推动后需要把 dir 同步为 angle（冰锥）
};

// 技能实体碰撞默认描述（按 kind 解析）。
struct SkillCollisionDesc {
    uint16_t layer = SCOL_NONE;
    uint16_t mask = SCOL_NONE;
    uint8_t shape = SCS_CIRCLE;
    uint8_t flags = SCF_NONE;
    float mass = 1.0f; // 冰锥物理碰撞的等效质量兜底值（knockMass > 0.01 时优先用 knockMass）
};

// 查询时如何解释目标实体的 collisionShape。
enum SkillShapeQueryMode : uint8_t {
    SSQ_CIRCLE_OR_SPIN = 0, // 通用子弹：投掷武器按刃部胶囊，其余圆形
    SSQ_PHYSICAL = 1,       // 冰锥物理：投掷武器/冰刺按胶囊，其余圆形
    SSQ_EXTENDED = 2,       // 激光反射：投掷武器/激光/光束/闪电按各自线性形状，其余圆形
};

struct SkillEntityHit {
    int entityIndex = -1;
    float fraction = 1.0f;
    Vec2 point{};
    Vec2 normal{}; // 从被撞实体指向移动实体（反射/弹开用）
    float depth = 0.0f;
};

// 地形碰撞掩码：各技能按原规则组合，公共查询统一处理。
enum TerrainCollisionMask : uint8_t {
    TCOL_NONE = 0,
    TCOL_SOLID_TILE = 1u << 0,            // 实心格
    TCOL_ONE_WAY_FULL = 1u << 1,          // 单向平台按完整方块（四面）
    TCOL_BOARD_ONE_WAY = 1u << 2,         // 旋转板按单向平台（仅正面）
    TCOL_BOARD_FULL = 1u << 3,            // 旋转板按完整实体
    TCOL_BOUNDS_LEFT_RIGHT_BOTTOM = 1u << 4,
    TCOL_BOUNDS_TOP = 1u << 5,
};

constexpr uint8_t TCOL_MASK_WEAPON_BOUNCE =
    TCOL_SOLID_TILE | TCOL_ONE_WAY_FULL | TCOL_BOARD_ONE_WAY | TCOL_BOUNDS_LEFT_RIGHT_BOTTOM;
constexpr uint8_t TCOL_MASK_WEAPON_BOUNCE_ALL =
    TCOL_MASK_WEAPON_BOUNCE | TCOL_BOUNDS_TOP;

// 按 kind 取默认碰撞描述；生成实体或切换 kind 后调用 ConfigureSkillCollision。
SkillCollisionDesc ResolveSkillCollisionDesc(uint8_t kind);
void ConfigureSkillCollision(SkillEntity& entity);

// 冰锥物理碰撞等效质量：优先使用实体自身的 knockMass，否则取描述表兜底质量。
float SkillEntityMass(const SkillEntity& entity);

// 抛掷物/盾牌光圈按圆形近似目标时的半径（投掷武器按刃部胶囊估算）。
float SkillApproxRadius(const SkillEntity& entity, float minRadius, float spinScale);

// 扫掠圆（start -> end，半径 radius）与技能实体查询最早命中。
// 过滤条件：other.active != 0、otherIndex != selfIndex、other.ownerIndex != selfOwner、
// (queryMask & other.collisionLayer) != 0。
// preferDeeperOnTie=true 用于冰锥/激光（同 fraction 取更深穿透），false 用于通用子弹（同 fraction 取更早槽位）。
bool QuerySkillEntityHit(const World& world, int selfIndex, uint8_t selfOwner, Vec2 start,
                         Vec2 end, float radius, uint16_t queryMask, uint8_t shapeMode,
                         bool preferDeeperOnTie, SkillEntityHit& outHit);

// 地形公共窄相：
// 圆 vs 单个格子的实心/完整单向平台接触（法向从格子指向圆心）。
bool TerrainCircleTileContact(Vec2 center, float radius, int tx, int ty, Vec2& outNormal,
                              float& outDepth);
// 圆与地形/边界/旋转板的最深接触。
bool TerrainPointContact(const World& world, Vec2 center, float radius, Vec2 motion, uint8_t mask,
                         Vec2& outNormal, float& outDepth);
// 圆形技能实体撞地形反弹（推出 + 按法向反射 + bounceCount++），返回是否发生接触。
bool ResolveCircleTerrainBounce(World& world, SkillEntity& entity, float radius, uint8_t mask);
// 沿线段分步采样地形首次接触（激光/毒药射线共用）。
bool FindSweptTerrainHit(const World& world, Vec2 start, Vec2 end, float radius, uint8_t mask,
                         float stepSize, bool includeStart, float& outFraction, Vec2& outPoint,
                         Vec2& outNormal, float& outDepth);

} // namespace sf
