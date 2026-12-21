#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include <raylib.h>

#include "rlImGui.h"

#include "core/model.h"
#include "platform/win_util.h"
#include "ui/editor.h"
#include "ui/theme.h"

namespace {

namespace fs = std::filesystem;
using namespace sf::maped;

void ApplyWindowIcon() {
    const fs::path map_dir = DefaultMapDir();
    fs::path icon_path = map_dir.parent_path() / "icon.png";
    std::error_code ec;
    if (!fs::is_regular_file(icon_path, ec)) {
        const fs::path exe = ExecutablePath();
        if (!exe.empty()) {
            icon_path = exe.parent_path() / "assets" / "icon.png";
        }
    }
    if (!fs::is_regular_file(icon_path, ec)) {
        return;
    }
    const std::string icon_utf8 = PathToUtf8(icon_path);
    if (!FileExists(icon_utf8.c_str())) {
        return;
    }
    Image icon = LoadImage(icon_utf8.c_str());
    if (icon.data != nullptr) {
        SetWindowIcon(icon);
        UnloadImage(icon);
    }
}

} // namespace

int main() {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIDDEN);
    InitWindow(1480, 820, "StickFight 地图编辑器");
    if (!IsWindowReady()) {
        return 1;
    }
    SetExitKey(KEY_NULL);
    ApplyWindowIcon();

    const Vector2 initial_dpi = GetWindowScaleDPI();
    float ui_scale = (initial_dpi.y > 0.1f) ? initial_dpi.y : 1.0f;
    const float base_ui_scale = ui_scale;
    int desired_w = static_cast<int>(std::lround(1480.0f * ui_scale));
    int desired_h = static_cast<int>(std::lround(820.0f * ui_scale));
    const int monitor = GetCurrentMonitor();
    const int monitor_w = GetMonitorWidth(monitor);
    const int monitor_h = GetMonitorHeight(monitor);
    const Vector2 monitor_pos = GetMonitorPosition(monitor);
    if (monitor_w > 0 && monitor_h > 0) {
        const float fit_w = static_cast<float>(monitor_w) * 0.94f / static_cast<float>(desired_w);
        const float fit_h = static_cast<float>(monitor_h) * 0.88f / static_cast<float>(desired_h);
        const float fit = std::min(1.0f, std::min(fit_w, fit_h));
        desired_w = std::max(320, static_cast<int>(std::lround(static_cast<float>(desired_w) * fit)));
        desired_h = std::max(240, static_cast<int>(std::lround(static_cast<float>(desired_h) * fit)));
    }
    SetWindowSize(desired_w, desired_h);
    if (monitor_w > 0 && monitor_h > 0) {
        SetWindowPosition(static_cast<int>(monitor_pos.x) + (monitor_w - desired_w) / 2,
                          static_cast<int>(monitor_pos.y) + (monitor_h - desired_h) / 2);
    }
    const int min_w = std::min(desired_w, static_cast<int>(std::lround(1080.0f * ui_scale)));
    const int min_h = std::min(desired_h, static_cast<int>(std::lround(660.0f * ui_scale)));
    SetWindowMinSize(min_w, min_h);
    SetTargetFPS(60);

    std::string font_error;
    const bool fonts_ok = InitializeEditorImGui(ui_scale, &font_error);

    const std::vector<std::string> args = CommandLineArgsUtf8();
    fs::path map_path;
    if (args.size() > 1) {
        map_path = fs::path(Utf8ToWide(args[1]));
    } else {
        map_path = DefaultMapPath();
    }

    MapDocument doc = MapDocument::New();
    try {
        doc = MapDocument::Load(map_path);
    } catch (const MapError& e) {
        ShowError("打开失败", e.what());
        doc = MapDocument::New();
    }

    if (!fonts_ok) {
        const std::string message =
            font_error.empty() ? std::string("中文字体加载失败，界面可能无法正确显示中文。") : font_error;
        ShowWarning("字体加载失败", message);
    }

    ClearWindowState(FLAG_WINDOW_HIDDEN);

    EditorApp app(std::move(doc), ui_scale, base_ui_scale);
    bool quit = false;
    while (!quit) {
        if (WindowShouldClose()) {
            if (app.ConfirmDiscard()) {
                break;
            }
        }
        const Vector2 dpi = GetWindowScaleDPI();
        const float new_scale = (dpi.y > 0.1f) ? dpi.y : 1.0f;
        app.OnDpiChanged(new_scale);

        BeginDrawing();
        ClearBackground(Color{238, 243, 249, 255});
        rlImGuiBegin();
        app.Frame();
        rlImGuiEnd();
        EndDrawing();
    }

    rlImGuiShutdown();
    CloseWindow();
    return 0;
}
