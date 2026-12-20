#include <algorithm>
#include <cmath>

#include "front/shapes.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

// 等比缩放颜色明度，保持色相不变（用于纯拟色模式的明暗层次）。
Color ScaleColor(Color c, float mul) {
    auto clampByte = [](float v) {
        return static_cast<unsigned char>(Clamp(v, 0.0f, 255.0f));
    };
    return Color{clampByte(static_cast<float>(c.r) * mul),
                 clampByte(static_cast<float>(c.g) * mul),
                 clampByte(static_cast<float>(c.b) * mul), c.a};
}

// 以 center 为球心画一圈尖刺：先画稍大的深色/暗色底刺作描边，再画主色尖刺。
void DrawSpikes(const Camera& cam, Vec2 center, float radius, float angle, Color edgeColor,
                Color mainColor) {
    constexpr int kSpikeCount = 8; // 一圈 8 根白刺
    for (int i = 0; i < kSpikeCount; ++i) {
        const float theta = angle + kTwoPi * static_cast<float>(i) /
                                        static_cast<float>(kSpikeCount);
        const Vec2 dir{std::cos(theta), std::sin(theta)};
        const Vec2 side{-dir.y, dir.x};
        const Vec2 edgePts[] = {
            center + dir * (radius * 1.50f),
            center + dir * (radius * 0.86f) + side * (radius * 0.34f),
            center + dir * (radius * 0.86f) - side * (radius * 0.34f),
        };
        DrawPolygon(cam, edgePts, 3, edgeColor);
        const Vec2 mainPts[] = {
            center + dir * (radius * 1.37f),
            center + dir * (radius * 0.84f) + side * (radius * 0.24f),
            center + dir * (radius * 0.84f) - side * (radius * 0.24f),
        };
        DrawPolygon(cam, mainPts, 3, mainColor);
    }
}

void DrawCircularPattern(Vector2 centerScreen, float screenR, float angle,
                         Color ringColor, Color innerColor, Color dotColor, Color edgeColor) {
    DrawFilledCircle(centerScreen, screenR * 0.54f, edgeColor);
    DrawFilledCircle(centerScreen, screenR * 0.48f, ringColor);
    DrawFilledCircle(centerScreen, screenR * 0.36f, innerColor);
    DrawFilledCircle(centerScreen, screenR * 0.16f, dotColor);
    // 四个小圆点构成环绕花纹，随锤体一起旋转。
    for (int i = 0; i < 4; ++i) {
        const float theta = angle + kPi * 0.5f * static_cast<float>(i);
        const Vector2 dot{centerScreen.x + std::cos(theta) * screenR * 0.25f,
                          centerScreen.y - std::sin(theta) * screenR * 0.25f};
        DrawFilledCircle(dot, screenR * 0.075f, dotColor);
    }
}

} // namespace

// 流星锤球头：淡黄色球体 + 白色尖刺 + 持有者颜色圆形花纹；
// pureColor=true 用于大招纯拟色形态（球体、尖刺与花纹全部取持有者颜色）。
void DrawMeteorHammerBall(const Camera& cam, Vec2 center, float radius, float angle,
                          Color actorColor, bool pureColor) {
    const float r = std::max(1.5f, radius);
    const float zoom = cam.zoom;
    const Vector2 screen = cam.ToScreen(center);
    const float screenR = r * zoom;

    if (pureColor) {
        const Color shade = ScaleColor(actorColor, 0.76f);
        const Color bright = ScaleColor(actorColor, 1.16f);
        DrawSpikes(cam, center, r, angle, shade, actorColor);
        DrawFilledCircle(screen, screenR * 1.04f, ScaleColor(actorColor, 0.62f)); // 外轮廓
        DrawFilledCircle(screen, screenR, shade);                                  // 球体暗面
        DrawFilledCircle(screen, screenR * 0.92f, actorColor);                     // 球体主色
        // 左上方高光：同色系提亮，不引入其他色相。
        const Vector2 highlight{screen.x - screenR * 0.28f, screen.y - screenR * 0.30f};
        DrawFilledCircle(highlight, screenR * 0.38f, Color{bright.r, bright.g, bright.b, 150});
        // 中心圆形花纹：同样只用持有者颜色系的明暗变化。
        DrawCircularPattern(screen, screenR, angle, ScaleColor(actorColor, 0.72f), bright,
                            ScaleColor(actorColor, 0.70f), ScaleColor(actorColor, 0.58f));
        return;
    }

    constexpr Color kSpikeEdge{78, 72, 54, 150};      // 白刺柔和描边
    constexpr Color kSpikeWhite{250, 250, 246, 255};  // 白色尖刺
    constexpr Color kBallEdge{116, 102, 54, 205};     // 淡黄球体外轮廓
    constexpr Color kBallShade{208, 190, 114, 255};   // 球体暗部
    constexpr Color kBallMain{234, 219, 152, 255};    // 淡黄色球体
    constexpr Color kBallLight{255, 247, 208, 140};   // 球体高光
    constexpr Color kPatternEdge{96, 84, 48, 110};    // 花纹外圈细描边
    constexpr Color kPatternInner{232, 218, 150, 255}; // 花纹内底色（球体淡黄）

    DrawSpikes(cam, center, r, angle, kSpikeEdge, kSpikeWhite);
    DrawFilledCircle(screen, screenR * 1.04f, kBallEdge);
    DrawFilledCircle(screen, screenR, kBallShade);
    DrawFilledCircle(screen, screenR * 0.94f, kBallMain);
    const Vector2 highlight{screen.x - screenR * 0.28f, screen.y - screenR * 0.30f};
    DrawFilledCircle(highlight, screenR * 0.38f, kBallLight);
    DrawCircularPattern(screen, screenR, angle, actorColor, kPatternInner, actorColor,
                        kPatternEdge);
}

// 手持流星锤：深灰细绳/链条 + 淡黄色带白刺球头；握点 (0,0)，+X 指向球头。
// 设计基准长度 42（与 meteor_hammer.json pendulum.length 一致），球头中心在 x=33。
void DrawMeteorHammer(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    constexpr float kBaseLength = 42.0f; // 设计基准长度
    const float scale = ctx.length / kBaseLength;
    const float zoom = ctx.cam->zoom;
    const float ballCx = 33.0f * scale;
    const float ballR = 9.0f * scale;

    // 链条/绳索：先画深色轮廓，再画浅灰主线；握点附近有一段深灰握柄包缠。
    const float ropeEnd = std::max(1.0f, ballCx - ballR * 0.86f);
    DrawLocalBone(ctx, 0.0f, 0.0f, ropeEnd, 0.0f, std::max(2.0f, 3.2f * scale * zoom),
                  Color{58, 62, 68, 235});
    DrawLocalBone(ctx, 0.0f, 0.0f, ropeEnd, 0.0f, std::max(1.0f, 1.5f * scale * zoom),
                  Color{208, 214, 222, 255});
    DrawLocalBone(ctx, 0.0f, 0.0f, std::min(8.0f * scale, ropeEnd), 0.0f,
                  std::max(2.0f, 4.2f * scale * zoom), Color{82, 88, 96, 255});

    const Vec2 ballCenter = WeaponLocalToWorld(ctx, ballCx, 0.0f);
    DrawMeteorHammerBall(*ctx.cam, ballCenter, ballR, ctx.angle, ctx.actorColor, false);
}

} // namespace sf::front::weapon
