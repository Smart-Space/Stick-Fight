#include "front/release/customize_ui.h"

#include <algorithm>
#include <cmath>

#include "front/release/localization.h"
#include "front/weapon/weapon_render.h"

namespace sf::front::release_ui {

namespace {

const Color kPlayerColors[kColorCount] = {
    {64, 132, 240, 255},  {255, 150, 60, 255},  {245, 196, 64, 255},  {86, 196, 112, 255},
    {64, 200, 214, 255},  {174, 112, 232, 255}, {240, 120, 170, 255}, {150, 220, 80, 255},
    {232, 72, 82, 255},   {255, 112, 96, 255},  {248, 172, 44, 255},  {76, 222, 160, 255},
    {38, 170, 168, 255},  {92, 178, 250, 255},  {112, 104, 240, 255}, {226, 84, 204, 255},
    {250, 100, 134, 255}, {186, 150, 252, 255}, {255, 188, 132, 255}, {96, 232, 226, 255},
    {200, 58, 84, 255},   {40, 138, 224, 255},  {134, 82, 212, 255},  {44, 152, 106, 255},
};

constexpr Color kTextSecondary{84, 104, 134, 255};
constexpr Color kAccentBlue{64, 132, 240, 255};

constexpr float kPopupPad = 10.0f;
constexpr float kPopupHeaderH = 30.0f;
constexpr int kPopupColumns = 2;
constexpr int kPopupVisibleRows = 3;
constexpr float kPopupViewportPad = 4.0f;
constexpr float kPopupCellH = 58.0f;
constexpr float kPopupRowGap = 8.0f;
constexpr float kPopupColGap = 8.0f;
constexpr float kPopupScrollbarW = 7.0f;
constexpr float kPopupScrollbarGap = 7.0f;
constexpr float kPopupMinW = 286.0f;
constexpr float kPopupWheelStep = 48.0f;

Rectangle Px(Rectangle r, float s) {
    return {r.x * s, r.y * s, r.width * s, r.height * s};
}

bool PointInRect(Vector2 p, Rectangle r) {
    return p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y && p.y <= r.y + r.height;
}

void DrawTextLeft(const char* text, float x, float y, float fontSize, Color color, float s) {
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    DrawLocalizedText(text, static_cast<int>(std::lround(x * s)),
                      static_cast<int>(std::lround(y * s)), fs, color);
}

void DrawPanel(Rectangle logical, float s, Color fill, Color border, float roundness,
               float lineThick) {
    const Rectangle r = Px(logical, s);
    DrawRectangleRounded(r, roundness, 12, fill);
    DrawRectangleRoundedLinesEx(r, roundness, 12, std::max(1.0f, lineThick * s), border);
}

int PopupRows(int weaponCount) {
    return std::max(1, (std::max(0, weaponCount) + kPopupColumns - 1) / kPopupColumns);
}

float ViewportHeightForRows(int rows) {
    return static_cast<float>(rows) * kPopupCellH +
           static_cast<float>(std::max(0, rows - 1)) * kPopupRowGap;
}

float PopupContentHeight(int weaponCount) {
    return 2.0f * kPopupViewportPad + ViewportHeightForRows(PopupRows(weaponCount));
}

float PopupMaxScroll(Rectangle popup, int weaponCount) {
    const float viewportH = ComputeWeaponPopupViewport(popup).height;
    return std::max(0.0f, PopupContentHeight(weaponCount) - viewportH);
}

Rectangle PopupScrollbarTrack(Rectangle popup) {
    const Rectangle vp = ComputeWeaponPopupViewport(popup);
    return {popup.x + popup.width - kPopupPad - kPopupScrollbarW, vp.y + kPopupViewportPad,
            kPopupScrollbarW, std::max(1.0f, vp.height - 2.0f * kPopupViewportPad)};
}

Rectangle PopupScrollbarThumb(Rectangle popup, int weaponCount, float scroll) {
    const float maxScroll = PopupMaxScroll(popup, weaponCount);
    if (maxScroll <= 0.0f) {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    const Rectangle track = PopupScrollbarTrack(popup);
    const float viewportH = ComputeWeaponPopupViewport(popup).height;
    const float contentH = PopupContentHeight(weaponCount);
    const float thumbH = std::clamp(track.height * (viewportH / std::max(1.0f, contentH)),
                                    std::min(28.0f, track.height), track.height);
    const float t = std::clamp(scroll / maxScroll, 0.0f, 1.0f);
    return {track.x, track.y + t * (track.height - thumbH), track.width, thumbH};
}

Rectangle PopupScrollbarHit(Rectangle popup) {
    const Rectangle track = PopupScrollbarTrack(popup);
    return {track.x - 5.0f, track.y, track.width + 10.0f, track.height};
}

} // namespace

Color PlayerColor(int index) {
    index %= kColorCount;
    if (index < 0) {
        index += kColorCount;
    }
    return kPlayerColors[index];
}

void LayoutColorSwatches(Rectangle area, Rectangle* outRects, float cellSize, float gapX,
                         float gapY) {
    if (outRects == nullptr) {
        return;
    }
    const float gridW =
        static_cast<float>(kColorColumns) * cellSize + static_cast<float>(kColorColumns - 1) * gapX;
    const float gridH =
        static_cast<float>(kColorRows) * cellSize + static_cast<float>(kColorRows - 1) * gapY;
    const float startX = area.x + (area.width - gridW) * 0.5f;
    const float startY = area.y + (area.height - gridH) * 0.5f;
    for (int i = 0; i < kColorCount; ++i) {
        const int row = i / kColorColumns;
        const int col = i % kColorColumns;
        outRects[i] = {startX + static_cast<float>(col) * (cellSize + gapX),
                       startY + static_cast<float>(row) * (cellSize + gapY), cellSize, cellSize};
    }
}

int HitColorSwatch(const Rectangle* rects, Vector2 mouse) {
    if (rects == nullptr) {
        return -1;
    }
    for (int i = 0; i < kColorCount; ++i) {
        if (PointInRect(mouse, rects[i])) {
            return i;
        }
    }
    return -1;
}

void DrawColorSwatches(const Rectangle* rects, int selected, Vector2 mouse, float s) {
    if (rects == nullptr) {
        return;
    }
    const Rectangle grid{rects[0].x, rects[0].y,
                         rects[kColorCount - 1].x + rects[kColorCount - 1].width - rects[0].x,
                         rects[kColorCount - 1].y + rects[kColorCount - 1].height - rects[0].y};
    const Rectangle panel{grid.x - kColorPalettePad, grid.y - kColorPalettePad,
                          grid.width + 2.0f * kColorPalettePad,
                          grid.height + 2.0f * kColorPalettePad};
    const Rectangle panelPx = Px(panel, s);
    DrawRectangleRounded(panelPx, 0.12f, 14, Color{228, 240, 255, 165});
    DrawRectangleRoundedLinesEx(panelPx, 0.12f, 14, std::max(1.0f, 1.2f * s),
                                Color{170, 199, 233, 230});

    for (int i = 0; i < kColorCount; ++i) {
        const Rectangle cr = rects[i];
        const bool hover = PointInRect(mouse, cr);
        const Rectangle tile{cr.x + 2.5f, cr.y + 2.5f, cr.width - 5.0f, cr.height - 5.0f};
        const Rectangle tilePx = Px(tile, s);
        DrawRectangleRounded(tilePx, 0.32f, 12, PlayerColor(i));
        DrawRectangleRounded(
            {tilePx.x + 2.0f * s, tilePx.y + 1.5f * s, tilePx.width - 4.0f * s,
             tilePx.height * 0.32f},
            0.36f, 8, Color{255, 255, 255, 44});
        if (i == selected) {
            DrawRectangleRoundedLinesEx(tilePx, 0.32f, 12, 2.2f * s, Color{26, 66, 136, 255});
        } else if (hover) {
            DrawRectangleRoundedLinesEx(tilePx, 0.32f, 12, 1.6f * s, Color{255, 255, 255, 235});
        }
    }
}

void OpenWeaponPopup(CustomizeUiState& state, Rectangle popup, int weaponCount, int selected) {
    state.weaponPopupOpen = true;
    state.headgearPopupOpen = false;
    state.headgearScrollDragging = false;
    state.weaponScrollDragging = false;
    state.weaponScrollGrab = 0.0f;
    const int count = std::max(0, weaponCount);
    if (count <= 0) {
        state.weaponScroll = 0.0f;
        return;
    }
    const int clamped = std::clamp(selected, 0, count - 1);
    const Rectangle vp = ComputeWeaponPopupViewport(popup);
    const Rectangle cell = WeaponPopupCell(popup, clamped, 0.0f);
    const float reveal =
        std::max(0.0f, (cell.y + cell.height) - (vp.y + vp.height - kPopupViewportPad));
    state.weaponScroll = std::clamp(reveal, 0.0f, PopupMaxScroll(popup, count));
}

void OpenHeadgearPopup(CustomizeUiState& state) {
    CloseWeaponPopup(state);
    state.headgearPopupOpen = true;
    state.headgearScrollDragging = false;
    state.headgearScrollGrab = 0.0f;
}

void CloseWeaponPopup(CustomizeUiState& state) {
    state.weaponPopupOpen = false;
    state.weaponScrollDragging = false;
    state.weaponScrollGrab = 0.0f;
}

void CloseCustomizePopups(CustomizeUiState& state) {
    CloseWeaponPopup(state);
    state.headgearPopupOpen = false;
    state.headgearScroll = 0.0f;
    state.headgearScrollDragging = false;
    state.headgearScrollGrab = 0.0f;
}

void DrawWeaponSelector(Rectangle button, const WeaponDB& weapons, int selected, Color actorColor,
                        bool hover, bool open, float s) {
    const Rectangle r = Px(button, s);
    const Color fill = (hover || open) ? Color{224, 238, 255, 248} : Color{248, 252, 255, 226};
    const Color border = (hover || open) ? Color{110, 158, 228, 255} : Color{160, 196, 234, 255};
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);

