#pragma once

#include <cstdint>

#include "sim/math.h"

namespace sf {

struct Actor;
struct World;

// Body-part collision nodes sampled along the solved skeleton (head, torso, limbs).
// Circles are cheap, deterministic, and follow the actual drawn stickman instead of a bbox.
constexpr int MAX_BODY_NODES = 24;

enum BodyPart : uint8_t {
    BODY_HEAD = 0,
    BODY_TORSO = 1,
    BODY_ARM = 2,
    BODY_LEG = 3,
};

// 四肢节点类型（用于把接触冲量回馈到肢体物理状态）。
enum BodyLimbLink : uint8_t {
    LIMB_NONE = 0,
    LIMB_ARM_UPPER = 1,
    LIMB_ARM_FORE = 2,
    LIMB_LEG_THIGH = 3,
    LIMB_LEG_SHIN = 4,
};

struct BodyNode {
    Vec2 center{};
    float radius = 0.0f;
    uint8_t part = 0;
    uint8_t limb = LIMB_NONE;
    int8_t side = 0;    // 0 = 左，1 = 右
    float along = 0.0f; // 在对应肢体段上的位置比例（0..1）
};

struct StickBody {
    BodyNode nodes[MAX_BODY_NODES] = {};
    int count = 0;
};

struct BodyTileResult {
    bool grounded = false;
    float landImpact = 0.0f;
};

// Builds body colliders from the actor's current pose shifted by `offset`
// (typically actor.pos - actor.prevPos during movement/collision resolution).
void BuildStickBody(const World& world, const Actor& actor, Vec2 offset, StickBody& out);

// 缓存的 StickBody：活人姿态在一个 tick 内未变化时，位置变化只需整体平移节点，
// 省去反复 SolveStickSkeleton 的三角函数；死人布娃娃被整体平移时同理，位置变化则重建。
// 调用方若修改了 pose 的几何（角度/脚位置等），必须把 valid 置 false 或重新缓存。
struct StickBodyCache {
    StickBody body{};
    Vec2 builtPos{};
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
    uint8_t builtDead = 0;
    bool valid = false;
};
void RefreshStickBodyCache(const World& world, const Actor& actor, StickBodyCache& cache);
// StepStickPose 之后（姿态即当前世界坐标）的缓存刷新：offset 取 0，位置变化时整体平移。
void RefreshStickBodyCacheCurrentPose(const World& world, const Actor& actor,
                                      StickBodyCache& cache);

bool BodyTouchingSolidTiles(const World& world, const StickBody& body, float pad);
bool BodyTouchingBody(const StickBody& a, const StickBody& b, float pad);

// Collects the horizontal support interval [outMinX, outMaxX] where non-arm body
// nodes rest on solid/one-way tile top faces (with a small skin tolerance).
// Returns false when nothing is supported from below.
bool CollectActorSupportContacts(const World& world, const Actor& actor, Vec2 offset, float skin,
                                 float& outMinX, float& outMaxX);

// Returns true when there is solid/one-way tile floor directly beneath world X
// at surface height `surfaceY` (used to keep standing/landing on continuous ground stable).
bool HasGroundSupportAtX(const World& world, float x, float surfaceY);

// Pushes the actor's body nodes out of solid tiles and cancels colliding velocity.
BodyTileResult ResolveActorBodyTiles(World& world, Actor& actor);

// StepStickPose 之后的活人姿态地形修正：此时 pose 已在当前世界坐标，
// 把被髋部/躯干弹簧压进墙角或平台的身体节点推回并同步平移姿态，返回根位移。
Vec2 ResolveActorBodyTilesCurrentPose(World& world, Actor& actor);

// 利用已建立的身体缓存把活人根节点按 delta 分段平移并解算地形碰撞
// （撞墙时只保留切向分量），不解算骨架/姿态，适合武器与角色碰撞中的直接位置修正。
// cache 会在 actor 移动后保持与 actor.pos 对应；返回实际生效的根位移。
Vec2 TranslateActorWithBodyCache(World& world, Actor& actor, StickBodyCache& cache, Vec2 delta);

// Resolves actor-vs-actor collisions using body nodes (head, torso, limbs).
void ResolveActorBodyCollisions(World& world);

// Generic equal-and-opposite momentum exchange between one actor's body and a moving
// circular entity (weapon / projectile / moving platform). Modifies entityPos/entityVel
// and the actor's root + torso simulation; caller supplies entity mass (<=0 means static).
bool ResolveActorVsCircleEntity(World& world, int actorIndex, Vec2& entityPos, float entityRadius,
                                Vec2& entityVel, float entityMass, float knockbackScale = 1.0f,
                                StickBodyCache* bodyCache = nullptr);

// Applies a world-space impulse to one body node of an actor (normalized by actor total
// mass) and feeds the extra limb response into arms / legs as well as root + torso.
// `normal` is the contact normal used to project the impulse onto limb generalized speeds.
void ApplyActorBodyImpulse(World& world, int actorIndex, Vec2 impulseOnActor, Vec2 contactPoint,
                           uint8_t part, uint8_t limb, int side, float along, Vec2 normal);

} // namespace sf
