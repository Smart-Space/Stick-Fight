#include "ui/editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "platform/win_util.h"
#include "ui/theme.h"

namespace sf::maped {

namespace {

constexpr float kPi = 3.14159265358979323846f;

ImVec2 MapPoint(const ImVec2& origin, float scale, double x, double y) {
    return ImVec2(origin.x + static_cast<float>(x) * scale, origin.y + static_cast<float>(y) * scale);
}

double ObjNumber(const Json& obj, const char* key, double fallback = 0.0) {
    auto it = obj.find(key);
    return it != obj.end() ? JsonNumber(*it, fallback) : fallback;
}

std::string ObjIdText(const Json& obj) {
    auto it = obj.find("id");
    if (it == obj.end()) {
        return "?";
    }
    if (it->is_number_integer() || it->is_number_unsigned()) {
        return std::to_string(it->get<long long>());
    }
    if (it->is_number_float()) {
        return FormatNumber(it->get<double>());
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    return "?";
}

void DashedLine(ImDrawList* draw_list, ImVec2 a, ImVec2 b, ImU32 color, float thickness, float dash,
                float gap) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (length <= 0.01f) {
        return;
    }
    const float ux = dx / length;
    const float uy = dy / length;
    dash = std::max(1.0f, dash);
    gap = std::max(0.5f, gap);
    for (float pos = 0.0f; pos < length; pos += dash + gap) {
        const float end = std::min(length, pos + dash);
        draw_list->AddLine(ImVec2(a.x + ux * pos, a.y + uy * pos), ImVec2(a.x + ux * end, a.y + uy * end),
                           color, thickness);
    }
}

void DashedRect(ImDrawList* draw_list, float x0, float y0, float x1, float y1, ImU32 color, float thickness,
                float dash, float gap) {
    DashedLine(draw_list, ImVec2(x0, y0), ImVec2(x1, y0), color, thickness, dash, gap);
    DashedLine(draw_list, ImVec2(x1, y0), ImVec2(x1, y1), color, thickness, dash, gap);
    DashedLine(draw_list, ImVec2(x1, y1), ImVec2(x0, y1), color, thickness, dash, gap);
    DashedLine(draw_list, ImVec2(x0, y1), ImVec2(x0, y0), color, thickness, dash, gap);
}

void DashedEllipse(ImDrawList* draw_list, ImVec2 center, float rx, float ry, ImU32 color, float thickness,
                   float dash, float gap) {
    if (rx <= 0.0f || ry <= 0.0f) {
        return;
    }
    const int samples = 96;
    std::vector<ImVec2> points;
    points.reserve(samples);
    for (int i = 0; i < samples; ++i) {
        const float angle = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(samples);
        points.emplace_back(center.x + rx * std::cos(angle), center.y + ry * std::sin(angle));
    }
    float prev_dist = 0.0f;
    for (int i = 0; i <= samples; ++i) {
        const ImVec2& a = points[static_cast<std::size_t>(i % samples)];
        const ImVec2& b = points[static_cast<std::size_t>((i + 1) % samples)];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float seg_len = std::sqrt(dx * dx + dy * dy);
        if (seg_len <= 0.0001f) {
            continue;
        }
        const float ux = dx / seg_len;
        const float uy = dy / seg_len;
        float t = 0.0f;
        while (t < seg_len) {
            const float phase = std::fmod(prev_dist + t, dash + gap);
            if (phase < dash) {
                const float step = std::min(seg_len - t, dash - phase);
                draw_list->AddLine(ImVec2(a.x + ux * t, a.y + uy * t),
                                   ImVec2(a.x + ux * (t + step), a.y + uy * (t + step)), color, thickness);
                t += step;
            } else {
                const float step = std::min(seg_len - t, dash + gap - phase);
                t += step;
            }
        }
        prev_dist += seg_len;
    }
}

void ArrowHead(ImDrawList* draw_list, ImVec2 tip, ImVec2 direction, float length, ImU32 color) {
    const float len = std::sqrt(direction.x * direction.x + direction.y * direction.y);
    if (len <= 0.0001f) {
        return;
    }
    const float ux = direction.x / len;
    const float uy = direction.y / len;
    const float half = length * 0.45f;
    const ImVec2 base(tip.x - ux * length, tip.y - uy * length);
    draw_list->AddTriangleFilled(tip, ImVec2(base.x - uy * half, base.y + ux * half),
                                 ImVec2(base.x + uy * half, base.y - ux * half), color);
}

void ArrowLine(ImDrawList* draw_list, ImVec2 from, ImVec2 to, ImU32 color, float thickness, float dash,
               float gap, float arrow_len) {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (length <= 0.01f) {
        return;
    }
    const ImVec2 dir(dx / length, dy / length);
    const float line_len = std::max(0.0f, length - arrow_len * 0.75f);
    DashedLine(draw_list, from, ImVec2(from.x + dir.x * line_len, from.y + dir.y * line_len), color,
               thickness, dash, gap);
    ArrowHead(draw_list, to, dir, arrow_len, color);
}

void CenteredText(ImDrawList* draw_list, ImFont* font, float font_size, ImVec2 center,
                  const std::string& text, ImU32 color) {
    const ImVec2 size = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text.c_str());
    draw_list->AddText(font, font_size, ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f), color,
                       text.c_str());
}

void CenteredMultiLineText(ImDrawList* draw_list, ImFont* font, float font_size, ImVec2 center,
                           const std::string& text, ImU32 color) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t pos = text.find('\n', start);
        if (pos == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    const float line_h = font_size * 1.12f;
    const float total_h = line_h * static_cast<float>(lines.size());
    float y = center.y - total_h * 0.5f;
    for (const std::string& line : lines) {
        const ImVec2 size = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, line.c_str());
        draw_list->AddText(font, font_size, ImVec2(center.x - size.x * 0.5f, y), color, line.c_str());
        y += line_h;
    }
}

