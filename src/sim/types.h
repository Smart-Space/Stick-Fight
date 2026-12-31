#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <type_traits>

#include "sim/math.h"
#include "sim/ragdoll.h"
#include "sim/skill/skill_types.h"
#include "sim/stickman/stickman.h"
#include "sim/weapon/weapons.h"
#include "sim/weapon/weapon_swing.h"

namespace sf {

// Fixed simulation rate. The whole game advances on integer ticks at 60 Hz.
constexpr int TICK_RATE = 60;
constexpr float DT = 1.0f / static_cast<float>(TICK_RATE);

// 按住 W 蓄力 40 个模拟帧后起跳。
constexpr int JUMP_CHARGE_TICKS = 40;

// D7 血条：最后一次受伤后保持显示 1 秒（60 tick）。
constexpr int HP_BAR_VISIBLE_TICKS = TICK_RATE;
// D7 死亡：人物在这段时间内快速渐变为白。
constexpr int DEATH_FADE_TICKS = 12;

// 1v3: four fixed actor slots, no ECS needed.
constexpr int MAX_ACTORS = 4;
static_assert(MAX_ACTORS == MAX_SKILL_ENTITY_TARGET_TIMERS,
              "SkillEntity target timer slots must cover all actor slots");

// D11 对局模式与出生点预留。
enum MatchMode : uint8_t {
    MATCH_BOT_1V3 = 0,     // 人机 1v3：玩家（蓝）+ 三个 Bot 敌人（红，随机武器）
    MATCH_MULTIPLAYER = 1, // 正常多人：2~4 人，随机出生点与随机顺序
};

// Release 对局规则
enum GameRule : uint8_t {
    GAME_RULE_NORMAL = 0,      // 普通模式
    GAME_RULE_DARK_FOREST = 1, // 黑暗森林：仅本地玩家周围可见
    GAME_RULE_INVISIBLE = 2,   // 瞒天过海：轮流隐身，技能保持可见
    GAME_RULE_LIFESTEAL = 3,   // 移花接木：造成伤害的 80% 回复自身
};
constexpr int kGameRuleCount = 4;

// 每个角色槽位的控制来源（由前端/调试面板决定，模拟层只消费 InputCmd）。
enum ActorControl : uint8_t {
    ACTOR_CONTROL_HUMAN = 0,
    ACTOR_CONTROL_BOT = 1,
    ACTOR_CONTROL_IDLE = 2,
};

// 请求的对局设置：WorldInit 会根据它解析实际出生点与阵营并写入 World::match。
struct MatchSetup {
    uint8_t mode = MATCH_BOT_1V3;
    uint8_t playerCount = 4; // 仅正常多人使用，范围 2..4
    uint8_t botCount = 3;    // 仅人机模式使用：1..3 个 Bot（Release 菜单可选）
    uint8_t freeForAll = 0;  // 人机模式是否各自独立阵营（Release 大乱斗）
    uint8_t shuffleBotSpawns = 0; // Release 人机模式随机分配已用出生点顺序
    uint8_t gameRule = GAME_RULE_NORMAL; // Release 对局规则
    uint32_t shuffleSeed = 0; // 0 表示使用 WorldInit 的 seed
};
static_assert(std::is_trivially_copyable_v<MatchSetup>, "MatchSetup must stay trivially copyable");

// 已解析的对局信息（POD，随 World 快照复制）：
// - actorSpawn 为角色分配到的出生点槽位（0..3，对应地图 spawn1..spawn4）；
// - actorTeam 在人机模式为 0=用户 / 1=敌人（freeForAll 时等于角色下标），
//   在正常多人为各自独立阵营（等于角色下标）。
struct MatchInfo {
    uint8_t mode = MATCH_BOT_1V3;
    uint8_t gameRule = GAME_RULE_NORMAL;
    uint8_t playerCount = 4;
    uint8_t botCount = 3;
    uint8_t actorCount = MAX_ACTORS;
    uint8_t actorActive[MAX_ACTORS] = {1, 1, 1, 1};
    uint8_t actorTeam[MAX_ACTORS] = {0, 1, 1, 1};
    uint8_t actorSpawn[MAX_ACTORS] = {0, 1, 2, 3};
    uint8_t spawnSlotsUsed[MAX_ACTORS] = {1, 1, 1, 1};
    uint32_t rollSeed = 0;
};
static_assert(std::is_trivially_copyable_v<MatchInfo>, "MatchInfo must stay trivially copyable");

// Fixed projectile capacity (used from D8 onward).
constexpr int MAX_PROJECTILES = 256;

// 地图允许的最大尺寸（40 x 22 格，每格 32px = 1280 x 704 世界单位）；
// 实际地图宽高由 TileMap::width/height 和 Tiled .tmj 根字段决定，范围 1..最大。
constexpr int MAP_MAX_W = 40;
constexpr int MAP_MAX_H = 22;
constexpr int MAP_MIN_W = 1;
constexpr int MAP_MIN_H = 1;
// 兼容旧名称：它们表示最大尺寸，不是运行时地图尺寸。
constexpr int MAP_W = MAP_MAX_W;
constexpr int MAP_H = MAP_MAX_H;
constexpr int TILE_SIZE = 32;
constexpr float kInvTileSize = 1.0f / static_cast<float>(TILE_SIZE);
// 世界坐标 -> 所在格子下标（向下取整）。32 为 2 的幂，乘倒数与除 32 位结果相同。
inline int TileFloor(float v) {
    return FloorToInt(v * kInvTileSize);
}

// Actor root reference extent (world units, sim Y axis points up).
// ACTOR_HALF_H is the distance from actor.pos down to the feet; body collisions
// themselves use head/torso/limb body nodes instead of this box.
constexpr float ACTOR_HALF_W = 15.0f;
constexpr float ACTOR_HALF_H = 29.0f;

enum TileType : uint8_t {
    TILE_EMPTY = 0,
    TILE_SOLID = 1,
    TILE_ONE_WAY = 2,
};

// One byte per tick: WASD is both movement and 8-way aim.
enum Button : uint8_t {
    BTN_LEFT = 1u << 0,   // A
    BTN_RIGHT = 1u << 1,  // D
    BTN_UP = 1u << 2,     // W (jump / aim up)
    BTN_DOWN = 1u << 3,   // S (aim down / drop)
    BTN_DASH = 1u << 4,   // M
    BTN_ULT = 1u << 5,    // Space
};

inline bool Held(uint8_t buttons, Button b) {
    return (buttons & static_cast<uint8_t>(b)) != 0;
}

struct InputCmd {
    uint8_t buttons = 0;
};
static_assert(sizeof(InputCmd) == 1, "InputCmd must stay a single byte");

// 可选的模拟指向输入（鼠标指向 / 与跳跃键分离的键盘八向指向）。
// 与 1 字节 InputCmd 分开传递，避免改变 InputCmd 布局；active=0 时模拟沿用
// 按钮位中的八向指向（Bot / 旧路径）。
struct AimInput {
    float angle = 0.0f; // world-space angle, radians, sim Y up
    uint8_t active = 0;
    uint8_t ignoreButtons = 0; // active=0 时也忽略按钮位中的八向指向
    uint8_t reserved[2] = {};
};
static_assert(std::is_trivially_copyable_v<AimInput>, "AimInput must stay trivially copyable");

// Tunable movement parameters. Kept in the World so snapshots include them;
// edited live by the debug ImGui panel.
struct Tuning {
    // 人物动作时间倍率：只缩放角色速度/跳跃/落地等运动积分（见 controller.cpp），
    // 技能冷却、武器摆动等其它系统仍按固定 60Hz 推进。1 = 正常，越低人物动作越慢。
    float worldSpeed = 0.7f;
    float moveSpeed = 150.0f;
    float groundAccel = 2600.0f;
    float airAccel = 1600.0f;
    float groundFriction = 2800.0f;
    float gravity = 1200.0f;
    float jumpVel = 505.0f;
    float jumpHoldGravityMul = 0.45f;
    float maxFallSpeed = 700.0f;
    int coyoteTicks = 6;
    int jumpBufferTicks = 8;

