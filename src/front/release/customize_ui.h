#pragma once

#include <raylib.h>

#include "sim/types.h"
#include "sim/weapon/weapons.h"

namespace sf::front::release_ui {

// Player color palette shared by the menu and the in-match pause panel.
struct ColorChoice {
    const char* name;
    Color color;
};

constexpr int kColorColumns = 4;
constexpr int kColorRows = 2;
constexpr int kColorCount = kColorColumns * kColorRows;

const ColorChoice& PlayerColorChoice(int index);
Color PlayerColor(int index);

// Layout count color swatches in a 4x2 grid, centered inside `area`.
void LayoutColorSwatches(Rectangle area, Rectangle* outRects, float cellSize, float gapX, float gapY);
int HitColorSwatch(const Rectangle* rects, Vector2 mouse);
void DrawColorSwatches(const Rectangle* rects, int selected, Vector2 mouse, float s);

// Weapon choice widget: selector button + floating scrollable icon grid.
// Weapons are shown by their rendered appearance only (no names), so adding more
// weapons later only grows the scrollable content.
struct CustomizeUiState {
    bool weaponPopupOpen = false;
    float weaponScroll = 0.0f;
    bool weaponScrollDragging = false;
    float weaponScrollGrab = 0.0f;
};

void OpenWeaponPopup(CustomizeUiState& state, Rectangle popup, int weaponCount, int selected);
void CloseWeaponPopup(CustomizeUiState& state);

void DrawWeaponSelector(Rectangle button, const WeaponDB& weapons, int selected, Color actorColor,
                        bool hover, bool open, float s);
Rectangle ComputeWeaponPopup(Rectangle weaponButton, int weaponCount);
Rectangle ComputeWeaponPopupViewport(Rectangle popup);
Rectangle WeaponPopupCell(Rectangle popup, int index, float scroll);

struct WeaponPopupUpdate {
    int clickedWeapon = -1;
    bool keepOpen = false; // click/drag belonged to the popup or its scrollbar
};

// Advances wheel/scrollbar state and resolves clicks inside the popup.
// Call every frame while the popup is open.
WeaponPopupUpdate UpdateWeaponPopup(CustomizeUiState& state, Rectangle popup, int weaponCount,
                                    Vector2 mouse, float wheelDelta, bool clickPressed,
                                    bool mouseDown);
void DrawWeaponPopup(const CustomizeUiState& state, Rectangle popup, const WeaponDB& weapons,
                     int selected, Color actorColor, Vector2 mouse, float s);

} // namespace sf::front::release_ui