void FilledTriangleOutlined(ImDrawList* draw_list, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 fill, ImU32 outline,
                            float thickness) {
    draw_list->AddTriangleFilled(a, b, c, fill);
    const ImVec2 pts[3] = {a, b, c};
    draw_list->AddPolyline(pts, 3, outline, ImDrawFlags_Closed, thickness);
}

struct CanvasRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

CanvasRect ObjectRect(const ImVec2& origin, float scale, const Json& obj) {
    const double x = ObjNumber(obj, "x");
    const double y = ObjNumber(obj, "y");
    const double w = ObjNumber(obj, "width");
    const double h = ObjNumber(obj, "height");
    return {origin.x + static_cast<float>(x * scale), origin.y + static_cast<float>(y * scale),
            origin.x + static_cast<float>((x + w) * scale), origin.y + static_cast<float>((y + h) * scale)};
}

CanvasRect PlatformRect(CanvasRect rect, double dx, double dy, float scale) {
    rect.x0 += static_cast<float>(dx * scale);
    rect.y0 += static_cast<float>(dy * scale);
    rect.x1 += static_cast<float>(dx * scale);
    rect.y1 += static_cast<float>(dy * scale);
    return rect;
}

} // namespace

// ---------------------------------------------------------------------------
// 画布绘制
// ---------------------------------------------------------------------------

void EditorApp::DrawCanvas(const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(theme::kCanvasBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool open = ImGui::BeginChild("##canvas", size, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (open) {
        const float cell_px = CellPhysical();
        const float scale = cell_px / static_cast<float>(kTileSize);
        const float content_w = std::max(1.0f, static_cast<float>(doc_.Width()) * cell_px);
        const float content_h = std::max(1.0f, static_cast<float>(doc_.Height()) * cell_px);
        ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##map_area", ImVec2(content_w, content_h), ImGuiButtonFlags_MouseButtonLeft);
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const bool interactive =
            !size_dialog_open_ && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        DrawCanvasScene(draw_list, origin, cell_px, interactive);

        const bool hovered = interactive && ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const double mx = static_cast<double>(mouse.x - origin.x) / static_cast<double>(scale);
        const double my = static_cast<double>(mouse.y - origin.y) / static_cast<double>(scale);
        const bool just_pressed = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (just_pressed) {
            canvas_captured_ = true;
            canvas_last_mouse_ = mouse;
            OnCanvasMouseDown(mx, my);
        } else if (canvas_captured_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            // 只在鼠标实际移动时触发拖动（与 Tk 的 B1-Motion 一致），
            // 避免按住不动就立刻把对象吸附到 4px 网格。
            if (mouse.x != canvas_last_mouse_.x || mouse.y != canvas_last_mouse_.y) {
                canvas_last_mouse_ = mouse;
                OnCanvasMouseDrag(mx, my);
            }
        }
        if (canvas_captured_ &&
            (ImGui::IsMouseReleased(ImGuiMouseButton_Left) || !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
            OnCanvasMouseUp();
            canvas_captured_ = false;
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawCanvasScene(ImDrawList* draw_list, const ImVec2& origin, float cell_px, bool /*interactive*/) {
    const float s = ui_scale_;
    const float scale = cell_px / static_cast<float>(kTileSize);
    const int map_w = doc_.Width();
    const int map_h = doc_.Height();
    const float width_px = static_cast<float>(map_w) * cell_px;
    const float height_px = static_cast<float>(map_h) * cell_px;
    const ImVec2 map_min = origin;
    const ImVec2 map_max(origin.x + width_px, origin.y + height_px);

    draw_list->AddRectFilled(map_min, map_max, theme::kCanvasBg);

    const float grid_width = std::max(1.0f, std::round(s));
    for (int col = 0; col <= map_w; ++col) {
        const float x = origin.x + static_cast<float>(col) * cell_px;
        const bool major = (col % 5 == 0);
        draw_list->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + height_px),
                           major ? theme::kGridMajor : theme::kGrid, grid_width);
    }
    for (int row = 0; row <= map_h; ++row) {
        const float y = origin.y + static_cast<float>(row) * cell_px;
        const bool major = (row % 5 == 0);
        draw_list->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + width_px, y),
                           major ? theme::kGridMajor : theme::kGrid, grid_width);
    }

    // 瓦片
    for (int trow = 0; trow < map_h; ++trow) {
        for (int col = 0; col < map_w; ++col) {
            const bool solid = doc_.GetTile(false, col, trow) != 0;
            const bool one_way = doc_.GetTile(true, col, trow) != 0;
            if (!solid && !one_way) {
                continue;
            }
            const float x0 = origin.x + static_cast<float>(col) * cell_px;
            const float y0 = origin.y + static_cast<float>(trow) * cell_px;
            const float x1 = x0 + cell_px;
            const float y1 = y0 + cell_px;
            if (solid) {
                draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::kSolid);
                draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), theme::kSolidOutline, 0.0f, 0, std::max(1.0f, s));
            } else {
                draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::kOneWay);
                draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), theme::kOneWayOutline, 0.0f, 0, std::max(1.0f, s));
                const float top_h = std::max(1.0f, 2.0f / 32.0f * cell_px);
                const float inset = std::max(1.0f, s);
                draw_list->AddRectFilled(ImVec2(x0 + inset, y0 + inset), ImVec2(x1 - inset, y0 + inset + top_h),
                                         theme::kOneWayTop);
            }
        }
    }

    // 移动平台路径预览先画在对象下面
    const int count = doc_.ObjectCount();
    for (int i = 0; i < count; ++i) {
        if (ClassifyObject(doc_.ObjectAt(i)) == ObjectKind::MovingPlatform) {
            DrawPlatformPath(draw_list, origin, scale, cell_px, doc_.ObjectAt(i));
        }
    }
    // 对象（按列表顺序绘制，后画的在上）
    for (int i = 0; i < count; ++i) {
        DrawObject(draw_list, origin, scale, cell_px, i, i == selected_);
    }
    DrawBindingMarks(draw_list, origin, scale, cell_px);
    DrawPendingWormhole(draw_list, origin, scale, cell_px);
}