    // 火柴人姿态（D3-D5）：腿部 IK + 髋部弹簧。
    float legLen = 31.0f;             // 整条腿长度（大腿 + 小腿）
    float hipHeightRatio = 0.85f;     // 静止时髋部高度 = legLen * 该比例（越小蹲得越深）
    float hipSpringK = 700.0f;        // 髋部弹簧刚度（落地压缩/回弹）
    float hipSpringDamping = 14.0f;   // 髋部弹簧阻尼（越大回弹越少）
    float landSquashImpulse = 1.05f;  // 落地冲击速度转成向下冲量的比例
    float torsoLen = 22.0f;           // 躯干长度（髋部到颈部）
    float torsoLeanGain = 0.00045f;   // 水平速度 -> 躯干前倾角增益
    float maxTorsoLean = 0.28f;       // 躯干最大前倾角（弧度）
    float footSpread = 12.84f;        // 静止时双脚相对身体中心的半间距
    float armLen = 24.0f;             // 手臂总长度（上臂 + 小臂）
    float headRadius = 8.0f;          // 头部圆半径（渲染与头部碰撞共用）

    // 程序化行走（D4）：落地脚锁世界坐标 + 抛物线迈步。
    float walkStepThreshold = 9.0f;   // 移动时脚落后多少距离触发迈步
    float idleStepThreshold = 1.5f;   // 停下后脚偏离站姿多少距离触发归位迈步
    int stepDurationTicks = 12;       // 单次迈步时长（帧）；高速时会自动缩短以防腿拉脱
    float stepLift = 9.0f;            // 迈步时的最大抬脚高度
    float walkHipHeightRatio = 0.80f; // 行走时髋部高度比例（略下蹲以增大步幅、放慢步频）

