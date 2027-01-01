#include <algorithm>
#include <cmath>
#include <cstdio>

#include <raylib.h>

#include "front/render.h"
#include "front/release/localization.h"
#include "front/shapes.h"
#include "front/skill/skill_render.h"
#include "front/stickman/stickman_render.h"
#include "sim/math.h"
#include "sim/types.h"
#include "sim/world.h"

namespace sf::front {

namespace {

Rectangle WorldRectToScreen(const Camera& cam, sf::Vec2 center, float w, float h) {
    const Vector2 tl = cam.ToScreen({center.x - w * 0.5f, center.y + h * 0.5f});
    return {tl.x, tl.y, w * cam.zoom, h * cam.zoom};
}

// raylib 开启了背面剔除，DrawTriangle 需要固定绕序：raylib 2D 正交投影下
// 屏幕坐标负面积（顺时针）才是正面。这里统一调整为负面积，避免朝左/朝下的
// 锯齿因绕序相反被剔除而只显示底座。
void DrawTriangleVisible(Vector2 v1, Vector2 v2, Vector2 v3, Color color) {
    const float area = (v2.x - v1.x) * (v3.y - v1.y) - (v2.y - v1.y) * (v3.x - v1.x);
    if (area > 0.0f) {
        std::swap(v2, v3);
    }
    DrawTriangle(v1, v2, v3, color);
}

Color WithAlpha(Color color, float strength) {
    const float a = sf::Clamp(strength, 0.0f, 1.0f) * static_cast<float>(color.a);
    return {color.r, color.g, color.b, static_cast<unsigned char>(a)};
}

struct RenderUnitCircle32 {
    sf::Vec2 points[32];
    RenderUnitCircle32() {
        for (int i = 0; i < 32; ++i) {
            const float ang = sf::kTwoPi * static_cast<float>(i) / 32.0f;
            points[i] = {std::cos(ang), std::sin(ang)};
        }
    }
};

Color LerpEntityColor(Color a, Color b, float t) {
    t = sf::Clamp(t, 0.0f, 1.0f);
    return {
        static_cast<unsigned char>(std::lround(static_cast<float>(a.r) +
                                               (static_cast<float>(b.r) - static_cast<float>(a.r)) * t)),
        static_cast<unsigned char>(std::lround(static_cast<float>(a.g) +
                                               (static_cast<float>(b.g) - static_cast<float>(a.g)) * t)),
        static_cast<unsigned char>(std::lround(static_cast<float>(a.b) +
                                               (static_cast<float>(b.b) - static_cast<float>(a.b)) * t)),
        static_cast<unsigned char>(std::lround(static_cast<float>(a.a) +
                                               (static_cast<float>(b.a) - static_cast<float>(a.a)) * t)),
    };
}

// 联机开局本地玩家高亮：角色身后的光晕与脚下光环。
void DrawHighlightAura(const World& world, const Actor& actor, float alpha, const Camera& cam,
                       Color color, float strength) {
    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(world, actor, alpha, skel);
    const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(GetTime() * 6.0));
    const float zoom = cam.zoom;
    const Color glow = WithAlpha(color, strength * (0.35f + 0.15f * pulse));
    const float bodyW = std::max(7.0f, 8.8f * zoom);
    const float armW = std::max(6.0f, 7.6f * zoom);
    auto Bone = [&](sf::Vec2 p0, sf::Vec2 p1, float width) {
        const Vector2 s0 = cam.ToScreen(p0);
        const Vector2 s1 = cam.ToScreen(p1);
        DrawLineEx(s0, s1, width, glow);
        DrawFilledCircle(s0, width * 0.5f, glow);
        DrawFilledCircle(s1, width * 0.5f, glow);
    };
    Bone(skel.hipL, skel.kneeL, bodyW);
    Bone(skel.kneeL, skel.footL, bodyW);
    Bone(skel.hipR, skel.kneeR, bodyW);
    Bone(skel.kneeR, skel.footR, bodyW);
    Bone(skel.hip, skel.neck, bodyW);
    Bone(skel.shoulderL, skel.elbowL, armW);
    Bone(skel.elbowL, skel.handL, armW);
    Bone(skel.shoulderR, skel.elbowR, armW);
    Bone(skel.elbowR, skel.handR, armW);
    const float headR = std::max(4.0f, (world.tune.headRadius + 3.5f) * zoom);
    DrawFilledCircle(cam.ToScreen(skel.head), headR, glow);

    const sf::Vec2 feet{(skel.footL.x + skel.footR.x) * 0.5f, std::min(skel.footL.y, skel.footR.y) - 1.0f};
    const Vector2 fs = cam.ToScreen(feet);
    const float rx = std::max(8.0f, (30.0f + 3.0f * pulse) * zoom);
    const float ry = std::max(2.5f, 9.0f * zoom);
    DrawEllipseLines(static_cast<int>(std::lround(fs.x)),
                     static_cast<int>(std::lround(fs.y)), rx, ry,
                     WithAlpha(color, strength * (0.75f + 0.25f * pulse)));
}

// 联机开局本地玩家高亮：头顶弹跳箭头与 "YOU" 标签。
void DrawHighlightMarker(const World& world, const Actor& actor, float alpha, const Camera& cam,
                         Color color, float strength) {
    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(world, actor, alpha, skel);
    const float ui = std::max(
        0.25f, std::min(static_cast<float>(cam.screenW) / 1280.0f,
                        static_cast<float>(cam.screenH) / 800.0f));
    const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(GetTime() * 5.0));
    const float headX = cam.ToScreenX(skel.head.x);
    const float headTopY = cam.ToScreenY(skel.head.y + world.tune.headRadius);
    const float bounce = (2.0f + 2.5f * pulse) * ui;
    const float arrowTipY = headTopY - 12.0f * ui - bounce;
    const float arrowBaseY = arrowTipY - 16.0f * ui;
    const float arrowHalfW = 7.0f * ui;
    const Color outline{18, 30, 50, static_cast<unsigned char>(sf::Clamp(strength * 210.0f, 0.0f, 255.0f))};
    const Color arrow = WithAlpha(Color{255, 214, 76, 255}, strength);
    DrawTriangleVisible({headX, arrowTipY + 2.5f * ui},
                        {headX - arrowHalfW - 2.0f * ui, arrowBaseY - 2.0f * ui},
                        {headX + arrowHalfW + 2.0f * ui, arrowBaseY - 2.0f * ui}, outline);
    DrawTriangleVisible({headX, arrowTipY}, {headX - arrowHalfW, arrowBaseY},
                        {headX + arrowHalfW, arrowBaseY}, arrow);