void EditorApp::DrawPlatformPath(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px,
                                 const Json& obj) {
    const double dx = PropertyNumber(obj, "dx", 0.0);
    const double dy = PropertyNumber(obj, "dy", 0.0);
    if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
        return;
    }
    const float s = ui_scale_;
    const CanvasRect rect = ObjectRect(origin, scale, obj);
    const CanvasRect moved = PlatformRect(rect, dx, dy, scale);
    const float line_w = std::max(1.0f, std::round(s));
    const float dash = std::max(2.0f, std::round(4.0f * s));
    const float gap = std::max(2.0f, std::round(3.0f * s));
    DashedRect(draw_list, moved.x0, moved.y0, moved.x1, moved.y1, theme::kPlatformPath, line_w, dash, gap);
    const ImVec2 center((rect.x0 + rect.x1) * 0.5f, (rect.y0 + rect.y1) * 0.5f);
    const ImVec2 target(center.x + static_cast<float>(dx * scale), center.y + static_cast<float>(dy * scale));
    ArrowLine(draw_list, center, target, theme::kPlatformPath, line_w, std::max(1.0f, 2.0f * s),
              std::max(1.0f, 2.0f * s), std::max(5.0f * s, cell_px * 0.2f));
}

void EditorApp::DrawBindingMarks(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px) {
    const float s = ui_scale_;
    const float line_w = std::max(1.0f, std::round(1.5f * s));
    const float dash = std::max(2.0f, std::round(4.0f * s));
    const float gap = std::max(2.0f, std::round(3.0f * s));
    const float font_size = 9.0f * s;
    ImFont* font = UiBoldFont() != nullptr ? UiBoldFont() : UiNormalFont();
    const int count = doc_.ObjectCount();
    for (int i = 0; i < count; ++i) {
        const Json& obj = doc_.ObjectAt(i);
        if (!IsSpecialKind(ClassifyObject(obj))) {
            continue;
        }
        const int platform_index = FindBoundPlatform(doc_, obj);
        if (platform_index < 0) {
            continue;
        }
        const Json& platform = doc_.ObjectAt(platform_index);
        const CanvasRect sr = ObjectRect(origin, scale, obj);
        const CanvasRect pr = ObjectRect(origin, scale, platform);
        const ImVec2 sc((sr.x0 + sr.x1) * 0.5f, (sr.y0 + sr.y1) * 0.5f);
        const ImVec2 pc((pr.x0 + pr.x1) * 0.5f, (pr.y0 + pr.y1) * 0.5f);
        const bool highlight = (i == selected_) || (platform_index == selected_);
        const ImU32 color = highlight ? theme::kSelect : theme::kBinding;
        ArrowLine(draw_list, sc, pc, color, line_w + (highlight ? s : 0.0f), dash, gap,
                  std::max(5.0f * s, cell_px * 0.2f));
        const float label_x = (sc.x + pc.x) * 0.5f;
        const float label_y = std::max(7.0f * s, std::min(sr.y0, pr.y0) - 8.0f * s);
        const std::string label = "绑定平台#" + ObjIdText(platform);
        if (font != nullptr) {
            CenteredText(draw_list, font, font_size, ImVec2(label_x, label_y), label, color);
        }
    }
}

