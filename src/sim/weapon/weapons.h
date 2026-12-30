#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace sf {

// Three weapon families are enough for the first playable (D6-D8).
enum class WeaponClass : uint8_t {
    MeleeSwing,
    Projectile,
    Hitscan,
};

// 具体武器实现标识：sim/front 都按它在各自武器类型目录下分派到
// <武器类型>/<武器名>.cpp 的专属实现；Generic 使用基础渲染/基础物理。
enum class WeaponKind : uint8_t {
    Generic = 0,
    Katana,
    Lightsaber,
    RuyiStaff,
    MagicWand,
    ThrowingKnife,
    Boomerang,
    Pistol,
    Shield,
    AK47,
    Laser,
    Hammer,
    MeteorHammer,
    PoisonJar,
    IceCone,
    Bow,
    PlayingCard,
    Brush,
    Magnet,
    Shuriken,
    Bomb,
    Trident,
};

WeaponKind WeaponKindFromId(std::string_view id);

// 单把武器的技能池配置（从武器 JSON 顶层 "skills" / "ultimate_dmg" 读取）。
// 所有字段保持 POD，运行时复制进 Actor 随 World 快照保存。
constexpr int MAX_WEAPON_SMALL_SKILLS = 2; // 每把武器最多两个小技能配置（M）

// 武器 JSON 未写冷却字段时的默认值（秒换算成 tick）：小技能 3 秒、大招 15 秒。
constexpr int DEFAULT_WEAPON_SKILL_COOLDOWN_TICKS = 180;
constexpr int DEFAULT_WEAPON_ULTIMATE_COOLDOWN_TICKS = 900;

struct WeaponSkillDef {
    float probability = 0.0f; // 该技能触发概率（百分比 0..100）
    int damage = 0;           // 该技能命中伤害
    int altDamage = 0;        // 可选附加弹体伤害（JSON "alt_dmg"，如 U 型磁铁同分支第二颗光球）
};
static_assert(std::is_trivially_copyable_v<WeaponSkillDef>, "WeaponSkillDef must stay trivially copyable");

struct WeaponSkillSet {
    WeaponSkillDef small[MAX_WEAPON_SMALL_SKILLS] = {}; // 小技能概率/伤害池（M）
    int smallCount = 0;                                 // 已配置的小技能数量
    int ultimateDamage = 0;                             // 大招（Space）单次伤害
    int skillCooldownTicks = DEFAULT_WEAPON_SKILL_COOLDOWN_TICKS;       // M 小技能完整冷却 tick（按武器单独配置）
    int ultimateCooldownTicks = DEFAULT_WEAPON_ULTIMATE_COOLDOWN_TICKS; // Space 大招完整冷却 tick（按武器单独配置）
};
static_assert(std::is_trivially_copyable_v<WeaponSkillSet>, "WeaponSkillSet must stay trivially copyable");

// 每把武器独有的一份二级摆/力道参数。
// 数据位置：assets/data/weapons/<武器类型>/<武器名>.json 的 "pendulum" 对象。
// 所有字段均为 POD，运行时会复制进 Actor 并随 World 快照一起保存。
struct WeaponTuning {
    float length = 42.0f;              // 握点到武器尖端长度
    float weight = 1.0f;               // 重量：增大转动惯量，降低跟随/击退响应
    float force = 1.0f;                // 力道：击飞人物/实体/其他武器的冲量倍率
    float followStiffness = 120000.0f; // 追随持握方向的角刚度（力矩/弧度）
    float followDamping = 6000.0f;     // 追随阻尼
    float aimFollowMul = 4.0f;         // 指向时（armHold）刚度与阻尼的倍数
    float gravityScale = 1.0f;         // 重力力矩比例（0 关闭）
    float accelCoupling = 1.0f;        // 握点加速度耦合比例（跑动/起跳时甩动）
    float collisionRadius = 4.0f;      // 武器碰撞节点半径
    float restitution = 0.35f;         // 武器撞击其他角色/武器/实体时的恢复系数（0..1）
};
static_assert(std::is_trivially_copyable_v<WeaponTuning>, "WeaponTuning must stay trivially copyable");

struct WeaponDef {
    std::string id;
    std::string name;
    std::string type;       // 二级目录武器类型（如 “刀剑”）
    std::string sourcePath; // 源 JSON 路径（保存该武器 pendulum 时写回）
    WeaponKind kind = WeaponKind::Generic;
    WeaponClass cls = WeaponClass::MeleeSwing;
    int dmg = 0;
    float range = 0.0f;
    float arc = 0.0f;
    int windup = 0;   // ticks
    int active = 0;   // ticks
    int recovery = 0; // ticks
    float knock = 0.0f;
    float weight = 1.0f;
    float moveMul = 1.0f;

    float projSpeed = 0.0f;  // 投射物速度（D8 使用）
    float projGravity = 0.0f; // 投射物重力（D8 使用）
    int pierce = 0;          // 穿透次数（D8 使用）

    // D9 武器技能配置：小技能概率/伤害（M）、大招伤害（Space）与各自的冷却 tick。
    WeaponSkillSet weaponSkills{};

    WeaponTuning pendulum{};
};

struct WeaponDB {
    std::vector<WeaponDef> weapons;

    const WeaponDef* Find(std::string_view id) const;
};

// 加载 assets/data/weapons/<武器类型>/<武器名>.json 两层目录下的全部武器记录。
// 设计草图（weapon-sketch/v1，没有顶层 "id"）会被跳过，不会进入 WeaponDB。
bool LoadWeaponsDir(const char* dirPath, WeaponDB& outDb, std::string* outErr = nullptr);

// 只更新某一武器 JSON 里的 "pendulum" 对象，保留该文件中的其他字段。
bool SaveWeaponPendulumFile(const WeaponDef& weapon, std::string* outErr = nullptr);

} // namespace sf