    const int fontSize = std::max(1, static_cast<int>(std::lround(13.0f * ui)));
    const char* youLabel = release_ui::Tr("common.you");
    const int textW = release_ui::MeasureLocalizedText(youLabel, fontSize);
    const float padX = 7.0f * ui;
    const float padY = 4.0f * ui;
    const float pillW = static_cast<float>(textW) + padX * 2.0f;
    const float pillH = static_cast<float>(fontSize) + padY * 2.0f;
    const float pillX = std::clamp(headX - pillW * 0.5f, 4.0f,
                                   std::max(4.0f, static_cast<float>(cam.screenW) - pillW - 4.0f));
    const float pillY = std::max(4.0f, arrowBaseY - 6.0f * ui - pillH);
    DrawRectangleRounded({pillX, pillY, pillW, pillH}, 0.35f, 8,
                         Color{18, 30, 50,
                               static_cast<unsigned char>(sf::Clamp(strength * 225.0f, 0.0f, 255.0f))});
    DrawRectangleRoundedLinesEx({pillX, pillY, pillW, pillH}, 0.35f, 8,
                                std::max(1.0f, 1.5f * ui), WithAlpha(color, strength));
    release_ui::DrawLocalizedText(youLabel, static_cast<int>(std::lround(pillX + padX)),
                                  static_cast<int>(std::lround(pillY + padY)), fontSize,
                                  WithAlpha(Color{255, 255, 255, 255}, strength));
}

// 当前仅使用明亮配色
constexpr Color kBackdrop{228, 239, 250, 255};
constexpr Color kMapBoundary{112, 158, 212, 255};
constexpr Color kSolidTile{144, 182, 228, 255};
constexpr Color kPlatformTile{92, 201, 176, 255};
// D10 地图交互实体配色：移动平台（暖橙）、弹簧板（亮红橙）、尖刺（深红）。
constexpr Color kMovingPlatform{246, 170, 88, 255};
constexpr Color kMovingPlatformTop{255, 224, 168, 255};
// 旋转板：紫色板身，正面（武器技能的单向面）用浅色高亮。
constexpr Color kRotatingBoard{139, 120, 214, 255};
constexpr Color kRotatingBoardTop{232, 220, 255, 255};
constexpr Color kRotatingBoardPivot{91, 33, 182, 255};
// 弹簧板上盖使用深红褐，与橙色主体、浅蓝背景都有明显明度对比。
constexpr Color kSpringBody{230, 88, 48, 255};
constexpr Color kSpringTop{96, 24, 20, 255};
constexpr Color kSpikeBody{205, 72, 86, 255};
constexpr Color kSpikeBase{158, 52, 66, 255};
// 加速通道：浅绿色头部到透明尾部渐变。
constexpr Color kAccelLaneHead{158, 240, 190, 200};
constexpr Color kAccelLaneTail{158, 240, 190, 0};
// 滑冰地形：冰蓝底色 + 深蓝边 + 白色高光；蜂蜜地形：琥珀色底 + 深褐边与滴落圆点。
constexpr Color kIceBody{168, 226, 252, 235};
constexpr Color kIceEdge{76, 158, 222, 255};
constexpr Color kIceGlint{245, 253, 255, 225};
constexpr Color kHoneyBody{246, 178, 38, 245};
constexpr Color kHoneyEdge{178, 102, 12, 255};
constexpr Color kHoneyGloss{255, 224, 132, 235};
// 虫洞：黑色内部 + 彩色外框，同对的虫洞共用颜色。
constexpr Color kWormholeInner{8, 10, 14, 255};
constexpr Color kWormholeFrames[] = {
    {86, 204, 255, 255},  {190, 128, 255, 255}, {255, 198, 86, 255},
    {112, 232, 148, 255}, {255, 124, 176, 255}, {255, 150, 90, 255},
};
constexpr Color kTextPrimary{36, 48, 68, 255};
constexpr Color kTextSecondary{90, 106, 132, 255};

// D7 血条：红色为底，绿色为当前血量线条；满血时绿色完全覆盖红色。
constexpr Color kHealthRed{222, 72, 82, 255};
constexpr Color kHealthGreen{64, 190, 108, 255};
constexpr float kHealthBarWidth = 42.0f; // 世界单位
constexpr float kHealthBarHeight = 4.0f;
constexpr float kOverheadBaseOffset = 12.0f; // 头顶基准位置（与既有蓄力条一致）
constexpr float kOverheadStackGap = 12.0f;   // 血条显示时，把蓄力条再往上错开

// --- D9 右下角技能 HUD 配色与尺寸（逻辑像素，绘制时乘以 uiScale） ---
constexpr Color kSkillRimReady{78, 205, 255, 255};        // 可用：高亮冰蓝外环
constexpr Color kSkillRimCooling{116, 130, 150, 255};    // 冷却/施放占用：灰蓝外环
constexpr Color kSkillRimDisabled{94, 103, 116, 255};    // 武器无技能或死亡：灰外环
constexpr Color kSkillPlate{30, 43, 62, 255};            // 徽章深色底盘
constexpr Color kSkillPlateDisabled{52, 60, 71, 255};    // 不可用时的暗灰底盘
constexpr Color kSkillIconReady{236, 248, 255, 255};     // 可用图标：近白冷色
constexpr Color kSkillIconCooling{190, 206, 224, 255};   // 冷却中图标
constexpr Color kSkillIconDisabled{130, 140, 154, 255};  // 不可用图标
constexpr Color kSkillCooldownGray{108, 116, 128, 190};  // 叠在图标上的半透明灰色冷却扇形
constexpr Color kSkillPillReady{78, 205, 255, 255};      // 可用按键标签底色
constexpr Color kSkillPillMuted{82, 96, 114, 255};       // 冷却/不可用按键标签底色
constexpr Color kSkillPillTextReady{15, 29, 45, 255};    // 可用按键文字
constexpr Color kSkillPillTextMuted{226, 234, 244, 255}; // 冷却/不可用按键文字
constexpr int kSkillCrescentSegments = 16;               // 新月图标弧线分段数
constexpr float kSkillSmallRadius = 32.0f;               // 小技能圆形半径（逻辑像素）
constexpr float kSkillUltimateRadius = 40.0f;            // 大招圆形半径（逻辑像素）
constexpr float kSkillBadgeGap = 18.0f;                  // 两个圆形徽章之间的间距
constexpr float kSkillScreenMargin = 24.0f;              // 距屏幕右/下边缘的留白
constexpr float kSkillPillHeight = 21.0f;                // 按键标签高度
constexpr float kSkillPillGap = 7.0f;                    // 圆形徽章与按键标签的间距

// 以 arcCenter 为弧心绘制一枚向右、两端收尖的新月形图标（使用屏幕坐标）。
void DrawCrescentMark(Vector2 arcCenter, float outerRadius, float innerRadius, float halfAngle,
                      Color color) {
    Vector2 strip[(kSkillCrescentSegments + 1) * 2];
    for (int i = 0; i <= kSkillCrescentSegments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kSkillCrescentSegments);
        const float theta = -halfAngle + 2.0f * halfAngle * u;
        const float taper = std::sin(kPi * u); // 两端收尖、中部最厚
        const float rInner = outerRadius - (outerRadius - innerRadius) * taper;
        const float cs = std::cos(theta);
        const float sn = std::sin(theta);
        // 屏幕坐标 Y 向下，按外弧在前/内弧在后的顺序组成逆时针三角带（匹配 raylib 背面剔除）。
        strip[i * 2] = {arcCenter.x + cs * outerRadius, arcCenter.y + sn * outerRadius};
        strip[i * 2 + 1] = {arcCenter.x + cs * rInner, arcCenter.y + sn * rInner};
    }
    DrawTriangleStrip(strip, (kSkillCrescentSegments + 1) * 2, color);
}