void EditorApp::DrawPendingWormhole(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px) {
    if (!has_pending_wormhole_) {
        return;
    }
    const int col = pending_col_;
    const int trow = pending_row_;
    if (col < 0 || col >= doc_.Width() || trow < 0 || trow >= doc_.Height()) {
        return;
    }
    const Facing facing = pending_facing_;
    double w = 0.0;
    double h = 0.0;
    double x = 0.0;
    double y = 0.0;
    if (FacingAxisVertical(ObjectKind::Wormhole, facing)) {
        w = kDefaultWormholeH;
        h = kDefaultWormholeW;
        x = col * kTileSize + (kTileSize - w) * 0.5;
        y = trow * kTileSize;
    } else {
        w = kDefaultWormholeW;
        h = kDefaultWormholeH;
        x = col * kTileSize;
        y = trow * kTileSize + (kTileSize - h) * 0.5;
    }
    x = std::max(0.0, std::min(x, std::max(0.0, static_cast<double>(doc_.PixelWidth()) - w)));
    y = std::max(0.0, std::min(y, std::max(0.0, static_cast<double>(doc_.PixelHeight()) - h)));
    const float s = ui_scale_;
    const CanvasRect r{origin.x + static_cast<float>(x * scale), origin.y + static_cast<float>(y * scale),
                       origin.x + static_cast<float>((x + w) * scale),
                       origin.y + static_cast<float>((y + h) * scale)};
    const float line_w = std::max(2.0f, std::round(2.0f * s));
    const float dash = std::max(2.0f, std::round(4.0f * s));
    const float gap = std::max(2.0f, std::round(3.0f * s));
    const ImVec2 center((r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f);
    DashedEllipse(draw_list, center, (r.x1 - r.x0) * 0.5f, (r.y1 - r.y0) * 0.5f, theme::kPending, line_w, dash,
                  gap);
    ImFont* font = UiBoldFont() != nullptr ? UiBoldFont() : UiNormalFont();
    if (font != nullptr) {
        CenteredText(draw_list, font, 9.0f * s, ImVec2(center.x, r.y1 + 9.0f * s), "虫洞 1（再点一格配对）",
                     theme::kPending);
    }
    (void)cell_px;
}

void EditorApp::DrawObject(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px, int index,
                           bool selected) {
    if (index < 0 || index >= doc_.ObjectCount()) {
        return;
    }
    const Json& obj = doc_.ObjectAt(index);
    const ObjectKind kind = ClassifyObject(obj);
    if (kind == ObjectKind::Spawn) {
        DrawSpawn(draw_list, origin, scale, cell_px, obj, selected);
        return;
    }
    const float s = ui_scale_;
    ImFont* normal = UiNormalFont();
    ImFont* bold = UiBoldFont() != nullptr ? UiBoldFont() : normal;
    const float label_size = 9.0f * s;

    if (kind == ObjectKind::Unknown) {
        CanvasRect r = ObjectRect(origin, scale, obj);
        if (r.x1 <= r.x0) {
            r.x1 = r.x0 + 10.0f * s;
        }
        if (r.y1 <= r.y0) {
            r.y1 = r.y0 + 10.0f * s;
        }
        DashedRect(draw_list, r.x0, r.y0, r.x1, r.y1, theme::kUnknown, std::max(1.0f, s), 2.0f * s, 2.0f * s);
        std::string name;
        auto it = obj.find("name");
        if (it != obj.end() && it->is_string()) {
            name = it->get<std::string>();
        }
        if (name.empty()) {
            name = "?";
        }
        if (normal != nullptr) {
            CenteredText(draw_list, normal, label_size,
                         ImVec2((r.x0 + r.x1) * 0.5f, std::max(6.0f * s, r.y0 - 7.0f * s)), name, theme::kUnknown);
        }
        if (selected) {
            DrawSelectionRect(draw_list, r.x0, r.y0, r.x1, r.y1, cell_px);
        }
        return;
    }

    CanvasRect r = ObjectRect(origin, scale, obj);
    if (r.x1 <= r.x0) {
        r.x1 = r.x0 + 2.0f;
    }
    if (r.y1 <= r.y0) {
        r.y1 = r.y0 + 2.0f;
    }
    const float x0 = r.x0;
    const float y0 = r.y0;
    const float x1 = r.x1;
    const float y1 = r.y1;
    const float w_px = x1 - x0;
    const float h_px = y1 - y0;

    if (kind == ObjectKind::Spring) {
        draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::kSpring);
        draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), theme::kSpringTop, 0.0f, 0, std::max(1.0f, s));
        const Facing facing = ObjectFacing(obj, ObjectKind::Spring);
        if (facing == Facing::Left || facing == Facing::Right) {
            const float cap_w = std::max(2.0f * s, std::min(6.0f * s, w_px * 0.35f));
            const float cx0 = facing == Facing::Left ? x0 : x1 - cap_w;
            draw_list->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx0 + cap_w, y1), theme::kSpringTop);
        } else {
            const float cap_h = std::max(2.0f * s, std::min(6.0f * s, h_px * 0.35f));
            const float cy0 = facing == Facing::Up ? y0 : y1 - cap_h;
            draw_list->AddRectFilled(ImVec2(x0, cy0), ImVec2(x1, cy0 + cap_h), theme::kSpringTop);
            if (w_px > 26.0f * s && normal != nullptr) {
                CenteredText(draw_list, normal, label_size,
                             ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f + cap_h * 0.35f), "弹簧",
                             theme::kSpringLabel);
            }
        }
    } else if (kind == ObjectKind::Spike) {
        const Facing facing = ObjectFacing(obj, ObjectKind::Spike);
        const float tooth_unit = std::max(5.0f * s, cell_px * 0.42f);
        const float thick = std::max(1.0f, s);
        if (facing == Facing::Left || facing == Facing::Right) {
            const bool point_left = facing == Facing::Left;
            const float base_w = w_px * 0.42f;
            const float base_x = point_left ? x1 - base_w : x0;
            const float base_edge_x = point_left ? base_x : base_x + base_w;
            const float tip_x = point_left ? x0 : x1;
            draw_list->AddRectFilled(ImVec2(base_x, y0), ImVec2(base_x + base_w, y1), theme::kSpikeBase);
            const int teeth = std::max(1, static_cast<int>(std::llround(h_px / tooth_unit)));
            for (int i = 0; i < teeth; ++i) {
                const float ty0 = y0 + h_px * static_cast<float>(i) / static_cast<float>(teeth);
                const float ty1 = y0 + h_px * static_cast<float>(i + 1) / static_cast<float>(teeth);
                const float mid = (ty0 + ty1) * 0.5f;
                FilledTriangleOutlined(draw_list, ImVec2(tip_x, mid), ImVec2(base_edge_x, ty0),
                                       ImVec2(base_edge_x, ty1), theme::kSpike, theme::kSpikeBase, thick);
            }
        } else {
            const bool point_up = facing == Facing::Up;
            const float base_h = h_px * 0.42f;
            const float base_y = point_up ? y1 - base_h : y0;
            const float base_edge_y = point_up ? base_y : base_y + base_h;
            const float tip_y = point_up ? y0 : y1;
            draw_list->AddRectFilled(ImVec2(x0, base_y), ImVec2(x1, base_y + base_h), theme::kSpikeBase);
            const int teeth = std::max(1, static_cast<int>(std::llround(w_px / tooth_unit)));
            for (int i = 0; i < teeth; ++i) {
                const float tx0 = x0 + w_px * static_cast<float>(i) / static_cast<float>(teeth);
                const float tx1 = x0 + w_px * static_cast<float>(i + 1) / static_cast<float>(teeth);
                const float mid = (tx0 + tx1) * 0.5f;
                FilledTriangleOutlined(draw_list, ImVec2(mid, tip_y), ImVec2(tx0, base_edge_y),
                                       ImVec2(tx1, base_edge_y), theme::kSpike, theme::kSpikeBase, thick);
            }
        }
    } else if (kind == ObjectKind::AccelLane) {
        const Vec2 dir = ObjectDirectionTiled(obj, ObjectKind::AccelLane);
        const float sim_dx = static_cast<float>(dir.x);
        const float sim_dy = static_cast<float>(-dir.y);
        constexpr int kSegments = 14;
        if (w_px >= h_px) {
            const bool head_right = sim_dx >= 0.0f;
            for (int i = 0; i < kSegments; ++i) {
                const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSegments);
                const ImU32 color = head_right ? theme::Blend(theme::kAccelTail, theme::kAccelHead, t)
                                               : theme::Blend(theme::kAccelHead, theme::kAccelTail, t);
                const float sx0 = x0 + w_px * static_cast<float>(i) / static_cast<float>(kSegments);
                const float sx1 = x0 + w_px * static_cast<float>(i + 1) / static_cast<float>(kSegments);
                draw_list->AddRectFilled(ImVec2(sx0, y0), ImVec2(sx1 + 0.5f, y1), color);
            }
            if (w_px > 34.0f * s && bold != nullptr) {
                CenteredText(draw_list, bold, label_size, ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f),
                             head_right ? "加速 →" : "← 加速", theme::kAccelLabel);
            }
        } else {
            const bool head_up = sim_dy >= 0.0f;
            for (int i = 0; i < kSegments; ++i) {
                const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSegments);
                const ImU32 color = head_up ? theme::Blend(theme::kAccelHead, theme::kAccelTail, t)
                                            : theme::Blend(theme::kAccelTail, theme::kAccelHead, t);
                const float sy0 = y0 + h_px * static_cast<float>(i) / static_cast<float>(kSegments);
                const float sy1 = y0 + h_px * static_cast<float>(i + 1) / static_cast<float>(kSegments);
                draw_list->AddRectFilled(ImVec2(x0, sy0), ImVec2(x1, sy1 + 0.5f), color);
            }
            if (h_px > 46.0f * s && bold != nullptr) {
                CenteredMultiLineText(draw_list, bold, label_size, ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f),
                                      head_up ? "加\n速\n↑" : "加\n速\n↓", theme::kAccelLabel);
            }
        }
    } else if (kind == ObjectKind::Wormhole) {
        const int pair_id = WormholePairId(obj);
        const ImU32 frame = theme::kWormholeFrames[static_cast<std::size_t>((std::max(1, pair_id) - 1) % 6)];
        const ImVec2 center((x0 + x1) * 0.5f, (y0 + y1) * 0.5f);
        const ImVec2 radius(w_px * 0.5f, h_px * 0.5f);
        draw_list->AddEllipseFilled(center, radius, frame, 0.0f, 32);
        draw_list->AddEllipse(center, radius, frame, 0.0f, 32, 1.0f);
        const float pad_x = std::max(1.0f, w_px * 0.20f);
        const float pad_y = std::max(1.0f, h_px * 0.20f);
        draw_list->AddEllipseFilled(center, ImVec2(std::max(0.1f, w_px * 0.5f - pad_x), std::max(0.1f, h_px * 0.5f - pad_y)),
                                    theme::kWormholeInner, 0.0f, 32);
        if (pair_id > 0 && bold != nullptr) {
            CenteredText(draw_list, bold, label_size, center, std::to_string(pair_id), frame);
        }
    } else if (kind == ObjectKind::RotatingBoard) {
        const RotatingBoardGeometry geo = ComputeRotatingBoardGeometry(obj);
        ImVec2 points[4];
        for (int i = 0; i < 4; ++i) {
            points[i] = MapPoint(origin, scale, geo.corners[i].x, geo.corners[i].y);
        }
        draw_list->AddConvexPolyFilled(points, 4, theme::kRotatingBoard);
        draw_list->AddPolyline(points, 4, theme::kRotatingBoardOutline, ImDrawFlags_Closed, std::max(1.0f, s));
        draw_list->AddLine(points[3], points[2], theme::kRotatingBoardTop, std::max(2.0f, 3.0f * s));
        const ImVec2 pivot = MapPoint(origin, scale, geo.pivot.x, geo.pivot.y);
        const ImVec2 center = MapPoint(origin, scale, geo.center.x, geo.center.y);
        DashedLine(draw_list, pivot, center, theme::kRotatingBoardPivot, std::max(1.0f, s), 2.0f * s, 2.0f * s);
        const float cross = std::max(4.0f * s, cell_px * 0.18f);
        const float cross_w = std::max(1.0f, 1.5f * s);
        draw_list->AddLine(ImVec2(pivot.x - cross, pivot.y), ImVec2(pivot.x + cross, pivot.y),
                           theme::kRotatingBoardPivot, cross_w);
        draw_list->AddLine(ImVec2(pivot.x, pivot.y - cross), ImVec2(pivot.x, pivot.y + cross),
                           theme::kRotatingBoardPivot, cross_w);
        const float radius = std::max(10.0f * s, cell_px * 0.55f);
        const float start_deg = 30.0f;
        const float extent = RotatingBoardDirection(obj) == "ccw" ? 120.0f : -120.0f;
        constexpr int kArcSegments = 24;
        ImVec2 arc[kArcSegments + 1];
        for (int i = 0; i <= kArcSegments; ++i) {
            const float deg = start_deg + extent * static_cast<float>(i) / static_cast<float>(kArcSegments);
            const float rad = deg * kPi / 180.0f;
            arc[i] = ImVec2(pivot.x + radius * std::cos(rad), pivot.y - radius * std::sin(rad));
        }
        draw_list->AddPolyline(arc, kArcSegments + 1, theme::kRotatingBoardPivot, ImDrawFlags_None,
                               std::max(1.0f, 1.5f * s));
        const float end_rad = (start_deg + extent) * kPi / 180.0f;
        const ImVec2 end_point = arc[kArcSegments];
        const float sign = extent > 0.0f ? 1.0f : -1.0f;
        const ImVec2 tangent(-std::sin(end_rad) * sign, -std::cos(end_rad) * sign);
        const float arrow_len = std::max(5.0f * s, cell_px * 0.22f);
        const float arrow_w = arrow_len * 0.55f;
        const ImVec2 back(end_point.x - tangent.x * arrow_len, end_point.y - tangent.y * arrow_len);
        const ImVec2 perp(-tangent.y * arrow_w, tangent.x * arrow_w);
        draw_list->AddTriangleFilled(end_point, ImVec2(back.x + perp.x, back.y + perp.y),
                                     ImVec2(back.x - perp.x, back.y - perp.y), theme::kRotatingBoardPivot);

        float bx0 = points[0].x;
        float by0 = points[0].y;
        float bx1 = points[0].x;
        float by1 = points[0].y;
        for (int i = 1; i < 4; ++i) {
            bx0 = std::min(bx0, points[i].x);
            by0 = std::min(by0, points[i].y);
            bx1 = std::max(bx1, points[i].x);
            by1 = std::max(by1, points[i].y);
        }
        if (selected) {
            DrawSelectionRect(draw_list, bx0, by0, bx1, by1, cell_px);
        }
        return;
    } else if (kind == ObjectKind::MovingPlatform) {
        draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::kPlatform);
        draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), theme::kPlatformPath, 0.0f, 0, std::max(1.0f, s));
        const Facing facing = MovingPlatformFacing(obj);
        if (facing == Facing::Left || facing == Facing::Right) {
            const float edge_w = std::max(2.0f * s, std::min(6.0f * s, w_px * 0.32f));
            const float ex0 = facing == Facing::Left ? x0 : x1 - edge_w;
            draw_list->AddRectFilled(ImVec2(ex0, y0), ImVec2(ex0 + edge_w, y1), theme::kPlatformTop);
        } else {
            const float edge_h = std::max(2.0f * s, std::min(6.0f * s, h_px * 0.32f));
            const float ey0 = facing == Facing::Up ? y0 : y1 - edge_h;
            draw_list->AddRectFilled(ImVec2(x0, ey0), ImVec2(x1, ey0 + edge_h), theme::kPlatformTop);
        }
        if (w_px > 42.0f * s && h_px > 10.0f * s && normal != nullptr) {
            CenteredText(draw_list, normal, label_size,
                         ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f + s), "移动平台#" + ObjIdText(obj),
                         theme::kPlatformLabel);
        }
    }
    if (selected) {
        DrawSelectionRect(draw_list, x0, y0, x1, y1, cell_px);
    }
}