    // 空中腿部（D4）：弹簧阻尼模拟；按 S 才收腿。
    float airFootSpringK = 90.0f;       // 空中自然腿型的脚部弹簧刚度
    float airFootSpringDamping = 14.0f; // 空中自然腿型的脚部阻尼

    // 手臂物理（D5）：上臂 + 小臂双摆；放松时收敛到上臂张开、小臂竖直。
    float armAimStiffness = 150000.0f; // WASD 指向弹簧刚度（力矩/弧度，高刚度保持接近伸直）
    float armDamping = 10000.0f;       // WASD 指向时的阻尼（随 hold 生效，受击后能回弹收敛）
    float armIdleDamping = 900.0f;     // 平时自然摆动阻尼（外部冲量后可见摆动并逐渐收敛）
    float armMass = 1.0f;              // 整条手臂质量（上臂/小臂各一半，无武器前端附加质量）
    float armRestStiffness = 18000.0f; // 基础姿态弹簧刚度（含等效重力补偿，叠加双摆物理与外力）
    float armAimReach = 0.997f;        // 单手武器指向时手距肩部的比例（*armLen，接近伸直）
    float armOffhandBend = 1.15f;      // 单手武器指向时另一只小臂向上抬起的弯曲角（弧度）
    float twoHandReach = 0.72f;        // 双手武器：握点中心沿指向距肩部的比例（*armLen）
    float twoHandSpan = 0.32f;         // 双手武器：两手沿指向的间距比例（*armLen），手连线平行指向
    float limbRestitution = 0.35f;     // 四肢撞击平台/实体时的动量冲量恢复系数（0..1）

    // 指向时持武器手的持续颤抖：一个轻阻尼振荡器叠加到瞄准目标角。
    // 自激项让静止站立时也持续抖动；肩部加速度、髋部/躯干速度作为身体物理激励，
    // 跑动、落地和受击时抖动会更明显。0 = 关闭。
    float armAimTremor = 0.15f;   // 振荡幅度（弧度，目标角偏移）
    float armAimTremorHz = 3.0f;  // 振荡频率（Hz）

    // 躯干物理（D5）：躯干弹簧 + 碰撞冲量（动量守恒分配）。
    float torsoMassRatio = 0.35f;       // 躯干占角色总质量比例（其余为腿部/根节点）
    float torsoLeanStiffness = 140.0f;  // 躯干回正弹簧刚度
    float torsoLeanDamping = 18.0f;     // 躯干摆动阻尼
    float torsoCollisionGain = 0.55f;   // 躯干碰撞时转入躯干弹簧的冲量比例

    // 重心平衡与全身翻滚：一只脚悬空/重心离开支撑区间时会倾覆滑落，空中翻滚，落地回正。
    float bodyBalanceMargin = 1.5f;    // 重心允许超出支撑区间的余量（像素）
    float bodyTippingStrength = 0.35f;  // 平台边缘倾覆角加速度与下滑加速度倍率
    float bodyRecoverStiffness = 120.0f; // 落地回正弹簧刚度（1/s^2）
    float bodyRecoverDamping = 18.0f;    // 落地回正阻尼（1/s）
    float bodyAirDamping = 0.25f;      // 空中翻滚角速度阻尼（1/s）
    float bodyCollisionSpin = 0.5f;    // 空中身体撞击转化为翻滚角速度的比例
    float jumpRollDuration = 0.5f;     // 主动蓄力起跳中按 A/D 翻滚一圈的时长（秒，随 worldSpeed 缩放）
    // 坡面：
    float slopeWalkMaxAngle = 0.70f;   // 可步行斜坡最大倾角（弧度，约 40°；超过后按物理滑落）
};
static_assert(std::is_trivially_copyable_v<Tuning>, "Tuning must be POD-like");

// 人物动作时间倍率：worldSpeed 只缩放角色动作/姿态的时间积分（controller.cpp 的位移、
// stickman.cpp 的姿态与手臂物理），技能冷却、武器摆动等其它系统仍按固定 60Hz 推进。
inline float MotionScale(const Tuning& t) {
    return Clamp(t.worldSpeed, 0.1f, 3.0f);
}

// D10 地图交互实体：Tiled 对象层加载，所有状态保持 POD，随 World 快照复制。
constexpr int MAX_MAP_ENTITIES = 32;

enum MapEntityType : uint8_t {
    MAP_ENTITY_NONE = 0,
    MAP_ENTITY_SPRING = 1,
    MAP_ENTITY_SPIKE = 2,
    MAP_ENTITY_MOVING_PLATFORM = 3,
    MAP_ENTITY_ACCEL_LANE = 4,
    MAP_ENTITY_WORMHOLE = 5,
    MAP_ENTITY_ROTATING_BOARD = 6,
    MAP_ENTITY_ICE = 7,
    MAP_ENTITY_HONEY = 8,
};

// 角色/布娃娃节点接触到的地面效果地形位掩码（map.cpp QueryTerrainContact）。
enum ActorTerrainFlag : uint8_t {
    ACTOR_TERRAIN_ICE = 1u << 0,
    ACTOR_TERRAIN_HONEY = 1u << 1,
};

struct MapEntity {
    uint8_t type = MAP_ENTITY_NONE;
    uint8_t active = 0;
    // spring：已触发接触的角色位掩码（离开后清除，用于 onEnter 边沿触发）。
    uint8_t overlapMask = 0;
    uint8_t reserved = 0;
    // 特殊地形附着在移动平台/旋转板上时的父平台下标（-1 = 不附着）；
    // 移动平台随平台平移，旋转板随板绕轴心旋转。
    int16_t parentPlatform = -1;
    uint16_t attachPad = 0;