// 四角星点（小技能图标左侧的速度/能量点缀）。
void DrawFourPointSpark(Vector2 center, float outerRadius, float innerRadius, Color color) {
    Vector2 points[9];
    points[0] = center;
    for (int i = 0; i < 8; ++i) {
        const float angle = -kPi * 0.5f - static_cast<float>(i) * (kPi * 0.25f);
        const float r = ((i & 1) == 0) ? outerRadius : innerRadius;
        points[i + 1] = {center.x + std::cos(angle) * r, center.y + std::sin(angle) * r};
    }
    DrawTriangleFan(points, 9, color);
}

// 小技能图标：单枚向右的新月斩击 + 星点（与三重新月大招统一为一套弧形语言）。
void DrawSmallSkillIcon(Vector2 center, float radius, Color color) {
    const Vector2 arcCenter{center.x - radius * 0.62f, center.y};
    DrawCrescentMark(arcCenter, radius * 0.80f, radius * 0.50f, 1.0f, color);
    DrawFourPointSpark({center.x - radius * 0.43f, center.y}, radius * 0.15f, radius * 0.05f,
                       color);
}

// 大招图标：三道同心向右的新月冲击波。
void DrawUltimateSkillIcon(Vector2 center, float radius, Color color) {
    const Vector2 arcCenter{center.x - radius * 0.54f, center.y};
    constexpr float kHalfAngle = 0.95f;
    constexpr float kOuterRatios[3] = {0.86f, 0.62f, 0.38f}; // 外/中/内三道新月的半径比例
    for (int i = 0; i < 3; ++i) {
        const float outerRadius = radius * kOuterRatios[i];
        const float innerRadius = outerRadius - radius * 0.13f;
        DrawCrescentMark(arcCenter, outerRadius, innerRadius, kHalfAngle, color);
    }
}

// 绘制一个圆形技能徽章：外环 + 深色圆盘 + 统一风格图标 + 灰色半透明扇形冷却面板。
void DrawSkillBadge(Vector2 center, float radius, bool alive, bool ready,
                    float cooldownRatio, bool ultimate, float scale) {
    const bool enabled = alive;
    const bool cooling = enabled && cooldownRatio > 0.001f;
    const Color rimColor =
        !enabled ? kSkillRimDisabled : (ready ? kSkillRimReady : kSkillRimCooling);
    const Color plateColor = enabled ? kSkillPlate : kSkillPlateDisabled;
    const Color iconColor =
        !enabled ? kSkillIconDisabled : (ready ? kSkillIconReady : kSkillIconCooling);

    // 可用时加一圈淡淡的冰蓝光晕，便于一眼分辨技能已就绪。
    if (ready) {
        DrawFilledCircle(center, radius + 3.5f * scale, Color{78, 205, 255, 48});
    }
    // 轻微投影与圆形边框/底盘。
    DrawFilledCircle({center.x, center.y + 3.0f * scale}, radius + 1.0f * scale,
                Color{18, 28, 44, 60});
    DrawFilledCircle(center, radius, rimColor);
    const float plateRadius = radius - 3.5f * scale;
    DrawFilledCircle(center, plateRadius, plateColor);
    // 左上角细高光弧，增加徽章层次。
    DrawRing(center, plateRadius * 0.74f, plateRadius * 0.79f, 205.0f, 252.0f, 12,
             Color{255, 255, 255, static_cast<unsigned char>(enabled ? 26 : 14)});

    if (ultimate) {
        DrawUltimateSkillIcon(center, radius, iconColor);
    } else {
        DrawSmallSkillIcon(center, radius, iconColor);
    }

    // 冷却扇形叠在图标之上：从正上方开始顺时针覆盖“剩余冷却比例”对应的扇区。
    if (cooling) {
        const float frac = Clamp(cooldownRatio, 0.0f, 1.0f);
        if (frac >= 0.9995f) {
            DrawFilledCircle(center, plateRadius, kSkillCooldownGray);
        } else if (frac > 0.0005f) {
            DrawCircleSector(center, plateRadius, -90.0f, -90.0f + 360.0f * frac, 56,
                             kSkillCooldownGray);
        }
    }
}

// 绘制徽章下方的按键标签（M / Space）。
void DrawSkillKeyPill(float centerX, float centerY, const char* label, bool ready, float scale) {
    const int fontSize = std::max(10, static_cast<int>(std::lround(13.0f * scale)));
    const int textW = release_ui::MeasureLocalizedText(label, fontSize);
    const float height = kSkillPillHeight * scale;
    const float width =
        std::max(30.0f * scale, static_cast<float>(textW) + 18.0f * scale);
    const Rectangle rec{centerX - width * 0.5f, centerY - height * 0.5f, width, height};
    DrawRectangleRounded(rec, 0.5f, 12, ready ? kSkillPillReady : kSkillPillMuted);
    const int tx = static_cast<int>(std::lround(centerX - static_cast<float>(textW) * 0.5f));
    const int ty =
        static_cast<int>(std::lround(centerY - static_cast<float>(fontSize) * 0.5f + 1.0f * scale));
    release_ui::DrawLocalizedText(label, tx, ty, fontSize,
                                  ready ? kSkillPillTextReady : kSkillPillTextMuted);
}

// 右下角技能 UI：小技能（M）在左，大招（Space）在右，底边对齐。
void DrawSkillHud(const HudInfo& hud, const Camera& cam, float scale) {
    const float screenW = static_cast<float>(cam.screenW);
    const float screenH = static_cast<float>(cam.screenH);
    const float radiusSmall = kSkillSmallRadius * scale;
    const float radiusUlt = kSkillUltimateRadius * scale;
    const float gap = kSkillBadgeGap * scale;
    const float margin = kSkillScreenMargin * scale;
    const float pillHeight = kSkillPillHeight * scale;
    const float pillGap = kSkillPillGap * scale;

    const float ultCenterX = screenW - margin - radiusUlt;
    const float smallCenterX = ultCenterX - radiusUlt - gap - radiusSmall;
    const float circleBottom = screenH - margin - pillHeight - pillGap;
    const Vector2 smallCenter{smallCenterX, circleBottom - radiusSmall};
    const Vector2 ultCenter{ultCenterX, circleBottom - radiusUlt};

    const float smallRatio =
        (hud.smallCooldownTotal > 0)
            ? Clamp(static_cast<float>(hud.smallCooldown) /
                        static_cast<float>(hud.smallCooldownTotal),
                    0.0f, 1.0f)
            : 0.0f;
    const float ultRatio =
        (hud.ultimateCooldownTotal > 0)
            ? Clamp(static_cast<float>(hud.ultimateCooldown) /
                        static_cast<float>(hud.ultimateCooldownTotal),
                    0.0f, 1.0f)
            : 0.0f;

    DrawSkillBadge(smallCenter, radiusSmall, hud.playerAlive, hud.smallSkillReady, smallRatio,
                   false, scale);
    DrawSkillBadge(ultCenter, radiusUlt, hud.playerAlive, hud.ultimateReady, ultRatio, true,
                   scale);

    const float pillCenterY = screenH - margin - pillHeight * 0.5f;
    const char* smallLabel =
        (hud.smallSkillKeyLabel != nullptr && hud.smallSkillKeyLabel[0] != '\0')
            ? hud.smallSkillKeyLabel
            : "M";
    const char* ultLabel =
        (hud.ultimateKeyLabel != nullptr && hud.ultimateKeyLabel[0] != '\0')
            ? hud.ultimateKeyLabel
            : "Space";
    DrawSkillKeyPill(smallCenterX, pillCenterY, smallLabel, hud.smallSkillReady, scale);
    DrawSkillKeyPill(ultCenterX, pillCenterY, ultLabel, hud.ultimateReady, scale);
}

} // namespace