void EditorApp::DrawSpawn(ImDrawList* draw_list, const ImVec2& origin, float scale, float cell_px, const Json& obj,
                          bool selected) {
    const float s = ui_scale_;
    const float x = origin.x + static_cast<float>(ObjNumber(obj, "x") * scale);
    const float y = origin.y + static_cast<float>(ObjNumber(obj, "y") * scale);
    const float radius = std::max(7.0f * s, cell_px * 0.34f);
    const float line_w = std::max(1.0f, 1.5f * s);
    const int index = ParseSpawnIndex(obj);
    const ImVec2 center(x, y);
    draw_list->AddEllipseFilled(center, ImVec2(radius, radius), theme::kSpawn, 0.0f, 32);
    draw_list->AddEllipse(center, ImVec2(radius, radius), theme::kSpawnText, 0.0f, 32, line_w);
    ImFont* bold = UiBoldFont() != nullptr ? UiBoldFont() : UiNormalFont();
    if (bold != nullptr) {
        CenteredText(draw_list, bold, 9.0f * s, center, index >= 0 ? "P" + std::to_string(index + 1) : "P?",
                     theme::kSpawnText);
    }
    if (selected) {
        const float gap = 3.0f * s;
        DashedEllipse(draw_list, center, radius + gap, radius + gap, theme::kSelect, line_w, std::max(2.0f, 4.0f * s),
                      std::max(2.0f, 3.0f * s));
    }
}

