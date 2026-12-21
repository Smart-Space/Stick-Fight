#include "ui/editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include <raylib.h>

#include "platform/win_util.h"
#include "ui/theme.h"

namespace sf::maped {

namespace {

ImVec4 Color4(ImU32 color) {
    return ImGui::ColorConvertU32ToFloat4(color);
}

bool ToolButton(const char* label, bool active, const ImVec2& size) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, Color4(theme::kAccent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Color4(theme::kAccentHover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Color4(theme::kAccentActive));
        ImGui::PushStyleColor(ImGuiCol_Text, Color4(theme::kWhite));
    }
    const bool clicked = ImGui::Button(label, size);
    if (active) {
        ImGui::PopStyleColor(4);
    }
    return clicked;
}

bool PrimaryButton(const char* label, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, Color4(theme::kAccent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Color4(theme::kAccentHover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Color4(theme::kAccentActive));
    ImGui::PushStyleColor(ImGuiCol_Text, Color4(theme::kWhite));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

void SectionTitle(const char* title) {
    ImGui::PushFont(UiBoldFont(), 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, Color4(theme::kText));
    ImGui::SeparatorText(title);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void AlignedMutedTextSameLine(const char* text) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(Color4(theme::kMuted), "%s", text);
}

} // namespace

EditorApp::EditorApp(MapDocument doc, float ui_scale, float base_ui_scale)
    : doc_(std::move(doc)), ui_scale_(ui_scale), base_ui_scale_(base_ui_scale) {
    UpdateTitle();
    RefreshAll();
    if (doc_.HasPath()) {
        status_ = "已打开 " + PathToUtf8(doc_.Path().filename());
    } else {
        status_ = "已新建 " + std::to_string(doc_.Width()) + "×" + std::to_string(doc_.Height()) + " 地图";
    }
}

bool EditorApp::ConfirmDiscard() {
    if (!dirty_) {
        return true;
    }
    const int answer = AskYesNoCancel("未保存修改", "当前地图有未保存修改，是否保存？");
    if (answer < 0) {
        return false;
    }
    if (answer == 1) {
        return CmdSave();
    }
    return true;
}

void EditorApp::OnDpiChanged(float new_scale) {
    new_scale = std::max(0.5f, new_scale);
    if (std::fabs(new_scale - ui_scale_) < 0.001f) {
        return;
    }
    const float ratio = new_scale / ui_scale_;
    ui_scale_ = new_scale;
    ScaleEditorStyle(ratio, new_scale / base_ui_scale_);
}

void EditorApp::Frame() {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 display = io.DisplaySize;

    HandleShortcuts();

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus |
                                        ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##map_editor_root", nullptr, root_flags);
    ImGui::PopStyleVar();

    const float toolbar_h = ImGui::GetFrameHeight() + S(6.0f);
    const float status_h = S(28.0f);
    const float main_top = toolbar_h;
    const float main_bottom = std::max(main_top + S(100.0f), display.y - status_h);
    const float main_h = main_bottom - main_top;
    const float margin = S(8.0f);
    const float left_w = S(190.0f);
    const float right_w = S(320.0f);
    const float gap = S(8.0f);

    DrawToolbar(toolbar_h);

    // 左侧工具区（紧贴工具栏下方，不再留空隙）
    const ImVec2 left_pos(margin, main_top);
    ImGui::SetCursorPos(left_pos);
    DrawLeftPanel();

    // 中央画布
    const float canvas_x = margin + left_w + gap;
    const float canvas_w = std::max(S(120.0f), display.x - canvas_x - gap - right_w - margin);
    ImGui::SetCursorPos(ImVec2(canvas_x, main_top));
    DrawCanvas(ImVec2(canvas_w, std::max(S(80.0f), main_h)));

    // 右侧对象列表与属性
    ImGui::SetCursorPos(ImVec2(display.x - margin - right_w, main_top));
    DrawRightPanel();

    DrawStatusBar();
    DrawMapSizeDialog();

    ImGui::End();
}

void EditorApp::HandleShortcuts() {
    if (size_dialog_open_) {
        return;
    }
    if (!IsWindowFocused()) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool text_active = io.WantTextInput;
    const bool ctrl = io.KeyCtrl;

    if (!text_active && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
        DeleteSelected();
    }
    if (!text_active && ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
        DuplicateSelected();
    }
    if (!text_active && ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        CmdUndo();
    }
    if (!text_active && ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        CmdRedo();
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        CmdSave();
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        CmdOpen();
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) {
        CmdNew();
    }
    if (!text_active && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && has_pending_wormhole_) {
        CancelPendingWormhole();
        SetStatus("已取消放置虫洞对");
    }
}

void EditorApp::DrawToolbar(float toolbar_height) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color4(theme::kPanelBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(6.0f), S(4.0f)));
    ImGui::BeginChild("##toolbar", ImVec2(display.x, toolbar_height), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY(S(6.0f));
    if (ImGui::Button("新建")) {
        CmdNew();
    }
    ImGui::SameLine();
    if (ImGui::Button("打开…")) {
        CmdOpen();
    }
    ImGui::SameLine();
    if (ImGui::Button("保存")) {
        CmdSave();
    }
    ImGui::SameLine();
    if (ImGui::Button("另存为…")) {
        CmdSaveAs();
    }
    ImGui::SameLine();
    if (ImGui::Button("地图尺寸…")) {
        ShowSizeDialog();
    }
    char size_text[64];
    std::snprintf(size_text, sizeof(size_text), "%d×%d 格", doc_.Width(), doc_.Height());
    AlignedMutedTextSameLine(size_text);

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("|");
    ImGui::SameLine();

    ImGui::BeginDisabled(undo_stack_.empty());
    if (ImGui::Button("撤销")) {
        CmdUndo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(redo_stack_.empty());
    if (ImGui::Button("重做")) {
        CmdRedo();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("缩放");
    ImGui::SameLine();
    char zoom_buf[16];
    std::snprintf(zoom_buf, sizeof(zoom_buf), "%d%%", zoom_percent_);
    ImGui::SetNextItemWidth(S(92.0f));
    if (ImGui::BeginCombo("##zoom", zoom_buf)) {
        static constexpr int kZooms[] = {50, 75, 100, 125, 150};
        for (int value : kZooms) {
            char item[16];
            std::snprintf(item, sizeof(item), "%d%%", value);
            const bool selected = (value == zoom_percent_);
            if (ImGui::Selectable(item, selected)) {
                OnZoomChanged(value);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    const char* hint = "Ctrl+Z/Y 撤销重做 · Ctrl+S 保存 · Ctrl+D 复制 · Delete 删除";
    const float hint_w = ImGui::CalcTextSize(hint).x;
    const float hint_x = ImGui::GetWindowWidth() - S(10.0f) - hint_w;
    if (hint_x > ImGui::GetCursorPosX() + S(8.0f)) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(hint_x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Color4(theme::kMuted), "%s", hint);
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void EditorApp::DrawLeftPanel() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), S(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(6.0f), S(4.0f)));
    ImGui::BeginChild("##left_panel", ImVec2(S(190.0f), 0.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    SectionTitle("瓦片工具");
    struct ToolEntry {
        const char* label;
        const char* mode;
    };
    static constexpr ToolEntry kTileTools[] = {
        {"选择 / 移动", "select"},
        {"实心块 solid", "paint_solid"},
        {"单向平台 one_way", "paint_oneway"},
        {"橡皮擦", "erase"},
    };
    const float full_w = ImGui::GetContentRegionAvail().x;
    for (const auto& entry : kTileTools) {
        if (ToolButton(entry.label, mode_ == entry.mode, ImVec2(full_w, 0.0f))) {
            mode_ = entry.mode;
            OnModeChanged();
        }
    }

    SectionTitle("特殊地形/平台朝向");
    static constexpr Facing kFacings[] = {Facing::Up, Facing::Down, Facing::Left, Facing::Right};
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float orient_w = std::max(1.0f, (ImGui::GetContentRegionAvail().x - spacing * 3.0f) / 4.0f);
    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            ImGui::SameLine();
        }
        const Facing facing = kFacings[i];
        if (ToolButton(FacingToChinese(facing), orientation_ == facing, ImVec2(orient_w, 0.0f))) {
            orientation_ = facing;
            OnOrientationChanged();
        }
    }

    SectionTitle("放置对象");
    struct EntityEntry {
        const char* label;
        const char* mode;
    };
    static constexpr EntityEntry kEntityTools[] = {
        {"出生点 1 (spawn1)", "place_spawn1"},
        {"出生点 2 (spawn2)", "place_spawn2"},
        {"出生点 3 (spawn3)", "place_spawn3"},
        {"出生点 4 (spawn4)", "place_spawn4"},
        {"弹簧板 (spring)", "place_spring"},
        {"尖刺 (spike)", "place_spike"},
        {"加速通道 (accel)", "place_accel"},
        {"移动平台", "place_platform"},
        {"旋转板", "place_rotating_board"},
        {"虫洞对 (wormhole)", "place_wormhole"},
    };
    for (const auto& entry : kEntityTools) {
        if (ToolButton(entry.label, mode_ == entry.mode, ImVec2(full_w, 0.0f))) {
            mode_ = entry.mode;
            OnModeChanged();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
}

void EditorApp::DrawStatusBar() {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float status_h = S(28.0f);
    ImGui::SetCursorPos(ImVec2(0.0f, display.y - status_h));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color4(MakeColor(0xf3f7fc)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), S(4.0f)));
    ImGui::BeginChild("##status_bar", ImVec2(display.x, status_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(Color4(theme::kText), "%s", status_.c_str());

    char right[96];
    const float physical_cell = CellPhysical();
    std::snprintf(right, sizeof(right), "缩放 %d%% · 逻辑 %dpx/格 · 物理 %.1fpx/格 · DPI %d%%", zoom_percent_,
                  cell_logical_, static_cast<double>(physical_cell),
                  static_cast<int>(std::lround(ui_scale_ * 100.0f)));
    const float right_w = ImGui::CalcTextSize(right).x;
    const float right_x = ImGui::GetWindowWidth() - S(10.0f) - right_w;
    if (right_x > ImGui::GetCursorPosX() + S(12.0f)) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(right_x);
        ImGui::TextColored(Color4(theme::kMuted), "%s", right);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void EditorApp::ShowSizeDialog() {
    size_dialog_requested_ = true;
    size_dialog_message_.clear();
    std::snprintf(size_width_, sizeof(size_width_), "%d", doc_.Width());
    std::snprintf(size_height_, sizeof(size_height_), "%d", doc_.Height());
}

void EditorApp::DrawMapSizeDialog() {
    if (size_dialog_requested_) {
        size_dialog_requested_ = false;
        size_dialog_open_ = true;
        focus_size_dialog_ = true;
        ImGui::OpenPopup("地图尺寸");
    }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("地图尺寸", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoCollapse)) {
        if (size_dialog_open_) {
            // 弹窗已被关闭（例如按 Esc 或点击取消）。
            size_dialog_open_ = false;
        }
        return;
    }
    size_dialog_open_ = true;
    ImGui::PushFont(UiBoldFont(), 0.0f);
    ImGui::TextUnformatted("调整地图尺寸");
    ImGui::PopFont();
    ImGui::Spacing();

    const ImGuiInputTextFlags input_flags =
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
    bool apply = false;

    if (focus_size_dialog_) {
        ImGui::SetKeyboardFocusHere();
        focus_size_dialog_ = false;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("宽（格，1..40）");
    ImGui::SameLine(S(170.0f));
    ImGui::SetNextItemWidth(S(150.0f));
    if (ImGui::InputText("##map_size_width", size_width_, sizeof(size_width_), input_flags)) {
        apply = true;
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("高（格，1..22）");
    ImGui::SameLine(S(170.0f));
    ImGui::SetNextItemWidth(S(150.0f));
    if (ImGui::InputText("##map_size_height", size_height_, sizeof(size_height_), input_flags)) {
        apply = true;
    }

    ImGui::Spacing();
    std::string preview;
    bool valid = true;
    try {
        const auto [w, h] = ValidateMapSizeText(size_width_, size_height_);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "像素尺寸：%d × %d", w * kTileSize, h * kTileSize);
        preview = buf;
    } catch (const MapError& e) {
        valid = false;
        preview = std::string("请输入合法格数（宽 1..40，高 1..22）：") + e.what();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, Color4(valid ? theme::kMuted : MakeColor(0xb91c1c)));
    ImGui::TextUnformatted(preview.c_str());
    ImGui::PopStyleColor();

    if (!size_dialog_message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, Color4(MakeColor(0xb91c1c)));
        ImGui::TextUnformatted(size_dialog_message_.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::PushTextWrapPos(S(410.0f));
    ImGui::TextColored(Color4(theme::kMuted),
                       "缩放时保持左下角对齐：收起会裁掉上方/右侧，扩展会向上/向右增加空间。");
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    const float cancel_w = S(96.0f);
    const float apply_w = S(112.0f);
    const float buttons_w = cancel_w + apply_w + ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    if (avail_w > buttons_w) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_w - buttons_w));
    }
    if (ImGui::Button("取消", ImVec2(cancel_w, 0.0f))) {
        ImGui::CloseCurrentPopup();
        size_dialog_open_ = false;
    }
    ImGui::SameLine();
    if (PrimaryButton("应用尺寸", ImVec2(apply_w, 0.0f))) {
        apply = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        size_dialog_open_ = false;
    }
    if (apply) {
        if (ApplyMapSize(size_width_, size_height_)) {
            ImGui::CloseCurrentPopup();
            size_dialog_open_ = false;
        }
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
// 命令
// ---------------------------------------------------------------------------

void EditorApp::SetStatus(const std::string& text) {
    status_ = text;
}

void EditorApp::UpdateTitle() {
    const std::string name = doc_.HasPath() ? PathToUtf8(doc_.Path().filename()) : std::string("未命名.tmj");
    const std::string mark = dirty_ ? " *" : "";
    char buf[64];
    std::snprintf(buf, sizeof(buf), " (%d×%d)", doc_.Width(), doc_.Height());
    const std::string title = "StickFight 地图编辑器 - " + name + buf + mark;
    if (title != title_) {
        title_ = title;
        SetWindowTitle(title_.c_str());
    }
}

void EditorApp::SetDirty(bool dirty) {
    dirty_ = dirty;
    UpdateTitle();
}

void EditorApp::RefreshAll() {
    UpdateTitle();
    RebuildProperties();
    if (selected_ >= 0) {
        scroll_to_selected_ = true;
    }
}

void EditorApp::PushUndo() {
    undo_stack_.push_back(doc_.Doc());
    if (undo_stack_.size() > static_cast<std::size_t>(kMaxUndo)) {
        undo_stack_.erase(undo_stack_.begin());
    }
    redo_stack_.clear();
    SetDirty(true);
}

void EditorApp::RestoreDoc(Json snapshot) {
    const std::filesystem::path old_path = doc_.Path();
    const bool had_path = doc_.HasPath();
    std::optional<std::filesystem::path> path;
    if (had_path) {
        path = old_path;
    }
    doc_ = MapDocument(std::move(snapshot), path);
    selected_ = -1;
    has_pending_wormhole_ = false;
    drag_obj_ = -1;
    has_last_paint_ = false;
    canvas_captured_ = false;
    RefreshAll();
    SetDirty(true);
}

void EditorApp::CmdUndo() {
    if (undo_stack_.empty()) {
        return;
    }
    redo_stack_.push_back(doc_.Doc());
    Json snapshot = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    RestoreDoc(std::move(snapshot));
    SetStatus("已撤销");
}

void EditorApp::CmdRedo() {
    if (redo_stack_.empty()) {
        return;
    }
    undo_stack_.push_back(doc_.Doc());
    Json snapshot = std::move(redo_stack_.back());
    redo_stack_.pop_back();
    RestoreDoc(std::move(snapshot));
    SetStatus("已重做");
}

void EditorApp::CmdNew() {
    if (!ConfirmDiscard()) {
        return;
    }
    doc_ = MapDocument::New();
    selected_ = -1;
    has_pending_wormhole_ = false;
    drag_obj_ = -1;
    has_last_paint_ = false;
    canvas_captured_ = false;
    undo_stack_.clear();
    redo_stack_.clear();
    RefreshAll();
    SetDirty(false);
    SetStatus("已新建 " + std::to_string(doc_.Width()) + "×" + std::to_string(doc_.Height()) + " 地图");
}

void EditorApp::CmdOpen() {
    if (!ConfirmDiscard()) {
        return;
    }
    const std::filesystem::path initial_dir =
        doc_.HasPath() ? doc_.Path().parent_path() : DefaultMapDir();
    const auto chosen = OpenMapDialog(initial_dir);
    if (!chosen.has_value()) {
        return;
    }
    try {
        MapDocument loaded = MapDocument::Load(*chosen);
        doc_ = std::move(loaded);
    } catch (const MapError& e) {
        ShowError("打开失败", e.what());
        return;
    }
    selected_ = -1;
    has_pending_wormhole_ = false;
    drag_obj_ = -1;
    has_last_paint_ = false;
    canvas_captured_ = false;
    undo_stack_.clear();
    redo_stack_.clear();
    RefreshAll();
    SetDirty(false);
    SetStatus("已打开 " + PathToUtf8(chosen->filename()));
}

bool EditorApp::CmdSave() {
    if (!doc_.HasPath()) {
        return CmdSaveAs();
    }
    try {
        doc_.Save();
    } catch (const MapError& e) {
        ShowError("保存失败", e.what());
        return false;
    }
    SetDirty(false);
    SetStatus("已保存 " + PathToUtf8(doc_.Path()));
    return true;
}

bool EditorApp::CmdSaveAs() {
    const std::filesystem::path initial_dir =
        doc_.HasPath() ? doc_.Path().parent_path() : DefaultMapDir();
    const std::string initial_file =
        doc_.HasPath() ? PathToUtf8(doc_.Path().filename()) : std::string("map.tmj");
    const auto chosen = SaveMapDialog(initial_dir, initial_file);
    if (!chosen.has_value()) {
        return false;
    }
    try {
        doc_.Save(*chosen);
    } catch (const MapError& e) {
        ShowError("保存失败", e.what());
        return false;
    }
    SetDirty(false);
    SetStatus("已保存 " + PathToUtf8(doc_.Path()));
    return true;
}

bool EditorApp::ApplyMapSize(const char* width_text, const char* height_text) {
    int new_w = 0;
    int new_h = 0;
    try {
        const auto validated = ValidateMapSizeText(width_text, height_text);
        new_w = validated.first;
        new_h = validated.second;
    } catch (const MapError& e) {
        size_dialog_message_ = std::string("地图尺寸无效：") + e.what();
        SetStatus(size_dialog_message_);
        return false;
    }
    if (new_w == doc_.Width() && new_h == doc_.Height()) {
        size_dialog_message_ = "地图尺寸未变化（" + std::to_string(new_w) + "×" + std::to_string(new_h) + "）";
        SetStatus(size_dialog_message_);
        return false;
    }
    const int old_w = doc_.Width();
    const int old_h = doc_.Height();
    PushUndo();
    doc_.SetSize(new_w, new_h);
    SetDirty(true);
    RefreshAll();
    size_dialog_message_.clear();
    SetStatus("地图尺寸已从 " + std::to_string(old_w) + "×" + std::to_string(old_h) + " 改为 " +
              std::to_string(new_w) + "×" + std::to_string(new_h) + " 格（左侧/底边对齐）");
    return true;
}

void EditorApp::CancelPendingWormhole() {
    has_pending_wormhole_ = false;
}

void EditorApp::OnOrientationChanged() {
    CancelPendingWormhole();
    const char* label = FacingToChinese(orientation_);
    const char* facing = FacingToEnglish(orientation_);
    SetStatus(std::string("特殊地形/移动平台/旋转板朝向：") + label + " (" + facing +
              ")（弹簧/尖刺/加速通道/虫洞对/移动平台/旋转板）");
}

void EditorApp::OnModeChanged() {
    if (mode_.rfind("place_wormhole", 0) != 0) {
        CancelPendingWormhole();
    }
    if (mode_ == "select") {
        SetStatus("选择/移动对象：点击对象选中并拖动，Ctrl+D 复制对象（不含绑定），Delete 删除");
    } else if (mode_ == "paint_solid") {
        SetStatus("绘制实心块：在格子内按下并拖动连续绘制");
    } else if (mode_ == "paint_oneway") {
        SetStatus("绘制单向平台：在格子内按下并拖动连续绘制");
    } else if (mode_ == "erase") {
        SetStatus("橡皮擦：清除格子内的实心块/单向平台");
    } else if (mode_ == "place_spawn1") {
        SetStatus("放置出生点 1（spawn1）");
    } else if (mode_ == "place_spawn2") {
        SetStatus("放置出生点 2（spawn2）");
    } else if (mode_ == "place_spawn3") {
        SetStatus("放置出生点 3（spawn3）");
    } else if (mode_ == "place_spawn4") {
        SetStatus("放置出生点 4（spawn4）");
    } else if (mode_ == "place_spring") {
        SetStatus("放置弹簧板（按所选上/下/左/右朝向贴格边摆放，可贴在移动平台任意边）");
    } else if (mode_ == "place_spike") {
        SetStatus("放置尖刺（按所选上/下/左/右朝向贴格边摆放，可贴在移动平台任意边）");
    } else if (mode_ == "place_accel") {
        SetStatus("放置加速通道（长条渐变，按所选上/下/左/右朝向摆放）");
    } else if (mode_ == "place_platform") {
        SetStatus("放置移动平台（按所选上/下/左/右朝向贴格边摆放，横 96×14 / 竖 14×96）");
    } else if (mode_ == "place_rotating_board") {
        SetStatus("放置旋转板（朝向设为初始正面方向，默认轴心在板中心）");
    } else if (mode_ == "place_wormhole") {
        SetStatus("放置虫洞对：依次点击两个格子，自动配对为一对（上/下为横放，左/右为竖放）");
    }
}

void EditorApp::OnZoomChanged(int percent) {
    zoom_percent_ = percent;
    cell_logical_ = std::max(12, static_cast<int>(std::lround(kTileSize * percent / 100.0)));
    char buf[160];
    std::snprintf(buf, sizeof(buf), "缩放 %d%%（逻辑 %dpx/格，物理 %.1fpx/格）", percent, cell_logical_,
                  static_cast<double>(CellPhysical()));
    SetStatus(buf);
}

} // namespace sf::maped
