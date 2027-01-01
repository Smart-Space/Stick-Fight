#pragma once

#include <cstdint>
#include <type_traits>

#include <raylib.h>

#include "front/camera.h"
#include "sim/math.h"
#include "sim/types.h"

namespace sf::front {

// 渲染层命中特效样式。
enum HitEffectStyle : uint8_t {
    HIT_FX_SPARK = 0,  // 短亮线火花（光剑白色火花）
    HIT_FX_THREAD = 1, // 细长弯曲血丝（刀剑红色丝线）
    HIT_FX_SMOKE = 2,  // 通用白色小烟雾爆炸
    HIT_FX_STAR = 3,   // 银白色四角星点（魔法棒星点特效）
    HIT_FX_INK_BLOB = 4, // 圆润墨团 + 四周飞溅墨滴（毛笔涂鸦打击特效）
};

// 单个命中特效粒子（仅存在于 front，不进入 sim/World）。
struct HitEffectParticle {
    Vec2 pos{};
    Vec2 vel{};
    float age = 0.0f;
    float life = 0.2f;
    float gravity = 0.0f; // 世界单位/秒^2，向下
    float drag = 0.0f;    // 每秒速度衰减比例
    float width = 1.2f;   // 世界单位，绘制时乘以相机 zoom
    float tail = 6.0f;    // 拖尾长度（世界单位）
    float curve = 0.0f;   // 血丝弯曲相位种子
    Color color{255, 255, 255, 255};
    uint8_t style = HIT_FX_SPARK;
    uint8_t active = 0;
};
static_assert(std::is_trivially_copyable_v<HitEffectParticle>,
              "HitEffectParticle must stay trivially copyable");

// 供各武器命中特效实现调用的基础粒子池接口。
void AddHitEffectParticle(const HitEffectParticle& particle);

namespace hit_effect {

// 简单确定性随机数（由命中事件序号播种，渲染层保持可复现）。
struct Rng {
    uint32_t state = 1u;

    explicit Rng(uint32_t seed) : state(seed != 0u ? seed : 1u) {}

    uint32_t NextU32() {
        uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }

    float Next01() { return static_cast<float>(NextU32() >> 8) * (1.0f / 16777216.0f); }

    float Range(float lo, float hi) { return lo + (hi - lo) * Next01(); }
};

// 通用命中特效批量生成参数：各武器只声明差异（颜色、数量、速度/寿命范围等），
// 复用同一套粒子生成循环，避免每种武器重复一份几乎相同的采样代码。
enum HitFxYOffset : uint8_t {
    HIT_FX_Y_NONE = 0,     // 垂直速度仅 sin(angle) * speed
    HIT_FX_Y_RANDOM = 1,   // 额外叠加 rng.Range(yMin, yMax)
    HIT_FX_Y_CONSTANT = 2, // 额外叠加固定 yConst
};

struct HitFxBurstSpec {
    Vec2 point{};
    Vec2 normal{};
    Vec2 fallbackAway{0.0f, -1.0f};
    int count = 0;
    uint8_t style = HIT_FX_SPARK;
    bool fullCircle = false;
    float angleHalfRange = 0.0f;
    float speedMin = 0.0f;
    float speedMax = 0.0f;
    float posSpread = 0.0f;
    uint8_t yMode = HIT_FX_Y_NONE;
    float yMin = 0.0f;
    float yMax = 0.0f;
    float yConst = 0.0f;
    float lifeMin = 0.0f;
    float lifeMax = 0.0f;
    bool gravityRandom = false;
    float gravityMin = 0.0f;
    float gravityMax = 0.0f;
    float gravityConst = 0.0f;
    float drag = 0.0f;
    float widthMin = 0.0f;
    float widthMax = 0.0f;
    float tailMin = 0.0f;
    float tailMax = 0.0f;
    bool randomCurve = false;
    const Color* palette = nullptr;
    int paletteCount = 0;
    int paletteOffset = 0;
};

// 使用调用方提供的 Rng 顺序生成一批粒子（保证与原先逐武器实现完全相同的随机序列）。
void SpawnFxBurst(Rng& rng, const HitFxBurstSpec& spec);

// 各武器专属打击特效生成（位于 front/hit_effect/<武器类型>/<武器名>.cpp）。
void SpawnKatana(const HitEvent& event);
void SpawnLightsaber(const HitEvent& event);
void SpawnRuyiStaff(const HitEvent& event);
void SpawnMagicWand(const HitEvent& event);
void SpawnIceCone(const HitEvent& event);
void SpawnPistol(const HitEvent& event);
void SpawnLaser(const HitEvent& event);
void SpawnPoisonJar(const HitEvent& event);
void SpawnBow(const HitEvent& event);
void SpawnThrowingKnife(const HitEvent& event);
void SpawnBoomerang(const HitEvent& event);
void SpawnShield(const HitEvent& event);
void SpawnMeteorHammer(const HitEvent& event);
void SpawnBrush(const HitEvent& event);
void SpawnGenericSmoke(const HitEvent& event);

} // namespace hit_effect

// 按命中事件中的武器类型分派到对应武器专属打击特效。
void SpawnHitEffect(const HitEvent& event);

// 渲染层每帧更新/绘制命中特效。
void UpdateHitEffects(float dt);
void DrawHitEffects(const Camera& cam);
void ClearHitEffects();

} // namespace sf::front
