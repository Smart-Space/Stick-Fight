#pragma once

#include <raylib.h>

#include "sim/math.h"

namespace sf::front {

// Render-layer camera. World space is Y-up, screen space is Y-down.
struct Camera {
    float centerX = 0.0f;
    float centerY = 0.0f;
    float zoom = 1.0f;
    int screenW = 1280;
    int screenH = 800;

    void FitWorld(float worldW, float worldH, float padding = 0.97f);
    // 以世界坐标 (centerX, centerY) 为中心，显示至少 viewW x viewH 的世界区域
    // （保持宽高比；窗口比例与视口不同时会在较长轴显示更多内容）。
    void FocusView(float cx, float cy, float viewW, float viewH);

    Vector2 ToScreen(sf::Vec2 world) const;
    float ToScreenX(float worldX) const;
    float ToScreenY(float worldY) const;
};

// 动态视野平滑器：用临界阻尼弹簧跟随目标视野矩形的中心与宽高，
// 避免玩家阵亡、虫洞传送或全员阵亡切换全图视野时画面瞬间跳变。
struct SmoothView {
    float centerX = 0.0f;
    float centerY = 0.0f;
    float viewW = 0.0f;
    float viewH = 0.0f;
    float velCenterX = 0.0f;
    float velCenterY = 0.0f;
    float velViewW = 0.0f;
    float velViewH = 0.0f;
    float prevCx = 0.0f;
    float prevCy = 0.0f;
    float prevW = 0.0f;
    float prevH = 0.0f;
    float settleTimer = 0.0f;
    bool initialized = false;

    void Reset() { initialized = false; }
    // 立即定位到目标视野（用于新的一局/新地图）。
    void Snap(float cx, float cy, float width, float height);
    // 常规移动直接跟随目标视野；仅在检测到目标突变（阵亡/虫洞传送）后
    // 短暂进行平滑过渡。
    void Update(float cx, float cy, float width, float height, float dt);
};

} // namespace sf::front