    // 当前世界 AABB（模拟坐标，Y 向上）；prev 用于渲染插值。
    Vec2 min{};
    Vec2 max{};
    Vec2 prevMin{};
    Vec2 prevMax{};
    // 初始位置（静止实体即当前 min/max，移动平台为行程起点）。
    Vec2 baseMin{};
    Vec2 baseMax{};

    // 移动平台：base -> base + move 的往返位移；moveDist 为当前行程距离。
    // platformDir 为平台正面朝向（up/down/left/right，旧地图横向默认向上、竖向默认向左）。
    Vec2 platformDir{0.0f, 1.0f};
    Vec2 move{};
    float moveDist = 0.0f;
    float moveSpeed = 0.0f;
    int8_t moveDir = 1;
    uint8_t movePad = 0;

    // 弹簧起跳方向与速度；尖刺朝向（尖端方向）、伤害与每角色受击冷却。
    Vec2 springDir{0.0f, 1.0f};
    float springPower = 0.0f;
    Vec2 spikeDir{0.0f, 1.0f};
    int spikeDamage = 0;
    uint16_t spikeCooldown[MAX_ACTORS] = {};

    // 加速通道：沿 dir 增加速度，最高不超过 maxSpeed（<=0 表示不限制）。
    Vec2 accelDir{1.0f, 0.0f};
    float accelPower = 0.0f;
    float accelMaxSpeed = 0.0f;

    // 虫洞：总是按对绑定；wormholeLink 为配对虫洞实体下标（-1 = 未配对），
    // wormholePair 用于渲染配对颜色 / 编辑显示。overlapMask 用于防止传送到出口后
    // 在仍与出口重叠时立刻反向传送，离开出口后清除。
    int16_t wormholeLink = -1;
    int16_t wormholePair = 0;

    // 旋转板：绕固定轴心持续旋转。pivot 为世界坐标轴心，halfExtents 为板半尺寸；
    // angle 为当前角度（弧度，逆时针为正，不折返以支持连续多圈），angularSpeed 为
    // 带符号角速度（rad/s，正 = 逆时针 / 顺时针为负）。
    Vec2 pivot{};
    Vec2 halfExtents{};
    float angle = 0.0f;
    float prevAngle = 0.0f;
    float angularSpeed = 0.0f;
    float initialAngle = 0.0f;

