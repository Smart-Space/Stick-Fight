#include "front/release/localization.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <raylib.h>

namespace sf::front::release_ui {

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

struct LocaleData {
    std::string nativeName;
    std::unordered_map<std::string, std::string> texts;
};

LocaleData gLocales[kLanguageCount];
Language gLanguage = Language::English;
Font gUiFont{};
bool gUiFontReady = false;

constexpr int kUiFontBaseSize = 96;
constexpr float kUiFontSpacingRatio = 0.035f;

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

bool DecodeUtf8(const std::string& text, size_t& i, int& cp) {
    if (i >= text.size()) {
        return false;
    }
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    if (lead < 0x80) {
        cp = lead;
        ++i;
        return true;
    }
    int extra = 0;
    int value = 0;
    if ((lead & 0xE0u) == 0xC0u) {
        extra = 1;
        value = lead & 0x1Fu;
    } else if ((lead & 0xF0u) == 0xE0u) {
        extra = 2;
        value = lead & 0x0Fu;
    } else if ((lead & 0xF8u) == 0xF0u) {
        extra = 3;
        value = lead & 0x07u;
    } else {
        ++i;
        cp = 0xFFFD;
        return true;
    }
    if (i + static_cast<size_t>(extra) >= text.size()) {
        i = text.size();
        cp = 0xFFFD;
        return true;
    }
    for (int n = 1; n <= extra; ++n) {
        const unsigned char next = static_cast<unsigned char>(text[i + static_cast<size_t>(n)]);
        if ((next & 0xC0u) != 0x80u) {
            i += static_cast<size_t>(n);
            cp = 0xFFFD;
            return true;
        }
        value = (value << 6) | (next & 0x3Fu);
    }
    i += static_cast<size_t>(extra) + 1;
    cp = value;
    return true;
}

template <typename Fn>
void ForEachCodepoint(const std::string& text, Fn&& fn) {
    size_t i = 0;
    int cp = 0;
    while (DecodeUtf8(text, i, cp)) {
        fn(cp);
    }
}

bool LoadLocaleFile(const std::string& path, LocaleData& out) {
    try {
        std::ifstream file(PathFromUtf8(path));
        if (!file) {
            return false;
        }
        Json j = Json::parse(file);
        if (!j.is_object()) {
            return false;
        }
        out.texts.clear();
        out.nativeName.clear();
        if (j.contains("name") && j["name"].is_string()) {
            out.nativeName = j["name"].get<std::string>();
        }
        if (j.contains("texts") && j["texts"].is_object()) {
            for (auto it = j["texts"].begin(); it != j["texts"].end(); ++it) {
                if (it.value().is_string()) {
                    out.texts[it.key()] = it.value().get<std::string>();
                }
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool ContainsNonAscii(const char* text) {
    if (text == nullptr) {
        return false;
    }
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p != 0; ++p) {
        if (*p >= 0x80u) {
            return true;
        }
    }
    return false;
}

const char* FallbackNativeName(Language language) {
    return language == Language::SimplifiedChinese ? "中文(简体)" : "English";
}

std::string FindSystemCjkFont() {
#if defined(_WIN32)
    const char* windir = std::getenv("WINDIR");
    const std::string fontsDir =
        (windir != nullptr && windir[0] != '\0' ? std::string(windir) : std::string("C:\\Windows")) +
        "\\Fonts\\";
    // raylib's stb_truetype loader handles single-face TTF files, so prefer
    // common Windows CJK TTFs over TTC collections like msyh.ttc.
    const char* candidates[] = {"simhei.ttf", "Deng.ttf", "msyh.ttf", "msjh.ttf"};
    for (const char* name : candidates) {
        const std::string candidate = fontsDir + name;
        std::error_code ec;
        if (fs::is_regular_file(PathFromUtf8(candidate), ec) && !ec) {
            return candidate;
        }
    }
#endif
    return {};
}

} // namespace

const char* LanguageCode(Language language) {
    return language == Language::SimplifiedChinese ? "zh-CN" : "en";
}

const char* LanguageNativeName(Language language) {
    const int index = LanguageIndex(language);
    if (!gLocales[index].nativeName.empty()) {
        return gLocales[index].nativeName.c_str();
    }
    return FallbackNativeName(language);
}

int LanguageIndex(Language language) {
    const int index = static_cast<int>(language);
    if (index < 0 || index >= kLanguageCount) {
        return 0;
    }
    return index;
}

Language LanguageFromIndex(int index) {
    if (index < 0 || index >= kLanguageCount) {
        return Language::English;
    }
    return static_cast<Language>(index);
}

bool ParseLanguageCode(const std::string& code, Language& out) {
    std::string lower;
    lower.reserve(code.size());
    for (unsigned char ch : code) {
        if (ch == '_') {
            lower.push_back('-');
        } else {
            lower.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (lower == "zh" || lower == "zh-cn" || lower == "zh-hans" || lower == "chinese") {
        out = Language::SimplifiedChinese;
        return true;
    }
    if (lower == "en" || lower == "en-us" || lower == "en-gb" || lower == "english") {
        out = Language::English;
        return true;
    }
    return false;
}

bool InitLocalization(const std::string& root) {
    ShutdownLocalization();
    for (int i = 0; i < kLanguageCount; ++i) {
        gLocales[i] = LocaleData{};
    }
    gLanguage = Language::English;

    LoadLocaleFile(root + "assets/lang/en.json", gLocales[LanguageIndex(Language::English)]);
    LoadLocaleFile(root + "assets/lang/zh-CN.json",
                   gLocales[LanguageIndex(Language::SimplifiedChinese)]);

    std::vector<unsigned char> seen(0x110000u, 0);
    std::vector<int> codepoints;
    auto addCodepoint = [&](int cp) {
        if (cp >= 32 && cp < 0x110000 && seen[static_cast<size_t>(cp)] == 0) {
            seen[static_cast<size_t>(cp)] = 1;
            codepoints.push_back(cp);
        }
    };
    for (int cp = 32; cp <= 126; ++cp) {
        addCodepoint(cp);
    }
    for (int i = 0; i < kLanguageCount; ++i) {
        ForEachCodepoint(gLocales[i].nativeName, addCodepoint);
        for (const auto& entry : gLocales[i].texts) {
            ForEachCodepoint(entry.second, addCodepoint);
        }
    }
    std::sort(codepoints.begin(), codepoints.end());

    const std::string fontPath = FindSystemCjkFont();
    Font font{};
    if (!fontPath.empty()) {
        font = LoadFontEx(fontPath.c_str(), kUiFontBaseSize, codepoints.data(),
                          static_cast<int>(codepoints.size()));
    }
    if (font.texture.id != 0 && font.glyphCount > 0) {
        SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
        gUiFont = font;
        gUiFontReady = true;
        TraceLog(LOG_INFO, "StickFight: loaded system UI font: %s", fontPath.c_str());
    } else {
        TraceLog(LOG_WARNING, "StickFight: no usable system CJK UI font found");
    }
    return true;
}

void ShutdownLocalization() {
    if (gUiFontReady) {
        UnloadFont(gUiFont);
        gUiFont = Font{};
        gUiFontReady = false;
    }
}

void SetLanguage(Language language) {
    gLanguage = LanguageFromIndex(LanguageIndex(language));
}

Language CurrentLanguage() {
    return gLanguage;
}

const char* Tr(const char* key) {
    if (key == nullptr) {
        return "";
    }
    const auto& current = gLocales[LanguageIndex(gLanguage)].texts;
    auto it = current.find(key);
    if (it != current.end()) {
        return it->second.c_str();
    }
    const auto& fallback = gLocales[LanguageIndex(Language::English)].texts;
    it = fallback.find(key);
    if (it != fallback.end()) {
        return it->second.c_str();
    }
    return key;
}

int MeasureLocalizedText(const char* text, int fontSizePx) {
    if (text == nullptr || text[0] == '\0') {
        return 0;
    }
    if (gUiFontReady && ContainsNonAscii(text)) {
        const float fs = static_cast<float>(std::max(1, fontSizePx));
        const float spacing = std::max(0.5f, fs * kUiFontSpacingRatio);
        return static_cast<int>(std::lround(MeasureTextEx(gUiFont, text, fs, spacing).x));
    }
    return MeasureText(text, fontSizePx);
}

void DrawLocalizedText(const char* text, int posX, int posY, int fontSizePx, Color color) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    if (gUiFontReady && ContainsNonAscii(text)) {
        const float fs = static_cast<float>(std::max(1, fontSizePx));
        const float spacing = std::max(0.5f, fs * kUiFontSpacingRatio);
        DrawTextEx(gUiFont, text, {static_cast<float>(posX), static_cast<float>(posY)}, fs, spacing,
                   color);
        return;
    }
    DrawText(text, posX, posY, fontSizePx, color);
}

} // namespace sf::front::release_ui