void EditorApp::DrawSelectionRect(ImDrawList* draw_list, float x0, float y0, float x1, float y1, float /*cell_px*/) {
    const float s = ui_scale_;
    const float gap = 2.0f * s;
    DashedRect(draw_list, x0 - gap, y0 - gap, x1 + gap, y1 + gap, theme::kSelect, std::max(1.0f, 1.5f * s),
               std::max(2.0f, 4.0f * s), std::max(2.0f, 3.0f * s));
}

// ---------------------------------------------------------------------------
// 鼠标交互
// ---------------------------------------------------------------------------

int EditorApp::HitTest(double mx, double my) const {
    const int count = doc_.ObjectCount();
    for (int i = count - 1; i >= 0; --i) {
        const Json& obj = doc_.ObjectAt(i);
        const ObjectKind kind = ClassifyObject(obj);
        const double x = ObjNumber(obj, "x");
        const double y = ObjNumber(obj, "y");
        if (kind == ObjectKind::Spawn) {
            const double dist = std::hypot(mx - x, my - y);
            if (dist <= std::max(12.0, kTileSize * 0.45)) {
                return i;
            }
        } else if (kind == ObjectKind::RotatingBoard) {
            const RotatingBoardGeometry geo = ComputeRotatingBoardGeometry(obj);
            if (PointInPolygon(mx, my, geo.corners)) {
                return i;
            }
        } else {
            const double w = ObjNumber(obj, "width");
            const double h = ObjNumber(obj, "height");
            const double pad = 4.0;
            if (x - pad <= mx && mx <= x + std::max(w, 1.0) + pad && y - pad <= my &&
                my <= y + std::max(h, 1.0) + pad) {
                return i;
            }
        }
    }
    return -1;
}