    // 附着在旋转板上的特殊地形：initialAngle 为旋转板加载时的初始角度，
    // attachBaseDir 保存特殊地形初始触发方向，attachAngle 为当前相对初始姿态的旋转角
    // （弧度，逆时针为正）；prevAttachAngle 供渲染插值。
    Vec2 attachBaseDir{};
    float attachAngle = 0.0f;
    float prevAttachAngle = 0.0f;
};
static_assert(std::is_trivially_copyable_v<MapEntity>, "MapEntity must stay trivially copyable");

// 地图实体的真实朝向几何：旋转板用 halfExtents/angle，其余实体初始为轴对齐矩形
// （baseMin/baseMax），绑定旋转板后以 attachAngle 绕自身中心旋转。
inline Vec2 MapEntityVisualCenter(const MapEntity& entity) {
    return {(entity.min.x + entity.max.x) * 0.5f, (entity.min.y + entity.max.y) * 0.5f};
}

inline Vec2 MapEntityPrevVisualCenter(const MapEntity& entity) {
    return {(entity.prevMin.x + entity.prevMax.x) * 0.5f,
            (entity.prevMin.y + entity.prevMax.y) * 0.5f};
}

inline Vec2 MapEntityVisualHalfExtents(const MapEntity& entity) {
    if (entity.type == MAP_ENTITY_ROTATING_BOARD) {
        return entity.halfExtents;
    }
    return {(entity.baseMax.x - entity.baseMin.x) * 0.5f,
            (entity.baseMax.y - entity.baseMin.y) * 0.5f};
}

inline float MapEntityVisualAngle(const MapEntity& entity) {
    return entity.type == MAP_ENTITY_ROTATING_BOARD ? entity.angle : entity.attachAngle;
}

inline float MapEntityPrevVisualAngle(const MapEntity& entity) {
    return entity.type == MAP_ENTITY_ROTATING_BOARD ? entity.prevAngle : entity.prevAttachAngle;
}

// 轴对齐盒与旋转矩形（实体中心、旋转角、半尺寸）的分离轴重叠测试。
inline bool OrientedRectOverlapsBox(Vec2 rectCenter, float rectAngle, Vec2 rectHalf,
                                    Vec2 boxCenter, Vec2 boxHalf) {
    float s = 0.0f;
    float c = 1.0f;
    CachedSinCos(rectAngle, s, c);
    const Vec2 rectAxisX{c, s};
    const Vec2 rectAxisY{-s, c};
    const Vec2 delta = boxCenter - rectCenter;
    const Vec2 axes[4] = {rectAxisX, rectAxisY, Vec2{1.0f, 0.0f}, Vec2{0.0f, 1.0f}};
    for (const Vec2& axis : axes) {
        const float dist = std::fabs(Dot(delta, axis));
        const float r1 = rectHalf.x * std::fabs(Dot(rectAxisX, axis)) +
                         rectHalf.y * std::fabs(Dot(rectAxisY, axis));
        const float r2 = boxHalf.x * std::fabs(axis.x) + boxHalf.y * std::fabs(axis.y);
        if (dist >= r1 + r2) {
            return false;
        }
    }
    return true;
}

inline bool MapEntityContainsPoint(const MapEntity& entity, Vec2 point, float pad) {
    // 先用维护好的紧致 AABB 做宽相剔除，旋转/附着实体远离查询点时不再做旋转三角函数。
    if (point.x < entity.min.x - pad || point.x > entity.max.x + pad ||
        point.y < entity.min.y - pad || point.y > entity.max.y + pad) {
        return false;
    }
    const Vec2 center = MapEntityVisualCenter(entity);
    const Vec2 half = MapEntityVisualHalfExtents(entity);
    const float angle = MapEntityVisualAngle(entity);
    if (angle == 0.0f) {
        return std::fabs(point.x - center.x) < half.x + pad &&
               std::fabs(point.y - center.y) < half.y + pad;
    }
    float s = 0.0f;
    float c = 1.0f;
    CachedSinCos(-angle, s, c);
    const Vec2 rel = point - center;
    const Vec2 local{rel.x * c - rel.y * s, rel.x * s + rel.y * c};
    return std::fabs(local.x) < half.x + pad && std::fabs(local.y) < half.y + pad;
}

inline bool MapEntityOverlapsBox(const MapEntity& entity, Vec2 boxCenter, Vec2 boxHalf) {
    // 紧致 AABB 宽相：多数实体/查询点相距较远时直接返回。
    if (boxCenter.x + boxHalf.x < entity.min.x || boxCenter.x - boxHalf.x > entity.max.x ||
        boxCenter.y + boxHalf.y < entity.min.y || boxCenter.y - boxHalf.y > entity.max.y) {
        return false;
    }
    const Vec2 center = MapEntityVisualCenter(entity);
    const Vec2 half = MapEntityVisualHalfExtents(entity);
    const float angle = MapEntityVisualAngle(entity);
    if (angle == 0.0f) {
        return std::fabs(boxCenter.x - center.x) < half.x + boxHalf.x &&
               std::fabs(boxCenter.y - center.y) < half.y + boxHalf.y;
    }
    return OrientedRectOverlapsBox(center, angle, half, boxCenter, boxHalf);
}

// 旋转板碰撞的预计算帧：同一 tick 内多个身体节点/扫掠点复用，避免在每个节点上
// 重复 sin/cos，并可用紧致 AABB 做广相剔除。
struct RotatingBoardCollisionFrame {
    int index;
    Vec2 aabbMin;
    Vec2 aabbMax;
    Vec2 center;
    Vec2 axisX;
    Vec2 axisY;
    float hx;
    float hy;
};

inline RotatingBoardCollisionFrame MakeRotatingBoardCollisionFrame(const MapEntity& entity,
                                                                   int index) {
    RotatingBoardCollisionFrame frame{};
    frame.index = index;
    frame.aabbMin = entity.min;
    frame.aabbMax = entity.max;
    frame.center = {(entity.min.x + entity.max.x) * 0.5f,
                    (entity.min.y + entity.max.y) * 0.5f};
    float s = 0.0f;
    float c = 0.0f;
    CachedSinCos(entity.angle, s, c);
    frame.axisX = {c, s};
    frame.axisY = {-s, c};
    frame.hx = entity.halfExtents.x;
    frame.hy = entity.halfExtents.y;
    return frame;
}

inline bool CircleRotatingBoardContactFrame(const RotatingBoardCollisionFrame& board, Vec2 center,
                                            float radius, Vec2 motion, bool oneWay,
                                            Vec2& outNormal, float& outDepth) {
    const Vec2 rel = center - board.center;
    const float localX = Dot(rel, board.axisX);
    const float localY = Dot(rel, board.axisY);
    const float hx = board.hx;
    const float hy = board.hy;

    float localNormalX = 0.0f;
    float localNormalY = 0.0f;
    float depth = 0.0f;
    if (oneWay) {
        if (std::fabs(localX) > hx + radius || localY < 0.0f || localY > hy + radius) {
            return false;
        }
        // 低于正面平面且横向已在板外：属于侧面擦碰，单向平台不阻挡。
        if (localY < hy && std::fabs(localX) > hx) {
            return false;
        }
        // 朝正面外法向运动时直接穿过（从背面跳上正面、或从正面离开）。
        // 反向运动（落向正面）和静止接触才参与碰撞。
        if (Dot(motion, board.axisY) > 0.1f) {
            return false;
        }
        localNormalY = 1.0f;
        depth = hy + radius - localY;
    } else {
        const float qx = Clamp(localX, -hx, hx);
        const float qy = Clamp(localY, -hy, hy);
        const float dx = localX - qx;
        const float dy = localY - qy;
        const float distSq = dx * dx + dy * dy;
        if (distSq >= radius * radius) {
            return false;
        }
        if (distSq > 1e-10f) {
            const float dist = std::sqrt(distSq);
            localNormalX = dx / dist;
            localNormalY = dy / dist;
            depth = radius - dist;
        } else {
            const float dl = localX + hx;
            const float dr = hx - localX;
            const float db = localY + hy;
            const float dt = hy - localY;
            const float m = std::min(std::min(dl, dr), std::min(db, dt));
            if (m == dt) {
                localNormalY = 1.0f;
                depth = radius + dt;
            } else if (m == db) {
                localNormalY = -1.0f;
                depth = radius + db;
            } else if (m == dl) {
                localNormalX = -1.0f;
                depth = radius + dl;
            } else {
                localNormalX = 1.0f;
                depth = radius + dr;
            }
        }
    }
    outNormal = board.axisX * localNormalX + board.axisY * localNormalY;
    outDepth = depth;
    return true;
}

// Tile collision grid. Row 0 is the bottom row in sim space (Y up).
// 数组按最大尺寸分配，只有 [0, height) x [0, width) 是当前地图的有效范围。
struct TileMap {
    int width = MAP_MAX_W;
    int height = MAP_MAX_H;
    uint8_t solid[MAP_MAX_H][MAP_MAX_W] = {};
    uint8_t oneWay[MAP_MAX_H][MAP_MAX_W] = {};
    Vec2 spawns[MAX_ACTORS] = {};
    uint8_t spawnValid[MAX_ACTORS] = {};
    MapEntity entities[MAX_MAP_ENTITIES] = {};
    int entityCount = 0;