void DrawWorld(const World& world, float alpha, const Camera& cam, const WorldRenderStyle* style,
               bool drawMapBoundary) {
    // 背景铺满整个窗口，使边框贴着窗口边缘，而不是在地图范围周围留白。
    const float screenW = static_cast<float>(cam.screenW);
    const float screenH = static_cast<float>(cam.screenH);
    DrawRectangleRec({0.0f, 0.0f, screenW, screenH}, kBackdrop);

    // 实心块与平台都画成完整、无描边的方块；只绘制当前地图宽高内的格子。
    // 同一行内相同类型的连续格子合并成一个矩形，避免每格一次 raylib 绘制调用。
    const int mapW = std::min(std::max(world.map.width, 0), MAP_MAX_W);
    const int mapH = std::min(std::max(world.map.height, 0), MAP_MAX_H);
    for (int ty = 0; ty < mapH; ++ty) {
        int tx = 0;
        while (tx < mapW) {
            const bool solid = world.map.solid[ty][tx] != 0;
            const bool platform = !solid && world.map.oneWay[ty][tx] != 0;
            if (!solid && !platform) {
                ++tx;
                continue;
            }
            int runEnd = tx + 1;
            while (runEnd < mapW) {
                const bool nextSolid = world.map.solid[ty][runEnd] != 0;
                const bool nextPlatform = !nextSolid && world.map.oneWay[ty][runEnd] != 0;
                if (nextSolid != solid || nextPlatform != platform) {
                    break;
                }
                ++runEnd;
            }
            const int runLen = runEnd - tx;
            const sf::Vec2 center = {
                (static_cast<float>(tx) + static_cast<float>(runLen) * 0.5f) *
                    static_cast<float>(TILE_SIZE),
                (static_cast<float>(ty) + 0.5f) * static_cast<float>(TILE_SIZE),
            };
            const Rectangle r =
                WorldRectToScreen(cam, center, static_cast<float>(runLen * TILE_SIZE),
                                  static_cast<float>(TILE_SIZE));
            DrawRectangleRec(r, solid ? kSolidTile : kPlatformTile);
            tx = runEnd;
        }
    }

    // 每帧绘制当前地图的可玩边界：窗口背景与地图背景同色，且窗口宽高比
    // 不总与地图一致，沿地图矩形描边可明确区分地图范围与窗外留白。
    if (drawMapBoundary && mapW > 0 && mapH > 0) {
        const Vector2 mapTopLeft = cam.ToScreen({0.0f, static_cast<float>(mapH * TILE_SIZE)});
        const Rectangle mapRect{mapTopLeft.x, mapTopLeft.y,
                                static_cast<float>(mapW * TILE_SIZE) * cam.zoom,
                                static_cast<float>(mapH * TILE_SIZE) * cam.zoom};
        DrawRectangleLinesEx(mapRect, 3.0f, kMapBoundary);
    }

    const float a = sf::Clamp(alpha, 0.0f, 1.0f);

    // D10 地图交互实体：移动平台/弹簧板/尖刺（位于地形之上、角色之下）。
    for (int ei = 0; ei < world.map.entityCount && ei < MAX_MAP_ENTITIES; ++ei) {
        const sf::MapEntity& entity = world.map.entities[ei];
        if (entity.active == 0) {
            continue;
        }
        const sf::Vec2 mn = sf::Lerp(entity.prevMin, entity.min, a);
        const sf::Vec2 mx = sf::Lerp(entity.prevMax, entity.max, a);
        const sf::Vec2 center{(mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f};
        const float w = mx.x - mn.x;
        const float h = mx.y - mn.y;
        if (w <= 0.0f || h <= 0.0f) {
            continue;
        }
        const Rectangle r = WorldRectToScreen(cam, center, w, h);

        // 特殊地形使用真实朝向矩形（绑定旋转板后绕板轴心旋转，而不是撑大 AABB）。
        const float frameAngle = sf::MapEntityPrevVisualAngle(entity) +
                                 (sf::MapEntityVisualAngle(entity) -
                                  sf::MapEntityPrevVisualAngle(entity)) *
                                     a;
        const sf::Vec2 frameCenter = sf::Lerp(sf::MapEntityPrevVisualCenter(entity),
                                              sf::MapEntityVisualCenter(entity), a);
        const sf::Vec2 frameHalf = sf::MapEntityVisualHalfExtents(entity);
        const bool frameUnrotated = (frameAngle == 0.0f);
        const float frameC = frameUnrotated ? 1.0f : std::cos(frameAngle);
        const float frameS = frameUnrotated ? 0.0f : std::sin(frameAngle);
        const float frameHx = frameHalf.x;
        const float frameHy = frameHalf.y;
        auto ToWorld = [&](float lx, float ly) -> sf::Vec2 {
            return {frameCenter.x + frameC * lx - frameS * ly,
                    frameCenter.y + frameS * lx + frameC * ly};
        };
        auto ToScreen = [&](float lx, float ly) -> Vector2 {
            return cam.ToScreen(ToWorld(lx, ly));
        };
        auto DrawQuad = [&](float x0, float y0, float x1, float y1, Color color) {
            const Vector2 p0 = ToScreen(x0, y0);
            const Vector2 p1 = ToScreen(x1, y0);
            const Vector2 p2 = ToScreen(x1, y1);
            const Vector2 p3 = ToScreen(x0, y1);
            DrawTriangleVisible(p0, p1, p2, color);
            DrawTriangleVisible(p0, p2, p3, color);
        };

        if (entity.type == MAP_ENTITY_MOVING_PLATFORM) {
            DrawRectangleRec(r, kMovingPlatform);
            const float surfaceW = std::max(1.0f, 3.0f * cam.zoom);
            sf::Vec2 dir = sf::Normalize(entity.platformDir);
            if (sf::LengthSq(dir) <= 0.5f) {
                dir = {0.0f, 1.0f};
            }
            if (std::fabs(dir.x) > std::fabs(dir.y)) {
                const bool faceLeft = dir.x < 0.0f;
                DrawRectangleRec(
                    {faceLeft ? r.x : r.x + r.width - surfaceW, r.y, surfaceW, r.height},
                    kMovingPlatformTop);
            } else {
                const bool faceUp = dir.y > 0.0f;
                DrawRectangleRec(
                    {r.x, faceUp ? r.y : r.y + r.height - surfaceW, r.width, surfaceW},
                    kMovingPlatformTop);
            }
        } else if (entity.type == MAP_ENTITY_ROTATING_BOARD) {
            const float angle = entity.prevAngle + (entity.angle - entity.prevAngle) * a;
            const sf::Vec2 initialCenter{(entity.baseMin.x + entity.baseMax.x) * 0.5f,
                                         (entity.baseMin.y + entity.baseMax.y) * 0.5f};
            const sf::Vec2 boardCenter = entity.pivot + sf::Rotate(initialCenter - entity.pivot, angle);
            const sf::Vec2 axisX{std::cos(angle), std::sin(angle)};
            const sf::Vec2 axisY{-std::sin(angle), std::cos(angle)};
            const sf::Vec2 hx = axisX * entity.halfExtents.x;
            const sf::Vec2 hy = axisY * entity.halfExtents.y;
            const sf::Vec2 corners[4] = {
                boardCenter - hx - hy,
                boardCenter + hx - hy,
                boardCenter + hx + hy,
                boardCenter - hx + hy,
            };
            Vector2 points[4];
            for (int ci = 0; ci < 4; ++ci) {
                points[ci] = cam.ToScreen(corners[ci]);
            }
            DrawTriangleVisible(points[0], points[1], points[2], kRotatingBoard);
            DrawTriangleVisible(points[0], points[2], points[3], kRotatingBoard);
            // 正面 = 局部 +Y 边（corners[3] -> corners[2]）。
            DrawLineEx(points[3], points[2], std::max(1.0f, 3.0f * cam.zoom), kRotatingBoardTop);
            DrawCircleV(cam.ToScreen(entity.pivot), std::max(2.0f, 2.5f * cam.zoom), kRotatingBoardPivot);
        } else if (entity.type == MAP_ENTITY_SPRING) {
            if (frameHx <= 0.0f || frameHy <= 0.0f) {
                continue;
            }
            sf::Vec2 dir = sf::Normalize(entity.springDir);
            if (sf::LengthSq(dir) <= 0.5f) {
                dir = {0.0f, 1.0f};
            }
            if (frameUnrotated) {
                DrawRectangleRec(r, kSpringBody);
                const float capSize = std::max(1.0f, 3.0f * cam.zoom);
                if (std::fabs(dir.x) > std::fabs(dir.y)) {
                    const bool capLeft = dir.x < 0.0f;
                    DrawRectangleRec({capLeft ? r.x : r.x + r.width - capSize, r.y, capSize,
                                      r.height},
                                     kSpringTop);
                } else {
                    const bool capTop = dir.y > 0.0f;
                    DrawRectangleRec({r.x, capTop ? r.y : r.y + r.height - capSize, r.width,
                                      capSize},
                                     kSpringTop);
                }
                continue;
            }
            DrawQuad(-frameHx, -frameHy, frameHx, frameHy, kSpringBody);
            const float capSize = 3.0f;
            const sf::Vec2 localDir = sf::Rotate(dir, -frameAngle);
            if (std::fabs(localDir.x) > std::fabs(localDir.y)) {
                if (localDir.x < 0.0f) {
                    DrawQuad(-frameHx, -frameHy, -frameHx + capSize, frameHy, kSpringTop);
                } else {
                    DrawQuad(frameHx - capSize, -frameHy, frameHx, frameHy, kSpringTop);
                }
            } else {
                if (localDir.y > 0.0f) {
                    DrawQuad(-frameHx, frameHy - capSize, frameHx, frameHy, kSpringTop);
                } else {
                    DrawQuad(-frameHx, -frameHy, frameHx, -frameHy + capSize, kSpringTop);
                }
            }
        } else if (entity.type == MAP_ENTITY_SPIKE) {
            if (frameHx <= 0.0f || frameHy <= 0.0f) {
                continue;
            }
            sf::Vec2 dir = sf::Normalize(entity.spikeDir);
            if (sf::LengthSq(dir) <= 0.5f) {
                dir = {0.0f, 1.0f};
            }
            if (frameUnrotated) {
                if (std::fabs(dir.x) > std::fabs(dir.y)) {
                    // 朝左/朝右：竖向排列锯齿，底座在朝向的反侧。
                    const bool pointLeft = dir.x < 0.0f;
                    const float baseW = r.width * 0.42f;
                    const float baseX = pointLeft ? r.x + r.width - baseW : r.x;
                    const float baseEdgeX = pointLeft ? baseX : baseX + baseW;
                    const float tipX = pointLeft ? r.x : r.x + r.width;
                    DrawRectangleRec({baseX, r.y, baseW, r.height}, kSpikeBase);
                    const int teeth = std::max(1, static_cast<int>(std::lround(h / 10.0f)));
                    for (int t = 0; t < teeth; ++t) {
                        const float y0 = r.y + r.height * static_cast<float>(t) /
                                                   static_cast<float>(teeth);
                        const float y1 = r.y + r.height * static_cast<float>(t + 1) /
                                                   static_cast<float>(teeth);
                        const float mid = (y0 + y1) * 0.5f;
                        DrawTriangleVisible({tipX, mid}, {baseEdgeX, y0}, {baseEdgeX, y1},
                                            kSpikeBody);
                    }
                } else {
                    // 朝上/朝下：横向排列锯齿，底座在朝向的反侧。
                    const bool pointUp = dir.y > 0.0f;
                    const float baseH = r.height * 0.42f;
                    const float baseY = pointUp ? r.y + r.height - baseH : r.y;
                    const float baseEdgeY = pointUp ? baseY : baseY + baseH;
                    const float tipY = pointUp ? r.y : r.y + r.height;
                    DrawRectangleRec({r.x, baseY, r.width, baseH}, kSpikeBase);
                    const int teeth = std::max(1, static_cast<int>(std::lround(w / 10.0f)));
                    for (int t = 0; t < teeth; ++t) {
                        const float x0 = r.x + r.width * static_cast<float>(t) /
                                                   static_cast<float>(teeth);
                        const float x1 = r.x + r.width * static_cast<float>(t + 1) /
                                                   static_cast<float>(teeth);
                        const float mid = (x0 + x1) * 0.5f;
                        DrawTriangleVisible({mid, tipY}, {x0, baseEdgeY}, {x1, baseEdgeY},
                                            kSpikeBody);
                    }
                }
                continue;
            }
            const sf::Vec2 localDir = sf::Rotate(dir, -frameAngle);
            if (std::fabs(localDir.x) > std::fabs(localDir.y)) {
                // 朝左/朝右：竖向排列锯齿，底座在朝向的反侧。
                const bool pointLeft = localDir.x < 0.0f;
                const float baseW = frameHx * 2.0f * 0.42f;
                const float baseX = pointLeft ? frameHx - baseW : -frameHx;
                const float baseEdgeX = pointLeft ? baseX : baseX + baseW;
                const float tipX = pointLeft ? -frameHx : frameHx;
                DrawQuad(baseX, -frameHy, baseX + baseW, frameHy, kSpikeBase);
                const int teeth = std::max(1, static_cast<int>(std::lround((frameHy * 2.0f) / 10.0f)));
                for (int t = 0; t < teeth; ++t) {
                    const float y0 =
                        -frameHy + frameHy * 2.0f * static_cast<float>(t) / static_cast<float>(teeth);
                    const float y1 = -frameHy + frameHy * 2.0f * static_cast<float>(t + 1) /
                                                   static_cast<float>(teeth);
                    const float mid = (y0 + y1) * 0.5f;
                    DrawTriangleVisible(ToScreen(tipX, mid), ToScreen(baseEdgeX, y0),
                                        ToScreen(baseEdgeX, y1), kSpikeBody);
                }
            } else {
                // 朝上/朝下：横向排列锯齿，底座在朝向的反侧。
                const bool pointUp = localDir.y > 0.0f;
                const float baseH = frameHy * 2.0f * 0.42f;
                const float baseY = pointUp ? -frameHy : frameHy - baseH;
                const float baseEdgeY = pointUp ? baseY + baseH : baseY;
                const float tipY = pointUp ? frameHy : -frameHy;
                DrawQuad(-frameHx, baseY, frameHx, baseY + baseH, kSpikeBase);
                const int teeth = std::max(1, static_cast<int>(std::lround((frameHx * 2.0f) / 10.0f)));
                for (int t = 0; t < teeth; ++t) {
                    const float x0 =
                        -frameHx + frameHx * 2.0f * static_cast<float>(t) / static_cast<float>(teeth);
                    const float x1 = -frameHx + frameHx * 2.0f * static_cast<float>(t + 1) /
                                                   static_cast<float>(teeth);
                    const float mid = (x0 + x1) * 0.5f;
                    DrawTriangleVisible(ToScreen(mid, tipY), ToScreen(x0, baseEdgeY),
                                        ToScreen(x1, baseEdgeY), kSpikeBody);
                }
            }
        } else if (entity.type == MAP_ENTITY_ICE || entity.type == MAP_ENTITY_HONEY) {
            if (frameHx <= 0.0f || frameHy <= 0.0f) {
                continue;
            }
            const bool isIce = entity.type == MAP_ENTITY_ICE;
            sf::Vec2 dir = sf::Normalize(entity.attachBaseDir);
            if (sf::LengthSq(dir) <= 0.5f) {
                dir = (frameHx >= frameHy) ? sf::Vec2{0.0f, 1.0f} : sf::Vec2{-1.0f, 0.0f};
            }
            const sf::Vec2 localDir = sf::Rotate(dir, -frameAngle);
            const bool verticalStrip = frameHy > frameHx;
            DrawQuad(-frameHx, -frameHy, frameHx, frameHy, isIce ? kIceBody : kHoneyBody);
            // 贴附面（朝外一侧）加一条高对比边，便于看清四向朝向。
            const float edge = 2.5f;
            if (verticalStrip) {
                const bool faceLeft = localDir.x < 0.0f;
                const float ex0 = faceLeft ? -frameHx : frameHx - edge;
                DrawQuad(ex0, -frameHy, ex0 + edge, frameHy, isIce ? kIceEdge : kHoneyEdge);
            } else {
                const bool faceUp = localDir.y >= 0.0f;
                const float ey0 = faceUp ? frameHy - edge : -frameHy;
                DrawQuad(-frameHx, ey0, frameHx, ey0 + edge, isIce ? kIceEdge : kHoneyEdge);
            }
            // 沿长轴绘制装饰：滑冰地形画斜向反光条，蜂蜜地形画黏稠滴落圆点。
            const float longHalf = verticalStrip ? frameHy : frameHx;
            const float thick = verticalStrip ? frameHx : frameHy;
            constexpr int kMarks = 4;
            for (int m = 0; m < kMarks; ++m) {
                const float u = (static_cast<float>(m) + 0.5f) / static_cast<float>(kMarks);
                const float along = -longHalf + longHalf * 2.0f * u;
                if (isIce) {
                    const float glintHalf = std::max(0.8f, longHalf * 0.10f);
                    const float glintW = std::max(0.8f, thick * 0.16f);
                    if (verticalStrip) {
                        DrawQuad(-glintW, along - glintHalf, glintW, along + glintHalf, kIceGlint);
                    } else {
                        DrawQuad(along - glintHalf, -glintW, along + glintHalf, glintW, kIceGlint);
                    }
                } else {
                    const float outOffset = thick * 0.28f * (verticalStrip ? (localDir.x < 0.0f ? -1.0f : 1.0f)
                                                                             : (localDir.y >= 0.0f ? 1.0f : -1.0f));
                    const float markR = std::max(1.2f, std::min(thick * 0.28f, 3.2f));
                    const Vector2 c = verticalStrip ? ToScreen(outOffset, along) : ToScreen(along, outOffset);
                    DrawCircleV(c, std::max(1.0f, markR * cam.zoom), kHoneyGloss);
                }
            }
        } else if (entity.type == MAP_ENTITY_ACCEL_LANE) {
            if (frameHx <= 0.0f || frameHy <= 0.0f) {
                continue;
            }
            sf::Vec2 dir = sf::Normalize(entity.accelDir);
            if (sf::LengthSq(dir) <= 0.5f) {
                dir = (frameHx >= frameHy) ? sf::Vec2{1.0f, 0.0f} : sf::Vec2{0.0f, 1.0f};
            }
            if (frameUnrotated) {
                const int rx = static_cast<int>(std::lround(r.x));
                const int ry = static_cast<int>(std::lround(r.y));
                const int rw = std::max(1, static_cast<int>(std::lround(r.width)));
                const int rh = std::max(1, static_cast<int>(std::lround(r.height)));
                if (std::fabs(dir.x) >= std::fabs(dir.y)) {
                    const Color left = (dir.x >= 0.0f) ? kAccelLaneTail : kAccelLaneHead;
                    const Color right = (dir.x >= 0.0f) ? kAccelLaneHead : kAccelLaneTail;
                    DrawRectangleGradientH(rx, ry, rw, rh, left, right);
                } else {
                    const Color top = (dir.y > 0.0f) ? kAccelLaneHead : kAccelLaneTail;
                    const Color bottom = (dir.y > 0.0f) ? kAccelLaneTail : kAccelLaneHead;
                    DrawRectangleGradientV(rx, ry, rw, rh, top, bottom);
                }
                continue;
            }
            const sf::Vec2 localDir = sf::Rotate(dir, -frameAngle);
            constexpr int kSegments = 28;
            if (std::fabs(localDir.x) >= std::fabs(localDir.y)) {
                const float sign = localDir.x >= 0.0f ? 1.0f : -1.0f;
                const float tailX = -sign * frameHx;
                const float headX = sign * frameHx;
                for (int i = 0; i < kSegments; ++i) {
                    const float t0 = static_cast<float>(i) / static_cast<float>(kSegments);
                    const float t1 = static_cast<float>(i + 1) / static_cast<float>(kSegments);
                    const float xa = tailX + (headX - tailX) * t0;
                    const float xb = tailX + (headX - tailX) * t1;
                    const Color color =
                        LerpEntityColor(kAccelLaneTail, kAccelLaneHead, (t0 + t1) * 0.5f);
                    DrawQuad(std::min(xa, xb), -frameHy, std::max(xa, xb), frameHy, color);
                }
            } else {
                const float sign = localDir.y > 0.0f ? 1.0f : -1.0f;
                const float tailY = -sign * frameHy;
                const float headY = sign * frameHy;
                for (int i = 0; i < kSegments; ++i) {
                    const float t0 = static_cast<float>(i) / static_cast<float>(kSegments);
                    const float t1 = static_cast<float>(i + 1) / static_cast<float>(kSegments);
                    const float ya = tailY + (headY - tailY) * t0;
                    const float yb = tailY + (headY - tailY) * t1;
                    const Color color =
                        LerpEntityColor(kAccelLaneTail, kAccelLaneHead, (t0 + t1) * 0.5f);
                    DrawQuad(-frameHx, std::min(ya, yb), frameHx, std::max(ya, yb), color);
                }
            }
        } else if (entity.type == MAP_ENTITY_WORMHOLE) {
            if (frameHx <= 0.0f || frameHy <= 0.0f) {
                continue;
            }
            const int pairIndex = entity.wormholePair > 0 ? entity.wormholePair - 1 : ei / 2;
            constexpr int kFrameCount =
                static_cast<int>(sizeof(kWormholeFrames) / sizeof(kWormholeFrames[0]));
            const Color frame = kWormholeFrames[pairIndex % kFrameCount];
            if (frameUnrotated) {
                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                const float rx = std::max(2.0f, r.width * 0.5f);
                const float ry = std::max(2.0f, r.height * 0.5f);
                DrawEllipse(static_cast<int>(std::lround(cx)), static_cast<int>(std::lround(cy)), rx,
                            ry, frame);
                DrawEllipse(static_cast<int>(std::lround(cx)), static_cast<int>(std::lround(cy)),
                            rx * 0.72f, ry * 0.72f, kWormholeInner);
                DrawEllipseLines(static_cast<int>(std::lround(cx)), static_cast<int>(std::lround(cy)),
                                 rx, ry, Color{255, 255, 255, 90});
                continue;
            }
            const float rx = std::max(2.0f, frameHx);
            const float ry = std::max(2.0f, frameHy);
            constexpr int kSides = 32;
            static const RenderUnitCircle32 kUnitCircle;
            auto FillEllipse = [&](float ex, float ey, Color color) {
                const Vector2 c = ToScreen(0.0f, 0.0f);
                Vector2 prev = ToScreen(ex, 0.0f);
                for (int i = 1; i <= kSides; ++i) {
                    const sf::Vec2 unit = kUnitCircle.points[i % kSides];
                    const Vector2 next = ToScreen(ex * unit.x, ey * unit.y);
                    DrawTriangleVisible(c, prev, next, color);
                    prev = next;
                }
            };
            FillEllipse(rx, ry, frame);
            FillEllipse(rx * 0.72f, ry * 0.72f, kWormholeInner);
            const Color outline{255, 255, 255, 90};
            Vector2 prev = ToScreen(rx, 0.0f);
            for (int i = 1; i <= kSides; ++i) {
                const sf::Vec2 unit = kUnitCircle.points[i % kSides];
                const Vector2 next = ToScreen(rx * unit.x, ry * unit.y);
                DrawLineEx(prev, next, 1.0f, outline);
                prev = next;
            }
        }
    }

    // 阵亡玩家作为旁观者时可以看到隐身的存活角色，以半透明形式呈现。
    const bool viewerIsDead =
        style != nullptr && style->viewerActor >= 0 && style->viewerActor < MAX_ACTORS &&
        world.actors[style->viewerActor].active != 0 &&
        world.actors[style->viewerActor].dead != 0;
    auto ActorHiddenForViewer = [&](int actorIndex) {
        if (!sf::IsActorInvisible(world, actorIndex)) {
            return false;
        }
        if (viewerIsDead) {
            return false;
        }
        return style == nullptr || style->viewerActor != actorIndex;
    };
    auto ApplyInvisibilityFade = [&](int actorIndex, StickmanLook look) {
        if (!sf::IsActorInvisible(world, actorIndex) || style == nullptr) {
            return look;
        }
        const bool isSelf = style->viewerActor == actorIndex;
        if (!isSelf && !viewerIsDead) {
            return look;
        }
        // 自己或阵亡旁观者看到隐身角色时身体半透明，提示其处于隐身状态。
        look.body.a = static_cast<unsigned char>((static_cast<int>(look.body.a) * 120) / 255);
        look.accent.a = static_cast<unsigned char>((static_cast<int>(look.accent.a) * 120) / 255);
        return look;
    };

    for (int i = 0; i < MAX_ACTORS; ++i) {
        const sf::Actor& actor = world.actors[i];
        if (actor.active == 0) {
            continue;
        }
        // 瞒天过海：其他隐身角色的身体与手持武器不绘制，本地观察者始终可见；
        // 技能实体仍由下方统一绘制。
        if (ActorHiddenForViewer(i)) {
            continue;
        }

        if (style != nullptr && style->highlightActor == i && style->highlightStrength > 0.0f &&
            actor.dead == 0) {
            DrawHighlightAura(world, actor, a, cam, style->highlightColor, style->highlightStrength);
        }

        // Stickman body (IK legs / ragdoll after death).
        if (style != nullptr && (style->overrideActorColor[i] || style->overrideActorHeadgear[i])) {
            StickmanLook look = MatchStickmanLook(world, i);
            if (style->overrideActorColor[i]) {
                look.body = style->actorColors[i];
            }
            if (style->overrideActorHeadgear[i]) {
                look.headgear = style->actorHeadgear[i];
            }
            look = ApplyInvisibilityFade(i, look);
            DrawStickmanWithLook(world, actor, a, cam, look);
        } else {
            StickmanLook look = ApplyInvisibilityFade(i, MatchStickmanLook(world, i));
            DrawStickmanWithLook(world, actor, a, cam, look);
        }
    }

    // D9 技能实体绘制在人物之上、头顶状态条之下。
    DrawSkillEntities(world, a, cam, style);

    // 头顶状态条在人物之后绘制：血条只在最近 1 秒内受过伤时显示；
    // 与起跳蓄力条上下错开（血条贴近头顶，蓄力条在血条上方）。
    for (int i = 0; i < MAX_ACTORS; ++i) {
        const sf::Actor& actor = world.actors[i];
        if (actor.active == 0 || ActorHiddenForViewer(i)) {
            continue;
        }

        const sf::Vec2 p = sf::Lerp(actor.prevPos, actor.pos, a);
        const bool showHealth = actor.lastHurtTick >= 0 &&
                                (world.tick - actor.lastHurtTick) <= HP_BAR_VISIBLE_TICKS;

        if (showHealth) {
            sf::Vec2 healthCenterWorld{};
            if (actor.dead != 0) {
                sf::StickSkeleton skel{};
                sf::SolveRagdollSkeleton(actor.ragdoll, a, skel);
                // 断头/断肢时血条锚在躯干上，不跟着飞出去的头或手脚移动。
                const uint8_t severed = actor.ragdoll.severedMask;
                float top = std::max(skel.neck.y, skel.hip.y) + 8.0f;
                if ((severed & sf::RAGDOLL_SEVER_ARM_L) == 0) {
                    top = std::max({top, skel.elbowL.y, skel.handL.y});
                }
                if ((severed & sf::RAGDOLL_SEVER_ARM_R) == 0) {
                    top = std::max({top, skel.elbowR.y, skel.handR.y});
                }
                if ((severed & sf::RAGDOLL_SEVER_LEG_L) == 0) {
                    top = std::max({top, skel.kneeL.y, skel.footL.y});
                }
                if ((severed & sf::RAGDOLL_SEVER_LEG_R) == 0) {
                    top = std::max({top, skel.kneeR.y, skel.footR.y});
                }
                float centerX = skel.hip.x;
                if (actor.ragdoll.headDetached == 0) {
                    top = std::max(top, skel.head.y + world.tune.headRadius + 8.0f);
                    centerX = (skel.head.x + skel.hip.x) * 0.5f;
                }
                healthCenterWorld = {centerX, top};
            } else {
                healthCenterWorld = {p.x, p.y + ACTOR_HALF_H + kOverheadBaseOffset};
            }

            const Vector2 center = cam.ToScreen(healthCenterWorld);
            const float barW = kHealthBarWidth * cam.zoom;
            const float barH = kHealthBarHeight * cam.zoom;
            const Rectangle background = {center.x - barW * 0.5f, center.y - barH * 0.5f, barW,
                                          barH};
            DrawRectangleRec(background, kHealthRed);

            const float ratio = (actor.maxHp > 0)
                                    ? sf::Clamp(static_cast<float>(actor.hp) /
                                                    static_cast<float>(actor.maxHp),
                                                0.0f, 1.0f)
                                    : 0.0f;
            if (ratio > 0.0f) {
                const float fillW = (ratio >= 1.0f) ? barW : barW * ratio;
                DrawRectangleRec({background.x, background.y, fillW, barH}, kHealthGreen);
            }
        }

        // 蓄力时在头顶显示白色进度条；血条显示时抬高一层避免重叠。
        if (actor.dead == 0 && actor.jumpCharge > 0) {
            const float ratio = static_cast<float>(actor.jumpCharge) / static_cast<float>(JUMP_CHARGE_TICKS);
            const float chargeOffset =
                kOverheadBaseOffset + (showHealth ? kOverheadStackGap : 0.0f);
            const Vector2 barCenter = cam.ToScreen({p.x, p.y + ACTOR_HALF_H + chargeOffset});
            const float barW = 48.0f * cam.zoom;
            const float barH = 6.0f * cam.zoom;
            const Rectangle track = {barCenter.x - barW * 0.5f, barCenter.y - barH * 0.5f, barW, barH};
            DrawRectangleRec(track, Color{210, 220, 235, 255});
            DrawRectangleRec({track.x, track.y, track.width * ratio, track.height}, Color{255, 255, 255, 255});
        }
    }

    if (style != nullptr && style->highlightActor >= 0 && style->highlightActor < MAX_ACTORS &&
        style->highlightStrength > 0.0f) {
        const Actor& actor = world.actors[style->highlightActor];
        if (actor.active != 0 && actor.dead == 0 && !ActorHiddenForViewer(style->highlightActor)) {
            DrawHighlightMarker(world, actor, a, cam, style->highlightColor, style->highlightStrength);
        }
    }
}

void DrawCrownOverhead(const World& world, int actorIndex, float alpha, const Camera& cam) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return;
    }
    const sf::Actor& actor = world.actors[actorIndex];
    if (actor.active == 0 || actor.dead != 0) {
        return;
    }
    sf::StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(world, actor, alpha, skel);
    const float headRadius = std::max(1.0f, world.tune.headRadius);
    const Vector2 center = cam.ToScreen({skel.head.x, skel.head.y + headRadius + 8.0f});
    const float crownW = std::max(16.0f, headRadius * 2.3f * cam.zoom);
    const float crownH = std::max(8.0f, headRadius * 1.15f * cam.zoom);
    const float halfW = crownW * 0.5f;
    const float baseTop = center.y - crownH * 0.42f;
    const Color gold{255, 198, 52, 255};
    const Color goldDark{176, 118, 16, 255};
    const Color gem{78, 190, 255, 255};

    // Base band.
    DrawRectangleRec({center.x - halfW, baseTop, crownW, crownH * 0.42f}, goldDark);
    DrawRectangleRec({center.x - halfW + 1.5f * cam.zoom, baseTop + 1.5f * cam.zoom,
                      crownW - 3.0f * cam.zoom, crownH * 0.42f - 3.0f * cam.zoom},
                     gold);

    // Three spikes (left, center taller, right).
    auto Spike = [&](float xBase, float halfSpike, float tipX, float tipY) {
        const float y0 = baseTop;
        DrawTriangleVisible({tipX, tipY}, {xBase - halfSpike, y0}, {xBase + halfSpike, y0}, gold);
    };
    const float spikeHalf = crownW / 6.0f;
    Spike(center.x - halfW + spikeHalf, spikeHalf, center.x - halfW + spikeHalf * 1.2f,
          baseTop - crownH * 0.62f);
    Spike(center.x, spikeHalf, center.x, baseTop - crownH * 1.05f);
    Spike(center.x + halfW - spikeHalf, spikeHalf, center.x + halfW - spikeHalf * 1.2f,
          baseTop - crownH * 0.62f);

    // Jewels on the band.
    const float gemR = std::max(1.2f, crownH * 0.10f);
    const float gemY = baseTop + crownH * 0.21f;
    DrawFilledCircle({center.x - halfW * 0.5f, gemY}, gemR, gem);
    DrawFilledCircle({center.x, gemY}, gemR, Color{255, 92, 112, 255});
    DrawFilledCircle({center.x + halfW * 0.5f, gemY}, gemR, gem);
}