void EditorApp::SelectObject(int index, bool scroll_to) {
    if (index < -1 || index >= doc_.ObjectCount()) {
        index = -1;
    }
    selected_ = index;
    RebuildProperties();
    if (scroll_to && index >= 0) {
        scroll_to_selected_ = true;
    }
}

void EditorApp::OnCanvasMouseDown(double mx, double my) {
    const int col = std::max(0, std::min(doc_.Width() - 1, static_cast<int>(std::floor(mx / kTileSize))));
    const int trow = std::max(0, std::min(doc_.Height() - 1, static_cast<int>(std::floor(my / kTileSize))));
    paint_undo_pushed_ = false;
    has_last_paint_ = false;
    drag_obj_ = -1;
    drag_undo_pushed_ = false;

    if (mode_ == "paint_solid" || mode_ == "paint_oneway" || mode_ == "erase") {
        PaintCell(col, trow, mode_);
        has_last_paint_ = true;
        last_paint_col_ = col;
        last_paint_row_ = trow;
        last_paint_mode_ = mode_;
        return;
    }
    if (mode_.rfind("place_", 0) == 0) {
        PlaceObject(mode_, col, trow);
        return;
    }
    // select / move
    const int hit = HitTest(mx, my);
    SelectObject(hit, true);
    if (hit >= 0) {
        drag_obj_ = hit;
        const Json& obj = doc_.ObjectAt(hit);
        if (ClassifyObject(obj) == ObjectKind::Spawn) {
            drag_offset_x_ = 0.0;
            drag_offset_y_ = 0.0;
        } else {
            drag_offset_x_ = mx - ObjNumber(obj, "x");
            drag_offset_y_ = my - ObjNumber(obj, "y");
        }
        SetStatus("已选中：" + ObjectLabel(hit));
    } else {
        SetStatus("未选中对象");
    }
}

void EditorApp::PaintCell(int col, int trow, const std::string& mode) {
    if (mode == "erase") {
        bool changed = false;
        if (!paint_undo_pushed_) {
            if (doc_.GetTile(false, col, trow) != 0 || doc_.GetTile(true, col, trow) != 0) {
                PushUndo();
                paint_undo_pushed_ = true;
            }
        }
        if (doc_.SetTile(false, col, trow, TileKind::Erase)) {
            changed = true;
        }
        if (doc_.SetTile(true, col, trow, TileKind::Erase)) {
            changed = true;
        }
        if (changed) {
            SetDirty(true);
        }
        return;
    }
    const bool one_way = (mode == "paint_oneway");
    const TileKind kind = one_way ? TileKind::OneWay : TileKind::Solid;
    const int new_gid = one_way ? doc_.OneWayGid() : doc_.SolidGid();
    if (doc_.GetTile(one_way, col, trow) == new_gid) {
        return;
    }
    if (!paint_undo_pushed_) {
        PushUndo();
        paint_undo_pushed_ = true;
    }
    doc_.SetTile(one_way, col, trow, kind);
    SetDirty(true);
}

void EditorApp::OnCanvasMouseDrag(double mx, double my) {
    if (mode_ == "paint_solid" || mode_ == "paint_oneway" || mode_ == "erase") {
        if (!has_last_paint_) {
            return;
        }
        const int col = std::max(0, std::min(doc_.Width() - 1, static_cast<int>(std::floor(mx / kTileSize))));
        const int trow = std::max(0, std::min(doc_.Height() - 1, static_cast<int>(std::floor(my / kTileSize))));
        const int last_col = last_paint_col_;
        const int last_trow = last_paint_row_;
        if (col == last_col && trow == last_trow && last_paint_mode_ == mode_) {
            return;
        }
        const int steps = std::max(std::abs(col - last_col), std::abs(trow - last_trow));
        if (steps > 0) {
            for (int step = 1; step <= steps; ++step) {
                const int cx = static_cast<int>(
                    std::llround(last_col + (col - last_col) * static_cast<double>(step) / steps));
                const int cy = static_cast<int>(
                    std::llround(last_trow + (trow - last_trow) * static_cast<double>(step) / steps));
                PaintCell(cx, cy, mode_);
            }
        }
        has_last_paint_ = true;
        last_paint_col_ = col;
        last_paint_row_ = trow;
        last_paint_mode_ = mode_;
        return;
    }
    if (drag_obj_ < 0 || drag_obj_ >= doc_.ObjectCount()) {
        return;
    }
    Json& obj = doc_.ObjectAt(drag_obj_);
    double nx = mx - drag_offset_x_;
    double ny = my - drag_offset_y_;
    nx = std::round(nx / kDragSnap) * kDragSnap;
    ny = std::round(ny / kDragSnap) * kDragSnap;
    nx = std::max(-static_cast<double>(kTileSize),
                  std::min(static_cast<double>(doc_.PixelWidth()), nx));
    ny = std::max(-static_cast<double>(kTileSize),
                  std::min(static_cast<double>(doc_.PixelHeight()), ny));
    const double old_x = ObjNumber(obj, "x");
    const double old_y = ObjNumber(obj, "y");
    if (std::abs(nx - old_x) < 1e-9 && std::abs(ny - old_y) < 1e-9) {
        return;
    }
    std::vector<int> bound_specials;
    if (ClassifyObject(obj) == ObjectKind::MovingPlatform) {
        bound_specials = BoundSpecials(drag_obj_);
    }
    if (!drag_undo_pushed_) {
        PushUndo();
        drag_undo_pushed_ = true;
    }
    const double dx_move = nx - old_x;
    const double dy_move = ny - old_y;
    obj["x"] = nx;
    obj["y"] = ny;
    for (int special_index : bound_specials) {
        Json& special = doc_.ObjectAt(special_index);
        special["x"] = ObjNumber(special, "x") + dx_move;
        special["y"] = ObjNumber(special, "y") + dy_move;
    }
    SetDirty(true);
    if (!prop_fields_.empty()) {
        LoadPropertyValues();
    }
    SetStatus("移动 " + ObjectLabel(drag_obj_) + "  尺寸 " + FormatNumber(ObjNumber(obj, "width")) + "×" +
              FormatNumber(ObjNumber(obj, "height")));
}