    // 由 RebuildTileCaches 生成的只读派生索引（POD，随 World 快照复制）：
    // 每列/每行实体与单向平台位图（MAP_MAX_H/W <= 32）与移动平台/旋转板/特殊地形实体位掩码，
    // 让子弹/身体碰撞不再逐格或遍历全部实体扫描空行/无关实体。
    uint32_t solidRowsByColumn[MAP_MAX_W] = {};
    uint32_t oneWayRowsByColumn[MAP_MAX_W] = {};
    uint64_t solidColsByRow[MAP_MAX_H] = {};
    uint64_t oneWayColsByRow[MAP_MAX_H] = {};
    uint32_t movingPlatformMask = 0;
    uint32_t rotatingBoardMask = 0;
    uint32_t iceEntityMask = 0;
    uint32_t honeyEntityMask = 0;
    uint32_t accelLaneMask = 0;
    // 旋转板当前角度的碰撞帧缓存：每 tick 由 StepMapEntities 更新一次，
    // 多个碰撞查询复用，避免在身体节点/Ragdoll 循环里重复 sin/cos。
    RotatingBoardCollisionFrame rotatingBoardFrames[MAX_MAP_ENTITIES] = {};
};
static_assert(MAP_MAX_H <= 32 && MAP_MAX_W <= 64,
              "TileMap row/column masks assume MAP_MAX_H <= 32 and MAP_MAX_W <= 64");
static_assert(std::is_trivially_copyable_v<TileMap>, "TileMap must stay trivially copyable");

inline int GatherActiveEntityIndices(const TileMap& map, uint32_t mask, int* outIndices) {
    int count = 0;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        if (map.entities[i].active == 0) {
            continue;
        }
        outIndices[count++] = i;
    }
    return count;
}

