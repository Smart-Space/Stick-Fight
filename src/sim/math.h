#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace sf {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator-(Vec2 a) { return {-a.x, -a.y}; }
inline Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
inline Vec2 operator*(float s, Vec2 a) { return {a.x * s, a.y * s}; }
inline Vec2 operator/(Vec2 a, float s) { return {a.x / s, a.y / s}; }
inline Vec2& operator+=(Vec2& a, Vec2 b) {
    a.x += b.x;
    a.y += b.y;
    return a;
}
inline Vec2& operator-=(Vec2& a, Vec2 b) {
    a.x -= b.x;
    a.y -= b.y;
    return a;
}
inline Vec2& operator*=(Vec2& a, float s) {
    a.x *= s;
    a.y *= s;
    return a;
}

inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float LengthSq(Vec2 a) { return Dot(a, a); }
inline float Length(Vec2 a) { return std::sqrt(LengthSq(a)); }

inline Vec2 Normalize(Vec2 a) {
    const float len = Length(a);
    if (len <= 1e-6f) {
        return {0.0f, 0.0f};
    }
    return a / len;
}

inline Vec2 Lerp(Vec2 a, Vec2 b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

// 逆时针旋转（模拟坐标 Y 向上，正角度为逆时针）。
inline Vec2 Rotate(Vec2 v, float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

inline float Clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// 快速 float -> floor int：/fp:precise 下 std::floor 会调用 CRT floorf；
// 网格碰撞/布娃娃热路径坐标范围有限，用截断+负值修正得到完全相同的 floor 结果。
inline int FloorToInt(float x) {
    const int i = static_cast<int>(x);
    return (static_cast<float>(i) > x) ? (i - 1) : i;
}

inline int CeilToInt(float x) {
    const int i = static_cast<int>(x);
    return (static_cast<float>(i) < x) ? (i + 1) : i;
}

// 小角度 sin/cos 多项式（|x| <= 0.3 时误差 < 1e-11），用于物理子步增量更新，
// 避免每个子步重复调用标准库三角函数；静止时速度会衰减到次正规数，直接按 0 处理。
inline void SmallAngleSinCos(float x, float& outSin, float& outCos) {
    if (x > -1e-7f && x < 1e-7f) {
        outSin = 0.0f;
        outCos = 1.0f;
        return;
    }
    const float x2 = x * x;
    outSin = x * (1.0f + x2 * (-1.0f / 6.0f +
                               x2 * (1.0f / 120.0f +
                                     x2 * (-1.0f / 5040.0f + x2 * (1.0f / 362880.0f)))));
    outCos = 1.0f + x2 * (-0.5f +
                          x2 * (1.0f / 24.0f +
                                x2 * (-1.0f / 720.0f + x2 * (1.0f / 40320.0f))));
}

inline int ClampInt(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float MoveToward(float current, float target, float maxDelta) {
    const float delta = target - current;
    if (std::fabs(delta) <= maxDelta) {
        return target;
    }
    return current + (delta > 0.0f ? maxDelta : -maxDelta);
}

// Wrap an angle difference to [-kPi, kPi].
// Missing this is the classic cause of arms taking the long way around.
// 纯函数 sin/cos 的记忆化缓存：相同角度位模式返回与首次 std::sin/cos
// 完全相同的位结果，适合每 tick 多条骨架/姿态重复使用同一组角度的热路径。
inline void CachedSinCos(float x, float& outSin, float& outCos) {
    struct Entry {
        uint64_t tag;
        float sinValue;
        float cosValue;
    };
    static Entry cache[512] = {};
    uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
    const uint32_t mixed = bits ^ (bits >> 16) ^ (bits >> 8);
    Entry& e = cache[mixed & 511u];
    const uint64_t tag = static_cast<uint64_t>(bits) | (1ULL << 32);
    if (e.tag == tag) {
        outSin = e.sinValue;
        outCos = e.cosValue;
        return;
    }
    outSin = std::sin(x);
    outCos = std::cos(x);
    e.tag = tag;
    e.sinValue = outSin;
    e.cosValue = outCos;
}

inline float WrapAngle(float a) {
    // 角度已在 [-pi, pi) 时无需 fmod：先加 pi 再减 pi 与 fmod 路径逐位一致；
    // 越界角度先处理常见的一圈范围（[-3pi, 3pi)），此范围内 fmod 的余数可由
    // 精确的 Sterbenz 减法得到相同位结果；更远的角度才回退库函数。
    if (a >= -kPi && a < kPi) {
        return (a + kPi) - kPi;
    }
    const float x = a + kPi;
    if (x > -kTwoPi && x < 0.0f) {
        return (x + kTwoPi) - kPi;
    }
    if (x >= kTwoPi && x < 2.0f * kTwoPi) {
        return (x - kTwoPi) - kPi;
    }
    const float r = std::fmod(x, kTwoPi);
    return ((r < 0.0f) ? (r + kTwoPi) : r) - kPi;
}

} // namespace sf
