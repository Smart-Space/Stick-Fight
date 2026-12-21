#include "ui/theme.h"

#include <algorithm>
#include <cmath>

#include "platform/win_util.h"
#include "rlImGui.h"

namespace sf::maped {

namespace {

ImFont* g_normal_font = nullptr;
ImFont* g_bold_font = nullptr;

ImVec4 ToVec4(ImU32 color) {
    return ImGui::ColorConvertU32ToFloat4(color);
}

void ApplyPalette() {
    ImGuiStyle& style = ImGui::GetStyle();
    const ImVec4 accent = ToVec4(theme::kAccent);
    style.Colors[ImGuiCol_Text] = ToVec4(theme::kText);
    style.Colors[ImGuiCol_TextDisabled] = ToVec4(theme::kMuted);
    style.Colors[ImGuiCol_WindowBg] = ToVec4(theme::kAppBg);
    style.Colors[ImGuiCol_ChildBg] = ToVec4(theme::kPanelBg);
    style.Colors[ImGuiCol_PopupBg] = ImVec4(1.0f, 1.0f, 1.0f, 0.99f);
    style.Colors[ImGuiCol_Border] = ToVec4(MakeColor(0xcfdaea));
    style.Colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_FrameBg] = ToVec4(MakeColor(0xf8fafc));
    style.Colors[ImGuiCol_FrameBgHovered] = ToVec4(MakeColor(0xeef4fb));
    style.Colors[ImGuiCol_FrameBgActive] = ToVec4(MakeColor(0xe2ecf8));
    style.Colors[ImGuiCol_TitleBg] = ToVec4(MakeColor(0xe7eef8));
    style.Colors[ImGuiCol_TitleBgActive] = ToVec4(MakeColor(0xdbe7f7));
    style.Colors[ImGuiCol_TitleBgCollapsed] = ToVec4(MakeColor(0xe7eef8));
    style.Colors[ImGuiCol_MenuBarBg] = ToVec4(MakeColor(0xf3f7fc));
    style.Colors[ImGuiCol_ScrollbarBg] = ToVec4(MakeColor(0xf3f6fb));
    style.Colors[ImGuiCol_ScrollbarGrab] = ToVec4(MakeColor(0xcbd5e1));
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = ToVec4(MakeColor(0xa9b8cc));
    style.Colors[ImGuiCol_ScrollbarGrabActive] = ToVec4(MakeColor(0x8296b0));
    style.Colors[ImGuiCol_CheckMark] = accent;
    style.Colors[ImGuiCol_SliderGrab] = accent;
    style.Colors[ImGuiCol_SliderGrabActive] = ToVec4(theme::kAccentActive);
    style.Colors[ImGuiCol_Button] = ToVec4(MakeColor(0xedf3fa));
    style.Colors[ImGuiCol_ButtonHovered] = ToVec4(MakeColor(0xdbe8f7));
    style.Colors[ImGuiCol_ButtonActive] = ToVec4(MakeColor(0xc5daf3));
    style.Colors[ImGuiCol_Header] = ToVec4(MakeColor(0xdbeafe));
    style.Colors[ImGuiCol_HeaderHovered] = ToVec4(MakeColor(0xcfe2fb));
    style.Colors[ImGuiCol_HeaderActive] = ToVec4(MakeColor(0xbfd7f8));
    style.Colors[ImGuiCol_Separator] = ToVec4(theme::kGridMajor);
    style.Colors[ImGuiCol_SeparatorHovered] = ToVec4(MakeColor(0x60a5fa));
    style.Colors[ImGuiCol_SeparatorActive] = accent;
    style.Colors[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripHovered] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_TextSelectedBg] = ToVec4(MakeColor(0xbfdbfe));
    style.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.05f, 0.1f, 0.18f, 0.35f);
    style.Colors[ImGuiCol_NavCursor] = accent;
}

void ApplyMetrics(ImGuiStyle& style) {
    style.WindowPadding = ImVec2(10.0f, 8.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.CellPadding = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize = 14.0f;
    style.GrabMinSize = 10.0f;
    style.WindowRounding = 0.0f;
    style.ChildRounding = 0.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(0.0f, 4.0f);
    style.DisabledAlpha = 0.55f;
}

} // namespace

namespace theme {

ImU32 Blend(ImU32 color_a, ImU32 color_b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const int ar = static_cast<int>(color_a & 0xFF);
    const int ag = static_cast<int>((color_a >> 8) & 0xFF);
    const int ab = static_cast<int>((color_a >> 16) & 0xFF);
    const int aa = static_cast<int>((color_a >> 24) & 0xFF);
    const int br = static_cast<int>(color_b & 0xFF);
    const int bg = static_cast<int>((color_b >> 8) & 0xFF);
    const int bb = static_cast<int>((color_b >> 16) & 0xFF);
    const int ba = static_cast<int>((color_b >> 24) & 0xFF);
    const int r = static_cast<int>(std::lround(ar + (br - ar) * t));
    const int g = static_cast<int>(std::lround(ag + (bg - ag) * t));
    const int b = static_cast<int>(std::lround(ab + (bb - ab) * t));
    const int a = static_cast<int>(std::lround(aa + (ba - aa) * t));
    return static_cast<ImU32>((r & 0xFF) | ((g & 0xFF) << 8) | ((b & 0xFF) << 16) | ((a & 0xFF) << 24));
}

} // namespace theme

ImFont* UiNormalFont() {
    return g_normal_font != nullptr ? g_normal_font : ImGui::GetIO().Fonts->Fonts.empty()
                                                         ? nullptr
                                                         : ImGui::GetIO().Fonts->Fonts[0];
}

ImFont* UiBoldFont() {
    return g_bold_font != nullptr ? g_bold_font : UiNormalFont();
}

bool InitializeEditorImGui(float ui_scale, std::string* error) {
    rlImGuiBeginInitImGui();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    const auto fonts = FindEditorFonts(error);
    if (fonts.has_value()) {
        // 丢弃 rlImGui 默认的英文位图字体，改为加载系统中文字体。
        io.Fonts->Clear();
        ImFontConfig cfg;
        cfg.SizePixels = kBaseFontSize * ui_scale;
        cfg.PixelSnapH = false;
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        g_normal_font = io.Fonts->AddFontFromFileTTF(PathToUtf8(fonts->normal).c_str(), 0.0f, &cfg);
        if (g_normal_font != nullptr) {
            io.FontDefault = g_normal_font;
        }
        if (!fonts->bold.empty() && fonts->bold != fonts->normal) {
            ImFontConfig bold_cfg = cfg;
            g_bold_font = io.Fonts->AddFontFromFileTTF(PathToUtf8(fonts->bold).c_str(), 0.0f, &bold_cfg);
        }
        if (g_bold_font == nullptr) {
            g_bold_font = g_normal_font;
        }
    }

    rlImGuiEndInitImGui();

    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsLight();
    ApplyMetrics(style);
    ApplyPalette();
    style.ScaleAllSizes(ui_scale);
    style.FontScaleMain = 1.0f;
    return fonts.has_value() && g_normal_font != nullptr;
}

void ScaleEditorStyle(float ratio, float new_main_scale) {
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(ratio);
    style.FontScaleMain = new_main_scale;
}

} // namespace sf::maped
