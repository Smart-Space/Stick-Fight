#include <algorithm>

#include "front/weapon/weapon_render.h"

namespace sf::front::weapon {

namespace {

constexpr float kMagnetBaseLength = 40.0f; // U型磁铁设计基准长度（握点到前端磁极）

} // namespace

// U型磁铁：长条形马蹄磁铁，黑色U形磁臂 + 前端一头红一头蓝的磁极。
// 设计坐标原点为握点（U形底部中心），+X 指向磁极开口，+Y 垂直磁铁向上。
void DrawMagnet(const WeaponRenderContext& ctx) {
    if (ctx.cam == nullptr) {
        return;
    }
    const float scale = ctx.length / kMagnetBaseLength;
    const float zoom = ctx.cam->zoom;
    constexpr Color kOutline{6, 7, 9, 255};          // 磁铁最外圈深色描边
    constexpr Color kSteelDark{34, 37, 42, 255};     // 黑色磁臂背光面
    constexpr Color kSteel{18, 19, 22, 255};         // 磁臂主体（黑色）
    constexpr Color kSteelLight{88, 96, 108, 220};   // 磁臂边缘高光
    constexpr Color kPoleRed{218, 46, 54, 255};      // 红色 N 极
    constexpr Color kPoleRedLight{255, 126, 124, 220}; // 红极高光
    constexpr Color kPoleBlue{42, 92, 220, 255};     // 蓝色 S 极
    constexpr Color kPoleBlueLight{116, 176, 255, 220}; // 蓝极高光

    auto bone = [&](float x0, float y0, float x1, float y1, float thickness, Color color) {
        DrawLocalBone(ctx, x0 * scale, y0 * scale, x1 * scale, y1 * scale,
                      std::max(1.0f, thickness * scale * zoom), color);
    };

    // U 形磁臂路径点：上臂前端 -> 上臂后段 -> 底部圆角 -> 下臂后段 -> 下臂前端。
    constexpr float kPathX[8] = {38.0f, 12.0f, 6.2f, 3.6f, 3.6f, 6.2f, 12.0f, 38.0f};
    constexpr float kPathY[8] = {4.4f, 4.4f, 3.3f, 1.6f, -1.6f, -3.3f, -4.4f, -4.4f};

    // 1) 深色外描边：略粗于主体，保证浅色背景与其它武器交叠时轮廓清晰。
    for (int i = 0; i + 1 < 8; ++i) {
        bone(kPathX[i], kPathY[i], kPathX[i + 1], kPathY[i + 1], 6.6f, kOutline);
    }
    // 2) 金属主体：银灰磁臂，背光下半部略暗。
    for (int i = 0; i + 1 < 8; ++i) {
        bone(kPathX[i], kPathY[i], kPathX[i + 1], kPathY[i + 1], 4.7f, kSteel);
    }
    for (int i = 4; i + 1 < 8; ++i) {
        bone(kPathX[i], kPathY[i], kPathX[i + 1], kPathY[i + 1], 2.1f, kSteelDark);
    }
    // 3) 前端红/蓝磁极：两头分色，各占磁臂前段（x 29..38）。
    bone(29.0f, 4.4f, 38.0f, 4.4f, 4.9f, kPoleRed);
    bone(29.0f, -4.4f, 38.0f, -4.4f, 4.9f, kPoleBlue);
    // 磁极与银灰磁臂之间留一道细深色分界环。
    bone(29.0f, 4.4f, 29.0f, 4.4f, 5.1f, kOutline);
    bone(29.0f, -4.4f, 29.0f, -4.4f, 5.1f, kOutline);
    // 4) 高光：上臂/红极上缘与下臂/蓝极外侧的细亮线。
    bone(7.0f, 5.05f, 14.0f, 5.05f, 0.9f, kSteelLight);
    bone(14.0f, 5.05f, 27.0f, 5.05f, 0.9f, kSteelLight);
    bone(30.0f, 5.15f, 36.8f, 5.15f, 0.9f, kPoleRedLight);
    bone(30.0f, -5.15f, 36.8f, -5.15f, 0.9f, kPoleBlueLight);
}

} // namespace sf::front::weapon