void EditorApp::OnCanvasMouseUp() {
    const bool moved_or_edited = drag_obj_ >= 0 && drag_undo_pushed_;
    paint_undo_pushed_ = false;
    has_last_paint_ = false;
    drag_obj_ = -1;
    drag_undo_pushed_ = false;
    if (moved_or_edited) {
        RefreshAll();
    }
}

void EditorApp::PlaceObject(const std::string& mode, int col, int trow) {
    const Facing orientation = orientation_;
    if (mode == "place_wormhole") {
        if (!has_pending_wormhole_) {
            has_pending_wormhole_ = true;
            pending_col_ = col;
            pending_row_ = trow;
            pending_facing_ = orientation;
            SetStatus("已标记第 1 个虫洞：请点击第 2 个格子完成配对（Esc 取消）");
            return;
        }
        if (pending_col_ == col && pending_row_ == trow) {
            SetStatus("第二个虫洞不能与第一个在同一格");
            return;
        }
        if (doc_.CountEntities() + 2 > kMaxMapEntities) {
            ShowWarning("对象过多", "地图实体数量上限 " + std::to_string(kMaxMapEntities) + " 个。");
            return;
        }
        PushUndo();
        std::pair<int, int> pair;
        try {
            pair = doc_.AddWormholePair(pending_col_, pending_row_, col, trow, FacingToEnglish(pending_facing_));
        } catch (const MapError& e) {
            undo_stack_.pop_back();
            has_pending_wormhole_ = false;
            ShowError("虫洞对无效", e.what());
            return;
        }
        has_pending_wormhole_ = false;
        SetDirty(true);
        selected_ = pair.second;
        RefreshAll();
        const int pair_id = WormholePairId(doc_.ObjectAt(pair.second));
        SetStatus("已放置虫洞对 #" + std::to_string(pair_id) + "：两个虫洞已自动配对");
        return;
    }

    int spawn_index = -1;
    if (mode == "place_spawn1") {
        spawn_index = 0;
    } else if (mode == "place_spawn2") {
        spawn_index = 1;
    } else if (mode == "place_spawn3") {
        spawn_index = 2;
    } else if (mode == "place_spawn4") {
        spawn_index = 3;
    }
    if (spawn_index >= 0) {
        const int count = doc_.ObjectCount();
        for (int i = 0; i < count; ++i) {
            const Json& obj = doc_.ObjectAt(i);
            if (ClassifyObject(obj) == ObjectKind::Spawn && ParseSpawnIndex(obj) == spawn_index) {
                const std::string name = "spawn" + std::to_string(spawn_index + 1);
                ShowWarning("出生点已存在", name + " 已存在，请拖动已有出生点。");
                SetStatus(name + " 已存在");
                return;
            }
        }
    } else {
        const bool is_special = (mode == "place_spring" || mode == "place_spike" || mode == "place_accel" ||
                                 mode == "place_platform" || mode == "place_rotating_board");
        if (!is_special) {
            return;
        }
        if (doc_.CountEntities() >= kMaxMapEntities) {
            ShowWarning("对象过多", "地图实体数量已达上限 " + std::to_string(kMaxMapEntities) + " 个。");
            return;
        }
    }

    PushUndo();
    int obj_index = -1;
    try {
        if (spawn_index >= 0) {
            obj_index = doc_.AddSpawn(col, trow, spawn_index);
        } else if (mode == "place_spring") {
            obj_index = doc_.AddSpring(col, trow, orientation);
        } else if (mode == "place_spike") {
            obj_index = doc_.AddSpike(col, trow, orientation);
        } else if (mode == "place_accel") {
            obj_index = doc_.AddAccelLane(col, trow, orientation);
        } else if (mode == "place_platform") {
            obj_index = doc_.AddMovingPlatform(col, trow, orientation);
        } else if (mode == "place_rotating_board") {
            obj_index = doc_.AddRotatingBoard(col, trow, orientation);
        }
    } catch (const MapError& e) {
        undo_stack_.pop_back();
        ShowError("放置失败", e.what());
        return;
    }
    if (obj_index < 0) {
        undo_stack_.pop_back();
        return;
    }
    SetDirty(true);
    selected_ = obj_index;
    RefreshAll();
    SetStatus("已放置：" + ObjectLabel(obj_index) + "（格 " + std::to_string(col) + "," + std::to_string(trow) + "）");
}

} // namespace sf::maped
