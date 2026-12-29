#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include <raylib.h>

namespace sf::front::release_ui {

// Languages selectable in the Release settings panel. The order here is also
// the display order of the language dropdown, so keep it stable.
enum class Language : uint8_t {
    English = 0,
    SimplifiedChinese = 1,
};

constexpr int kLanguageCount = 2;

const char* LanguageCode(Language language);
const char* LanguageNativeName(Language language);
int LanguageIndex(Language language);
Language LanguageFromIndex(int index);
bool ParseLanguageCode(const std::string& code, Language& out);

// Loads assets/lang/<code>.json and locates a system CJK font for non-ASCII
// Release UI text. Safe to call once after the window has been created.
bool InitLocalization(const std::string& root);
void ShutdownLocalization();
void SetLanguage(Language language);
Language CurrentLanguage();

// Translation lookup: current language -> English fallback -> key itself.
const char* Tr(const char* key);

template <typename... Args>
std::string TrFormat(const char* key, Args... args) {
    char buffer[512];
    std::snprintf(buffer, sizeof(buffer), Tr(key), args...);
    return std::string(buffer);
}

// Release UI drawing helpers: pure ASCII keeps raylib's default pixel font,
// while strings containing non-ASCII characters use the loaded CJK UI font.
int MeasureLocalizedText(const char* text, int fontSizePx);
void DrawLocalizedText(const char* text, int posX, int posY, int fontSizePx, Color color);

} // namespace sf::front::release_ui
