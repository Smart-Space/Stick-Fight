#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/model.h"

namespace sf::maped {

class EditorApp {
public:
    EditorApp(MapDocument doc, float ui_scale, float base_ui_scale);

    void Frame();
    void OnDpiChanged(float new_scale);
    float UiScale() const { return ui_scale_; }
    bool ConfirmDiscard();

private:
    struct PropField {
        std::string key;
        std::string label;
        char buffer[128] = {};
    };

    float S(float logical) const { return logical * ui_scale_; }
    float CellPhysical() const { return static_cast<float>(cell_logical_) * ui_scale_; }

    void HandleShortcuts();
    void DrawToolbar(float toolbar_height);
    void DrawLeftPanel();
    void DrawRightPanel();
    void DrawStatusBar();
    void DrawMapSizeDialog();

    // 画布（canvas.cpp）
    void DrawCanvas(const ImVec2& size);
    void DrawCanvasScene(ImDrawList* draw_list, const ImVec2& origin, float cell_px, bool interactive);
    void DrawBindingMarks(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px);
    void DrawPendingWormhole(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px);
    void DrawObject(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px, int index, bool selected);
    void DrawPlatformPath(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px, const Json& obj);
    void DrawSpawn(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px, const Json& obj, bool selected);
    void DrawSelectionRect(ImDrawList* draw_list, float x0, float y0, float x1, float y1, float cell_px);
    void OnCanvasMouseDown(double mx, double my);
    void OnCanvasMouseDrag(double mx, double my);
    void OnCanvasMouseUp();
    void PaintCell(int col, int trow, const std::string& mode);
    void PlaceObject(const std::string& mode, int col, int trow);
    void SelectObject(int index, bool scroll_to = false);
    int HitTest(double mx, double my) const;

    // 属性面板与编辑（properties.cpp）
    void RebuildProperties();
    void LoadPropertyValues();
    void SetFieldValue(const std::string& key, const std::string& value);
    std::string GetFieldValue(const std::string& key) const;
    PropField* FindField(const std::string& key);
    void CommitField(const std::string& key);
    void PropError(const std::string& message);
    void AfterPropertyChange(const std::string& message);
    void DuplicateSelected();
    void DeleteSelected();
    std::string ObjectLabel(int index) const;
    int BoundPlatformIndex(int object_index) const;
    std::vector<int> BoundSpecials(int platform_index) const;

    // 命令
    void SetStatus(const std::string& text);
    void UpdateTitle();
    void SetDirty(bool dirty = true);
    void RefreshAll();
    void UpdateUndoState() {}
    void PushUndo();
    void RestoreDoc(Json snapshot);
    void CmdUndo();
    void CmdRedo();
    void CmdNew();
    void CmdOpen();
    bool CmdSave();
    bool CmdSaveAs();
    bool ApplyMapSize(const char* width_text, const char* height_text);
    void OnModeChanged();
    void OnOrientationChanged();
    void OnZoomChanged(int percent);
    void CancelPendingWormhole();
    void NewDocument();
    void ShowSizeDialog();

    MapDocument doc_;
    int selected_ = -1;
    std::vector<Json> undo_stack_;
    std::vector<Json> redo_stack_;
    bool dirty_ = false;

    std::string mode_ = "select";
    Facing orientation_ = Facing::Up;
    std::string status_;
    int zoom_percent_ = 75;
    int cell_logical_ = 24;
    float ui_scale_ = 1.0f;
    float base_ui_scale_ = 1.0f;

    bool has_pending_wormhole_ = false;
    int pending_col_ = 0;
    int pending_row_ = 0;
    Facing pending_facing_ = Facing::Up;

    // 鼠标绘制/拖动状态
    bool paint_undo_pushed_ = false;
    bool has_last_paint_ = false;
    int last_paint_col_ = 0;
    int last_paint_row_ = 0;
    std::string last_paint_mode_;
    int drag_obj_ = -1;
    double drag_offset_x_ = 0.0;
    double drag_offset_y_ = 0.0;
    bool drag_undo_pushed_ = false;
    bool canvas_captured_ = false;
    ImVec2 canvas_last_mouse_ = ImVec2(0.0f, 0.0f);

    // 属性面板
    ObjectKind prop_kind_ = ObjectKind::Unknown;
    std::vector<PropField> prop_fields_;

    // 地图尺寸对话框
    bool size_dialog_requested_ = false;
    bool size_dialog_open_ = false;
    bool focus_size_dialog_ = false;
    char size_width_[32] = {};
    char size_height_[32] = {};
    std::string size_dialog_message_;

    // 列表滚动
    bool scroll_to_selected_ = false;

    std::string title_;
};

} // namespace sf::maped
