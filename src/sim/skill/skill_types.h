#pragma once

#include <cstdint>
#include <type_traits>

#include "sim/math.h"

namespace sf {

// D9 武器技能实体（全部 POD，随 World 快照直接复制，不动态分配）。
constexpr int MAX_SKILL_ENTITIES = 96; // 同时存在的技能实体上限（光球/飞剑/波/手枪弹）
constexpr int MAX_SKILL_ENTITY_TARGET_TIMERS = 4; // 持续接触间隔伤害计时槽位数（与 MAX_ACTORS 保持一致）

// 技能实体类型；None 表示空槽。
enum SkillEntityKind : uint8_t {
    SKILL_ENTITY_NONE = 0,              // 空槽位
    SKILL_ENTITY_LIGHTSABER_ORB = 1,    // 光剑/金箍棒小技能：大光球
    SKILL_ENTITY_THROWN_WEAPON = 2,     // 小技能：掷出后飞回的武器本体（飞刀）
    SKILL_ENTITY_CRESCENT_WAVE = 3,     // 刀剑类大招：新月形冲击波
    SKILL_ENTITY_PISTOL_BULLET = 4,     // 手枪小技能：抛物线普通子弹
    SKILL_ENTITY_PISTOL_RAY = 5,        // 手枪小技能：直线射线子弹
    SKILL_ENTITY_PISTOL_GRENADE = 6,    // 手枪大招：碰撞爆炸榴弹
    SKILL_ENTITY_KNIFE_FAN = 7,         // 飞刀大招：扇形展开的单色飞刀
    SKILL_ENTITY_SHIELD_THROWN = 8,     // 盾牌小技能1：可弹射的飞行盾牌本体
    SKILL_ENTITY_SHIELD_RING = 9,       // 盾牌大招：从小到大的亮色隔离光圈
    SKILL_ENTITY_AK47_BURST = 10,       // AK47 小技能：三连发直线子弹
    SKILL_ENTITY_AK47_BULLET = 11,      // AK47 小技能：单发黄铜色直线子弹
    SKILL_ENTITY_AK47_ULT_BULLET = 12,  // AK47 大招：可反弹的圆形子弹
    SKILL_ENTITY_BOOMERANG_THROWN = 13, // 回旋镖小技能1：抛掷（无视地形，撞角色/武器反弹后飞回）
    SKILL_ENTITY_BOOMERANG_WAVE = 14,   // 回旋镖小技能2：双轮光波抛掷（含地形在内全部反弹）
    SKILL_ENTITY_BOOMERANG_FAN = 15,    // 回旋镖大招：五枚拟色飞镖扇形展开
    SKILL_ENTITY_LASER_LIGHTNING = 16,  // 激光枪小技能1：短距离闪电（无视地形、不可阻挡）
    SKILL_ENTITY_LASER_THIN = 17,       // 激光枪小技能2：可反射的持续细小激光（有限射程）
    SKILL_ENTITY_LASER_ULT = 18,        // 激光枪大招：三箭头预警后发射的粗激光
    SKILL_ENTITY_HAMMER_ULT = 19,       // 锤子大招：三箭头预警后从自身发出的大激光闪电流
    SKILL_ENTITY_METEOR_HAMMER_FAR = 20,     // 流星锤小技能1：远距离白线牵连抛掷并飞回
    SKILL_ENTITY_METEOR_HAMMER_ANCHOR = 21,  // 流星锤小技能2：近距离白线牵连抛出后定在原处 1 秒
    SKILL_ENTITY_METEOR_HAMMER_FAN = 22,     // 流星锤大招：三枚纯拟色流星锤扇形掷出
    SKILL_ENTITY_POISON_DROP = 23,           // 毒药罐小技能1：抛物线毒液滴
    SKILL_ENTITY_POISON_RAY = 24,            // 毒药罐小技能2：无限射程射线毒液（碰墙/地形化毒液滩）
    SKILL_ENTITY_POISON_PUDDLE = 25,         // 毒药罐小技能2后续：持续 2 秒的毒液滩
    SKILL_ENTITY_POISON_JAR = 26,            // 毒药罐大招：抛物线毒气罐（有限射程/撞障碍爆炸）
    SKILL_ENTITY_POISON_CLOUD = 27,          // 毒药罐大招后续：持续 4 秒的毒物气团
    SKILL_ENTITY_MAGIC_WAND_STARS = 28,      // 魔法棒小技能：一定范围内的星光点点（同一连续接触每目标一次碰撞伤害）
    SKILL_ENTITY_ICE_CONE_SHARD = 29,        // 冰锥小技能 1：细小冰刺带（无视地形、无限射程、直线穿透）
    SKILL_ENTITY_ICE_CONE_BIG = 30,          // 冰锥小技能 2：大冰锥（无视地形、有限射程、可与其他技能物理碰撞）
    SKILL_ENTITY_BOW_ARROW = 31,             // 弓箭小技能 1：抛物弓矢（无视地形、无限射程、会被武器格挡）
    SKILL_ENTITY_BOW_LASER_ARROW = 32,       // 弓箭小技能 2 / 大招：可随地形反射的激光箭（不可阻挡）
    SKILL_ENTITY_PLAYING_CARD_THROWN = 33,   // 扑克牌小技能1：有限射程，考虑地形与实体碰撞的普通纸牌
    SKILL_ENTITY_PLAYING_CARD_MAGIC = 34,    // 扑克牌小技能2/大招：无限射程，无视地形，持有者色魔法牌
    SKILL_ENTITY_BRUSH_INK_BALL = 35,        // 毛笔小技能1：持有者颜色墨水球（无视地形、与所有实体碰撞、有限射程、带拖尾）
    SKILL_ENTITY_BRUSH_GRAFFITI = 36,        // 毛笔小技能2：随机 3~6 边形空心涂鸦轮廓（有重量的物理实体，弹开内部角色，碰几次伤几次）
    SKILL_ENTITY_LIGHTSABER_BATON = 37,      // 光剑小技能2：独立抛掷并飞回的旋转激光棍（光剑仍留在手中）
    SKILL_ENTITY_MAGNET_ORB_BOUNCE = 38,     // U型磁铁小技能1：持有者颜色小光球（极小抛物线，地形/实体反弹，有限射程）
    SKILL_ENTITY_MAGNET_ORB_HOMING = 39,     // U型磁铁小技能1第二颗/大招：追踪最近敌人的小光球（无视地形与实体）
    SKILL_ENTITY_MAGNET_FIELD = 40,          // U型磁铁小技能2：无限射程直线磁感线流（无视地形，贯穿）
    SKILL_ENTITY_SHURIKEN_THROWN = 41,       // 手里剑小技能1：扔出去再飞回来（考虑地形与实体碰撞）
    SKILL_ENTITY_SHURIKEN_SPIN = 42,         // 手里剑小技能2：扔出一段距离后渐变变大、定住高速旋转
    SKILL_ENTITY_SHURIKEN_ULT = 43,          // 手里剑大招：三枚拟色手里剑平行同向飞行（上下三角波摆动）
    SKILL_ENTITY_BOMB = 44,                  // 炸弹小技能1/大招：可碰撞的抛物炸弹（碰到人或 3 秒后爆炸）
    SKILL_ENTITY_BOMB_SPARK = 45,            // 炸弹小技能2：无视地形飞行，直接撞人造成伤害并继续飞行，飞满距离后爆炸
    SKILL_ENTITY_BOMB_EXPLOSION = 46,        // 炸弹爆炸视觉实体（大招带持有者颜色）
    SKILL_ENTITY_TRIDENT_PHANTOM = 47,       // 三叉戟小技能1：持有者颜色半透明戟刃幻影（剑气，冲刺固定距离）
    SKILL_ENTITY_TRIDENT_WATER_TORNADO = 48, // 三叉戟小技能2：水龙卷（无视地形、有限射程、水纹持有者颜色）
};

// 激光枪专属技能实体：闪电 / 持续反射细小激光 / 三箭头预警后发射的粗激光。
constexpr int MAX_SKILL_ENTITY_PATH_POINTS = 12; // 持续激光折线路径最大点数（含起点与各反射点）

struct SkillEntity {
    uint8_t active = 0;      // 是否激活（1=参与模拟与渲染）
    uint8_t kind = 0;        // SkillEntityKind
    uint8_t ownerIndex = 0;  // 施放者角色槽位（渲染取使用者颜色）
    uint8_t weaponKind = 0;  // 来源武器类型（static_cast<uint8_t>(WeaponKind)）
    uint8_t isUltimate = 0;  // 1 = 大招生成的实体（致命击杀会使目标断头并物理击飞）
    uint8_t phase = 0;       // 投掷物阶段：0=飞出，1=飞回
    uint8_t hitMask = 0;     // 已造成伤害的角色位掩码（同一连续接触只结算一次；接触断开后清除对应位，再次接触可再次造成伤害）
    uint8_t hitIntervalTimers[MAX_SKILL_ENTITY_TARGET_TIMERS] = {}; // 持续接触类技能对每个角色的下次间隔伤害倒计时（tick）
    uint8_t spawnHitEffect = 0; // 命中时是否写入 HitEvent 播放既有武器打击特效
    uint8_t weaponHitMask = 0;  // 已与哪些角色武器发生过碰撞的位掩码
    uint8_t effectHitMask = 0;  // 已推开过的技能效果所属角色位掩码（光球/其他新月波，每波每目标一次）
    int spawnTick = 0;       // 生成时的 world.tick（同一大招批次的新月波组号）
    int spawnDelayTicks = 0; // 出膛前延迟 tick（延迟期间不移动、不命中、不渲染）
    int ageTicks = 0;        // 已存活 tick
    int bounceCount = 0;     // 已反弹次数
    int lifeTicks = 0;       // 最大存活 tick（<=0 表示不按时间过期）
    int damage = 0;          // 命中伤害
    float knockback = 0.0f;  // 命中角色时施加的击退冲量（0 = 不击退）
    float knockbackScale = 1.0f; // 冲击波/投掷武器碰撞传递到角色的击退冲量倍率
    Vec2 pos{};              // 当前世界位置（光球/飞剑中心/冲击波中心）
    Vec2 prevPos{};          // 上一 tick 位置（渲染插值用）
    Vec2 vel{};              // 当前速度（世界单位/秒）
    Vec2 origin{};           // 生成起点（光球/冲击波轨迹参考，飞剑超时回收位置）
    Vec2 dir{};              // 主飞行/朝向单位向量
    float angle = 0.0f;      // 投掷物当前旋转角（rad，用于滚动视觉）
    float prevAngle = 0.0f;  // 上一 tick 旋转角（渲染最短角插值）
    float angularVel = 0.0f; // 投掷物滚动角速度（rad/s）
    float radius = 0.0f;     // 光球/冲击波碰撞半径（世界单位）
    float length = 0.0f;     // 投掷武器长度（渲染与刃部采样用，世界单位）
    float bladeRadius = 0.0f; // 投掷武器刃部碰撞半径（世界单位）
    float traveled = 0.0f;   // 已飞行距离（世界单位）
    float maxDistance = 0.0f; // 最大飞行距离（世界单位）
    float returnSpeed = 0.0f; // 飞回速度（仅返程型技能，世界单位/秒）
    float catchRadius = 0.0f; // 回到持有者手心判定半径（世界单位）
    float angularDamping = 0.0f; // 飞行角速度阻尼（1/s；0=无阻尼，不强制匀速旋转）
    float angularSpeedLimit = 0.0f; // 飞行角速度上限（rad/s；0=不额外限制）
    float returnSteerAccel = 0.0f; // 返程追手转向加速度（世界单位/秒²）
    float restitution = 0.0f; // 与角色/武器碰撞的恢复系数（0..1）
    float collisionSpin = 0.0f; // 碰撞接触力对旋转的响应系数（rad/s per impulse）
    float knockMass = 0.0f;  // 动量定理击退用的等效质量（0=用通用默认值）
    uint64_t effectHitLo = 0; // 盾牌光圈已处理技能实体槽位 0..63 的位掩码
    uint64_t effectHitHi = 0; // 盾牌光圈已处理技能实体槽位 64..95 的位掩码
    uint8_t pathPointCount = 0; // 持续性激光的折线路径点数量（含起点与反射点）
    Vec2 pathPoints[MAX_SKILL_ENTITY_PATH_POINTS] = {}; // 持续性激光折线路径（世界坐标）
    // 碰撞描述（POD，随实体快照复制）：生成/切换 kind 时由 ConfigureSkillCollision 写入，
    // 运行时逻辑可修改以表达动态阶段（如激光大招预警/发射）。
    uint16_t collisionLayer = 0; // 我属于哪些碰撞层/特征（SkillCollisionLayer）
    uint16_t collisionMask = 0;  // 我主动碰撞哪些层（SkillCollisionLayer 组合）
    uint8_t collisionShape = 0;  // 形状（SkillCollisionShape）
    uint8_t collisionFlags = 0;  // 物理/响应特征（SkillCollisionFlags）
};
static_assert(std::is_trivially_copyable_v<SkillEntity>, "SkillEntity must stay trivially copyable");

} // namespace sf
