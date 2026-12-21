#pragma once

#include <string>

#include <imgui.h>

#include "core/model.h"

namespace sf::maped {

constexpr float kBaseFontSize = 15.0f;

constexpr ImU32 MakeColor(unsigned rgb, unsigned alpha = 255) {
    // 输入 0xRRGGBB；ImGui 的 ImU32 在内存/低位顺序上是 R,G,B,A。
    return static_cast<ImU32>(((rgb >> 16) & 0xFFu) | (((rgb >> 8) & 0xFFu) << 8) | ((rgb & 0xFFu) << 16) |
                              ((alpha & 0xFFu) << 24));
}

namespace theme {

inline constexpr ImU32 kCanvasBg = MakeColor(0xf7faff);
inline constexpr ImU32 kGrid = MakeColor(0xe6edf6);
inline constexpr ImU32 kGridMajor = MakeColor(0xd3deec);
inline constexpr ImU32 kSolid = MakeColor(0x90b6e4);
inline constexpr ImU32 kSolidOutline = MakeColor(0x7aa1d0);
inline constexpr ImU32 kOneWay = MakeColor(0x5cc9b0);
inline constexpr ImU32 kOneWayOutline = MakeColor(0x47b299);
inline constexpr ImU32 kOneWayTop = MakeColor(0xc8f4e8);
inline constexpr ImU32 kSpring = MakeColor(0xe65830);
inline constexpr ImU32 kSpringTop = MakeColor(0x601814);
inline constexpr ImU32 kSpike = MakeColor(0xcd4856);
inline constexpr ImU32 kSpikeBase = MakeColor(0x9e3442);
inline constexpr ImU32 kPlatform = MakeColor(0xf6aa58);
inline constexpr ImU32 kPlatformTop = MakeColor(0xffe0a8);
inline constexpr ImU32 kPlatformPath = MakeColor(0xc28032);
inline constexpr ImU32 kRotatingBoard = MakeColor(0x8b78d6);
inline constexpr ImU32 kRotatingBoardOutline = MakeColor(0x6d5bb8);
inline constexpr ImU32 kRotatingBoardTop = MakeColor(0xe8dcff);
inline constexpr ImU32 kRotatingBoardPivot = MakeColor(0x5b21b6);
inline constexpr ImU32 kSpawn = MakeColor(0xd6453d);
inline constexpr ImU32 kSpawnText = MakeColor(0xffffff);
inline constexpr ImU32 kAccelHead = MakeColor(0x9ef0be);
inline constexpr ImU32 kAccelTail = kCanvasBg;
inline constexpr ImU32 kWormholeFrames[] = {
    MakeColor(0x56ccff), MakeColor(0xbe80ff), MakeColor(0xffc656),
    MakeColor(0x70e894), MakeColor(0xff7cb0), MakeColor(0xff965a),
};
inline constexpr ImU32 kWormholeInner = MakeColor(0x080a0e);
inline constexpr ImU32 kBinding = MakeColor(0xb45309);
inline constexpr ImU32 kPending = MakeColor(0x7c3aed);
inline constexpr ImU32 kSelect = MakeColor(0x2563eb);
inline constexpr ImU32 kUnknown = MakeColor(0x94a3b8);
inline constexpr ImU32 kText = MakeColor(0x334155);
inline constexpr ImU32 kMuted = MakeColor(0x64748b);
inline constexpr ImU32 kSpringLabel = MakeColor(0xfff2e8);
inline constexpr ImU32 kAccelLabel = MakeColor(0x1d6b46);
inline constexpr ImU32 kPlatformLabel = MakeColor(0x7a4310);
inline constexpr ImU32 kWhite = MakeColor(0xffffff);
inline constexpr ImU32 kAccent = MakeColor(0x2563eb);
inline constexpr ImU32 kAccentHover = MakeColor(0x1d4ed8);
inline constexpr ImU32 kAccentActive = MakeColor(0x1e40af);
inline constexpr ImU32 kPanelBg = MakeColor(0xffffff);
inline constexpr ImU32 kAppBg = MakeColor(0xeef3f9);

ImU32 Blend(ImU32 color_a, ImU32 color_b, float t);

} // namespace theme

ImFont* UiNormalFont();
ImFont* UiBoldFont();

// 在 rlImGuiBeginInitImGui / rlImGuiEndInitImGui 之间加载中文字体并设置亮色主题。
bool InitializeEditorImGui(float ui_scale, std::string* error);
void ScaleEditorStyle(float ratio, float new_main_scale);

} // namespace sf::maped