    if (!weapons.weapons.empty()) {
        const int clamped = std::clamp(selected, 0, static_cast<int>(weapons.weapons.size()) - 1);
        const WeaponDef& def = weapons.weapons[static_cast<size_t>(clamped)];
        const Rectangle iconBox{button.x + 10.0f, button.y + 4.0f, button.width - 46.0f, button.height - 8.0f};
        DrawWeaponPreview(def.kind, def.pendulum, iconBox, actorColor, s);
    }

    const char* arrow = open ? "^" : "v";
    const int afs = std::max(1, static_cast<int>(std::lround(17.0f * s)));
    DrawLocalizedText(
        arrow, static_cast<int>(std::lround((button.x + button.width - 26.0f) * s)),
        static_cast<int>(std::lround((button.y + button.height * 0.5f) * s -
                                     static_cast<float>(afs) * 0.52f)),
        afs, kTextSecondary);
}

Rectangle ComputeWeaponPopup(Rectangle weaponButton, int weaponCount) {
    const int rows = PopupRows(weaponCount);
    const int visibleRows = std::min(rows, kPopupVisibleRows);
    const float viewportH =
        ViewportHeightForRows(visibleRows) + 2.0f * kPopupViewportPad;
    const float popupH = kPopupHeaderH + viewportH + kPopupPad;
    const float popupW = std::max(weaponButton.width, kPopupMinW);
    return {weaponButton.x + (weaponButton.width - popupW) * 0.5f,
            weaponButton.y - popupH, popupW, popupH};
}

Rectangle ComputeWeaponPopupViewport(Rectangle popup) {
    const float rightGutter = kPopupScrollbarGap + kPopupScrollbarW;
    return {popup.x + kPopupPad, popup.y + kPopupHeaderH,
            std::max(1.0f, popup.width - 2.0f * kPopupPad - rightGutter),
            std::max(1.0f, popup.height - kPopupHeaderH - kPopupPad)};
}

Rectangle WeaponPopupCell(Rectangle popup, int index, float scroll) {
    const Rectangle vp = ComputeWeaponPopupViewport(popup);
    const float innerW = std::max(1.0f, vp.width - 2.0f * kPopupViewportPad);
    const float cellW = (innerW - static_cast<float>(kPopupColumns - 1) * kPopupColGap) /
                        static_cast<float>(kPopupColumns);
    const int row = index / kPopupColumns;
    const int col = index % kPopupColumns;
    return {vp.x + kPopupViewportPad + static_cast<float>(col) * (cellW + kPopupColGap),
            vp.y + kPopupViewportPad + static_cast<float>(row) * (kPopupCellH + kPopupRowGap) - scroll,
            cellW, kPopupCellH};
}

WeaponPopupUpdate UpdateWeaponPopup(CustomizeUiState& state, Rectangle popup, int weaponCount,
                                    Vector2 mouse, float wheelDelta, bool clickPressed,
                                    bool mouseDown) {
    WeaponPopupUpdate out{};
    const int count = std::max(0, weaponCount);
    const float maxScroll = PopupMaxScroll(popup, count);
    state.weaponScroll = std::clamp(state.weaponScroll, 0.0f, maxScroll);
    if (maxScroll <= 0.0f) {
        state.weaponScroll = 0.0f;
        state.weaponScrollDragging = false;
    }

    const Rectangle vp = ComputeWeaponPopupViewport(popup);
    const Rectangle track = PopupScrollbarTrack(popup);
    const Rectangle scrollHit = PopupScrollbarHit(popup);

    if (wheelDelta != 0.0f && maxScroll > 0.0f) {
        state.weaponScroll =
            std::clamp(state.weaponScroll - wheelDelta * kPopupWheelStep, 0.0f, maxScroll);
    }

    if (maxScroll > 0.0f) {
        const Rectangle thumb = PopupScrollbarThumb(popup, count, state.weaponScroll);
        if (clickPressed && PointInRect(mouse, scrollHit)) {
            state.weaponScrollDragging = true;
            state.weaponScrollGrab =
                PointInRect(mouse, thumb) ? (mouse.y - thumb.y) : (thumb.height * 0.5f);
            out.keepOpen = true;
        }
        if (state.weaponScrollDragging) {
            out.keepOpen = true;
            if (mouseDown) {
                const Rectangle currentThumb =
                    PopupScrollbarThumb(popup, count, state.weaponScroll);
                const float travel = std::max(1.0f, track.height - currentThumb.height);
                const float t = std::clamp(
                    (mouse.y - state.weaponScrollGrab - track.y) / travel, 0.0f, 1.0f);
                state.weaponScroll = t * maxScroll;
            } else {
                state.weaponScrollDragging = false;
            }
        }
    }

    if (clickPressed && !out.keepOpen && PointInRect(mouse, popup)) {
        out.keepOpen = true;
        if (PointInRect(mouse, vp)) {
            for (int i = 0; i < count; ++i) {
                if (PointInRect(mouse, WeaponPopupCell(popup, i, state.weaponScroll))) {
                    out.clickedWeapon = i;
                    break;
                }
            }
        }
    }
    return out;
}

void DrawWeaponPopup(const CustomizeUiState& state, Rectangle popup, const WeaponDB& weapons,
                     int selected, Color actorColor, Vector2 mouse, float s) {
    const Rectangle popPx = Px(popup, s);
    DrawRectangleRounded({popPx.x + 4.0f * s, popPx.y + 5.0f * s, popPx.width, popPx.height}, 0.06f,
                         12, Color{20, 40, 74, 55});
    DrawPanel(popup, s, Color{251, 254, 255, 250}, Color{96, 148, 220, 255}, 0.06f, 2.0f);
    DrawTextLeft(Tr("weapon.select"), popup.x + kPopupPad, popup.y + 8.5f, 12.5f, kTextSecondary, s);

    const int count = static_cast<int>(weapons.weapons.size());
    const Rectangle vp = ComputeWeaponPopupViewport(popup);
    const Rectangle vpPx = Px(vp, s);
    const int sx = static_cast<int>(std::floor(vpPx.x));
    const int sy = static_cast<int>(std::floor(vpPx.y));
    const int sw = static_cast<int>(std::ceil(vpPx.x + vpPx.width)) - sx;
    const int sh = static_cast<int>(std::ceil(vpPx.y + vpPx.height)) - sy;
    BeginScissorMode(sx, sy, std::max(0, sw), std::max(0, sh));
    for (int i = 0; i < count; ++i) {
        const Rectangle cell = WeaponPopupCell(popup, i, state.weaponScroll);
        if (cell.y + cell.height <= vp.y || cell.y >= vp.y + vp.height) {
            continue;
        }
        const bool isSelected = (i == selected);
        const bool hover = PointInRect(mouse, cell) && PointInRect(mouse, vp);
        Color fill = Color{240, 247, 255, 238};
        if (isSelected) {
            fill = Color{210, 231, 255, 255};
        } else if (hover) {
            fill = Color{222, 238, 255, 250};
        }
        const Rectangle cellPx = Px(cell, s);
        DrawRectangleRounded(cellPx, 0.22f, 10, fill);
        if (isSelected) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 2.0f * s),
                                        kAccentBlue);
        } else if (hover) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 1.0f * s),
                                        Color{142, 182, 236, 255});
        }
        const WeaponDef& def = weapons.weapons[static_cast<size_t>(i)];
        const Rectangle iconBox{cell.x + 9.0f, cell.y + 5.0f, cell.width - 18.0f, cell.height - 10.0f};
        DrawWeaponPreview(def.kind, def.pendulum, iconBox, actorColor, s);
    }
    EndScissorMode();

    if (PopupMaxScroll(popup, count) > 0.0f) {
        const Rectangle track = PopupScrollbarTrack(popup);
        const Rectangle thumb = PopupScrollbarThumb(popup, count, state.weaponScroll);
        DrawRectangleRounded(Px(track, s), 0.5f, 8, Color{186, 205, 232, 220});
        const bool hot = state.weaponScrollDragging || PointInRect(mouse, thumb);
        DrawRectangleRounded(Px(thumb, s), 0.5f, 8, hot ? Color{42, 102, 214, 255} : Color{64, 132, 240, 235});
    }
}

} // namespace sf::front::release_ui