void DrawHud(const HudInfo& hud, const Camera& cam, float uiScale) {
    const float s = (uiScale > 0.1f) ? uiScale : 1.0f;
#if defined(SF_DEBUG_UI) && SF_DEBUG_UI
    char line1[160];
    char line2[200];
    char line3[200];

    std::snprintf(line1, sizeof(line1), "StickFight - D3 stickman | FPS %d | tick %d", hud.fps, hud.tick);
    std::snprintf(line2, sizeof(line2),
                  "A/D move  W charge jump  S fast fall  M weapon skill  Space ult");
    std::snprintf(line3, sizeof(line3), "R reset  F1 show/hide ImGui debug panel");

    const int fontSize = std::max(1, static_cast<int>(std::lround(18.0f * s)));
    const int lineH = static_cast<int>(std::lround(23.0f * s));

    const int x = static_cast<int>(std::lround(20.0f * s));
    const int y = static_cast<int>(std::lround(16.0f * s));

    // 无边框/无底框的 HUD 文字，在明亮背景上使用深色。
    DrawText(line1, x, y, fontSize, kTextPrimary);
    DrawText(line2, x, y + lineH, fontSize, kTextSecondary);
    DrawText(line3, x, y + lineH * 2, fontSize, kTextSecondary);
#else
    (void)hud.fps;
    (void)hud.tick;
#endif

    // D9 右下角技能 UI（圆形技能图标 + 灰色半透明扇形冷却面板）。
    DrawSkillHud(hud, cam, s);
}

} // namespace sf::front