inline int GatherRotatingBoardCollisionFrames(const TileMap& map,
                                              RotatingBoardCollisionFrame* outFrames) {
    int count = 0;
    uint32_t mask = map.rotatingBoardMask;
    while (mask != 0u) {
        const int i = std::countr_zero(mask);
        mask &= mask - 1u;
        if (map.entities[i].active == 0) {
            continue;
        }
        outFrames[count++] = map.rotatingBoardFrames[i];
    }
    return count;
}

// Weapon grip handedness used by the arm pose/aim logic.
enum WeaponGrip : uint8_t {
    WEAPON_GRIP_ONE_HAND = 0,
    WEAPON_GRIP_TWO_HAND = 1,
};

// 武器刃部接触记录：普通攻击只在剑身/刀身接触其他角色身体时结算。
// `normal` 从武器接触点指向目标身体节点，`point` 为身体朝向武器的表面接触点。
struct WeaponContact {
    Vec2 point{};
    Vec2 normal{};
    uint8_t valid = 0;
};
static_assert(std::is_trivially_copyable_v<WeaponContact>, "WeaponContact must stay trivially copyable");

// 普通攻击命中事件（POD）：由模拟层写入固定环形缓冲，供渲染层生成各武器专属打击特效。
// 只作为渲染事件队列使用，不参与任何模拟反馈。
constexpr int MAX_HIT_EVENTS = 64;

enum HitEventEffect : uint8_t {
    HIT_EVENT_DAMAGE = 0,         // 普通命中反馈
    HIT_EVENT_GENERIC_SMOKE = 1,  // 通用消失烟雾
    HIT_EVENT_PISTOL_GRENADE = 2, // 手枪榴弹专属爆炸
};

struct HitEvent {
    Vec2 point{};
    Vec2 normal{};
    uint32_t serial = 0;
    uint8_t weaponKind = 0; // static_cast<uint8_t>(WeaponKind)
    uint8_t attackerIndex = 0;
    uint8_t targetIndex = 0;
    uint8_t valid = 0;
    uint8_t effectKind = HIT_EVENT_DAMAGE; // 渲染层选择通用/专属特效
};
static_assert(std::is_trivially_copyable_v<HitEvent>, "HitEvent must stay trivially copyable");

// Per-actor persistent simulation state.
struct Actor {
    uint8_t active = 0;
    int8_t facing = 1;
    uint8_t onGround = 0;
    uint8_t prevButtons = 0;

    // 本 tick 的模拟指向（鼠标指向或分离出的键盘指向）；aimAnalog=0 时沿用 prevButtons，
    // aimIgnoreButtons=1 时忽略按钮位（避免独立跳跃键的 BTN_UP 被当成向上瞄准）。
    uint8_t aimAnalog = 0;
    uint8_t aimIgnoreButtons = 0;
    float aimAngle = 0.0f; // world-space aim angle (radians, sim Y up)

    // 武器握持信息（供手臂指向使用）：0 = 单手 / 1 = 双手；weaponHand 0 = 左 / 1 = 右。
    uint8_t weaponGrip = WEAPON_GRIP_ONE_HAND;
    uint8_t weaponHand = 1;
    WeaponKind weaponKind = WeaponKind::Generic; // 当前所持武器（分派 sim/front 专属实现）

    Vec2 pos = {};     // center of the collision box
    Vec2 prevPos = {}; // position at the previous tick (for render interpolation)
    Vec2 vel = {};

    int coyoteTicks = 0;
    int jumpBufferTicks = 0;
    int jumpCharge = 0; // 0..JUMP_CHARGE_TICKS，蓄力进行中
    // 1 = 本次滞空来自主动蓄力起跳（仅此时 A/D 触发空中翻滚）；落地/死亡/外部弹射清零，
    // 普通走下平台或被击飞的滞空保持原有倾覆/翻滚模式。
    uint8_t jumpActive = 0;

    int hp = 100;
    int maxHp = 100;

    // D7：death 一局内不可逆（只有重置对局才会恢复）；lastHurtTick 驱动“受伤后显示
    // 血条 1 秒”的渲染判定；deathTick 驱动死亡渐变为白。所有字段保持 POD。
    uint8_t dead = 0;
    int lastHurtTick = -1000000;
    int deathTick = 0;
    uint8_t lastAttacker = 0xFF; // 最近一次伤害来源角色下标（0xFF = 环境/无）
    RagdollState ragdoll{};

    // Stickman pose state (hip spring + legs, see sim/stickman/).
    StickPose pose{};

    // Weapon secondary pendulum state + that weapon's own pendulum parameters.
    WeaponTuning weaponTuning{};
    WeaponPose weaponPose{};

    // 普通攻击（D6）：武器 JSON 的 dmg 复制到这里，供接触伤害结算使用。
    int weaponDmg = 0;

    // D9：当前武器技能配置（从 WeaponDef::weaponSkills 复制）。
    WeaponSkillSet weaponSkills{};

    // D9 武器技能运行状态（全部 POD，随 Actor 快照复制）：
    int katanaRushTicks = 0;       // 打刀高速冲击剩余 tick（>0 表示冲刺中）
    float katanaRushDirX = 1.0f;   // 打刀高速冲击方向 x 分量（单位向量，指向人物瞄准方向）
    float katanaRushDirY = 0.0f;   // 打刀高速冲击方向 y 分量（单位向量，支持斜向/竖直冲击）
    uint8_t katanaRushHitMask = 0; // 本次高速冲击当前连续接触中已命中过的角色位掩码
    uint8_t rushContactMask = 0;   // 本 tick 角色碰撞检测到的高速冲击目标位掩码
    // 每个高速冲击目标的接触点/法向（由角色碰撞写入，技能结算消费）。
    WeaponContact rushContacts[MAX_ACTORS] = {};
    uint8_t weaponThrown = 0;  // 武器是否正离手飞行（1=隐藏手持武器/禁用普通接触）
    int ruyiStaffExtendTicks = 0; // 金箍棒伸长技能剩余 tick
    float ruyiStaffExtendLength = 0.0f; // 金箍棒伸长期间的有效长度
    uint8_t ruyiStaffExtendHitMask = 0; // 本次伸长技能当前连续接触中已命中的角色位掩码
    // 残留毒素保底（毒滩/毒气团命中后离开区域仍跳伤）：剩余 tick、跳间隔计数、
    // 每跳伤害与伤害归属者（0xFF = 无）。
    int poisonLingerTicks = 0;
    int poisonLingerTickTimer = 0;
    int poisonLingerDamage = 0;
    uint8_t poisonLingerOwner = 0xFF;
    uint8_t poisonLingerUltimate = 0; // 残留毒素来源是否为毒气罐大招（决定跳伤击杀是否断头）

    // D9 技能冷却剩余 tick（0 = 可用；技能成功施放时写入完整冷却，每 tick 递减）。
    int skillCooldown = 0;    // M 小技能剩余冷却（开局即可用）
    int ultimateCooldown = 0; // Space 大招剩余冷却（开局即开始冷却）
    int skillInputBufferTicks = 0;    // M 输入缓冲剩余 tick（按下后短时间内有效）
    int ultimateInputBufferTicks = 0; // Space 输入缓冲剩余 tick（按下后短时间内有效）

    // 武器接触状态（每 tick 由 StepWeapon 写入，由 StepCombat 结算并维护命中去重）。
    uint8_t weaponContactMask = 0; // 本 tick 刃部接触到的其他角色位掩码
    uint8_t weaponHitMask = 0;     // 本次连续接触中已造成伤害的目标位掩码
    WeaponContact weaponContacts[MAX_ACTORS] = {};

    // 本帧落地时的竖直速度（由 controller 记录，pose 消费后清零）。
    float landingImpact = 0.0f;

};
static_assert(std::is_trivially_copyable_v<Actor>, "Actor must stay trivially copyable");

inline WeaponTuning EffectiveWeaponTuning(const Actor& actor) {
    WeaponTuning tuning = actor.weaponTuning;
    if (actor.weaponKind == WeaponKind::RuyiStaff && actor.ruyiStaffExtendTicks > 0) {
        tuning.length = actor.ruyiStaffExtendLength;
    }
    return tuning;
}

// The entire simulation state is one flat trivially-copyable struct:
// snapshot = memcpy, future rollback/frame-sync needs no rewrite.
struct World {
    int tick = 0;
    uint32_t seed = 1337;
    uint32_t rngState = 0;

    Tuning tune = {};
    TileMap map = {};
    MatchInfo match = {};
    // 瞒天过海规则状态（POD，随 World 快照复制）：
    // 当前隐身角色槽位（0xFF = 无）与当前回合剩余 tick。
    uint8_t invisActor = 0xFF;
    int invisTicksLeft = 0;
    Actor actors[MAX_ACTORS] = {};
    // 普通攻击命中事件：递增序号 + 固定环形缓冲，供渲染层生成各武器专属打击特效。
    uint32_t hitSerial = 0;
    uint32_t hitEventHead = 0; // 下一个写入的环形槽位
    HitEvent hitEvents[MAX_HIT_EVENTS] = {};

    // D9 武器技能实体（POD 固定容量池）。
    SkillEntity skillEntities[MAX_SKILL_ENTITIES] = {};
    // 技能实体活跃位图（派生索引，随 World 快照复制）：SpawnSkillEntity 置位，
    // StepSkillEntities 开始时按 active 重算；查询时跳过空槽/已失活槽位。
    uint64_t skillActiveLo = 0;
    uint64_t skillActiveHi = 0;
};
static_assert(std::is_trivially_copyable_v<World>, "World must stay trivially copyable (no pointers/vectors)");

} // namespace sf
