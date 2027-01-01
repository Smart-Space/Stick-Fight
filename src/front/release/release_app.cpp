#include "front/release/release_app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>
#include <raylib.h>

#include "front/camera.h"
#include "front/hit_effect/hit_effect.h"
#include "front/input.h"
#include "front/release/customize_ui.h"
#include "front/release/lan_net.h"
#include "front/release/localization.h"
#include "front/render.h"
#include "front/shapes.h"
#include "front/stickman/stickman_render.h"
#include "sim/math.h"
#include "sim/sim.h"
#include "sim/skill/skill.h"
#include "sim/types.h"
#include "sim/weapon/weapon_swing.h"
#include "sim/weapon/weapons.h"
#include "sim/world.h"

#if defined(_WIN32)
// Declared manually to avoid pulling <windows.h> into the unity build (raylib symbol clashes).
extern "C" __declspec(dllimport) void* __stdcall ShellExecuteA(
    void* hwnd, const char* operation, const char* file, const char* parameters,
    const char* directory, int showCmd);
#endif

namespace sf::front {
namespace release_detail {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr double kTickDt = 1.0 / static_cast<double>(TICK_RATE);
constexpr int kCountdownTicks = 3 * TICK_RATE;
constexpr int kRoundOverTicks = 3 * TICK_RATE;
constexpr int kMaxNameChars = 12;
// 动态相机：人机模式固定显示玩家周围 640x400（20x12.5 格）的世界区域；
// 联机模式按所有玩家包围盒加 160 单位余量，并保持不低于该最小视野。
constexpr float kDynamicViewWidth = 640.0f;
constexpr float kDynamicViewHeight = 400.0f;
constexpr float kLanViewMargin = 160.0f;
constexpr int kLanIntroHighlightTicks = 2 * TICK_RATE;

constexpr int kColorCount = release_ui::kColorCount;
using release_ui::CurrentLanguage;
using release_ui::DrawLocalizedText;
using release_ui::InitLocalization;
using release_ui::Language;
using release_ui::LanguageFromIndex;
using release_ui::LanguageIndex;
using release_ui::LanguageNativeName;
using release_ui::MeasureLocalizedText;
using release_ui::ParseLanguageCode;
using release_ui::PlayerColor;
using release_ui::SetLanguage;
using release_ui::ShutdownLocalization;
using release_ui::Tr;
using release_ui::TrFormat;

struct ReleaseSettings {
    std::string name = "Player";
    int colorIndex = 0;
    int headgearIndex = 0; // StickHeadgear index (0 = None)
    std::string weaponId = "katana";
    bool botWeaponRandom = true;
    std::string botWeaponId = "katana";
    int botCount = 3;
    int botDifficulty = 0; // 0 = default_bot, 1 = bot_advance2, 2 = bot_master
    int gameRule = GAME_RULE_NORMAL; // GameRule index (applies to bot and LAN matches)
    int jumpBinding = KEY_W;
    int skillBinding = KEY_M;
    int ultBinding = KEY_SPACE;
    bool mouseControl = false;
    bool fullscreen = false;
    Language language = Language::English;
};

// Configurable title-screen metadata: config/default/app_info.json.
// `repository` is shown as a clickable hyperlink when it is a valid http(s) URL.
struct ReleaseAppInfo {
    std::string version = "v0.1.0";
    std::string author = "Smart-Space";
    std::string repository;
};

StickmanLook MakePlayerLook(const ReleaseSettings& settings) {
    StickmanLook look{};
    look.body = release_ui::PlayerColor(settings.colorIndex);
    look.accent = {255, 255, 255, 255};
    look.headgear = StickHeadgearFromIndex(settings.headgearIndex);
    return look;
}

struct ReleaseSessionStats {
    int playerKills = 0;
    int botKills = 0;
    int playerWins = 0;
    int botWins = 0;
};

enum class ReleasePhase : uint8_t {
    Menu,
    LanRoom,
    Countdown,
    Playing,
    RoundOver,
};

constexpr Color kUiTextPrimary{32, 48, 72, 255};
constexpr Color kUiTextSecondary{84, 104, 134, 255};
constexpr Color kPanelFill{248, 252, 255, 226};
constexpr Color kPanelBorder{160, 196, 234, 255};
constexpr Color kAccentBlue{64, 132, 240, 255};
constexpr Color kAccentBlueHover{92, 158, 255, 255};
constexpr Color kButtonText{255, 255, 255, 255};
constexpr Color kEnemyRed{228, 72, 86, 255};
constexpr Color kGold{255, 205, 72, 255};
constexpr Color kHudPanel{18, 30, 50, 214};
constexpr Color kHudBorder{130, 176, 232, 232};
constexpr Color kHudText{242, 248, 255, 255};

fs::path PathFromUtf8(const std::string& s) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(s.data()), s.size());
    return fs::path(u8);
}

std::string Utf8FromPath(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string MapStemFromPath(const std::string& path) {
    return path.empty() ? std::string() : Utf8FromPath(PathFromUtf8(path).stem());
}

std::string MapDisplayLabelFromName(const char* mapName) {
    if (mapName == nullptr || mapName[0] == '\0') {
        return Tr("map.unknown");
    }
    return TrFormat("map.label", mapName);
}

std::string MapDisplayLabel(const std::string& path) {
    return MapDisplayLabelFromName(MapStemFromPath(path).c_str());
}

std::string LowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string NormalizeSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

bool IsValidBinding(int binding) {
    if (binding < 0) {
        const int button = MouseButtonFromBinding(binding);
        return button >= 0 && button <= MOUSE_BUTTON_BACK;
    }
    return binding > 0 && binding < 512 && binding != KEY_ESCAPE;
}

std::string BindingDisplayName(int binding) {
    if (binding < 0) {
        switch (MouseButtonFromBinding(binding)) {
        case MOUSE_BUTTON_LEFT:
            return Tr("binding.mouse_left");
        case MOUSE_BUTTON_RIGHT:
            return Tr("binding.mouse_right");
        case MOUSE_BUTTON_MIDDLE:
            return Tr("binding.mouse_middle");
        case MOUSE_BUTTON_SIDE:
            return Tr("binding.mouse_side");
        case MOUSE_BUTTON_EXTRA:
            return Tr("binding.mouse_extra");
        case MOUSE_BUTTON_FORWARD:
            return Tr("binding.mouse_forward");
        case MOUSE_BUTTON_BACK:
            return Tr("binding.mouse_back");
        default:
            return Tr("binding.mouse");
        }
    }
    switch (binding) {
    case KEY_SPACE:
        return Tr("binding.space");
    case KEY_ENTER:
        return Tr("binding.enter");
    case KEY_KP_ENTER:
        return Tr("binding.kp_enter");
    case KEY_TAB:
        return Tr("binding.tab");
    case KEY_BACKSPACE:
        return Tr("binding.backspace");
    case KEY_LEFT_SHIFT:
        return Tr("binding.left_shift");
    case KEY_RIGHT_SHIFT:
        return Tr("binding.right_shift");
    case KEY_LEFT_CONTROL:
        return Tr("binding.left_ctrl");
    case KEY_RIGHT_CONTROL:
        return Tr("binding.right_ctrl");
    case KEY_LEFT_ALT:
        return Tr("binding.left_alt");
    case KEY_RIGHT_ALT:
        return Tr("binding.right_alt");
    case KEY_UP:
        return Tr("binding.up");
    case KEY_DOWN:
        return Tr("binding.down");
    case KEY_LEFT:
        return Tr("binding.left");
    case KEY_RIGHT:
        return Tr("binding.right");
    case KEY_INSERT:
        return Tr("binding.insert");
    case KEY_DELETE:
        return Tr("binding.delete");
    case KEY_HOME:
        return Tr("binding.home");
    case KEY_END:
        return Tr("binding.end");
    case KEY_PAGE_UP:
        return Tr("binding.page_up");
    case KEY_PAGE_DOWN:
        return Tr("binding.page_down");
    case KEY_MINUS:
        return "-";
    case KEY_EQUAL:
        return "=";
    case KEY_LEFT_BRACKET:
        return "[";
    case KEY_RIGHT_BRACKET:
        return "]";
    case KEY_BACKSLASH:
        return "\\";
    case KEY_SEMICOLON:
        return ";";
    case KEY_APOSTROPHE:
        return "'";
    case KEY_GRAVE:
        return "`";
    case KEY_COMMA:
        return ",";
    case KEY_PERIOD:
        return ".";
    case KEY_SLASH:
        return "/";
    default:
        break;
    }
    if (binding >= KEY_A && binding <= KEY_Z) {
        return std::string(1, static_cast<char>('A' + (binding - KEY_A)));
    }
    if (binding >= KEY_ZERO && binding <= KEY_NINE) {
        return std::string(1, static_cast<char>('0' + (binding - KEY_ZERO)));
    }
    if (binding >= KEY_F1 && binding <= KEY_F12) {
        return "F" + std::to_string(binding - KEY_F1 + 1);
    }
    if (binding >= KEY_KP_0 && binding <= KEY_KP_9) {
        return TrFormat("binding.kp_n", binding - KEY_KP_0);
    }
    return TrFormat("binding.key", binding);
}

std::string ShortBindingLabel(int binding) {
    if (binding < 0) {
        switch (MouseButtonFromBinding(binding)) {
        case MOUSE_BUTTON_LEFT:
            return Tr("binding.lmb");
        case MOUSE_BUTTON_RIGHT:
            return Tr("binding.rmb");
        case MOUSE_BUTTON_MIDDLE:
            return Tr("binding.mmb");
        default:
            return Tr("binding.mouse");
        }
    }
    return BindingDisplayName(binding);
}

// 将一个动作绑定到新输入；若与其他动作冲突则交换，保持三个动作互不重复。
void AssignBinding(ReleaseSettings& settings, int slot, int code) {
    if (slot < 0 || slot > 2 || !IsValidBinding(code)) {
        return;
    }
    int* slots[3] = {&settings.jumpBinding, &settings.skillBinding, &settings.ultBinding};
    const int old = *slots[slot];
    if (old == code) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        if (i != slot && *slots[i] == code) {
            *slots[i] = old;
        }
    }
    *slots[slot] = code;
}

// 解析 CLI `map <name>`：支持绝对/相对路径、assets/maps 下相对路径、文件名或地图名（忽略大小写）。
std::string ResolveMapArgument(const std::string& root, const std::string& name) {
    if (name.empty()) {
        return {};
    }
    std::error_code ec;
    const fs::path raw = PathFromUtf8(name);
    if (fs::is_regular_file(raw, ec) && !ec) {
        const fs::path abs = fs::absolute(raw, ec);
        return Utf8FromPath(ec ? raw : abs);
    }
    if (raw.is_relative()) {
        const fs::path underRoot = PathFromUtf8(root) / raw;
        ec.clear();
        if (fs::is_regular_file(underRoot, ec) && !ec) {
            const fs::path abs = fs::absolute(underRoot, ec);
            return Utf8FromPath(ec ? underRoot : abs);
        }
    }

    const fs::path mapsDir = PathFromUtf8(root + "assets/maps");
    ec.clear();
    if (!fs::is_directory(mapsDir, ec) || ec) {
        return {};
    }
    const std::string target = LowerAscii(NormalizeSlashes(name));
    std::string bestPath;
    int bestScore = 100;
    for (fs::recursive_directory_iterator it(mapsDir, fs::directory_options::skip_permission_denied,
                                            ec),
         end;
         !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (!fs::is_regular_file(p, ec) || ec) {
            continue;
        }
        std::string ext = LowerAscii(Utf8FromPath(p.extension()));
        if (ext != ".tmj" && ext != ".json" && ext != ".txt") {
            continue;
        }
        std::error_code relEc;
        const fs::path relPath = fs::relative(p, mapsDir, relEc);
        const std::string rel = LowerAscii(
            NormalizeSlashes((!relEc && !relPath.empty()) ? Utf8FromPath(relPath)
                                                          : Utf8FromPath(p.filename())));
        const std::string filename = LowerAscii(Utf8FromPath(p.filename()));
        const std::string stem = LowerAscii(Utf8FromPath(p.stem()));
        int score = 100;
        auto stripExt = [](const std::string& value) {
            const size_t dot = value.rfind('.');
            return dot == std::string::npos ? value : value.substr(0, dot);
        };
        if (rel == target || stripExt(rel) == target) {
            score = 0;
        } else if (filename == target || stripExt(filename) == target) {
            score = 1;
        } else if (stem == target) {
            score = 2;
        }
        const std::string candidate = Utf8FromPath(p);
        if (score < bestScore || (score == bestScore && (bestPath.empty() || candidate < bestPath))) {
            bestScore = score;
            bestPath = candidate;
        }
    }
    return bestPath;
}

void CopyMapName(char* dst, size_t dstSize, const std::string& path) {
    if (dst == nullptr || dstSize == 0) {
        return;
    }
    dst[0] = '\0';
    const std::string stem = MapStemFromPath(path);
    std::string clean;
    clean.reserve(stem.size());
    for (unsigned char ch : stem) {
        if (ch >= 32 && ch != 127) {
            clean.push_back(static_cast<char>(ch));
        }
    }
    size_t len = std::min(clean.size(), dstSize - 1);
    if (len < clean.size()) {
        // Do not cut a multi-byte UTF-8 sequence when truncating the wire name.
        while (len > 0 && (static_cast<unsigned char>(clean[len]) & 0xC0u) == 0x80u) {
            --len;
        }
    }
    for (size_t i = 0; i < len; ++i) {
        dst[i] = clean[i];
    }
    dst[len] = '\0';
}

std::string SanitizeName(const std::string& raw) {
    std::string out;
    for (unsigned char ch : raw) {
        if (ch >= 32 && ch <= 126 && out.size() < static_cast<size_t>(kMaxNameChars)) {
            out.push_back(static_cast<char>(ch));
        }
    }
    if (out.empty()) {
        out = "Player";
    }
    return out;
}

bool LoadReleaseSettings(const std::string& path, ReleaseSettings& out) {
    try {
        const fs::path p = PathFromUtf8(path);
        std::error_code ec;
        if (!fs::exists(p, ec) || ec) {
            return false;
        }
        std::ifstream file(p);
        if (!file) {
            return false;
        }
        Json j = Json::parse(file);
        if (!j.is_object()) {
            return false;
        }
        if (j.contains("name") && j["name"].is_string()) {
            out.name = SanitizeName(j["name"].get<std::string>());
        }
        if (j.contains("colorIndex") && j["colorIndex"].is_number_integer()) {
            out.colorIndex = std::clamp(j["colorIndex"].get<int>(), 0, kColorCount - 1);
        }
        if (j.contains("headgearIndex") && j["headgearIndex"].is_number_integer()) {
            out.headgearIndex = std::clamp(j["headgearIndex"].get<int>(), 0,
                                           kSelectableHeadgearCount - 1);
        }
        if (j.contains("weaponId") && j["weaponId"].is_string()) {
            out.weaponId = j["weaponId"].get<std::string>();
        }
        if (j.contains("botWeaponRandom") && j["botWeaponRandom"].is_boolean()) {
            out.botWeaponRandom = j["botWeaponRandom"].get<bool>();
        }
        if (j.contains("botWeaponId") && j["botWeaponId"].is_string()) {
            out.botWeaponId = j["botWeaponId"].get<std::string>();
        }
        if (j.contains("botCount") && j["botCount"].is_number_integer()) {
            out.botCount = std::clamp(j["botCount"].get<int>(), 1, 3);
        }
        if (j.contains("botDifficulty") && j["botDifficulty"].is_number_integer()) {
            out.botDifficulty = std::clamp(j["botDifficulty"].get<int>(), 0, 2);
        }
        if (j.contains("gameRule") && j["gameRule"].is_number_integer()) {
            out.gameRule = std::clamp(j["gameRule"].get<int>(), 0, kGameRuleCount - 1);
        }
        auto readBinding = [&](const char* key, int& target) {
            if (j.contains(key) && j[key].is_number_integer()) {
                const int value = j[key].get<int>();
                if (IsValidBinding(value)) {
                    target = value;
                }
            }
        };
        readBinding("jumpBinding", out.jumpBinding);
        readBinding("skillBinding", out.skillBinding);
        readBinding("ultBinding", out.ultBinding);
        if (j.contains("mouseControl") && j["mouseControl"].is_boolean()) {
            out.mouseControl = j["mouseControl"].get<bool>();
        }
        if (j.contains("fullscreen") && j["fullscreen"].is_boolean()) {
            out.fullscreen = j["fullscreen"].get<bool>();
        }
        if (j.contains("language") && j["language"].is_string()) {
            Language parsed = out.language;
            if (ParseLanguageCode(j["language"].get<std::string>(), parsed)) {
                out.language = parsed;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool SaveReleaseSettings(const std::string& path, const ReleaseSettings& settings) {
    try {
        const fs::path p = PathFromUtf8(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
        }
        Json j;
        j["name"] = settings.name;
        j["colorIndex"] = settings.colorIndex;
        j["headgearIndex"] = settings.headgearIndex;
        j["weaponId"] = settings.weaponId;
        j["botWeaponRandom"] = settings.botWeaponRandom;
        j["botWeaponId"] = settings.botWeaponId;
        j["botCount"] = settings.botCount;
        j["botDifficulty"] = settings.botDifficulty;
        j["gameRule"] = settings.gameRule;
        j["jumpBinding"] = settings.jumpBinding;
        j["skillBinding"] = settings.skillBinding;
        j["ultBinding"] = settings.ultBinding;
        j["mouseControl"] = settings.mouseControl;
        j["fullscreen"] = settings.fullscreen;
        j["language"] = release_ui::LanguageCode(settings.language);
        std::ofstream file(p, std::ios::trunc);
        if (!file) {
            return false;
        }
        file << j.dump(2) << '\n';
        return file.good();
    } catch (...) {
        return false;
    }
}

std::string SanitizeAppInfoText(const std::string& raw, size_t maxChars) {
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && (raw[begin] == ' ' || raw[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (raw[end - 1] == ' ' || raw[end - 1] == '\t')) {
        --end;
    }
    std::string out;
    for (size_t i = begin; i < end && out.size() < maxChars; ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch >= 32 && ch <= 126) {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

bool IsOpenableUrl(const std::string& url) {
    const bool https = url.rfind("https://", 0) == 0;
    const bool http = url.rfind("http://", 0) == 0;
    const size_t prefixLen = https ? 8u : (http ? 7u : 0u);
    if (prefixLen == 0u || url.size() <= prefixLen || url.size() > 64u) {
        return false;
    }
    for (size_t i = 0; i < url.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(url[i]);
        const bool alphaNum = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                              (ch >= '0' && ch <= '9');
        bool allowed = alphaNum;
        switch (ch) {
        case '-':
        case '.':
        case '_':
        case '~':
        case ':':
        case '/':
        case '?':
        case '#':
        case '[':
        case ']':
        case '@':
        case '!':
        case '$':
        case '&':
        case '\'':
        case '(':
        case ')':
        case '*':
        case '+':
        case ',':
        case ';':
        case '=':
        case '%':
            allowed = true;
            break;
        default:
            break;
        }
        if (!allowed) {
            return false;
        }
    }
    return true;
}

void OpenExternalUrl(const std::string& url) {
    if (!IsOpenableUrl(url)) {
        return;
    }
#if defined(_WIN32)
    ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, 1);
#else
    OpenURL(url.c_str());
#endif
}

bool LoadReleaseAppInfo(const std::string& path, ReleaseAppInfo& out) {
    ReleaseAppInfo info{};
    try {
        const fs::path p = PathFromUtf8(path);
        std::error_code ec;
        if (!fs::exists(p, ec) || ec) {
            out = info;
            return false;
        }
        std::ifstream file(p);
        if (!file) {
            out = info;
            return false;
        }
        Json j = Json::parse(file);
        if (!j.is_object()) {
            out = info;
            return false;
        }
        if (j.contains("version") && j["version"].is_string()) {
            const std::string v = SanitizeAppInfoText(j["version"].get<std::string>(), 24);
            if (!v.empty()) {
                info.version = v;
            }
        }
        if (j.contains("author") && j["author"].is_string()) {
            const std::string a = SanitizeAppInfoText(j["author"].get<std::string>(), 32);
            if (!a.empty()) {
                info.author = a;
            }
        }
        if (j.contains("repository") && j["repository"].is_string()) {
            info.repository = SanitizeAppInfoText(j["repository"].get<std::string>(), 64);
        }
        out = info;
        return true;
    } catch (...) {
        out = info;
        return false;
    }
}

void AppendCodepoint(std::string& s, int cp) {
    if (cp < 32) {
        return;
    }
    if (cp <= 126) {
        if (s.size() < static_cast<size_t>(kMaxNameChars)) {
            s.push_back(static_cast<char>(cp));
        }
        return;
    }
    // 名称输入保留可打印 UTF-8；当前默认字体只显示 ASCII，因此不接收非 ASCII 字符。
    (void)cp;
}

void PopUtf8Codepoint(std::string& s) {
    if (s.empty()) {
        return;
    }
    size_t i = s.size();
    while (i > 0 && (static_cast<unsigned char>(s[i - 1]) & 0xC0u) == 0x80u) {
        --i;
    }
    if (i > 0) {
        --i;
    }
    s.erase(i);
}

struct ReleaseMapPool {
    std::vector<std::string> all;
    std::vector<std::string> queue;
    uint32_t rng = 0x9E3779B9u;

    uint32_t NextRandom32() {
        uint32_t x = rng;
        if (x == 0u) {
            x = 0x9E3779B9u;
        }
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;
        return x;
    }

    void Discover(const std::string& root) {
        all.clear();
        queue.clear();
        const fs::path dir = PathFromUtf8(root + "assets/maps");
        std::error_code ec;
        if (!fs::is_directory(dir, ec) || ec) {
            return;
        }
        // 递归扫描 assets/maps 及其第三方子目录。
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end; it.increment(ec)) {
            const fs::path& p = it->path();
            if (!fs::is_regular_file(p, ec) || ec) {
                continue;
            }
            std::string ext = Utf8FromPath(p.extension());
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".tmj" && ext != ".json") {
                continue;
            }
            std::string stem = Utf8FromPath(p.stem());
            std::transform(stem.begin(), stem.end(), stem.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (stem == "arena") {
                continue;
            }
            all.push_back(Utf8FromPath(p));
        }
        std::sort(all.begin(), all.end());
    }

    void ResetQueue() { queue.clear(); }

    void Refill() {
        queue = all;
        for (size_t i = queue.size(); i > 1; --i) {
            const size_t j = static_cast<size_t>(NextRandom32() % static_cast<uint32_t>(i));
            std::swap(queue[i - 1], queue[j]);
        }
    }

    std::string TakeNext() {
        if (all.empty()) {
            return {};
        }
        if (queue.empty()) {
            Refill();
        }
        const std::string path = queue.back();
        queue.pop_back();
        return path;
    }
};

void BuildBlurredBackground(RenderTexture2D& rt, World& bgWorld, const Tuning& tune,
                            const std::string& mapPath) {
    constexpr int kBgW = 160;
    constexpr int kBgH = 100;
    rt = LoadRenderTexture(kBgW, kBgH);
    if (rt.id == 0) {
        return;
    }
    bgWorld = World{};
    WorldInit(bgWorld, 1u, tune, mapPath.empty() ? nullptr : mapPath.c_str(), nullptr);
    for (int i = 0; i < MAX_ACTORS; ++i) {
        bgWorld.actors[i] = Actor{};
        bgWorld.match.actorActive[i] = 0;
    }
    Camera cam{};
    cam.screenW = kBgW;
    cam.screenH = kBgH;
    cam.FitWorld(static_cast<float>(std::max(bgWorld.map.width, 1) * TILE_SIZE),
                 static_cast<float>(std::max(bgWorld.map.height, 1) * TILE_SIZE), 0.98f);
    BeginTextureMode(rt);
    ClearBackground(Color{228, 239, 250, 255});
    DrawWorld(bgWorld, 1.0f, cam, nullptr, false);
    EndTextureMode();
    SetTextureFilter(rt.texture, TEXTURE_FILTER_BILINEAR);
}

void ApplyWeaponDef(World& world, Actor& actor, const WeaponDef& def, bool resetPose) {
    const bool changed = actor.weaponKind != def.kind;
    if (changed) {
        actor.weaponContactMask = 0;
        actor.weaponHitMask = 0;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            actor.weaponContacts[i] = WeaponContact{};
        }
    }
    actor.weaponKind = def.kind;
    actor.weaponTuning = def.pendulum;
    actor.weaponDmg = def.dmg;
    actor.weaponSkills = def.weaponSkills;
    if (changed || resetPose) {
        ResetActorSkillState(actor);
        if (resetPose) {
            InitWeaponPose(world, actor);
        }
    }
}

void InitPreviewWorld(World& previewWorld, const Tuning& tune, const WeaponDef* def) {
    MatchSetup setup{};
    setup.mode = MATCH_BOT_1V3;
    setup.playerCount = 4;
    setup.botCount = 1;
    setup.freeForAll = 1;
    WorldInit(previewWorld, 1u, tune, nullptr, &setup);
    for (int i = 1; i < MAX_ACTORS; ++i) {
        previewWorld.actors[i] = Actor{};
        previewWorld.match.actorActive[i] = 0;
    }
    previewWorld.match.actorActive[0] = 1;
    previewWorld.actors[0].active = 1;
    previewWorld.actors[0].facing = 1;
    if (def != nullptr) {
        ApplyWeaponDef(previewWorld, previewWorld.actors[0], *def, true);
    }
    InputCmd zeros[MAX_ACTORS] = {};
    for (int i = 0; i < 90; ++i) {
        previewWorld.tune = tune;
        SimStep(previewWorld, zeros);
    }
}

Rectangle Px(float x, float y, float w, float h, float s) {
    return {x * s, y * s, w * s, h * s};
}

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

void DrawTextRight(const char* text, float rightX, float y, float fontSize, Color color, float s) {
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    const int textWidth = MeasureLocalizedText(text, fs);
    DrawLocalizedText(text, static_cast<int>(std::lround(rightX * s)) - textWidth,
                      static_cast<int>(std::lround(y * s)), fs, color);
}

void DrawTextCentered(const char* text, float cx, float y, float fontSize, Color color, float s) {
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    const int w = MeasureLocalizedText(text, fs);
    DrawLocalizedText(text, static_cast<int>(std::lround(cx * s)) - w / 2,
                      static_cast<int>(std::lround(y * s)), fs, color);
}

void DrawGlassPanel(Rectangle logical, float s, Color fill, Color border, float roundness,
                    float lineThick) {
    const Rectangle r = Px(logical, s);
    DrawRectangleRounded(r, roundness, 12, fill);
    DrawRectangleRoundedLinesEx(r, roundness, 12, std::max(1.0f, lineThick * s), border);
}

void DrawButton(Rectangle logical, const char* label, bool hover, bool primary, bool disabled,
                float s, float fontSize = 16.0f) {
    const Rectangle r = Px(logical, s);
    Color fill = kPanelFill;
    Color border = kPanelBorder;
    Color text = kUiTextPrimary;
    if (disabled) {
        fill = hover ? Color{214, 224, 238, 235} : Color{204, 214, 230, 230};
        border = Color{176, 190, 210, 255};
        text = Color{108, 124, 148, 255};
    } else if (primary) {
        fill = hover ? kAccentBlueHover : kAccentBlue;
        border = Color{44, 102, 198, 255};
        text = kButtonText;
    } else {
        fill = hover ? Color{224, 238, 255, 248} : kPanelFill;
        border = hover ? Color{110, 158, 228, 255} : kPanelBorder;
        text = kUiTextPrimary;
    }
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    int tw = MeasureLocalizedText(label, fs);
    const int maxTextW = std::max(1, static_cast<int>(r.width - 10.0f * s));
    const int minFs = std::max(1, static_cast<int>(std::lround(9.0f * s)));
    while (fs > minFs && tw > maxTextW) {
        --fs;
        tw = MeasureLocalizedText(label, fs);
    }
    DrawLocalizedText(
        label, static_cast<int>(std::lround(r.x + r.width * 0.5f - static_cast<float>(tw) * 0.5f)),
        static_cast<int>(std::lround(r.y + r.height * 0.5f - static_cast<float>(fs) * 0.52f)), fs,
        text);
}

void DrawDangerButton(Rectangle logical, const char* label, bool hover, float s,
                      float fontSize = 16.0f) {
    const Rectangle r = Px(logical, s);
    const Color fill = hover ? Color{210, 62, 78, 255} : Color{253, 247, 248, 242};
    const Color border = hover ? Color{164, 42, 56, 255} : Color{226, 178, 184, 255};
    const Color text = hover ? kButtonText : Color{162, 50, 62, 255};
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    const int fs = std::max(1, static_cast<int>(std::lround(fontSize * s)));
    const int tw = MeasureLocalizedText(label, fs);
    DrawLocalizedText(
        label, static_cast<int>(std::lround(r.x + r.width * 0.5f - static_cast<float>(tw) * 0.5f)),
        static_cast<int>(std::lround(r.y + r.height * 0.5f - static_cast<float>(fs) * 0.52f)), fs,
        text);
}

Rectangle SegmentButtonRect(Rectangle control, int index, int count) {
    constexpr float kGap = 4.0f;
    const float width = (control.width - kGap * static_cast<float>(count - 1)) /
                        static_cast<float>(count);
    return {control.x + static_cast<float>(index) * (width + kGap), control.y, width,
            control.height};
}

int HitSegmentButton(Rectangle control, int count, Vector2 mouse) {
    for (int i = 0; i < count; ++i) {
        if (PointInRect(mouse, SegmentButtonRect(control, i, count))) {
            return i;
        }
    }
    return -1;
}

void DrawSegmentButton(Rectangle control, const char* const* labels, int count, int selected,
                       Vector2 mouse, float s, float fontSize) {
    for (int i = 0; i < count; ++i) {
        const Rectangle rect = SegmentButtonRect(control, i, count);
        DrawButton(rect, labels[i], PointInRect(mouse, rect), i == selected, false, s, fontSize);
    }
}

constexpr int kHeadgearColumns = 3;
constexpr int kHeadgearVisibleRows = 2;
constexpr int kHeadgearTotalRows =
    (kSelectableHeadgearCount + kHeadgearColumns - 1) / kHeadgearColumns;
constexpr float kHeadgearPopupPad = 10.0f;
constexpr float kHeadgearPopupHeaderH = 30.0f;
constexpr float kHeadgearPopupViewportPad = 4.0f;
constexpr float kHeadgearPopupCellH = 62.0f;
constexpr float kHeadgearPopupGap = 6.0f;
constexpr float kHeadgearScrollbarW = 7.0f;
constexpr float kHeadgearScrollbarGap = 7.0f;
constexpr float kHeadgearWheelStep = 48.0f;
constexpr float kHeadgearPopupW = 238.0f;
constexpr float kHeadgearPopupH =
    kHeadgearPopupHeaderH + 2.0f * kHeadgearPopupViewportPad +
    static_cast<float>(kHeadgearVisibleRows) * kHeadgearPopupCellH +
    static_cast<float>(kHeadgearVisibleRows - 1) * kHeadgearPopupGap + kHeadgearPopupPad;
constexpr float kPreviewHaloScale = 2.0f;

Rectangle ComputeHeadgearPopup(Rectangle preview) {
    return {preview.x + preview.width + 12.0f, preview.y, kHeadgearPopupW, kHeadgearPopupH};
}

Rectangle HeadgearPopupViewport(Rectangle popup) {
    const float rightGutter = kHeadgearScrollbarGap + kHeadgearScrollbarW;
    return {popup.x + kHeadgearPopupPad, popup.y + kHeadgearPopupHeaderH,
            std::max(1.0f, popup.width - 2.0f * kHeadgearPopupPad - rightGutter),
            std::max(1.0f, popup.height - kHeadgearPopupHeaderH - kHeadgearPopupPad)};
}

float HeadgearContentHeight() {
    return 2.0f * kHeadgearPopupViewportPad +
           static_cast<float>(kHeadgearTotalRows) * kHeadgearPopupCellH +
           static_cast<float>(kHeadgearTotalRows - 1) * kHeadgearPopupGap;
}

float HeadgearMaxScroll(Rectangle popup) {
    return std::max(0.0f, HeadgearContentHeight() - HeadgearPopupViewport(popup).height);
}

Rectangle HeadgearPopupCell(Rectangle popup, int index, float scroll) {
    const Rectangle vp = HeadgearPopupViewport(popup);
    const float innerW = std::max(1.0f, vp.width - 2.0f * kHeadgearPopupViewportPad);
    const float cellW =
        (innerW - static_cast<float>(kHeadgearColumns - 1) * kHeadgearPopupGap) /
        static_cast<float>(kHeadgearColumns);
    const int row = index / kHeadgearColumns;
    const int col = index % kHeadgearColumns;
    return {vp.x + kHeadgearPopupViewportPad +
                static_cast<float>(col) * (cellW + kHeadgearPopupGap),
            vp.y + kHeadgearPopupViewportPad +
                static_cast<float>(row) * (kHeadgearPopupCellH + kHeadgearPopupGap) - scroll,
            cellW, kHeadgearPopupCellH};
}

Rectangle HeadgearScrollbarTrack(Rectangle popup) {
    const Rectangle vp = HeadgearPopupViewport(popup);
    return {popup.x + popup.width - kHeadgearPopupPad - kHeadgearScrollbarW,
            vp.y + kHeadgearPopupViewportPad, kHeadgearScrollbarW,
            std::max(1.0f, vp.height - 2.0f * kHeadgearPopupViewportPad)};
}

Rectangle HeadgearScrollbarThumb(Rectangle popup, float scroll) {
    const float maxScroll = HeadgearMaxScroll(popup);
    if (maxScroll <= 0.0f) {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    const Rectangle track = HeadgearScrollbarTrack(popup);
    const float viewportH = HeadgearPopupViewport(popup).height;
    const float contentH = HeadgearContentHeight();
    const float thumbH = std::clamp(track.height * (viewportH / std::max(1.0f, contentH)),
                                    std::min(28.0f, track.height), track.height);
    const float t = std::clamp(scroll / maxScroll, 0.0f, 1.0f);
    return {track.x, track.y + t * (track.height - thumbH), track.width, thumbH};
}

Rectangle HeadgearScrollbarHit(Rectangle popup) {
    const Rectangle track = HeadgearScrollbarTrack(popup);
    return {track.x - 5.0f, track.y, track.width + 10.0f, track.height};
}

int HitHeadgearPopupCell(Rectangle popup, Vector2 mouse, float scroll) {
    if (!PointInRect(mouse, HeadgearPopupViewport(popup))) {
        return -1;
    }
    for (int i = 0; i < kSelectableHeadgearCount; ++i) {
        if (PointInRect(mouse, HeadgearPopupCell(popup, i, scroll))) {
            return i;
        }
    }
    return -1;
}

float HeadgearRevealScroll(Rectangle popup, int selected) {
    const int clamped = std::clamp(selected, 0, kSelectableHeadgearCount - 1);
    const Rectangle vp = HeadgearPopupViewport(popup);
    const Rectangle cell = HeadgearPopupCell(popup, clamped, 0.0f);
    const float reveal =
        std::max(0.0f, (cell.y + cell.height) - (vp.y + vp.height - kHeadgearPopupViewportPad));
    return std::clamp(reveal, 0.0f, HeadgearMaxScroll(popup));
}

void OpenHeadgearPopupAt(release_ui::CustomizeUiState& state, Rectangle popup, int selected) {
    release_ui::OpenHeadgearPopup(state);
    state.headgearScroll = HeadgearRevealScroll(popup, selected);
}

struct HeadgearPopupUpdate {
    int clickedHeadgear = -1;
    bool keepOpen = false; // click/drag belonged to the popup or its scrollbar
};

HeadgearPopupUpdate UpdateHeadgearPopup(release_ui::CustomizeUiState& state, Rectangle popup,
                                        Vector2 mouse, float wheelDelta, bool clickPressed,
                                        bool mouseDown) {
    HeadgearPopupUpdate out{};
    const float maxScroll = HeadgearMaxScroll(popup);
    state.headgearScroll = std::clamp(state.headgearScroll, 0.0f, maxScroll);
    if (maxScroll <= 0.0f) {
        state.headgearScroll = 0.0f;
        state.headgearScrollDragging = false;
    }

    const Rectangle vp = HeadgearPopupViewport(popup);
    const Rectangle track = HeadgearScrollbarTrack(popup);
    const Rectangle scrollHit = HeadgearScrollbarHit(popup);
    if (wheelDelta != 0.0f && maxScroll > 0.0f) {
        state.headgearScroll =
            std::clamp(state.headgearScroll - wheelDelta * kHeadgearWheelStep, 0.0f, maxScroll);
    }
    if (maxScroll > 0.0f) {
        const Rectangle thumb = HeadgearScrollbarThumb(popup, state.headgearScroll);
        if (clickPressed && PointInRect(mouse, scrollHit)) {
            state.headgearScrollDragging = true;
            state.headgearScrollGrab =
                PointInRect(mouse, thumb) ? (mouse.y - thumb.y) : (thumb.height * 0.5f);
            out.keepOpen = true;
        }
        if (state.headgearScrollDragging) {
            out.keepOpen = true;
            if (mouseDown) {
                const Rectangle currentThumb =
                    HeadgearScrollbarThumb(popup, state.headgearScroll);
                const float travel = std::max(1.0f, track.height - currentThumb.height);
                const float t = std::clamp(
                    (mouse.y - state.headgearScrollGrab - track.y) / travel, 0.0f, 1.0f);
                state.headgearScroll = t * maxScroll;
            } else {
                state.headgearScrollDragging = false;
            }
        }
    }
    if (clickPressed && !out.keepOpen && PointInRect(mouse, popup)) {
        out.keepOpen = true;
        if (PointInRect(mouse, vp)) {
            out.clickedHeadgear = HitHeadgearPopupCell(popup, mouse, state.headgearScroll);
        }
    }
    return out;
}

Camera MakePreviewCamera(const World& previewWorld, Rectangle previewLogical, float s) {
    const Rectangle px = Px(previewLogical, s);
    const Actor& actor = previewWorld.actors[0];
    Camera cam{};
    cam.screenW = GetScreenWidth();
    cam.screenH = GetScreenHeight();
    cam.zoom = std::max(0.5f, px.height / 96.0f);
    const float targetX = px.x + px.width * 0.5f;
    const float targetY = px.y + px.height * 0.58f;
    cam.centerX = actor.pos.x - (targetX - static_cast<float>(cam.screenW) * 0.5f) / cam.zoom;
    cam.centerY = actor.pos.y + (targetY - static_cast<float>(cam.screenH) * 0.5f) / cam.zoom;
    return cam;
}

bool PointInPreviewHeadHalo(const World& previewWorld, Rectangle previewLogical, float s,
                            Vector2 mouse) {
    const Camera cam = MakePreviewCamera(previewWorld, previewLogical, s);
    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(previewWorld, previewWorld.actors[0], 1.0f, skel);
    const Vector2 headPx = cam.ToScreen(skel.head);
    const float headR = std::max(2.0f, previewWorld.tune.headRadius * cam.zoom);
    const float haloR = headR * kPreviewHaloScale;
    const float dx = mouse.x * s - headPx.x;
    const float dy = mouse.y * s - headPx.y;
    return dx * dx + dy * dy <= haloR * haloR;
}

constexpr float kLanguageItemH = 28.0f;
constexpr float kLanguagePopupPad = 4.0f;
constexpr float kLanguageItemGap = 4.0f;
constexpr float kRuleItemH = 28.0f;
constexpr float kRulePopupPad = 4.0f;
constexpr float kRuleItemGap = 4.0f;

struct ReleaseMenuLayout {
    float lw = 1280.0f;
    float lh = 800.0f;
    Rectangle leftCard{};
    Rectangle rightCard{};
    Rectangle nameBox{};
    Rectangle preview{};
    float colorLabelY = 0.0f;
    Rectangle colors[kColorCount]{};
    Rectangle headgearPopup{};
    float weaponLabelY = 0.0f;
    Rectangle weaponButton{};
    Rectangle weaponPopup{};
    Rectangle ruleButton{};
    Rectangle rulePopup{};
    float botCountLabelY = 0.0f;
    Rectangle botCountSegment{};
    float botDifficultyLabelY = 0.0f;
    Rectangle botDifficultySegment{};
    Rectangle startBotButton{};
    float botWeaponLabelY = 0.0f;
    Rectangle botWeaponModeButton{};
    float botWeaponLabelYFixed = 0.0f;
    Rectangle botWeaponButton{};
    Rectangle botWeaponPopup{};
    Rectangle createLan{};
    Rectangle joinLan{};
    Rectangle settingsButton{};
    Rectangle quitButton{};
    Rectangle settingsPanel{};
    float displayModeLabelY = 0.0f;
    float controlsLabelY = 0.0f;
    float languageLabelY = 0.0f;
    Rectangle windowedButton{};
    Rectangle fullscreenButton{};
    Rectangle keyBindingsButton{};
    Rectangle languageButton{};
    Rectangle languagePopup{};
};

ReleaseMenuLayout ComputeMenuLayout(float lw, float lh, int weaponCount, bool botWeaponRandom) {
    ReleaseMenuLayout L{};
    L.lw = lw;
    L.lh = lh;
    constexpr float sideW = 312.0f;
    constexpr float cardY = 54.0f;
    constexpr float pad = 18.0f;
    const float cardH = std::max(420.0f, lh - 108.0f);
    L.leftCard = {28.0f, cardY, sideW, cardH};
    L.rightCard = {lw - 28.0f - sideW, cardY, sideW, cardH};

    const float contentX = L.leftCard.x + pad;
    const float contentW = sideW - 2.0f * pad;
    L.nameBox = {contentX, L.leftCard.y + 40.0f, contentW, 36.0f};

    const float previewY = L.nameBox.y + L.nameBox.height + 14.0f;
    constexpr float colorLabelGap = 10.0f;
    constexpr float swatchSize = 30.0f;
    constexpr float gapX = 10.0f;
    constexpr float gapY = 8.0f;
    constexpr float paletteH = 2.0f * release_ui::kColorPalettePad +
                                static_cast<float>(release_ui::kColorRows) * swatchSize +
                                static_cast<float>(release_ui::kColorRows - 1) * gapY;
    constexpr float weaponLabelGap = 10.0f;
    constexpr float weaponLabelToButton = 20.0f;
    constexpr float weaponButtonH = 44.0f;
    constexpr float trailingH = colorLabelGap + 24.0f + paletteH + weaponLabelGap +
                                weaponLabelToButton + weaponButtonH;
    const float previewAvail = L.leftCard.y + L.leftCard.height - pad - previewY - trailingH;
    const float previewH = std::clamp(previewAvail, 170.0f, 356.0f);
    L.preview = {contentX, previewY, contentW, previewH};
    L.headgearPopup = ComputeHeadgearPopup(L.preview);

    const float colorLabelY = L.preview.y + L.preview.height + colorLabelGap;
    const float swatchY = colorLabelY + 24.0f;
    const Rectangle swatchArea{contentX, swatchY + release_ui::kColorPalettePad, contentW,
                               paletteH - 2.0f * release_ui::kColorPalettePad};
    release_ui::LayoutColorSwatches(swatchArea, L.colors, swatchSize, gapX, gapY);
    L.colorLabelY = colorLabelY;
    const float weaponLabelY = swatchY + paletteH + weaponLabelGap;
    L.weaponLabelY = weaponLabelY;
    L.weaponButton = {contentX, weaponLabelY + weaponLabelToButton, contentW, weaponButtonH};
    L.weaponPopup = release_ui::ComputeWeaponPopup(L.weaponButton, weaponCount);

    const float rightX = L.rightCard.x + pad;
    const float rightW = sideW - 2.0f * pad;
    // 对局规则选择：位于右侧面板标题下方的下拉框。
    L.ruleButton = {rightX, L.rightCard.y + 56.0f, rightW, 38.0f};
    const float rulePopupH = 2.0f * kRulePopupPad +
                             static_cast<float>(kGameRuleCount) * kRuleItemH +
                             static_cast<float>(kGameRuleCount - 1) * kRuleItemGap;
    L.rulePopup = {rightX, L.ruleButton.y + L.ruleButton.height + 4.0f, rightW, rulePopupH};
    L.botCountLabelY = L.ruleButton.y + L.ruleButton.height + 14.0f;
    L.botCountSegment = {rightX, L.botCountLabelY + 20.0f, rightW, 38.0f};
    L.botDifficultyLabelY = L.botCountSegment.y + L.botCountSegment.height + 14.0f;
    L.botDifficultySegment = {rightX, L.botDifficultyLabelY + 20.0f, rightW, 38.0f};
    L.startBotButton = {rightX,
                        L.botDifficultySegment.y + L.botDifficultySegment.height + 14.0f,
                        rightW, 46.0f};
    L.botWeaponLabelY = L.startBotButton.y + L.startBotButton.height + 18.0f;
    L.botWeaponModeButton = {rightX, L.botWeaponLabelY + 22.0f, rightW, 40.0f};
    L.botWeaponLabelYFixed = L.botWeaponModeButton.y + L.botWeaponModeButton.height + 14.0f;
    L.botWeaponButton = {rightX, L.botWeaponLabelYFixed + 22.0f, rightW, 44.0f};
    L.botWeaponPopup = release_ui::ComputeWeaponPopup(L.botWeaponButton, weaponCount);
    const float lanLabelY = botWeaponRandom
                                ? L.botWeaponModeButton.y + L.botWeaponModeButton.height + 18.0f
                                : L.botWeaponButton.y + L.botWeaponButton.height + 14.0f;
    L.createLan = {rightX, lanLabelY + 24.0f, rightW, 46.0f};
    L.joinLan = {rightX, L.createLan.y + 56.0f, rightW, 46.0f};

    // Bottom-center utility buttons: Settings (display mode/controls) and Quit.
    constexpr float bottomH = 44.0f;
    constexpr float bottomGap = 12.0f;
    constexpr float settingsW = 160.0f;
    constexpr float quitW = 112.0f;
    const float cardBottom = L.leftCard.y + L.leftCard.height;
    const float barW = settingsW + bottomGap + quitW;
    const float barX = lw * 0.5f - barW * 0.5f;
    const float barY = cardBottom - bottomH;
    L.settingsButton = {barX, barY, settingsW, bottomH};
    L.quitButton = {barX + settingsW + bottomGap, barY, quitW, bottomH};

    constexpr float panelW = 464.0f;
    constexpr float panelH = 136.0f;
    const float panelX = lw * 0.5f - panelW * 0.5f;
    const float panelY = barY - 10.0f - panelH;
    L.settingsPanel = {panelX, panelY, panelW, panelH};
    constexpr float panelPad = 16.0f;
    constexpr float optionGap = 8.0f;
    constexpr float optionH = 32.0f;
    constexpr float colGap = 16.0f;
    constexpr float leftColW = 272.0f;
    const float rightColX = panelX + panelPad + leftColW + colGap;
    const float rightColW = panelW - 2.0f * panelPad - leftColW - colGap;
    const float optionW = (leftColW - optionGap) * 0.5f;
    L.displayModeLabelY = panelY + 28.0f;
    const float optionY = panelY + 41.0f;
    L.windowedButton = {panelX + panelPad, optionY, optionW, optionH};
    L.fullscreenButton = {panelX + panelPad + optionW + optionGap, optionY, optionW, optionH};
    L.languageLabelY = L.displayModeLabelY;
    L.languageButton = {rightColX, optionY, rightColW, optionH};
    L.controlsLabelY = optionY + optionH + 9.0f;
    L.keyBindingsButton = {panelX + panelPad, L.controlsLabelY + 13.0f, leftColW, optionH};
    const float popupY = optionY + optionH + 4.0f;
    const float popupH = 2.0f * kLanguagePopupPad +
                         static_cast<float>(release_ui::kLanguageCount) * kLanguageItemH +
                         static_cast<float>(release_ui::kLanguageCount - 1) * kLanguageItemGap;
    L.languagePopup = {rightColX, popupY, rightColW, popupH};
    return L;
}

Rectangle LanguageOptionRect(Rectangle popup, int index) {
    return {popup.x + kLanguagePopupPad,
            popup.y + kLanguagePopupPad +
                static_cast<float>(index) * (kLanguageItemH + kLanguageItemGap),
            popup.width - 2.0f * kLanguagePopupPad, kLanguageItemH};
}

int HitLanguageOption(Rectangle popup, Vector2 mouse) {
    for (int i = 0; i < release_ui::kLanguageCount; ++i) {
        if (PointInRect(mouse, LanguageOptionRect(popup, i))) {
            return i;
        }
    }
    return -1;
}

void DrawLanguageSelector(Rectangle button, Language language, bool hover, bool open, float s) {
    const Rectangle r = Px(button, s);
    const Color fill = (hover || open) ? Color{224, 238, 255, 248} : Color{248, 252, 255, 226};
    const Color border = (hover || open) ? Color{110, 158, 228, 255} : Color{160, 196, 234, 255};
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    const int fs = std::max(1, static_cast<int>(std::lround(14.0f * s)));
    DrawLocalizedText(
        LanguageNativeName(language), static_cast<int>(std::lround((button.x + 12.0f) * s)),
        static_cast<int>(std::lround((button.y + button.height * 0.5f) * s -
                                     static_cast<float>(fs) * 0.52f)),
        fs, kUiTextPrimary);
    const char* arrow = open ? "^" : "v";
    const int afs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
    DrawLocalizedText(
        arrow, static_cast<int>(std::lround((button.x + button.width - 22.0f) * s)),
        static_cast<int>(std::lround((button.y + button.height * 0.5f) * s -
                                     static_cast<float>(afs) * 0.52f)),
        afs, Color{84, 104, 134, 255});
}

void DrawLanguagePopup(Rectangle popup, Language selected, Vector2 mouse, float s) {
    const Rectangle popPx = Px(popup, s);
    DrawRectangleRounded({popPx.x + 3.0f * s, popPx.y + 4.0f * s, popPx.width, popPx.height}, 0.16f,
                         12, Color{20, 40, 74, 55});
    DrawGlassPanel(popup, s, Color{251, 254, 255, 252}, Color{96, 148, 220, 255}, 0.16f, 2.0f);
    const int fs = std::max(1, static_cast<int>(std::lround(14.0f * s)));
    for (int i = 0; i < release_ui::kLanguageCount; ++i) {
        const Rectangle cell = LanguageOptionRect(popup, i);
        const bool isSelected = (i == LanguageIndex(selected));
        const bool hover = PointInRect(mouse, cell);
        Color fill = Color{240, 247, 255, 238};
        if (isSelected) {
            fill = Color{210, 231, 255, 255};
        } else if (hover) {
            fill = Color{222, 238, 255, 250};
        }
        const Rectangle cellPx = Px(cell, s);
        DrawRectangleRounded(cellPx, 0.22f, 10, fill);
        if (isSelected) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 2.0f * s), kAccentBlue);
        } else if (hover) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 1.0f * s),
                                        Color{142, 182, 236, 255});
        }
        const char* label = LanguageNativeName(LanguageFromIndex(i));
        const int tw = MeasureLocalizedText(label, fs);
        DrawLocalizedText(label,
                          static_cast<int>(std::lround((cell.x + cell.width * 0.5f) * s)) - tw / 2,
                          static_cast<int>(std::lround((cell.y + cell.height * 0.5f) * s -
                                                       static_cast<float>(fs) * 0.52f)),
                          fs, kUiTextPrimary);
    }
}

Rectangle RuleOptionRect(Rectangle popup, int index) {
    return {popup.x + kRulePopupPad,
            popup.y + kRulePopupPad +
                static_cast<float>(index) * (kRuleItemH + kRuleItemGap),
            popup.width - 2.0f * kRulePopupPad, kRuleItemH};
}

int HitRuleOption(Rectangle popup, Vector2 mouse) {
    for (int i = 0; i < kGameRuleCount; ++i) {
        if (PointInRect(mouse, RuleOptionRect(popup, i))) {
            return i;
        }
    }
    return -1;
}

void DrawRuleSelector(Rectangle button, const char* label, bool hover, bool open, float s) {
    const Rectangle r = Px(button, s);
    const Color fill = (hover || open) ? Color{224, 238, 255, 248} : Color{248, 252, 255, 226};
    const Color border = (hover || open) ? Color{110, 158, 228, 255} : Color{160, 196, 234, 255};
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    const int fs = std::max(1, static_cast<int>(std::lround(14.0f * s)));
    DrawLocalizedText(label, static_cast<int>(std::lround((button.x + 12.0f) * s)),
                      static_cast<int>(std::lround((button.y + button.height * 0.5f) * s -
                                                   static_cast<float>(fs) * 0.52f)),
                      fs, kUiTextPrimary);
    const char* arrow = open ? "^" : "v";
    const int afs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
    DrawLocalizedText(
        arrow, static_cast<int>(std::lround((button.x + button.width - 22.0f) * s)),
        static_cast<int>(std::lround((button.y + button.height * 0.5f) * s -
                                     static_cast<float>(afs) * 0.52f)),
        afs, Color{84, 104, 134, 255});
}

void DrawRulePopup(Rectangle popup, int selected, const char* const* labels, Vector2 mouse,
                   float s) {
    const Rectangle popPx = Px(popup, s);
    DrawRectangleRounded({popPx.x + 3.0f * s, popPx.y + 4.0f * s, popPx.width, popPx.height}, 0.16f,
                         12, Color{20, 40, 74, 55});
    DrawGlassPanel(popup, s, Color{251, 254, 255, 252}, Color{96, 148, 220, 255}, 0.16f, 2.0f);
    const int fs = std::max(1, static_cast<int>(std::lround(14.0f * s)));
    for (int i = 0; i < kGameRuleCount; ++i) {
        const Rectangle cell = RuleOptionRect(popup, i);
        const bool isSelected = (i == selected);
        const bool hover = PointInRect(mouse, cell);
        Color fill = Color{240, 247, 255, 238};
        if (isSelected) {
            fill = Color{210, 231, 255, 255};
        } else if (hover) {
            fill = Color{222, 238, 255, 250};
        }
        const Rectangle cellPx = Px(cell, s);
        DrawRectangleRounded(cellPx, 0.22f, 10, fill);
        if (isSelected) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 2.0f * s), kAccentBlue);
        } else if (hover) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 1.0f * s),
                                        Color{142, 182, 236, 255});
        }
        DrawLocalizedText(labels[i], static_cast<int>(std::lround((cell.x + 12.0f) * s)),
                          static_cast<int>(std::lround((cell.y + cell.height * 0.5f) * s -
                                                       static_cast<float>(fs) * 0.52f)),
                          fs, kUiTextPrimary);
    }
}

struct ReleaseTitleLayout {
    std::string versionAuthor;
    std::string repoLabel;
    std::string repoUrl;
    Rectangle repoHit{};
    bool repoClickable = false;
};

ReleaseTitleLayout ComputeReleaseTitleLayout(float lw, float lh, float s,
                                             const ReleaseAppInfo& info) {
    ReleaseTitleLayout L{};
    const float centerX = lw * 0.5f;
    const float iconLogical = std::min(184.0f, std::min(lw, lh) * 0.22f);
    const float iconTop = lh * 0.235f;
    const float titleY = iconTop + iconLogical + 20.0f;
    L.versionAuthor = TrFormat("title.version_author", info.version.c_str(), info.author.c_str());
    L.repoLabel = std::string(Tr("title.repository")) + "  ";
    L.repoClickable = IsOpenableUrl(info.repository);
    L.repoUrl = info.repository.empty() ? Tr("title.repository_not_set") : info.repository;
    const int fs = std::max(1, static_cast<int>(std::lround(12.0f * s)));
    const int labelW = MeasureLocalizedText(L.repoLabel.c_str(), fs);
    const int urlW = MeasureLocalizedText(L.repoUrl.c_str(), fs);
    const float totalWLogical = static_cast<float>(labelW + urlW) / s;
    const float x = centerX - totalWLogical * 0.5f;
    const float y = titleY + 151.0f;
    L.repoHit = {x - 4.0f, y - 3.0f, totalWLogical + 8.0f, 19.0f};
    return L;
}

void DrawBlurredBackground(const RenderTexture2D& rt, int screenW, int screenH) {
    if (rt.id != 0) {
        const Rectangle src{0.0f, 0.0f, static_cast<float>(rt.texture.width),
                            -static_cast<float>(rt.texture.height)};
        DrawTexturePro(rt.texture, src, {0.0f, 0.0f, static_cast<float>(screenW),
                                        static_cast<float>(screenH)},
                       {0.0f, 0.0f}, 0.0f, WHITE);
    } else {
        ClearBackground(Color{228, 239, 250, 255});
    }
    // 浅色磨砂遮罩，保证前景控件文字清晰，同时保留地图轮廓。
    DrawRectangle(0, 0, screenW, screenH, Color{236, 245, 255, 158});
    DrawRectangleGradientV(0, 0, screenW, screenH, Color{255, 255, 255, 45},
                           Color{196, 220, 248, 55});
}

// 黑暗森林：以本地玩家为中心保留渐变光圈，光圈外覆盖深色阴影。
// 仅 Release 渲染层使用，不修改任何模拟状态。
void DrawDarkForestOverlay(const World& world, float alpha, const Camera& cam, int focusActor) {
    if (focusActor < 0 || focusActor >= MAX_ACTORS) {
        return;
    }
    const Actor& actor = world.actors[focusActor];
    if (actor.active == 0) {
        return;
    }
    const Vec2 worldPos = Lerp(actor.prevPos, actor.pos, Clamp(alpha, 0.0f, 1.0f));
    const Vector2 center = cam.ToScreen(worldPos);
    const float radius = std::max(80.0f, DARK_FOREST_VISION_RADIUS * cam.zoom);
    constexpr Color kBlack{0, 0, 0, 255};
    const float coreRadius = radius * 0.24f;
    constexpr int kGradientBands = 64;
    for (int i = 0; i < kGradientBands; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(kGradientBands);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(kGradientBands);
        const float eased = t1 * t1 * (3.0f - 2.0f * t1);
        const float r0 = coreRadius + (radius - coreRadius) * t0;
        const float r1 = coreRadius + (radius - coreRadius) * t1;
        const auto bandAlpha =
            static_cast<unsigned char>(std::lround(255.0f * eased));
        DrawRing(center, r0, r1, 0.0f, 360.0f, 96, Color{0, 0, 0, bandAlpha});
    }
    const float farRadius =
        std::sqrt(static_cast<float>(cam.screenW) * static_cast<float>(cam.screenW) +
                  static_cast<float>(cam.screenH) * static_cast<float>(cam.screenH)) +
        radius + 32.0f;
    // 光圈外完全纯黑，不保留任何地图/角色/技能透出。
    DrawRing(center, radius, farRadius, 0.0f, 360.0f, 96, kBlack);
}

// 黑暗森林/瞒天过海下 Bot 看不到敌人时的游走与规避状态（仅 Release 使用）。
struct BotScoutState {
    uint32_t rng = 1;
    int dir = 0;
    int dirUntilTick = 0;
    int jumpUntilTick = -1;
    int nextHopTick = 0;
    int dodgeDir = 0;
    int dodgeUntilTick = -1;
};

void ResetBotScoutState(BotScoutState& state, uint32_t seed, int actorIndex, int tick) {
    state = BotScoutState{};
    state.rng = seed ^ (0x9E3779B9u + static_cast<uint32_t>(actorIndex + 1) * 0x85EBCA6Bu);
    if (state.rng == 0u) {
        state.rng = 1u;
    }
    state.nextHopTick = tick + 55 + actorIndex * 19;
}

uint32_t BotScoutNextRandom(BotScoutState& state) {
    uint32_t x = state.rng;
    if (x == 0u) {
        x = 0x9E3779B9u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state.rng = x;
    return x;
}

bool BotScoutSupportTileAt(const World& world, int tx, int ty) {
    if (tx < 0 || tx >= world.map.width || ty < 0 || ty >= world.map.height) {
        return false;
    }
    return world.map.solid[ty][tx] != 0 || world.map.oneWay[ty][tx] != 0;
}

bool BotScoutRectOverlapsSolid(const World& world, float minX, float minY, float maxX,
                               float maxY) {
    const int tx0 = std::max(
        0, static_cast<int>(std::floor(minX / static_cast<float>(TILE_SIZE))));
    const int tx1 = std::min(
        world.map.width - 1,
        static_cast<int>(std::floor(maxX / static_cast<float>(TILE_SIZE))));
    const int ty0 = std::max(
        0, static_cast<int>(std::floor(minY / static_cast<float>(TILE_SIZE))));
    const int ty1 = std::min(
        world.map.height - 1,
        static_cast<int>(std::floor(maxY / static_cast<float>(TILE_SIZE))));
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (world.map.solid[ty][tx] == 0 && world.map.oneWay[ty][tx] == 0) {
                continue;
            }
            const float tileMinX = static_cast<float>(tx * TILE_SIZE);
            const float tileMinY = static_cast<float>(ty * TILE_SIZE);
            const float tileMaxX = tileMinX + static_cast<float>(TILE_SIZE);
            const float tileMaxY = tileMinY + static_cast<float>(TILE_SIZE);
            if (maxX > tileMinX && minX < tileMaxX && maxY > tileMinY && minY < tileMaxY) {
                return true;
            }
        }
    }
    return false;
}

bool BotScoutBodyBlockedAt(const World& world, float x, float y, float shrink) {
    const float halfW = ACTOR_HALF_W - shrink;
    const float halfH = ACTOR_HALF_H - shrink;
    return BotScoutRectOverlapsSolid(world, x - halfW, y - halfH, x + halfW, y + halfH);
}

bool BotScoutActorHitsSpike(const World& world, float cx, float cy, float pad) {
    const float halfW = ACTOR_HALF_W + pad;
    const float halfH = ACTOR_HALF_H + pad;
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        const MapEntity& entity = world.map.entities[i];
        if (entity.active == 0 || entity.type != MAP_ENTITY_SPIKE) {
            continue;
        }
        if (MapEntityOverlapsBox(entity, Vec2{cx, cy}, Vec2{halfW, halfH})) {
            return true;
        }
    }
    return false;
}

bool BotScoutRotatingBoardTopAt(const MapEntity& entity, float x, float feetY, float tol) {
    const float c = std::cos(entity.angle);
    const float s = std::sin(entity.angle);
    const Vec2 center{(entity.min.x + entity.max.x) * 0.5f,
                      (entity.min.y + entity.max.y) * 0.5f};
    const Vec2 rel{x - center.x, feetY - center.y};
    const float localX = rel.x * c + rel.y * s;
    const float localY = -rel.x * s + rel.y * c;
    const float hx = entity.halfExtents.x + ACTOR_HALF_W * 0.2f;
    if (std::fabs(localX) > hx + 4.0f) {
        return false;
    }
    return std::fabs(localY - entity.halfExtents.y) <= tol;
}

// 检查 Bot 在指定位置的脚下是否有支撑物（地面、平台、旋转板等），允许一定的容差。
bool BotScoutHasSupportAtX(const World& world, float x, float feetY, float tolerance) {
    const int tx = static_cast<int>(std::floor(x / static_cast<float>(TILE_SIZE)));
    if (tx >= 0 && tx < world.map.width) {
        const int tyC = static_cast<int>(std::floor(feetY / static_cast<float>(TILE_SIZE)));
        for (int ty = tyC - 1; ty <= tyC + 1; ++ty) {
            if (ty < 0 || ty >= world.map.height) {
                continue;
            }
            if (!BotScoutSupportTileAt(world, tx, ty)) {
                continue;
            }
            const float top = static_cast<float>((ty + 1) * TILE_SIZE);
            if (std::fabs(top - feetY) <= tolerance) {
                return true;
            }
        }
    }
    for (int i = 0; i < world.map.entityCount && i < MAX_MAP_ENTITIES; ++i) {
        const MapEntity& entity = world.map.entities[i];
        if (entity.active == 0) {
            continue;
        }
        if (entity.type == MAP_ENTITY_MOVING_PLATFORM) {
            if (x >= entity.min.x - 2.0f && x <= entity.max.x + 2.0f &&
                std::fabs(entity.max.y - feetY) <= tolerance + 4.0f) {
                return true;
            }
        } else if (entity.type == MAP_ENTITY_ROTATING_BOARD) {
            if (BotScoutRotatingBoardTopAt(entity, x, feetY, tolerance + 4.0f)) {
                return true;
            }
        }
    }
    return false;
}

// 检查 Bot 前方单位。
bool BotScoutCanMoveDirection(const World& view, const Actor& self, int dir) {
    if (dir == 0) {
        return false;
    }
    const float nextX = self.pos.x + static_cast<float>(dir) * 24.0f;
    if (BotScoutBodyBlockedAt(view, nextX, self.pos.y, 2.0f)) {
        return false;
    }
    if (BotScoutActorHitsSpike(view, nextX, self.pos.y, 2.0f)) {
        return false;
    }
    if (self.onGround != 0) {
        const float feetY = self.pos.y - ACTOR_HALF_H;
        if (!BotScoutHasSupportAtX(view, nextX, feetY, 14.0f)) {
            return false;
        }
    }
    return true;
}

bool BotScoutHasVisibleHostileActor(const World& view, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const uint8_t selfTeam = view.match.actorTeam[actorIndex];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (i == actorIndex) {
            continue;
        }
        const Actor& actor = view.actors[i];
        if (actor.active != 0 && actor.dead == 0 && view.match.actorTeam[i] != selfTeam) {
            return true;
        }
    }
    return false;
}

bool BotScoutHasAnyAliveHostileActor(const World& world, int actorIndex) {
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return false;
    }
    const uint8_t selfTeam = world.match.actorTeam[actorIndex];
    for (int i = 0; i < MAX_ACTORS; ++i) {
        if (i == actorIndex) {
            continue;
        }
        const Actor& actor = world.actors[i];
        if (actor.active != 0 && actor.dead == 0 && world.match.actorTeam[i] != selfTeam) {
            return true;
        }
    }
    return false;
}

struct BotScoutThreat {
    int entityIndex = -1;
    float sourceX = 0.0f;
    float velX = 0.0f;
    float clearance = 1e30f;
};

float BotScoutClosestPointOnSegment(Vec2 point, Vec2 a, Vec2 b, Vec2& outClosest) {
    const Vec2 ab = b - a;
    const float lenSq = LengthSq(ab);
    const float t =
        (lenSq > 1e-6f) ? std::clamp(Dot(point - a, ab) / lenSq, 0.0f, 1.0f) : 0.0f;
    outClosest = a + ab * t;
    return LengthSq(point - outClosest);
}

Vec2 BotScoutNormalizeOr(Vec2 value, Vec2 fallback) {
    const float lenSq = LengthSq(value);
    if (lenSq <= 1e-8f) {
        return fallback;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {value.x * invLen, value.y * invLen};
}

// 检查技能实体
bool BotScoutFindSkillThreat(const World& view, int actorIndex, BotScoutThreat& outThreat) {
    const Actor& self = view.actors[actorIndex];
    const uint8_t selfTeam = view.match.actorTeam[actorIndex];
    constexpr float kThreatLookahead = 0.35f;
    constexpr float kThreatTrigger = 46.0f;
    bool found = false;
    float bestClearance = 1e30f;
    for (int i = 0; i < MAX_SKILL_ENTITIES; ++i) {
        const SkillEntity& entity = view.skillEntities[i];
        if (entity.active == 0 || entity.kind == SKILL_ENTITY_NONE ||
            entity.kind == SKILL_ENTITY_BOMB_EXPLOSION) {
            continue;
        }
        if (entity.ownerIndex < MAX_ACTORS &&
            view.match.actorTeam[entity.ownerIndex] == selfTeam) {
            continue;
        }
        const float pad = std::max(std::max(entity.radius, entity.bladeRadius), 4.0f);
        float closestDistSq = LengthSq(self.pos - entity.pos);
        auto considerPoint = [&](Vec2 p) {
            const float d2 = LengthSq(self.pos - p);
            if (d2 < closestDistSq) {
                closestDistSq = d2;
            }
        };
        auto considerSegment = [&](Vec2 a, Vec2 b) {
            Vec2 closest{};
            const float d2 = BotScoutClosestPointOnSegment(self.pos, a, b, closest);
            if (d2 < closestDistSq) {
                closestDistSq = d2;
            }
        };
        switch (entity.collisionShape) {
        case SCS_POLYLINE: {
            const int count =
                ClampInt(static_cast<int>(entity.pathPointCount), 0, MAX_SKILL_ENTITY_PATH_POINTS);
            if (count <= 0) {
                considerPoint(entity.pos);
            } else if (count == 1) {
                considerPoint(entity.pathPoints[0]);
            } else {
                for (int p = 0; p + 1 < count; ++p) {
                    considerSegment(entity.pathPoints[p], entity.pathPoints[p + 1]);
                }
            }
            break;
        }
        case SCS_LINE_BEAM: {
            const Vec2 dir = BotScoutNormalizeOr(entity.dir, {1.0f, 0.0f});
            const float len = std::max(0.0f, entity.length);
            if (len > 0.01f) {
                considerSegment(entity.origin, entity.origin + dir * len);
            } else {
                considerPoint(entity.pos);
            }
            break;
        }
        case SCS_LINE_BOLT: {
            const Vec2 dir = BotScoutNormalizeOr(entity.dir, {1.0f, 0.0f});
            const float len = std::max(0.0f, entity.maxDistance);
            if (len > 0.01f) {
                considerSegment(entity.origin, entity.origin + dir * len);
            } else {
                considerPoint(entity.pos);
            }
            break;
        }
        default: {
            const Vec2 ahead{entity.pos.x + entity.vel.x * kThreatLookahead,
                             entity.pos.y + entity.vel.y * kThreatLookahead};
            considerSegment(entity.pos, ahead);
            break;
        }
        }
        const float clearance = std::sqrt(closestDistSq) - pad;
        if (clearance <= kThreatTrigger && clearance < bestClearance) {
            bestClearance = clearance;
            found = true;
            outThreat.entityIndex = i;
            outThreat.sourceX = entity.pos.x;
            outThreat.velX = entity.vel.x;
            outThreat.clearance = clearance;
        }
    }
    return found;
}

int BotScoutChooseDodgeDir(const World& view, const Actor& self, const BotScoutThreat& threat,
                           BotScoutState& state) {
    const bool rightSafe = BotScoutCanMoveDirection(view, self, 1);
    const bool leftSafe = BotScoutCanMoveDirection(view, self, -1);
    float away = self.pos.x - threat.sourceX;
    int preferred = 0;
    if (std::fabs(away) > 6.0f) {
        preferred = (away > 0.0f) ? 1 : -1;
    } else if (std::fabs(threat.velX) > 10.0f) {
        preferred = (threat.velX > 0.0f) ? 1 : -1;
    } else {
        preferred = ((BotScoutNextRandom(state) & 1u) != 0u) ? 1 : -1;
    }
    if (preferred > 0) {
        if (rightSafe) return 1;
        if (leftSafe) return -1;
    } else {
        if (leftSafe) return -1;
        if (rightSafe) return 1;
    }
    return preferred;
}

InputCmd BotScoutThink(const World& view, int actorIndex, BotScoutState& state) {
    InputCmd cmd{};
    if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
        return cmd;
    }
    const Actor& self = view.actors[actorIndex];
    if (self.active == 0 || self.dead != 0) {
        return cmd;
    }
    const int tick = view.tick;

    BotScoutThreat threat{};
    if (BotScoutFindSkillThreat(view, actorIndex, threat)) {
        int dodgeDir = state.dodgeDir;
        const bool keepDodge = dodgeDir != 0 && tick <= state.dodgeUntilTick &&
                               BotScoutCanMoveDirection(view, self, dodgeDir);
        if (!keepDodge) {
            dodgeDir = BotScoutChooseDodgeDir(view, self, threat, state);
        }
        state.dodgeDir = dodgeDir;
        state.dodgeUntilTick = tick + 10;
        state.jumpUntilTick = -1;
        uint8_t buttons = 0;
        if (dodgeDir > 0) {
            buttons |= BTN_RIGHT;
        } else if (dodgeDir < 0) {
            buttons |= BTN_LEFT;
        } else if (self.onGround != 0) {
            buttons |= BTN_UP;
        }
        cmd.buttons = buttons;
        return cmd;
    }

    auto chooseDirection = [&]() -> int {
        const bool rightSafe = BotScoutCanMoveDirection(view, self, 1);
        const bool leftSafe = BotScoutCanMoveDirection(view, self, -1);
        if (rightSafe && leftSafe) {
            if (state.dir != 0 && (BotScoutNextRandom(state) % 100u) < 65u) {
                return state.dir;
            }
            return ((BotScoutNextRandom(state) & 1u) != 0u) ? 1 : -1;
        }
        if (rightSafe) {
            return 1;
        }
        if (leftSafe) {
            return -1;
        }
        return 0;
    };

    if (state.dir == 0 || tick >= state.dirUntilTick) {
        state.dir = chooseDirection();
        state.dirUntilTick = tick + 75 + static_cast<int>(BotScoutNextRandom(state) % 90u);
    }
    if (state.dir != 0 && !BotScoutCanMoveDirection(view, self, state.dir)) {
        const int opposite = -state.dir;
        if (BotScoutCanMoveDirection(view, self, opposite)) {
            state.dir = opposite;
            state.dirUntilTick = tick + 65 + static_cast<int>(BotScoutNextRandom(state) % 75u);
        } else {
            state.dir = 0;
            state.dirUntilTick = tick + 24;
        }
    }
    if (state.dir == 0) {
        return cmd;
    }

    uint8_t buttons = (state.dir > 0) ? BTN_RIGHT : BTN_LEFT;
    if (self.onGround != 0 && tick >= state.nextHopTick && tick >= state.jumpUntilTick) {
        state.jumpUntilTick = tick + JUMP_CHARGE_TICKS + 3;
        state.nextHopTick = tick + 115 + static_cast<int>(BotScoutNextRandom(state) % 110u);
    }
    if (tick < state.jumpUntilTick) {
        buttons |= BTN_UP;
    }
    cmd.buttons = buttons;
    return cmd;
}

void DrawStickmanBust(Vector2 centerPx, float radiusPx, Color color,
                      StickHeadgear headgear = StickHeadgear::None) {
    DrawFilledCircle(centerPx, radiusPx, Color{255, 255, 255, 36});
    const float headR = radiusPx * 0.24f;
    const Vector2 head{centerPx.x, centerPx.y - radiusPx * 0.30f};
    DrawFilledCircle(head, headR, color);
    StickmanLook headLook{};
    headLook.body = color;
    headLook.accent = {255, 255, 255, 255};
    headLook.headgear = headgear;
    DrawStickmanHeadgear(head, headR, 1.0f, headLook);
    const Vector2 neck{head.x, head.y + headR * 0.92f};
    const Vector2 hip{centerPx.x, centerPx.y + radiusPx * 0.90f};
    DrawLineEx(neck, hip, radiusPx * 0.16f, color);
    DrawFilledCircle(neck, radiusPx * 0.08f, color);
    const Vector2 shoulder{centerPx.x, neck.y + radiusPx * 0.14f};
    const Vector2 elbowL{centerPx.x - radiusPx * 0.40f, shoulder.y + radiusPx * 0.34f};
    const Vector2 elbowR{centerPx.x + radiusPx * 0.40f, shoulder.y + radiusPx * 0.34f};
    const float armW = radiusPx * 0.13f;
    DrawLineEx(shoulder, elbowL, armW, color);
    DrawLineEx(shoulder, elbowR, armW, color);
    DrawFilledCircle(elbowL, armW * 0.5f, color);
    DrawFilledCircle(elbowR, armW * 0.5f, color);
}

void DrawPreview(const World& previewWorld, const StickmanLook& look, Rectangle previewLogical,
                 float s, bool headgearHot) {
    const Rectangle px = Px(previewLogical, s);
    DrawRectangleRounded(px, 0.07f, 12, Color{226, 240, 255, 185});
    DrawRectangleRoundedLinesEx(px, 0.07f, 12, std::max(1.0f, 1.5f * s), Color{170, 202, 236, 255});

    BeginScissorMode(static_cast<int>(std::lround(px.x)), static_cast<int>(std::lround(px.y)),
                     static_cast<int>(std::lround(px.width)), static_cast<int>(std::lround(px.height)));
    const Actor& actor = previewWorld.actors[0];
    const Camera cam = MakePreviewCamera(previewWorld, previewLogical, s);
    const Vector2 feet = cam.ToScreen({actor.pos.x, actor.pos.y - ACTOR_HALF_H});
    DrawEllipse(static_cast<int>(std::lround(feet.x)), static_cast<int>(std::lround(feet.y)),
                std::max(8.0f, 30.0f * cam.zoom), std::max(3.0f, 7.0f * cam.zoom),
                Color{70, 110, 160, 42});

    StickSkeleton skel{};
    SolveInterpolatedStickSkeleton(previewWorld, actor, 1.0f, skel);
    const Vector2 headPx = cam.ToScreen(skel.head);
    const float headR = std::max(2.0f, previewWorld.tune.headRadius * cam.zoom);
    const float haloR = headR * kPreviewHaloScale;
    const unsigned char haloAlpha = headgearHot ? 165 : 115;
    const Color haloInner{look.body.r, look.body.g, look.body.b, haloAlpha};
    const Color haloOuter{look.body.r, look.body.g, look.body.b, 0};
    DrawCircleGradient(static_cast<int>(std::lround(headPx.x)),
                       static_cast<int>(std::lround(headPx.y)), haloR, haloInner, haloOuter);

    DrawStickmanWithLook(previewWorld, actor, 1.0f, cam, look);
    EndScissorMode();
}

void DrawHeadgearPreview(Vector2 centerPx, float cellH, Color color, StickHeadgear headgear) {
    const float r = cellH * 0.25f;
    DrawFilledCircle(centerPx, r, color);
    StickmanLook headLook{};
    headLook.body = color;
    headLook.accent = {255, 255, 255, 255};
    headLook.headgear = headgear;
    DrawStickmanHeadgear(centerPx, r, 1.0f, headLook);
}

void DrawHeadgearPopup(const release_ui::CustomizeUiState& ui, Rectangle popup, int selected,
                       Color actorColor, Vector2 mouse, float s) {
    const Rectangle popPx = Px(popup, s);
    DrawRectangleRounded({popPx.x + 4.0f * s, popPx.y + 5.0f * s, popPx.width, popPx.height}, 0.08f,
                         12, Color{20, 40, 74, 55});
    DrawGlassPanel(popup, s, Color{251, 254, 255, 250}, Color{96, 148, 220, 255}, 0.08f, 2.0f);
    DrawTextLeft(Tr("headgear.select"), popup.x + kHeadgearPopupPad, popup.y + 8.5f, 12.5f,
                 kUiTextSecondary, s);

    const Rectangle vp = HeadgearPopupViewport(popup);
    const Rectangle vpPx = Px(vp, s);
    const int sx = static_cast<int>(std::floor(vpPx.x));
    const int sy = static_cast<int>(std::floor(vpPx.y));
    const int sw = static_cast<int>(std::ceil(vpPx.x + vpPx.width)) - sx;
    const int sh = static_cast<int>(std::ceil(vpPx.y + vpPx.height)) - sy;
    BeginScissorMode(sx, sy, std::max(0, sw), std::max(0, sh));
    for (int i = 0; i < kSelectableHeadgearCount; ++i) {
        const Rectangle cell = HeadgearPopupCell(popup, i, ui.headgearScroll);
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
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 2.0f * s), kAccentBlue);
        } else if (hover) {
            DrawRectangleRoundedLinesEx(cellPx, 0.22f, 10, std::max(1.0f, 1.0f * s),
                                        Color{142, 182, 236, 255});
        }
        const Vector2 center{(cell.x + cell.width * 0.5f) * s, (cell.y + cell.height * 0.5f) * s};
        DrawHeadgearPreview(center, cell.height * s, actorColor, StickHeadgearFromIndex(i));
    }
    EndScissorMode();

    if (HeadgearMaxScroll(popup) > 0.0f) {
        const Rectangle track = HeadgearScrollbarTrack(popup);
        const Rectangle thumb = HeadgearScrollbarThumb(popup, ui.headgearScroll);
        DrawRectangleRounded(Px(track, s), 0.5f, 8, Color{186, 205, 232, 220});
        const bool hot = ui.headgearScrollDragging || PointInRect(mouse, thumb);
        DrawRectangleRounded(Px(thumb, s), 0.5f, 8,
                             hot ? Color{42, 102, 214, 255} : Color{64, 132, 240, 235});
    }
}

void DrawMatchStats(const ReleaseSessionStats& stats, const ReleaseSettings& settings, float lw,
                    float lh, float s) {
    (void)lw;
    // 紧凑版左下角统计：贴近底边，避免大面积遮挡地图。
    const float panelX = 10.0f;
    const float panelW = 280.0f;
    const float panelH = 58.0f;
    const float panelY = lh - 10.0f - panelH;
    DrawGlassPanel({panelX, panelY, panelW, panelH}, s, Color{18, 30, 50, 196},
                   Color{130, 176, 232, 210}, 0.16f, 1.2f);

    const float innerPad = 8.0f;
    const float entryW = (panelW - 2.0f * innerPad - 7.0f) * 0.5f;
    auto DrawEntry = [&](int entry, const char* label, Color color, StickHeadgear headgear,
                         int kills, int wins) {
        const float ex = panelX + innerPad + static_cast<float>(entry) * (entryW + 7.0f);
        const float ey = panelY;
        if (entry == 1) {
            DrawRectangleRec(Px(ex - 4.0f, ey + 9.0f, 1.0f, panelH - 18.0f, s),
                             Color{130, 160, 198, 95});
        }
        const Vector2 bustCenter{(ex + 19.0f) * s, (ey + panelH * 0.5f) * s};
        DrawStickmanBust(bustCenter, 16.0f * s, color, headgear);

        DrawTextLeft(label, ex + 39.0f, ey + 5.0f, 11.0f, color, s);
        const std::string killsLine = TrFormat("stats.kills", kills);
        DrawTextLeft(killsLine.c_str(), ex + 39.0f, ey + 20.0f, 12.0f, kHudText, s);
        const std::string winsLine = TrFormat("stats.wins", wins);
        DrawTextLeft(winsLine.c_str(), ex + 39.0f, ey + 36.0f, 12.0f, kGold, s);
    };

    DrawEntry(0, settings.name.c_str(), PlayerColor(settings.colorIndex),
              StickHeadgearFromIndex(settings.headgearIndex), stats.playerKills, stats.playerWins);
    DrawEntry(1, Tr("stats.bots"), kEnemyRed, StickHeadgear::None, stats.botKills, stats.botWins);
}

void DrawCountdownOverlay(int countdownTicks, int screenH, float lw, float lh, float s) {
    if (countdownTicks <= 0) {
        return;
    }
    int number = (countdownTicks + TICK_RATE - 1) / TICK_RATE;
    number = std::clamp(number, 1, 3);
    const float frac =
        static_cast<float>(countdownTicks % TICK_RATE) / static_cast<float>(TICK_RATE);
    const Vector2 center{lw * 0.5f * s, lh * 0.45f * s};
    const float radius = (76.0f + 10.0f * frac) * s;
    DrawFilledCircle(center, radius, Color{18, 32, 58, 138});
    DrawRing(center, radius - 5.0f * s, radius - 1.5f * s, 0.0f, 360.0f, 48,
             Color{122, 196, 255, 235});

    char text[8];
    std::snprintf(text, sizeof(text), "%d", number);
    const float fontSize = 92.0f + 10.0f * frac;
    const float textY = lh * 0.45f - fontSize * 0.52f;
    DrawTextCentered(text, lw * 0.5f + 2.0f, textY + 4.0f, fontSize, Color{6, 14, 28, 165}, s);
    DrawTextCentered(text, lw * 0.5f, textY, fontSize, Color{255, 255, 255, 255}, s);
    const char* readyText = Tr("hud.get_ready");
    DrawTextCentered(readyText, lw * 0.5f, lh * 0.45f + 92.0f + 2.0f, 17.0f,
                     Color{255, 255, 255, 170}, s);
    DrawTextCentered(readyText, lw * 0.5f, lh * 0.45f + 92.0f, 17.0f, Color{44, 72, 112, 238}, s);
    (void)screenH;
}

void DrawRoundOverBanner(int roundOverTicks, float lw, float lh, float s) {
    (void)lh;
    if (roundOverTicks <= 0) {
        return;
    }
    const int seconds = (roundOverTicks + TICK_RATE - 1) / TICK_RATE;
    const std::string text = TrFormat("hud.next_round_in", seconds);
    const float w = 224.0f;
    DrawGlassPanel({lw * 0.5f - w * 0.5f, 24.0f, w, 42.0f}, s, kHudPanel, kHudBorder, 0.24f, 1.5f);
    DrawTextCentered(text.c_str(), lw * 0.5f, 35.0f, 17.0f, kHudText, s);
}

struct ReleasePauseLayout {
    Rectangle card{};
    Rectangle preview{};
    Rectangle swatches[kColorCount]{};
    float rightX = 0.0f;
    float rightW = 0.0f;
    float colorLabelY = 0.0f;
    float weaponLabelY = 0.0f;
    float hintY = 0.0f;
    Rectangle headgearPopup{};
    Rectangle weaponButton{};
    Rectangle weaponPopup{};
    Rectangle continueBtn{};
    Rectangle exitBtn{};
};

ReleasePauseLayout ComputePauseLayout(float lw, float lh, int weaponCount) {
    ReleasePauseLayout P{};
    constexpr float w = 540.0f;
    constexpr float h = 430.0f;
    P.card = {lw * 0.5f - w * 0.5f, lh * 0.5f - h * 0.5f, w, h};
    P.preview = {P.card.x + 24.0f, P.card.y + 92.0f, 150.0f, 192.0f};
    P.rightX = P.card.x + 196.0f;
    P.rightW = 320.0f;
    P.colorLabelY = P.card.y + 80.0f;
    constexpr float swatchSize = 26.0f;
    constexpr float gapY = 7.0f;
    const Rectangle swatchArea{
        P.rightX, P.card.y + 98.0f + release_ui::kColorPalettePad, P.rightW,
        static_cast<float>(release_ui::kColorRows) * swatchSize +
            static_cast<float>(release_ui::kColorRows - 1) * gapY};
    release_ui::LayoutColorSwatches(swatchArea, P.swatches, swatchSize, 10.0f, gapY);
    P.headgearPopup = ComputeHeadgearPopup(P.preview);
    P.weaponLabelY = P.card.y + 256.0f;
    P.weaponButton = {P.rightX, P.card.y + 278.0f, P.rightW, 44.0f};
    P.weaponPopup = release_ui::ComputeWeaponPopup(P.weaponButton, weaponCount);
    P.hintY = P.card.y + 334.0f;
    P.continueBtn = {P.card.x + 36.0f, P.card.y + 356.0f, 226.0f, 44.0f};
    P.exitBtn = {P.card.x + 278.0f, P.card.y + 356.0f, 226.0f, 44.0f};
    return P;
}

void DrawPauseModal(const ReleasePauseLayout& P, const release_ui::CustomizeUiState& customizeUi,
                    const World& previewWorld, const StickmanLook& previewLook,
                    const WeaponDB& weapons, int selectedWeapon, const ReleaseSettings& settings,
                    Vector2 mouse, int screenW, int screenH, float s, const char* hintText,
                    const char* exitLabel) {
    DrawRectangle(0, 0, screenW, screenH, Color{8, 16, 30, 156});
    DrawGlassPanel(P.card, s, Color{246, 251, 255, 250}, Color{126, 174, 234, 255}, 0.08f, 2.0f);
    const float cx = P.card.x + P.card.width * 0.5f;
    DrawTextCentered(Tr("pause.title"), cx, P.card.y + 14.0f, 30.0f, kUiTextPrimary, s);

    const bool headgearHot = customizeUi.headgearPopupOpen ||
                             PointInPreviewHeadHalo(previewWorld, P.preview, s, mouse);
    DrawPreview(previewWorld, previewLook, P.preview, s, headgearHot);

    DrawTextLeft(Tr("pause.color"), P.rightX, P.colorLabelY, 13.0f, kUiTextSecondary, s);
    release_ui::DrawColorSwatches(P.swatches, settings.colorIndex, mouse, s);

    DrawTextLeft(Tr("pause.weapon"), P.rightX, P.weaponLabelY, 13.0f, kUiTextSecondary, s);
    const Color actorColor = PlayerColor(settings.colorIndex);
    release_ui::DrawWeaponSelector(P.weaponButton, weapons, selectedWeapon, actorColor,
                                   PointInRect(mouse, P.weaponButton),
                                   customizeUi.weaponPopupOpen, s);
    DrawTextCentered(hintText != nullptr ? hintText : Tr("common.changes_auto"),
                     P.rightX + P.rightW * 0.5f, P.hintY, 10.5f, kUiTextSecondary, s);

    DrawButton(P.continueBtn, Tr("pause.continue"), PointInRect(mouse, P.continueBtn), true, false,
               s, 17.0f);
    DrawButton(P.exitBtn, exitLabel != nullptr ? exitLabel : Tr("pause.exit"),
               PointInRect(mouse, P.exitBtn), false, false, s, 17.0f);

    if (customizeUi.headgearPopupOpen) {
        DrawHeadgearPopup(customizeUi, P.headgearPopup, settings.headgearIndex, actorColor, mouse,
                          s);
    } else if (customizeUi.weaponPopupOpen && !weapons.weapons.empty()) {
        release_ui::DrawWeaponPopup(customizeUi, P.weaponPopup, weapons, selectedWeapon, actorColor,
                                    mouse, s);
    }
}

struct LanDialogLayout {
    Rectangle card{};
    Rectangle portBox{};
    Rectangle ipBox{};
    Rectangle confirmBtn{};
    Rectangle cancelBtn{};
    float titleY = 0.0f;
    float portLabelY = 0.0f;
    float ipLabelY = 0.0f;
    float statusY = 0.0f;
    bool hasIp = false;
};

LanDialogLayout ComputeLanDialogLayout(bool join, float lw, float lh) {
    LanDialogLayout L{};
    L.hasIp = join;
    constexpr float w = 460.0f;
    const float h = join ? 316.0f : 232.0f;
    L.card = {lw * 0.5f - w * 0.5f, lh * 0.5f - h * 0.5f, w, h};
    L.titleY = L.card.y + 16.0f;
    L.portLabelY = L.card.y + 62.0f;
    L.portBox = {L.card.x + 34.0f, L.portLabelY + 20.0f, w - 68.0f, 40.0f};
    if (join) {
        L.ipLabelY = L.portBox.y + L.portBox.height + 14.0f;
        L.ipBox = {L.card.x + 34.0f, L.ipLabelY + 20.0f, w - 68.0f, 40.0f};
        L.statusY = L.ipBox.y + L.ipBox.height + 8.0f;
    } else {
        L.ipBox = {};
        L.ipLabelY = 0.0f;
        L.statusY = L.portBox.y + L.portBox.height + 10.0f;
    }
    L.confirmBtn = {L.card.x + 34.0f, L.card.y + h - 60.0f, 186.0f, 42.0f};
    L.cancelBtn = {L.card.x + w - 34.0f - 186.0f, L.card.y + h - 60.0f, 186.0f, 42.0f};
    return L;
}

void DrawLanInputBox(Rectangle box, const std::string& text, bool focused, const char* placeholder,
                     float s) {
    DrawGlassPanel(box, s, focused ? Color{238, 247, 255, 252} : Color{255, 255, 255, 235},
                   focused ? kAccentBlue : Color{180, 206, 234, 255}, 0.18f,
                   focused ? 2.2f : 1.4f);
    const float textY = box.y + (box.height - 18.0f) * 0.5f;
    if (text.empty()) {
        DrawTextLeft(placeholder, box.x + 12.0f, textY, 18.0f, Color{150, 166, 188, 255}, s);
    } else {
        DrawTextLeft(text.c_str(), box.x + 12.0f, textY, 18.0f, kUiTextPrimary, s);
    }
    if (focused && std::fmod(static_cast<float>(GetTime()), 1.0f) < 0.5f) {
        const int fs = std::max(1, static_cast<int>(std::lround(18.0f * s)));
        const int tw = MeasureLocalizedText(text.c_str(), fs);
        const float caretX = (box.x + 12.0f) * s + static_cast<float>(tw) + 2.0f * s;
        DrawRectangleRec({caretX, (box.y + 8.0f) * s, 2.0f * s, (box.height - 16.0f) * s},
                         kUiTextPrimary);
    }
}

void DrawLanDialog(const LanDialogLayout& D, bool join, const std::string& portText,
                   const std::string& ipText, int focus, const std::string& status,
                   bool connecting, Vector2 mouse, float s) {
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{8, 16, 30, 150});
    DrawGlassPanel(D.card, s, Color{246, 251, 255, 252}, Color{126, 174, 234, 255}, 0.07f, 2.0f);
    const float cx = D.card.x + D.card.width * 0.5f;
    DrawTextCentered(join ? Tr("lan.dialog.join_title") : Tr("lan.dialog.create_title"), cx,
                     D.titleY, 26.0f, kUiTextPrimary, s);
    DrawTextLeft(Tr("lan.port"), D.portBox.x, D.portLabelY, 13.0f, kUiTextSecondary, s);
    DrawLanInputBox(D.portBox, portText, focus == 0, "27015", s);
    if (join) {
        DrawTextLeft(Tr("lan.host_ip_optional"), D.ipBox.x, D.ipLabelY, 12.5f, kUiTextSecondary,
                     s);
        DrawLanInputBox(D.ipBox, ipText, focus == 1, Tr("lan.auto_placeholder"), s);
    }
    if (!status.empty()) {
        const int fs = std::max(1, static_cast<int>(std::lround(13.0f * s)));
        const int tw = MeasureLocalizedText(status.c_str(), fs);
        DrawLocalizedText(status.c_str(), static_cast<int>(std::lround(cx * s)) - tw / 2,
                          static_cast<int>(std::lround(D.statusY * s)), fs,
                          Color{198, 58, 66, 255});
    }
    DrawButton(D.confirmBtn,
               connecting ? Tr("lan.connecting")
                          : (join ? Tr("lan.confirm_join") : Tr("lan.confirm_create")),
               PointInRect(mouse, D.confirmBtn) && !connecting, true, connecting, s, 17.0f);
    DrawButton(D.cancelBtn, Tr("lan.cancel"), PointInRect(mouse, D.cancelBtn), false, false, s,
               17.0f);
}

struct ControlsDialogLayout {
    Rectangle card{};
    float titleY = 0.0f;
    float subtitleY = 0.0f;
    float rowLabelY[3]{};
    Rectangle bindingButtons[3]{};
    float mouseLabelY = 0.0f;
    Rectangle mouseToggle{};
    float statusY = 0.0f;
    Rectangle resetBtn{};
    Rectangle doneBtn{};
};

ControlsDialogLayout ComputeControlsDialogLayout(float lw, float lh) {
    ControlsDialogLayout L{};
    constexpr float w = 520.0f;
    constexpr float h = 448.0f;
    L.card = {lw * 0.5f - w * 0.5f, lh * 0.5f - h * 0.5f, w, h};
    L.titleY = L.card.y + 18.0f;
    L.subtitleY = L.card.y + 54.0f;
    constexpr float padX = 36.0f;
    constexpr float btnW = 210.0f;
    const float btnX = L.card.x + w - padX - btnW;
    const float rowStart = L.card.y + 86.0f;
    constexpr float rowStep = 52.0f;
    for (int i = 0; i < 3; ++i) {
        const float rowY = rowStart + static_cast<float>(i) * rowStep;
        L.rowLabelY[i] = rowY + 10.0f;
        L.bindingButtons[i] = {btnX, rowY, btnW, 38.0f};
    }
    const float mouseRowY = rowStart + 3.0f * rowStep + 6.0f;
    L.mouseLabelY = mouseRowY + 10.0f;
    L.mouseToggle = {btnX, mouseRowY, btnW, 38.0f};
    L.statusY = mouseRowY + 64.0f;
    const float bottomY = L.card.y + h - 62.0f;
    L.resetBtn = {L.card.x + padX, bottomY, 190.0f, 42.0f};
    L.doneBtn = {L.card.x + w - padX - 190.0f, bottomY, 190.0f, 42.0f};
    return L;
}

void DrawBindingButton(Rectangle logical, const char* label, bool hover, bool active, float s) {
    const Rectangle r = Px(logical, s);
    Color fill = kPanelFill;
    Color border = kPanelBorder;
    Color text = kUiTextPrimary;
    if (active) {
        fill = kAccentBlue;
        border = Color{44, 102, 198, 255};
        text = kButtonText;
    } else if (hover) {
        fill = Color{224, 238, 255, 248};
        border = Color{110, 158, 228, 255};
    }
    DrawRectangleRounded(r, 0.22f, 12, fill);
    DrawRectangleRoundedLinesEx(r, 0.22f, 12, std::max(1.0f, 1.5f * s), border);
    const int fs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
    const int tw = MeasureLocalizedText(label, fs);
    DrawLocalizedText(
        label, static_cast<int>(std::lround(r.x + r.width * 0.5f - static_cast<float>(tw) * 0.5f)),
        static_cast<int>(std::lround(r.y + r.height * 0.5f - static_cast<float>(fs) * 0.52f)), fs,
        text);
}

void DrawControlsDialog(const ControlsDialogLayout& D, const ReleaseSettings& settings,
                        int captureSlot, Vector2 mouse, int screenW, int screenH, float s) {
    DrawRectangle(0, 0, screenW, screenH, Color{8, 16, 30, 150});
    DrawGlassPanel(D.card, s, Color{246, 251, 255, 252}, Color{126, 174, 234, 255}, 0.07f, 2.0f);
    const float cx = D.card.x + D.card.width * 0.5f;
    DrawTextCentered(Tr("controls.title"), cx, D.titleY, 26.0f, kUiTextPrimary, s);
    DrawTextCentered(Tr("controls.subtitle"), cx, D.subtitleY, 12.0f, kUiTextSecondary, s);

    const char* labels[3] = {Tr("controls.charge_jump"), Tr("controls.small_skill"),
                             Tr("controls.ultimate")};
    const int bindings[3] = {settings.jumpBinding, settings.skillBinding, settings.ultBinding};
    for (int i = 0; i < 3; ++i) {
        DrawTextLeft(labels[i], D.card.x + 36.0f, D.rowLabelY[i], 15.0f, kUiTextPrimary, s);
        const bool capturing = (captureSlot == i);
        const std::string label =
            capturing ? std::string(Tr("controls.press_key_mouse")) : BindingDisplayName(bindings[i]);
        DrawBindingButton(D.bindingButtons[i], label.c_str(),
                          captureSlot < 0 && PointInRect(mouse, D.bindingButtons[i]), capturing,
                          s);
    }

    DrawTextLeft(Tr("controls.mouse_control"), D.card.x + 36.0f, D.mouseLabelY, 15.0f,
                 kUiTextPrimary, s);
    DrawBindingButton(D.mouseToggle, settings.mouseControl ? Tr("controls.on") : Tr("controls.off"),
                      captureSlot < 0 && PointInRect(mouse, D.mouseToggle),
                      settings.mouseControl, s);

    const char* hint = captureSlot >= 0 ? Tr("controls.hint_capture") : Tr("common.changes_auto");
    DrawTextCentered(hint, cx, D.statusY, 12.0f,
                     captureSlot >= 0 ? kAccentBlue : kUiTextSecondary, s);

    DrawButton(D.resetBtn, Tr("controls.reset_defaults"),
               captureSlot < 0 && PointInRect(mouse, D.resetBtn), false, false, s, 14.0f);
    DrawButton(D.doneBtn, Tr("controls.done"), captureSlot < 0 && PointInRect(mouse, D.doneBtn),
               true, false, s, 16.0f);
}

struct LanRoomLayout {
    Rectangle card{};
    Rectangle slots[lan::kMaxPlayers]{};
    Rectangle startBtn{};
    Rectangle leaveBtn{};
    float titleY = 0.0f;
    float infoY = 0.0f;
};

LanRoomLayout ComputeLanRoomLayout(float lw, float lh, bool isHost) {
    LanRoomLayout L{};
    L.card.width = std::min(1040.0f, lw - 60.0f);
    L.card.height = 480.0f;
    L.card.x = (lw - L.card.width) * 0.5f;
    L.card.y = std::max(150.0f, lh * 0.5f - 230.0f);
    L.titleY = L.card.y - 74.0f;
    L.infoY = L.card.y - 34.0f;
    constexpr float pad = 22.0f;
    constexpr float gap = 14.0f;
    const float slotW = (L.card.width - 2.0f * pad - 3.0f * gap) / 4.0f;
    const float slotY = L.card.y + 70.0f;
    const float slotH = 286.0f;
    for (int i = 0; i < lan::kMaxPlayers; ++i) {
        L.slots[i] = {L.card.x + pad + static_cast<float>(i) * (slotW + gap), slotY, slotW,
                      slotH};
    }
    const float btnY = L.card.y + L.card.height - 70.0f;
    if (isHost) {
        L.startBtn = {L.card.x + L.card.width * 0.5f - 260.0f, btnY, 240.0f, 46.0f};
        L.leaveBtn = {L.card.x + L.card.width * 0.5f + 20.0f, btnY, 240.0f, 46.0f};
    } else {
        L.startBtn = {};
        L.leaveBtn = {L.card.x + L.card.width * 0.5f - 120.0f, btnY, 240.0f, 46.0f};
    }
    return L;
}

int FindWeaponIndexById(const WeaponDB& weapons, const char* id) {
    if (id == nullptr || id[0] == '\0') {
        return -1;
    }
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

lan::Profile MakeLanProfile(const ReleaseSettings& settings) {
    lan::Profile p{};
    p.colorIndex = static_cast<uint8_t>(std::clamp(settings.colorIndex, 0, kColorCount - 1));
    p.headgear = static_cast<uint8_t>(
        std::clamp(settings.headgearIndex, 0, kSelectableHeadgearCount - 1));
    std::snprintf(p.name, sizeof(p.name), "%s", settings.name.c_str());
    std::snprintf(p.weaponId, sizeof(p.weaponId), "%s", settings.weaponId.c_str());
    return p;
}

void DrawLanRoomScene(const LanRoomLayout& L, const lan::Roster& roster, bool isHost,
                      uint16_t port, const std::vector<std::string>& hostIps,
                      const WeaponDB& weapons, uint8_t localSlot, Vector2 mouse, float s, float lw) {
    DrawGlassPanel(L.card, s, kPanelFill, kPanelBorder, 0.05f, 2.0f);
    DrawTextCentered(Tr("lan.room.title"), lw * 0.5f, L.titleY, 44.0f, Color{24, 58, 112, 255}, s);
    std::string info = TrFormat("lan.room.port", std::to_string(static_cast<unsigned>(port)).c_str());
    if (isHost) {
        if (!hostIps.empty()) {
            info += "   |   ";
            info += TrFormat("lan.room.host_ip", hostIps.front().c_str());
        }
        info += "   |   ";
        info += Tr("lan.room.waiting_players");
    } else {
        info += "   |   ";
        info += Tr("lan.room.waiting_host");
    }
    DrawTextCentered(info.c_str(), lw * 0.5f, L.infoY, 14.0f, kUiTextSecondary, s);

    for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
        const Rectangle r = L.slots[slot];
        const lan::RosterEntry& e = roster.entries[slot];
        DrawGlassPanel(r, s,
                       e.connected != 0 ? Color{246, 251, 255, 238} : Color{228, 238, 251, 140},
                       e.connected != 0 ? Color{150, 190, 234, 255} : Color{186, 208, 234, 205},
                       0.07f, e.connected != 0 ? 1.8f : 1.2f);
        const std::string label =
            slot == 0 ? std::string(Tr("lan.room.slot_host"))
                      : TrFormat("lan.room.slot_n", slot + 1);
        DrawTextLeft(label.c_str(), r.x + 12.0f, r.y + 10.0f, 12.0f, kUiTextSecondary, s);
        if (e.connected == 0) {
            DrawTextCentered(Tr("lan.room.empty"), r.x + r.width * 0.5f, r.y + r.height * 0.40f,
                             20.0f, Color{140, 160, 186, 235}, s);
            DrawTextCentered(Tr("lan.room.waiting_player"), r.x + r.width * 0.5f,
                             r.y + r.height * 0.40f + 30.0f, 11.5f, Color{160, 178, 200, 230}, s);
            continue;
        }
        const Color color = PlayerColor(e.colorIndex);
        DrawRectangleRec(Px({r.x + 10.0f, r.y + 30.0f, r.width - 20.0f, 3.0f}, s),
                         Color{color.r, color.g, color.b, 180});
        DrawStickmanBust({(r.x + r.width * 0.5f) * s, (r.y + 108.0f) * s}, 42.0f * s, color,
                         StickHeadgearFromIndex(e.headgear));
        DrawTextCentered(e.name, r.x + r.width * 0.5f, r.y + 160.0f, 18.0f, kUiTextPrimary, s);
        if (slot == static_cast<int>(localSlot)) {
            DrawTextCentered(Tr("common.you"), r.x + r.width * 0.5f, r.y + 185.0f, 11.0f,
                             kAccentBlue, s);
        }
        const Rectangle iconBox{r.x + 16.0f, r.y + 204.0f, r.width - 32.0f, 64.0f};
        DrawGlassPanel(iconBox, s, Color{238, 247, 255, 220}, Color{186, 212, 240, 255}, 0.16f,
                       1.2f);
        const int wi = FindWeaponIndexById(weapons, e.weaponId);
        if (wi >= 0 && static_cast<size_t>(wi) < weapons.weapons.size()) {
            const WeaponDef& def = weapons.weapons[static_cast<size_t>(wi)];
            DrawWeaponPreview(def.kind, def.pendulum,
                              {iconBox.x + 8.0f, iconBox.y + 6.0f, iconBox.width - 16.0f,
                               iconBox.height - 12.0f},
                              color, s);
        }
    }

    if (isHost) {
        int count = 0;
        for (int i = 0; i < lan::kMaxPlayers; ++i) {
            if (roster.entries[i].connected != 0) {
                ++count;
            }
        }
        const bool canStart = count >= 2;
        DrawButton(L.startBtn, Tr("lan.room.start_match"), PointInRect(mouse, L.startBtn) && canStart,
                   true, !canStart, s, 17.0f);
        DrawButton(L.leaveBtn, Tr("lan.room.close_room"), PointInRect(mouse, L.leaveBtn), false,
                   false, s, 17.0f);
        if (!canStart) {
            DrawTextCentered(Tr("lan.room.need_players"), lw * 0.5f, L.leaveBtn.y - 22.0f, 12.5f,
                             kUiTextSecondary, s);
        }
    } else {
        DrawButton(L.leaveBtn, Tr("lan.room.leave_room"), PointInRect(mouse, L.leaveBtn), false,
                   false, s, 17.0f);
        DrawTextCentered(Tr("lan.room.waiting_host_start"), lw * 0.5f, L.leaveBtn.y - 26.0f, 13.0f,
                         kUiTextSecondary, s);
    }
}

void DrawLanStats(const lan::Roster& roster, const int32_t* kills, const int32_t* wins,
                  uint8_t localSlot, float lh, float s) {
    int count = 0;
    for (int i = 0; i < lan::kMaxPlayers; ++i) {
        if (roster.entries[i].connected != 0) {
            ++count;
        }
    }
    if (count <= 0) {
        return;
    }
    const float entryW = 150.0f;
    const float gap = 8.0f;
    const float pad = 8.0f;
    const float panelW = 2.0f * pad + static_cast<float>(count) * entryW +
                         static_cast<float>(count - 1) * gap;
    const float panelH = 58.0f;
    const float panelX = 10.0f;
    const float panelY = lh - 10.0f - panelH;
    DrawGlassPanel({panelX, panelY, panelW, panelH}, s, Color{18, 30, 50, 196},
                   Color{130, 176, 232, 210}, 0.16f, 1.2f);
    int idx = 0;
    for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
        const lan::RosterEntry& e = roster.entries[slot];
        if (e.connected == 0) {
            continue;
        }
        const float ex = panelX + pad + static_cast<float>(idx) * (entryW + gap);
        if (slot == static_cast<int>(localSlot)) {
            DrawRectangleRounded(Px({ex - 3.0f, panelY + 4.0f, entryW + 6.0f, panelH - 8.0f}, s),
                                 0.16f, 8, Color{80, 140, 240, 62});
        }
        const Color color = PlayerColor(e.colorIndex);
        DrawStickmanBust({(ex + 18.0f) * s, (panelY + panelH * 0.5f) * s}, 15.0f * s, color,
                         StickHeadgearFromIndex(e.headgear));
        DrawTextLeft(e.name, ex + 36.0f, panelY + 5.0f, 11.0f, color, s);
        const std::string killsLine = TrFormat("stats.kills", static_cast<int>(kills[slot]));
        DrawTextLeft(killsLine.c_str(), ex + 36.0f, panelY + 20.0f, 12.0f, kHudText, s);
        const std::string winsLine = TrFormat("stats.wins", static_cast<int>(wins[slot]));
        DrawTextLeft(winsLine.c_str(), ex + 36.0f, panelY + 36.0f, 12.0f, kGold, s);
        ++idx;
    }
}

void AppendDialogChar(std::string& s, int cp, bool allowDot, size_t maxLen) {
    if (s.size() >= maxLen) {
        return;
    }
    if (cp >= '0' && cp <= '9') {
        s.push_back(static_cast<char>(cp));
    } else if (allowDot && cp == '.') {
        s.push_back('.');
    }
}

bool ParsePortString(const std::string& s, uint16_t& out) {
    if (s.empty() || s.size() > 5) {
        return false;
    }
    int value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
    }
    if (value < 1 || value > 65535) {
        return false;
    }
    out = static_cast<uint16_t>(value);
    return true;
}

SfBotParams MakeReleaseBotParams() {
    SfBotParams params{};
    params.structSize = static_cast<uint32_t>(sizeof(SfBotParams));
    params.reactionTicks = SF_BOT_DEFAULT_REACTION_TICKS;
    params.aimNoiseRadians = SF_BOT_DEFAULT_AIM_NOISE_RADIANS;
    params.decisionTicks = SF_BOT_DEFAULT_DECISION_TICKS;
    params.useSkills = SF_BOT_DEFAULT_USE_SKILLS;
    return params;
}

} // namespace release_detail

int RunReleaseApp(const std::string& root, WeaponDB& weapons, const Tuning& tune,
                  BotHost& botHost, const std::vector<std::string>& args) {
    using namespace release_detail;

    InitLocalization(root);
    const std::string settingsPath = root + "config/user/settings.json";
    ReleaseSettings settings{};
    LoadReleaseSettings(settingsPath, settings);
    SetLanguage(settings.language);
    settings.colorIndex = std::clamp(settings.colorIndex, 0, kColorCount - 1);
    settings.headgearIndex =
        std::clamp(settings.headgearIndex, 0, kSelectableHeadgearCount - 1);
    settings.name = SanitizeName(settings.name);
    settings.botCount = std::clamp(settings.botCount, 1, 3);
    settings.botDifficulty = std::clamp(settings.botDifficulty, 0, 2);
    settings.gameRule = std::clamp(settings.gameRule, 0, kGameRuleCount - 1);
    if (!IsValidBinding(settings.jumpBinding)) {
        settings.jumpBinding = KEY_W;
    }
    if (!IsValidBinding(settings.skillBinding)) {
        settings.skillBinding = KEY_M;
    }
    if (!IsValidBinding(settings.ultBinding)) {
        settings.ultBinding = KEY_SPACE;
    }
    if (settings.skillBinding == settings.jumpBinding) {
        settings.skillBinding = (settings.jumpBinding == KEY_M) ? KEY_W : KEY_M;
    }
    if (settings.ultBinding == settings.jumpBinding ||
        settings.ultBinding == settings.skillBinding) {
        settings.ultBinding = KEY_SPACE;
        if (settings.ultBinding == settings.jumpBinding ||
            settings.ultBinding == settings.skillBinding) {
            settings.ultBinding = KEY_K;
        }
    }
    ReleaseAppInfo appInfo{};
    LoadReleaseAppInfo(root + "config/default/app_info.json", appInfo);

    int selectedWeapon = 0;
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == settings.weaponId) {
            selectedWeapon = static_cast<int>(i);
            break;
        }
    }
    if (weapons.weapons.empty()) {
        selectedWeapon = 0;
    } else if (selectedWeapon == 0 && settings.weaponId != weapons.weapons[0].id) {
        bool found = false;
        for (size_t i = 0; i < weapons.weapons.size(); ++i) {
            if (weapons.weapons[i].id == "katana") {
                selectedWeapon = static_cast<int>(i);
                found = true;
                break;
            }
        }
        if (!found) {
            selectedWeapon = 0;
        }
        settings.weaponId = weapons.weapons[static_cast<size_t>(selectedWeapon)].id;
    } else if (!weapons.weapons.empty()) {
        settings.weaponId = weapons.weapons[static_cast<size_t>(selectedWeapon)].id;
    }

    int selectedBotWeapon = selectedWeapon;
    bool foundBotWeapon = false;
    for (size_t i = 0; i < weapons.weapons.size(); ++i) {
        if (weapons.weapons[i].id == settings.botWeaponId) {
            selectedBotWeapon = static_cast<int>(i);
            foundBotWeapon = true;
            break;
        }
    }
    if (!weapons.weapons.empty() && !foundBotWeapon) {
        settings.botWeaponId = weapons.weapons[static_cast<size_t>(selectedBotWeapon)].id;
    }

    auto SaveSettings = [&]() {
        if (!SaveReleaseSettings(settingsPath, settings)) {
            TraceLog(LOG_WARNING, "StickFight: failed to save user settings: %s",
                     settingsPath.c_str());
        }
    };

    auto ApplyFullscreen = [&](bool enable) {
        const bool currentlyFullscreen = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
        if (enable != currentlyFullscreen) {
            ToggleBorderlessWindowed();
        }
        const bool actualFullscreen = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
        if (settings.fullscreen != actualFullscreen) {
            settings.fullscreen = actualFullscreen;
            SaveSettings();
        }
    };
    ApplyFullscreen(settings.fullscreen);

    ReleaseMapPool mapPool;
    mapPool.Discover(root);
    const uint32_t timeSeed =
        static_cast<uint32_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    mapPool.rng = timeSeed != 0u ? timeSeed : 0x9E3779B9u;

    std::string backgroundMap;
    if (!mapPool.all.empty()) {
        const size_t index = static_cast<size_t>(mapPool.NextRandom32() % static_cast<uint32_t>(mapPool.all.size()));
        backgroundMap = mapPool.all[index];
    }

    RenderTexture2D bgTexture{};
    World bgWorld{};
    BuildBlurredBackground(bgTexture, bgWorld, tune, backgroundMap);

    Texture2D iconTexture{};
    const std::string iconPath = root + "assets/icon.png";
    if (FileExists(iconPath.c_str())) {
        iconTexture = LoadTexture(iconPath.c_str());
        if (iconTexture.id != 0) {
            SetTextureFilter(iconTexture, TEXTURE_FILTER_BILINEAR);
        }
    }

    World previewWorld{};
    const WeaponDef* initialDef =
        weapons.weapons.empty() ? nullptr : &weapons.weapons[static_cast<size_t>(selectedWeapon)];
    InitPreviewWorld(previewWorld, tune, initialDef);

    enum class SessionMode : uint8_t {
        None,
        Bot,
        LanHost,
        LanClient,
    };
    enum class MenuModal : uint8_t {
        None,
        CreateLan,
        JoinLan,
        Controls,
    };

    World world{};
    ReleasePhase phase = ReleasePhase::Menu;
    ReleaseSessionStats stats{};
    bool paused = false;
    int currentBotCount = std::clamp(settings.botCount, 1, 3);
    int activeBotModule = 0;
    bool mapTestMode = false;      // CLI `map <name>`：Bot 静止、相机固定显示全图
    std::string pinnedMapPath;     // CLI `map <name>`：整场固定在该地图
    std::string currentMapPath;
    std::string currentMapLabel = MapDisplayLabelFromName(nullptr);
    uint32_t shuffleState = timeSeed != 0u ? timeSeed : 0x9E3779B9u;
    int aliveCount = 0;
    bool prevDead[MAX_ACTORS] = {};
    int roundWinner = -1;
    int countdownTicks = 0;
    int roundOverTicks = 0;
    uint32_t processedHitSerial = 0;
    double acc = 0.0;
    double prevTime = GetTime();
    SmoothView dynamicView;
    Camera lastCam{};
    int localActorIndex = 0;
    BotScoutState botScout[MAX_ACTORS]{};

    bool nameEdit = false;
    bool settingsPanelOpen = false;
    bool languagePopupOpen = false;
    bool rulePopupOpen = false;
    bool quitRequested = false;
    release_ui::CustomizeUiState menuCustomize{};
    release_ui::CustomizeUiState botWeaponCustomize{};
    release_ui::CustomizeUiState pauseCustomize{};
    int bindingCapture = -1; // -1 none, 0 jump, 1 small skill, 2 ultimate
    float toastTimer = 0.0f;
    std::string toastText;

    auto CloseMenuWeaponPopups = [&]() {
        release_ui::CloseCustomizePopups(menuCustomize);
        release_ui::CloseCustomizePopups(botWeaponCustomize);
        rulePopupOpen = false;
    };

    // LAN session state.
    SessionMode sessionMode = SessionMode::None;
    lan::LanNet lan;
    MenuModal menuModal = MenuModal::None;
    std::string dialogPort = "27015";
    std::string dialogHost;
    int dialogFocus = 0;
    std::string dialogStatus;
    bool lanConnecting = false;
    uint16_t lanPort = 0;
    std::vector<std::string> hostIps;
    lan::Roster lanRoster{};
    uint8_t localLobbySlot = 0;
    bool lanHostPaused = false;      // client mirror of host pause
    bool clientLocalPanelOpen = false;
    bool clientPauseDismissed = false;
    int32_t lanKills[lan::kMaxPlayers] = {};
    int32_t lanWins[lan::kMaxPlayers] = {};
    uint32_t hostRoundSerial = 0;
    lan::MatchMeta clientMeta{};
    uint32_t clientRoundSerial = 0;
    bool clientHasSnapshot = false;
    double clientSnapshotTime = 0.0;

    auto FillRosterEntry = [](lan::RosterEntry& e, const lan::Profile& p, uint8_t actorIndex) {
        e = lan::RosterEntry{};
        e.connected = 1;
        e.actorIndex = actorIndex;
        e.colorIndex = static_cast<uint8_t>(p.colorIndex % kColorCount);
        e.headgear = static_cast<uint8_t>(
            std::clamp(static_cast<int>(p.headgear), 0, kSelectableHeadgearCount - 1));
        std::snprintf(e.name, sizeof(e.name), "%s", p.name);
        std::snprintf(e.weaponId, sizeof(e.weaponId), "%s", p.weaponId);
    };

    auto NextShuffleSeed = [&]() -> uint32_t {
        uint32_t h = NextRandom(shuffleState);
        if (h == 0u) {
            h = 0x9E3779B9u;
        }
        return h;
    };

    auto ActorDisplayName = [&](int actorIndex) -> std::string {
        if (actorIndex < 0 || actorIndex >= MAX_ACTORS) {
            return {};
        }
        if (sessionMode == SessionMode::LanHost) {
            for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
                const lan::RosterEntry& entry = lanRoster.entries[slot];
                if (entry.connected != 0 && entry.actorIndex == actorIndex) {
                    return std::string(entry.name);
                }
            }
        } else if (sessionMode == SessionMode::LanClient) {
            for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
                const lan::RosterEntry& entry = lanRoster.entries[slot];
                if (entry.connected != 0 && clientMeta.actorIndex[slot] == actorIndex) {
                    return std::string(entry.name);
                }
            }
        }
        if (sessionMode == SessionMode::Bot && actorIndex == 0) {
            return settings.name.empty() ? TrFormat("common.player_n", 1) : settings.name;
        }
        if (sessionMode == SessionMode::Bot) {
            return TrFormat("common.bot_n", actorIndex);
        }
        return TrFormat("common.player_n", actorIndex + 1);
    };

    auto ResolveBotModuleIndex = [&]() -> int {
        const int count = botHost.ModuleCount();
        if (count <= 0) {
            return -1;
        }
        int difficulty = std::clamp(settings.botDifficulty, 0, 2);
        const char* wanted = "default_bot";
        const char* fallbackA = "bot_advance2";
        const char* fallbackB = "bot_master";
        if (difficulty == 1) {
            wanted = "bot_advance2";
            fallbackA = "default_bot";
            fallbackB = "bot_master";
        } else if (difficulty == 2) {
            wanted = "bot_master";
            fallbackA = "bot_advance2";
            fallbackB = "default_bot";
        }
        const char* candidates[3] = {wanted, fallbackA, fallbackB};
        for (const char* name : candidates) {
            for (int i = 0; i < count; ++i) {
                if (LowerAscii(botHost.ModuleName(i)) == name) {
                    return i;
                }
            }
        }
        return 0;
    };

    auto RebuildBots = [&]() {
        botHost.DestroyAll();
        if (mapTestMode || botHost.ModuleCount() <= 0) {
            return;
        }
        activeBotModule = ResolveBotModuleIndex();
        if (activeBotModule < 0) {
            activeBotModule = 0;
        }
        for (int i = 1; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            if (actor.active == 0) {
                continue;
            }
            uint32_t botSeed =
                world.seed ^ world.match.rollSeed ^ (0x9E3779B9u * static_cast<uint32_t>(i + 1));
            if (botSeed == 0u) {
                botSeed = 0x9E3779B9u;
            }
            std::string botErr;
            if (!botHost.CreateInstance(activeBotModule, i, botSeed, &botErr)) {
                TraceLog(LOG_WARNING, "StickFight: bot init failed: %s", botErr.c_str());
            }
        }
    };

    auto ApplyPreviewWeapon = [&]() {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        selectedWeapon = std::clamp(selectedWeapon, 0, count - 1);
        ApplyWeaponDef(previewWorld, previewWorld.actors[0],
                       weapons.weapons[static_cast<size_t>(selectedWeapon)], true);
    };

    auto ApplyColorChoice = [&](int index) {
        index = std::clamp(index, 0, kColorCount - 1);
        if (settings.colorIndex == index) {
            return;
        }
        settings.colorIndex = index;
        SaveSettings();
        if (sessionMode == SessionMode::LanHost && lanRoster.entries[0].connected != 0) {
            lanRoster.entries[0].colorIndex = static_cast<uint8_t>(index);
            if (phase != ReleasePhase::Menu && phase != ReleasePhase::LanRoom) {
                lan.HostSendRoster(lanRoster);
            }
        } else if (sessionMode == SessionMode::LanClient && lan.ClientConnected()) {
            lan.ClientSendProfile(MakeLanProfile(settings));
        }
    };

    auto ApplyHeadgearChoice = [&](int index) {
        index = std::clamp(index, 0, kSelectableHeadgearCount - 1);
        if (settings.headgearIndex == index) {
            return;
        }
        settings.headgearIndex = index;
        SaveSettings();
        if (sessionMode == SessionMode::LanHost && lanRoster.entries[0].connected != 0) {
            lanRoster.entries[0].headgear = static_cast<uint8_t>(index);
            if (phase != ReleasePhase::Menu && phase != ReleasePhase::LanRoom) {
                lan.HostSendRoster(lanRoster);
            }
        } else if (sessionMode == SessionMode::LanClient && lan.ClientConnected()) {
            lan.ClientSendProfile(MakeLanProfile(settings));
        }
    };

    auto SelectWeapon = [&](int index, bool applyToMatchActor) {
        if (weapons.weapons.empty()) {
            return;
        }
        const int count = static_cast<int>(weapons.weapons.size());
        index = std::clamp(index, 0, count - 1);
        selectedWeapon = index;
        settings.weaponId = weapons.weapons[static_cast<size_t>(index)].id;
        SaveSettings();
        ApplyPreviewWeapon();
        if (sessionMode == SessionMode::LanClient) {
            if (applyToMatchActor && lan.ClientConnected()) {
                lan.ClientSendProfile(MakeLanProfile(settings));
            }
            return;
        }
        if (!applyToMatchActor || phase == ReleasePhase::Menu || phase == ReleasePhase::LanRoom) {
            return;
        }
        int targetActor = 0;
        if (sessionMode == SessionMode::LanHost) {
            targetActor = lanRoster.entries[0].actorIndex;
            if (targetActor < 0 || targetActor >= MAX_ACTORS) {
                targetActor = 0;
            }
        }
        if (world.actors[targetActor].active != 0) {
            ApplyWeaponDef(world, world.actors[targetActor],
                           weapons.weapons[static_cast<size_t>(index)], true);
        }
        if (sessionMode == SessionMode::LanHost && lanRoster.entries[0].connected != 0) {
            std::snprintf(lanRoster.entries[0].weaponId, sizeof(lanRoster.entries[0].weaponId),
                          "%s", settings.weaponId.c_str());
            lan.HostSendRoster(lanRoster);
        }
    };

    auto SetLanHostPaused = [&](bool value) {
        if (lanHostPaused == value) {
            return;
        }
        lanHostPaused = value;
        if (value) {
            clientPauseDismissed = false;
            clientLocalPanelOpen = false;
            release_ui::CloseCustomizePopups(pauseCustomize);
        } else {
            clientPauseDismissed = false;
            clientLocalPanelOpen = false;
            release_ui::CloseCustomizePopups(pauseCustomize);
            ResetInputState();
        }
    };

    auto StartRound = [&]() {
        currentMapPath = pinnedMapPath.empty() ? mapPool.TakeNext() : pinnedMapPath;
        currentMapLabel = MapDisplayLabel(currentMapPath);
        MatchSetup setup{};
        setup.mode = MATCH_BOT_1V3;
        setup.playerCount = static_cast<uint8_t>(1 + currentBotCount);
        setup.botCount = static_cast<uint8_t>(currentBotCount);
        // Bot 与玩家对战，但 Bot 之间保持同一阵营：AI 统一锁定玩家，
        // 同时模拟层不按阵营过滤伤害，误伤其他 Bot 仍然会生效。
        setup.freeForAll = 0;
        setup.shuffleSeed = NextShuffleSeed();
        setup.shuffleBotSpawns = 1;
        setup.gameRule = static_cast<uint8_t>(std::clamp(settings.gameRule, 0, kGameRuleCount - 1));
        WorldInit(world, 1337u, tune,
                  currentMapPath.empty() ? nullptr : currentMapPath.c_str(), &setup);

        if (!weapons.weapons.empty()) {
            const int count = static_cast<int>(weapons.weapons.size());
            const int sel = std::clamp(selectedWeapon, 0, count - 1);
            const int botSel = std::clamp(selectedBotWeapon, 0, count - 1);
            uint32_t rng = (world.match.rollSeed != 0u) ? world.match.rollSeed : 1u;
            rng ^= 0xB5297A4Du;
            if (rng == 0u) {
                rng = 0x9E3779B9u;
            }
            for (int i = 0; i < MAX_ACTORS; ++i) {
                Actor& actor = world.actors[i];
                if (actor.active == 0) {
                    continue;
                }
                int weaponIndex = sel;
                if (i != 0) {
                    weaponIndex = settings.botWeaponRandom
                                      ? static_cast<int>(NextRandom(rng) % static_cast<uint32_t>(count))
                                      : botSel;
                }
                ApplyWeaponDef(world, actor, weapons.weapons[static_cast<size_t>(weaponIndex)], true);
            }
        }
        RebuildBots();

        aliveCount = 0;
        roundWinner = -1;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            prevDead[i] = (actor.dead != 0);
            if (actor.active != 0 && actor.dead == 0) {
                ++aliveCount;
            }
        }
        countdownTicks = kCountdownTicks;
        roundOverTicks = 0;
        phase = ReleasePhase::Countdown;
        processedHitSerial = world.hitSerial;
        ClearHitEffects();
        ResetInputState();
        for (int i = 0; i < MAX_ACTORS; ++i) {
            ResetBotScoutState(botScout[i], world.match.rollSeed, i, world.tick);
        }
        dynamicView.Reset();
    };

    auto StartSession = [&](int botCount) {
        sessionMode = SessionMode::Bot;
        stats = ReleaseSessionStats{};
        currentBotCount = std::clamp(botCount, 1, 3);
        paused = false;
        pauseCustomize = release_ui::CustomizeUiState{};
        mapPool.ResetQueue();
        StartRound();
        acc = 0.0;
    };

    auto CountConnectedLan = [&]() {
        int count = 0;
        for (int i = 0; i < lan::kMaxPlayers; ++i) {
            if (lanRoster.entries[i].connected != 0) {
                ++count;
            }
        }
        return count;
    };

    auto HostSlotForActor = [&](int actorIndex) {
        for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
            if (lanRoster.entries[slot].connected != 0 &&
                lanRoster.entries[slot].actorIndex == actorIndex) {
                return slot;
            }
        }
        return -1;
    };

    auto HostActorForSlot = [&](int slot) {
        if (slot < 0 || slot >= lan::kMaxPlayers) {
            return -1;
        }
        const int actor = lanRoster.entries[slot].actorIndex;
        return (actor >= 0 && actor < MAX_ACTORS) ? actor : -1;
    };

    auto BuildHostMeta = [&]() {
        lan::MatchMeta m{};
        m.roundSerial = hostRoundSerial;
        m.phase = phase == ReleasePhase::Countdown
                      ? 1u
                      : (phase == ReleasePhase::Playing
                             ? 2u
                             : (phase == ReleasePhase::RoundOver ? 3u : 0u));
        m.paused = paused ? 1u : 0u;
        m.winner = static_cast<int8_t>(roundWinner);
        m.countdown = countdownTicks;
        m.roundOver = roundOverTicks;
        for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
            m.kills[slot] = lanKills[slot];
            m.wins[slot] = lanWins[slot];
            m.actorIndex[slot] = lanRoster.entries[slot].connected != 0
                                     ? lanRoster.entries[slot].actorIndex
                                     : static_cast<uint8_t>(0xFF);
        }
        CopyMapName(m.mapName, sizeof(m.mapName), currentMapPath);
        return m;
    };

    auto StartLanRound = [&]() {
        const int playerCount = CountConnectedLan();
        if (playerCount < 2) {
            return;
        }
        int nextActor = 0;
        for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
            lanRoster.entries[slot].actorIndex =
                lanRoster.entries[slot].connected != 0
                    ? static_cast<uint8_t>(nextActor++)
                    : static_cast<uint8_t>(0xFF);
        }
        currentMapPath = mapPool.TakeNext();
        currentMapLabel = MapDisplayLabel(currentMapPath);
        MatchSetup setup{};
        setup.mode = MATCH_MULTIPLAYER;
        setup.playerCount = static_cast<uint8_t>(playerCount);
        setup.botCount = 0;
        setup.freeForAll = 0;
        setup.shuffleSeed = NextShuffleSeed();
        setup.gameRule = static_cast<uint8_t>(std::clamp(settings.gameRule, 0, kGameRuleCount - 1));
        WorldInit(world, 1337u, tune,
                  currentMapPath.empty() ? nullptr : currentMapPath.c_str(), &setup);

        for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
            const lan::RosterEntry& entry = lanRoster.entries[slot];
            if (entry.connected == 0 || entry.actorIndex >= MAX_ACTORS) {
                continue;
            }
            const int wi = FindWeaponIndexById(weapons, entry.weaponId);
            if (wi >= 0 && world.actors[entry.actorIndex].active != 0) {
                ApplyWeaponDef(world, world.actors[entry.actorIndex],
                               weapons.weapons[static_cast<size_t>(wi)], true);
            }
        }

        ++hostRoundSerial;
        if (hostRoundSerial == 0u) {
            hostRoundSerial = 1u;
        }
        aliveCount = 0;
        roundWinner = -1;
        for (int i = 0; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            prevDead[i] = (actor.dead != 0);
            if (actor.active != 0 && actor.dead == 0) {
                ++aliveCount;
            }
        }
        countdownTicks = kCountdownTicks;
        roundOverTicks = 0;
        phase = ReleasePhase::Countdown;
        processedHitSerial = world.hitSerial;
        ClearHitEffects();
        ResetInputState();
        lan.HostClearInputs();
        dynamicView.Reset();
    };

    auto StartLanMatch = [&]() {
        if (sessionMode != SessionMode::LanHost || phase != ReleasePhase::LanRoom) {
            return;
        }
        const int count = CountConnectedLan();
        if (count < 2) {
            return;
        }
        for (int i = 0; i < lan::kMaxPlayers; ++i) {
            lanKills[i] = 0;
            lanWins[i] = 0;
        }
        hostRoundSerial = 0;
        mapPool.ResetQueue();
        paused = false;
        pauseCustomize = release_ui::CustomizeUiState{};
        StartLanRound();
        lan.HostSendRoster(lanRoster);
        lan.HostSendStartMatch(hostRoundSerial, static_cast<uint8_t>(count));
        lan.HostSendSnapshot(world, BuildHostMeta());
        acc = 0.0;
        ResetInputState();
    };

    auto ReturnToMenu = [&]() {
        if (sessionMode == SessionMode::LanHost) {
            lan.HostSendEndSession(0);
        } else if (sessionMode == SessionMode::LanClient) {
            lan.ClientLeave();
        }
        lan.Stop();
        sessionMode = SessionMode::None;
        mapTestMode = false;
        pinnedMapPath.clear();
        lanConnecting = false;
        menuModal = MenuModal::None;
        bindingCapture = -1;
        dialogStatus.clear();
        botHost.DestroyAll();
        paused = false;
        lanHostPaused = false;
        clientLocalPanelOpen = false;
        clientPauseDismissed = false;
        phase = ReleasePhase::Menu;
        roundWinner = -1;
        countdownTicks = 0;
        roundOverTicks = 0;
        acc = 0.0;
        nameEdit = false;
        settingsPanelOpen = false;
        clientHasSnapshot = false;
        clientRoundSerial = 0;
        clientMeta = lan::MatchMeta{};
        hostRoundSerial = 0;
        lanRoster = lan::Roster{};
        for (int i = 0; i < lan::kMaxPlayers; ++i) {
            lanKills[i] = 0;
            lanWins[i] = 0;
        }
        hostIps.clear();
        CloseMenuWeaponPopups();
        release_ui::CloseCustomizePopups(pauseCustomize);
        ClearHitEffects();
        ResetInputState();
        toastTimer = 0.0f;
    };

    auto LeaveLanToMenu = [&](const char* message) {
        ReturnToMenu();
        if (message != nullptr && message[0] != '\0') {
            toastText = message;
            toastTimer = 2.8f;
        }
    };

    auto CloseMenuModal = [&]() {
        if (lanConnecting) {
            lan.Stop();
            lanConnecting = false;
        }
        menuModal = MenuModal::None;
        bindingCapture = -1;
        dialogStatus.clear();
        dialogFocus = 0;
    };

    auto ConfirmLanDialog = [&]() {
        uint16_t port = 0;
        if (!ParsePortString(dialogPort, port)) {
            dialogStatus = Tr("lan.msg.enter_port");
            return;
        }
        if (menuModal == MenuModal::CreateLan) {
            if (!lan.StartHost(port)) {
                dialogStatus = Tr("lan.msg.open_udp_failed");
                return;
            }
            sessionMode = SessionMode::LanHost;
            phase = ReleasePhase::LanRoom;
            lanPort = port;
            hostIps = lan::LanNet::LocalIPv4Strings();
            lanRoster = lan::Roster{};
            FillRosterEntry(lanRoster.entries[0], MakeLanProfile(settings),
                            static_cast<uint8_t>(0xFF));
            localLobbySlot = 0;
            paused = false;
            lanHostPaused = false;
            clientLocalPanelOpen = false;
            clientPauseDismissed = false;
            menuModal = MenuModal::None;
            dialogStatus.clear();
            nameEdit = false;
            CloseMenuWeaponPopups();
            release_ui::CloseCustomizePopups(pauseCustomize);
            ResetInputState();
            return;
        }
        if (menuModal == MenuModal::JoinLan) {
            if (lanConnecting) {
                return;
            }
            lan.Stop();
            const bool ok = lan.StartClient(
                port, dialogHost.empty() ? nullptr : dialogHost.c_str(), MakeLanProfile(settings));
            if (!ok) {
                dialogStatus =
                    dialogHost.empty() ? Tr("lan.msg.socket_failed") : Tr("lan.msg.invalid_host_ip");
                return;
            }
            lanPort = port;
            lanConnecting = true;
            dialogStatus.clear();
        }
    };

    auto StepWorldTick = [&]() {
        InputCmd cmds[MAX_ACTORS] = {};
        AimInput aims[MAX_ACTORS] = {};
        cmds[0] = ConsumeInput();
        aims[0] = ConsumeAimInput();
        if (!mapTestMode) {
            const SfBotParams botParams = MakeReleaseBotParams();
            const int hiddenActor = CurrentInvisibleActor(world);
            const bool darkForest = world.match.gameRule == GAME_RULE_DARK_FOREST;
            const bool visionRestricted = darkForest || world.match.gameRule == GAME_RULE_INVISIBLE;
            for (int i = 1; i < MAX_ACTORS; ++i) {
                if (world.actors[i].active == 0) {
                    continue;
                }
                // 瞒天过海隐藏当前隐身角色；黑暗森林只保留 Bot 自身光圈内的
                // 角色与技能实体。以复制出的观察视图传给 Bot，不修改真实模拟状态。
                const bool hideInvisible = hiddenActor >= 0 && hiddenActor != i;
                World botView;
                const World* observation = &world;
                if (hideInvisible || darkForest) {
                    botView = world;
                    ApplyBotVisionRules(botView, i);
                    observation = &botView;
                }
                // 仍调用模块以便其清理旧目标状态；无可见敌人时由游走层接管，
                // 发现可见技能来袭时优先横向规避。
                InputCmd botCmd = (botHost.ModuleCount() > 0)
                                      ? botHost.Think(activeBotModule, i, *observation, botParams)
                                      : ThinkBot(*observation, i);
                if (visionRestricted &&
                    !BotScoutHasVisibleHostileActor(*observation, i) &&
                    BotScoutHasAnyAliveHostileActor(world, i)) {
                    botCmd = BotScoutThink(*observation, i, botScout[i]);
                }
                cmds[i] = botCmd;
            }
        }
        world.tune = tune;
        SimStep(world, cmds, aims);
    };

    auto StepLanHostTick = [&]() {
        InputCmd cmds[MAX_ACTORS] = {};
        AimInput aims[MAX_ACTORS] = {};
        const int hostActor = HostActorForSlot(0);
        if (hostActor >= 0) {
            cmds[hostActor] = ConsumeInput();
            aims[hostActor] = ConsumeAimInput();
        }
        for (int slot = 1; slot < lan::kMaxPlayers; ++slot) {
            if (lanRoster.entries[slot].connected == 0) {
                continue;
            }
            const int actorIndex = HostActorForSlot(slot);
            if (actorIndex < 0 || world.actors[actorIndex].active == 0) {
                continue;
            }
            InputCmd cmd{};
            cmd.buttons = lan.HostInput(static_cast<uint8_t>(slot));
            cmds[actorIndex] = cmd;
            aims[actorIndex] = lan.HostAim(static_cast<uint8_t>(slot));
        }
        world.tune = tune;
        SimStep(world, cmds, aims);
    };

    auto ProcessLanDeaths = [&]() {
        for (int i = 0; i < MAX_ACTORS; ++i) {
            const Actor& actor = world.actors[i];
            if (actor.active == 0 || prevDead[i] || actor.dead == 0) {
                continue;
            }
            prevDead[i] = true;
            if (aliveCount > 0) {
                --aliveCount;
            }
            const int killer = static_cast<int>(actor.lastAttacker);
            if (killer >= 0 && killer < MAX_ACTORS && killer != i &&
                world.actors[killer].active != 0) {
                const int killerSlot = HostSlotForActor(killer);
                if (killerSlot >= 0 && killerSlot < lan::kMaxPlayers) {
                    ++lanKills[killerSlot];
                }
            }
        }
    };

    auto ProcessWorldHitEvents = [&]() {
        if (world.hitSerial <= processedHitSerial) {
            return;
        }
        uint32_t startSerial = processedHitSerial + 1u;
        if (world.hitSerial - processedHitSerial > static_cast<uint32_t>(MAX_HIT_EVENTS)) {
            startSerial = world.hitSerial - static_cast<uint32_t>(MAX_HIT_EVENTS) + 1u;
        }
        for (uint32_t serial = startSerial; serial <= world.hitSerial; ++serial) {
            const HitEvent& event =
                world.hitEvents[(serial - 1u) % static_cast<uint32_t>(MAX_HIT_EVENTS)];
            if (event.valid != 0 && event.serial == serial) {
                SpawnHitEffect(event);
            }
        }
        processedHitSerial = world.hitSerial;
    };

    auto DrainHostEvents = [&]() {
        lan::HostEvent he;
        while (lan.NextHostEvent(he)) {
            if (sessionMode != SessionMode::LanHost) {
                continue;
            }
            if (he.type == lan::HostEventType::JoinRequest) {
                if (phase != ReleasePhase::LanRoom) {
                    lan.HostReject(he.addr, lan::REJECT_IN_MATCH);
                    continue;
                }
                int freeSlot = -1;
                for (int slot = 1; slot < lan::kMaxPlayers; ++slot) {
                    if (lanRoster.entries[slot].connected == 0) {
                        freeSlot = slot;
                        break;
                    }
                }
                if (freeSlot < 0) {
                    lan.HostReject(he.addr, lan::REJECT_FULL);
                    continue;
                }
                std::string name = SanitizeName(std::string(he.profile.name));
                std::string weaponId(he.profile.weaponId);
                if (FindWeaponIndexById(weapons, weaponId.c_str()) < 0) {
                    weaponId = weapons.weapons.empty() ? std::string("katana")
                                                       : weapons.weapons.front().id;
                }
                lan::Profile accepted = he.profile;
                accepted.colorIndex = static_cast<uint8_t>(he.profile.colorIndex % kColorCount);
                accepted.headgear = static_cast<uint8_t>(
                    std::clamp(static_cast<int>(he.profile.headgear), 0,
                               kSelectableHeadgearCount - 1));
                std::snprintf(accepted.name, sizeof(accepted.name), "%s", name.c_str());
                std::snprintf(accepted.weaponId, sizeof(accepted.weaponId), "%s",
                              weaponId.c_str());
                FillRosterEntry(lanRoster.entries[freeSlot], accepted,
                                static_cast<uint8_t>(0xFF));
                lan.HostAccept(he.addr, static_cast<uint8_t>(freeSlot), accepted);
                lan.HostSendRoster(lanRoster);
            } else if (he.type == lan::HostEventType::ClientLeft) {
                if (he.slot == 0 || he.slot >= lan::kMaxPlayers ||
                    lanRoster.entries[he.slot].connected == 0) {
                    continue;
                }
                const int oldActor = lanRoster.entries[he.slot].actorIndex;
                lanRoster.entries[he.slot] = lan::RosterEntry{};
                const int remaining = CountConnectedLan();
                if (phase == ReleasePhase::LanRoom) {
                    lan.HostSendRoster(lanRoster);
                } else if (remaining < 2) {
                    phase = ReleasePhase::LanRoom;
                    paused = false;
                    roundWinner = -1;
                    countdownTicks = 0;
                    roundOverTicks = 0;
                    aliveCount = 0;
                    acc = 0.0;
                    release_ui::CloseCustomizePopups(pauseCustomize);
                    ClearHitEffects();
                    ResetInputState();
                    lan.HostSendRoster(lanRoster);
                    toastText = Tr("lan.msg.not_enough_players");
                    toastTimer = 2.8f;
                } else if (phase == ReleasePhase::Countdown) {
                    StartLanRound();
                    lan.HostSendRoster(lanRoster);
                    lan.HostSendSnapshot(world, BuildHostMeta());
                } else {
                    if (oldActor >= 0 && oldActor < MAX_ACTORS) {
                        Actor& actor = world.actors[oldActor];
                        if (actor.active != 0 && actor.dead == 0) {
                            actor.hp = 0;
                            actor.lastAttacker = 0xFF;
                            InitRagdoll(world, oldActor, Vec2{0.0f, 0.0f});
                        }
                    }
                    lan.HostSendRoster(lanRoster);
                }
            } else if (he.type == lan::HostEventType::ProfileUpdate) {
                if (he.slot == 0 || he.slot >= lan::kMaxPlayers ||
                    lanRoster.entries[he.slot].connected == 0) {
                    continue;
                }
                lan::RosterEntry& e = lanRoster.entries[he.slot];
                e.colorIndex = static_cast<uint8_t>(he.profile.colorIndex % kColorCount);
                e.headgear = static_cast<uint8_t>(
                    std::clamp(static_cast<int>(he.profile.headgear), 0,
                               kSelectableHeadgearCount - 1));
                const int wi = FindWeaponIndexById(weapons, he.profile.weaponId);
                if (wi >= 0) {
                    std::snprintf(e.weaponId, sizeof(e.weaponId), "%s", he.profile.weaponId);
                    if (phase != ReleasePhase::LanRoom && phase != ReleasePhase::Menu) {
                        const int actorIndex = e.actorIndex;
                        if (actorIndex >= 0 && actorIndex < MAX_ACTORS) {
                            Actor& actor = world.actors[actorIndex];
                            if (actor.active != 0 && actor.dead == 0) {
                                ApplyWeaponDef(world, actor,
                                               weapons.weapons[static_cast<size_t>(wi)], true);
                            }
                        }
                    }
                }
                lan.HostSendRoster(lanRoster);
            }
        }
    };

    auto DrainClientEvents = [&](double now) {
        lan::ClientEvent ce;
        while (lan.NextClientEvent(ce)) {
            switch (ce.type) {
            case lan::ClientEventType::Connected:
                if (lanConnecting && menuModal == MenuModal::JoinLan) {
                    lanConnecting = false;
                    sessionMode = SessionMode::LanClient;
                    phase = ReleasePhase::LanRoom;
                    localLobbySlot = ce.value;
                    lanRoster = lan::Roster{};
                    menuModal = MenuModal::None;
                    dialogStatus.clear();
                    paused = false;
                    lanHostPaused = false;
                    clientLocalPanelOpen = false;
                    clientPauseDismissed = false;
                    clientHasSnapshot = false;
                    clientRoundSerial = 0;
                    hostIps.clear();
                    CloseMenuWeaponPopups();
                    release_ui::CloseCustomizePopups(pauseCustomize);
                    ResetInputState();
                }
                break;
            case lan::ClientEventType::Rejected:
                if (lanConnecting) {
                    lanConnecting = false;
                    lan.Stop();
                    if (ce.reason == lan::REJECT_FULL) {
                        dialogStatus = Tr("lan.msg.room_full");
                    } else if (ce.reason == lan::REJECT_IN_MATCH) {
                        dialogStatus = Tr("lan.msg.room_in_match");
                    } else if (ce.reason == lan::REJECT_VERSION) {
                        dialogStatus = Tr("lan.msg.version_mismatch");
                    } else if (ce.reason == lan::REJECT_BAD_ADDRESS) {
                        dialogStatus = Tr("lan.msg.invalid_host_address");
                    } else {
                        dialogStatus = Tr("lan.msg.no_host_found");
                    }
                }
                break;
            case lan::ClientEventType::RosterUpdated:
                if (sessionMode == SessionMode::LanClient || lanConnecting) {
                    lanRoster = ce.roster;
                }
                break;
            case lan::ClientEventType::MatchStarted:
                if (sessionMode == SessionMode::LanClient) {
                    phase = ReleasePhase::Countdown;
                    countdownTicks = kCountdownTicks;
                    roundOverTicks = 0;
                    roundWinner = -1;
                    clientMeta = lan::MatchMeta{};
                    clientHasSnapshot = false;
                    clientRoundSerial = 0;
                    clientSnapshotTime = now;
                    currentMapLabel = MapDisplayLabelFromName(nullptr);
                    world = World{};
                    processedHitSerial = 0;
                    ClearHitEffects();
                    ResetInputState();
                    release_ui::CloseCustomizePopups(pauseCustomize);
                    clientLocalPanelOpen = false;
                    clientPauseDismissed = false;
                    lanHostPaused = false;
                    paused = false;
                    acc = 0.0;
                }
                break;
            case lan::ClientEventType::PauseChanged:
                if (sessionMode == SessionMode::LanClient) {
                    SetLanHostPaused(ce.value != 0);
                }
                break;
            case lan::ClientEventType::EndSession:
                if (sessionMode == SessionMode::LanClient) {
                    LeaveLanToMenu(Tr("lan.msg.host_closed"));
                }
                break;
            case lan::ClientEventType::Disconnected:
                if (sessionMode == SessionMode::LanClient) {
                    LeaveLanToMenu(Tr("lan.msg.connection_lost"));
                } else if (lanConnecting) {
                    lanConnecting = false;
                    lan.Stop();
                    dialogStatus = Tr("lan.msg.connection_timeout");
                }
                break;
            }
        }
    };

    // CLI `map <name>`：跳过菜单直接以 3 Bot 模式进入指定地图（Bot 静止）。
    {
        std::string cliMapName;
        for (size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == "map") {
                cliMapName = args[i + 1];
                break;
            }
        }
        if (!cliMapName.empty()) {
            const std::string resolved = ResolveMapArgument(root, cliMapName);
            if (!resolved.empty()) {
                pinnedMapPath = resolved;
                mapTestMode = true;
                StartSession(3);
                TraceLog(LOG_INFO, "StickFight: CLI map test mode on %s", resolved.c_str());
            } else {
                toastText = TrFormat("lan.msg.map_not_found", cliMapName.c_str());
                toastTimer = 3.5f;
                TraceLog(LOG_WARNING, "StickFight: CLI map not found: %s", cliMapName.c_str());
            }
        }
    }

    SetTargetFPS(240);
    SetExitKey(KEY_NULL); // Release 用 ESC 打开暂停弹窗，避免 raylib 默认退出窗口

    while (!quitRequested && !WindowShouldClose()) {
        SetImeSuppressed(phase != ReleasePhase::Menu);
        const double now = GetTime();
        double frameDt = now - prevTime;
        prevTime = now;
        if (frameDt < 0.0) {
            frameDt = 0.0;
        }
        if (frameDt > 0.25) {
            frameDt = 0.25;
        }

        const int screenW = GetScreenWidth();
        const int screenH = GetScreenHeight();
        const float s = std::max(0.1f, std::min(static_cast<float>(screenW) / 1280.0f,
                                                static_cast<float>(screenH) / 800.0f));
        const float lw = static_cast<float>(screenW) / s;
        const float lh = static_cast<float>(screenH) / s;
        const Vector2 mousePx = GetMousePosition();
        const Vector2 mouse{mousePx.x / s, mousePx.y / s};
        const bool leftClick = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        const bool leftDown = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        const float wheelMove = GetMouseWheelMove();

        InputBindings inputBindings{};
        inputBindings.jump = settings.jumpBinding;
        inputBindings.skill = settings.skillBinding;
        inputBindings.ult = settings.ultBinding;
        inputBindings.mouseAim = settings.mouseControl;
        SetInputBindings(inputBindings);
        if (settings.mouseControl) {
            if (lastCam.zoom > 0.001f) {
                const int aimIndex = std::clamp(localActorIndex, 0, MAX_ACTORS - 1);
                const Actor& aimActor = world.actors[aimIndex];
                const float worldMouseX =
                    lastCam.centerX + (mousePx.x - static_cast<float>(lastCam.screenW) * 0.5f) /
                                          lastCam.zoom;
                const float worldMouseY =
                    lastCam.centerY - (mousePx.y - static_cast<float>(lastCam.screenH) * 0.5f) /
                                          lastCam.zoom;
                SetMouseAimDirection(worldMouseX - aimActor.pos.x,
                                     worldMouseY - aimActor.pos.y);
            } else {
                SetMouseAimDirection(0.0f, 0.0f);
            }
        }
        PollInput();
        lan.Poll();
        if (sessionMode == SessionMode::LanHost) {
            DrainHostEvents();
        } else if (sessionMode == SessionMode::LanClient || lanConnecting) {
            DrainClientEvents(now);
        }

        if (sessionMode == SessionMode::LanClient && phase != ReleasePhase::Menu &&
            phase != ReleasePhase::LanRoom) {
            lan::MatchMeta meta{};
            if (lan.ClientTakeWorld(world, meta)) {
                const bool newRound = (!clientHasSnapshot || meta.roundSerial != clientRoundSerial);
                clientRoundSerial = meta.roundSerial;
                clientMeta = meta;
                currentMapLabel = MapDisplayLabelFromName(meta.mapName);
                clientHasSnapshot = true;
                clientSnapshotTime = now;
                if (newRound) {
                    processedHitSerial = world.hitSerial;
                    ClearHitEffects();
                    dynamicView.Reset();
                }
                if (meta.phase == 1u) {
                    phase = ReleasePhase::Countdown;
                } else if (meta.phase == 2u) {
                    phase = ReleasePhase::Playing;
                } else if (meta.phase == 3u) {
                    phase = ReleasePhase::RoundOver;
                }
                countdownTicks = meta.countdown;
                roundOverTicks = meta.roundOver;
                roundWinner = meta.winner;
                if (meta.paused != (lanHostPaused ? 1u : 0u)) {
                    SetLanHostPaused(meta.paused != 0);
                }
                ProcessWorldHitEvents();
            }
        }
        SetImeSuppressed(phase != ReleasePhase::Menu);

        if (toastTimer > 0.0f) {
            toastTimer = std::max(0.0f, toastTimer - static_cast<float>(frameDt));
        }

        const int weaponCount = static_cast<int>(weapons.weapons.size());
        const ReleaseMenuLayout menuLayout =
            ComputeMenuLayout(lw, lh, weaponCount, settings.botWeaponRandom);
        const ReleaseTitleLayout titleLayout = ComputeReleaseTitleLayout(lw, lh, s, appInfo);
        bool repoHovered = false;
        bool pointerHover = false;

        if (phase == ReleasePhase::Menu) {
            const bool dialogOpen = menuModal != MenuModal::None;
            repoHovered = !dialogOpen && titleLayout.repoClickable &&
                          PointInRect(mouse, titleLayout.repoHit);
            const bool settingsControlHover =
                settingsPanelOpen &&
                ((languagePopupOpen &&
                  HitLanguageOption(menuLayout.languagePopup, mouse) >= 0) ||
                 (!languagePopupOpen &&
                  (PointInRect(mouse, menuLayout.windowedButton) ||
                   PointInRect(mouse, menuLayout.fullscreenButton) ||
                   PointInRect(mouse, menuLayout.keyBindingsButton) ||
                   PointInRect(mouse, menuLayout.languageButton))));
            const bool ruleHover =
                PointInRect(mouse, menuLayout.ruleButton) ||
                (rulePopupOpen && HitRuleOption(menuLayout.rulePopup, mouse) >= 0);
            pointerHover =
                repoHovered ||
                (!dialogOpen &&
                 (ruleHover ||
                  (!rulePopupOpen &&
                   (PointInRect(mouse, menuLayout.settingsButton) ||
                    PointInRect(mouse, menuLayout.quitButton) || settingsControlHover ||
                    (menuCustomize.headgearPopupOpen
                         ? HitHeadgearPopupCell(menuLayout.headgearPopup, mouse,
                                                menuCustomize.headgearScroll) >= 0
                         : PointInPreviewHeadHalo(previewWorld, menuLayout.preview, s, mouse))))));
            if (menuModal == MenuModal::Controls) {
                const ControlsDialogLayout D = ComputeControlsDialogLayout(lw, lh);
                if (bindingCapture >= 0) {
                    if (IsKeyPressed(KEY_ESCAPE)) {
                        bindingCapture = -1;
                        while (GetKeyPressed() != 0) {
                        }
                    } else {
                        int code = 0;
                        for (int b = 0; b <= MOUSE_BUTTON_BACK; ++b) {
                            if (IsMouseButtonPressed(b)) {
                                code = MakeMouseBinding(b);
                                break;
                            }
                        }
                        if (code == 0) {
                            int key = GetKeyPressed();
                            while (key != 0) {
                                if (IsValidBinding(key)) {
                                    code = key;
                                    break;
                                }
                                key = GetKeyPressed();
                            }
                        }
                        if (code != 0) {
                            AssignBinding(settings, bindingCapture, code);
                            bindingCapture = -1;
                            SaveSettings();
                        }
                    }
                } else if (IsKeyPressed(KEY_ESCAPE)) {
                    CloseMenuModal();
                    ResetInputState();
                } else if (leftClick) {
                    bool handled = false;
                    for (int i = 0; i < 3; ++i) {
                        if (PointInRect(mouse, D.bindingButtons[i])) {
                            bindingCapture = i;
                            while (GetKeyPressed() != 0) {
                            }
                            handled = true;
                            break;
                        }
                    }
                    if (!handled && PointInRect(mouse, D.mouseToggle)) {
                        settings.mouseControl = !settings.mouseControl;
                        if (settings.mouseControl) {
                            AssignBinding(settings, 0, MakeMouseBinding(MOUSE_BUTTON_LEFT));
                        } else if (settings.jumpBinding == MakeMouseBinding(MOUSE_BUTTON_LEFT)) {
                            AssignBinding(settings, 0, KEY_W);
                        }
                        SaveSettings();
                        handled = true;
                    }
                    if (!handled && PointInRect(mouse, D.resetBtn)) {
                        settings.jumpBinding = KEY_W;
                        settings.skillBinding = KEY_M;
                        settings.ultBinding = KEY_SPACE;
                        settings.mouseControl = false;
                        SaveSettings();
                        handled = true;
                    }
                    if (!handled && PointInRect(mouse, D.doneBtn)) {
                        CloseMenuModal();
                    }
                }
            } else if (dialogOpen) {
                if (IsKeyPressed(KEY_ESCAPE)) {
                    CloseMenuModal();
                    ResetInputState();
                } else {
                    int cp = 0;
                    while ((cp = GetCharPressed()) > 0) {
                        if (dialogFocus == 0) {
                            AppendDialogChar(dialogPort, cp, false, 5);
                        } else if (menuModal == MenuModal::JoinLan) {
                            AppendDialogChar(dialogHost, cp, true, 15);
                        }
                    }
                    if (IsKeyPressed(KEY_BACKSPACE) && !lanConnecting) {
                        std::string& target = (dialogFocus == 1 && menuModal == MenuModal::JoinLan)
                                                  ? dialogHost
                                                  : dialogPort;
                        if (!target.empty()) {
                            target.pop_back();
                        }
                    }
                    if (menuModal == MenuModal::JoinLan && IsKeyPressed(KEY_TAB) &&
                        !lanConnecting) {
                        dialogFocus = dialogFocus == 0 ? 1 : 0;
                    }
                    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
                        ConfirmLanDialog();
                    }
                    if (leftClick) {
                        const LanDialogLayout D =
                            ComputeLanDialogLayout(menuModal == MenuModal::JoinLan, lw, lh);
                        if (!lanConnecting && PointInRect(mouse, D.portBox)) {
                            dialogFocus = 0;
                        } else if (menuModal == MenuModal::JoinLan && !lanConnecting &&
                                   PointInRect(mouse, D.ipBox)) {
                            dialogFocus = 1;
                        } else if (PointInRect(mouse, D.confirmBtn)) {
                            if (!lanConnecting) {
                                ConfirmLanDialog();
                            }
                        } else if (PointInRect(mouse, D.cancelBtn)) {
                            CloseMenuModal();
                        }
                    }
                }
            } else {
                if (IsKeyPressed(KEY_ESCAPE)) {
                    if (rulePopupOpen) {
                        rulePopupOpen = false;
                    } else if (settingsPanelOpen) {
                        if (languagePopupOpen) {
                            languagePopupOpen = false;
                        } else {
                            settingsPanelOpen = false;
                        }
                    } else if (menuCustomize.weaponPopupOpen || botWeaponCustomize.weaponPopupOpen ||
                               menuCustomize.headgearPopupOpen) {
                        CloseMenuWeaponPopups();
                    } else if (nameEdit) {
                        nameEdit = false;
                        settings.name = SanitizeName(settings.name);
                        SaveSettings();
                    }
                }

                if (nameEdit) {
                    bool changed = false;
                    int cp = 0;
                    while ((cp = GetCharPressed()) > 0) {
                        const size_t before = settings.name.size();
                        AppendCodepoint(settings.name, cp);
                        if (settings.name.size() != before) {
                            changed = true;
                        }
                    }
                    if (IsKeyPressed(KEY_BACKSPACE)) {
                        if (!settings.name.empty()) {
                            PopUtf8Codepoint(settings.name);
                            changed = true;
                        }
                    }
                    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
                        nameEdit = false;
                        settings.name = SanitizeName(settings.name);
                        changed = true;
                    }
                    if (changed) {
                        SaveSettings();
                    }
                }

                const bool repoClicked = leftClick && titleLayout.repoClickable &&
                                         PointInRect(mouse, titleLayout.repoHit);
                if (repoClicked) {
                    if (nameEdit) {
                        nameEdit = false;
                        settings.name = SanitizeName(settings.name);
                        SaveSettings();
                    }
                    CloseMenuWeaponPopups();
                    settingsPanelOpen = false;
                    languagePopupOpen = false;
                    OpenExternalUrl(appInfo.repository);
                } else if (settingsPanelOpen) {
                    if (leftClick) {
                        if (languagePopupOpen) {
                            const int languageHit = HitLanguageOption(menuLayout.languagePopup, mouse);
                            if (languageHit >= 0) {
                                const Language next = LanguageFromIndex(languageHit);
                                if (settings.language != next) {
                                    settings.language = next;
                                    SetLanguage(next);
                                    SaveSettings();
                                }
                            } else if (!PointInRect(mouse, menuLayout.settingsPanel)) {
                                settingsPanelOpen = false;
                            }
                            languagePopupOpen = false;
                        } else if (PointInRect(mouse, menuLayout.windowedButton)) {
                            ApplyFullscreen(false);
                        } else if (PointInRect(mouse, menuLayout.fullscreenButton)) {
                            ApplyFullscreen(true);
                        } else if (PointInRect(mouse, menuLayout.languageButton)) {
                            languagePopupOpen = true;
                        } else {
                            settingsPanelOpen = false;
                            languagePopupOpen = false;
                            if (PointInRect(mouse, menuLayout.keyBindingsButton)) {
                                bindingCapture = -1;
                                while (GetKeyPressed() != 0) {
                                }
                                menuModal = MenuModal::Controls;
                            } else if (PointInRect(mouse, menuLayout.quitButton)) {
                                quitRequested = true;
                            }
                        }
                    }
                } else if (rulePopupOpen) {
                    if (leftClick) {
                        const int ruleHit = HitRuleOption(menuLayout.rulePopup, mouse);
                        if (ruleHit >= 0 && settings.gameRule != ruleHit) {
                            settings.gameRule = ruleHit;
                            SaveSettings();
                        }
                        rulePopupOpen = false;
                    }
                } else if (menuCustomize.headgearPopupOpen) {
                    const HeadgearPopupUpdate ev = UpdateHeadgearPopup(
                        menuCustomize, menuLayout.headgearPopup, mouse, wheelMove, leftClick,
                        leftDown);
                    if (leftClick) {
                        if (ev.clickedHeadgear >= 0) {
                            ApplyHeadgearChoice(ev.clickedHeadgear);
                            CloseMenuWeaponPopups();
                        } else if (!ev.keepOpen) {
                            CloseMenuWeaponPopups();
                        }
                    }
                } else if (menuCustomize.weaponPopupOpen || botWeaponCustomize.weaponPopupOpen) {
                    const bool botWeaponPopup = botWeaponCustomize.weaponPopupOpen;
                    release_ui::CustomizeUiState& popupState =
                        botWeaponPopup ? botWeaponCustomize : menuCustomize;
                    const Rectangle popup =
                        botWeaponPopup ? menuLayout.botWeaponPopup : menuLayout.weaponPopup;
                    const int popupWeapon = botWeaponPopup ? selectedBotWeapon : selectedWeapon;
                    const release_ui::WeaponPopupUpdate ev = release_ui::UpdateWeaponPopup(
                        popupState, popup, weaponCount, mouse, wheelMove, leftClick, leftDown);
                    if (leftClick) {
                        if (ev.clickedWeapon >= 0) {
                            if (botWeaponPopup) {
                                if (ev.clickedWeapon != selectedBotWeapon) {
                                    selectedBotWeapon = ev.clickedWeapon;
                                    settings.botWeaponId =
                                        weapons.weapons[static_cast<size_t>(selectedBotWeapon)].id;
                                    SaveSettings();
                                }
                            } else if (ev.clickedWeapon != popupWeapon) {
                                SelectWeapon(ev.clickedWeapon, false);
                            }
                            CloseMenuWeaponPopups();
                        } else if (!ev.keepOpen) {
                            CloseMenuWeaponPopups();
                        }
                    }
                } else if (leftClick) {
                    if (PointInRect(mouse, menuLayout.nameBox)) {
                        nameEdit = true;
                    } else {
                        nameEdit = false;
                        const std::string normalized = SanitizeName(settings.name);
                        if (normalized != settings.name) {
                            settings.name = normalized;
                            SaveSettings();
                        }

                        bool handled = false;
                        const int colorHit = release_ui::HitColorSwatch(menuLayout.colors, mouse);
                        if (colorHit >= 0) {
                            ApplyColorChoice(colorHit);
                            handled = true;
                        }
                        if (!handled &&
                            PointInPreviewHeadHalo(previewWorld, menuLayout.preview, s, mouse)) {
                            CloseMenuWeaponPopups();
                            OpenHeadgearPopupAt(menuCustomize, menuLayout.headgearPopup,
                                                settings.headgearIndex);
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.weaponButton)) {
                            release_ui::CloseCustomizePopups(botWeaponCustomize);
                            release_ui::OpenWeaponPopup(menuCustomize, menuLayout.weaponPopup,
                                                        weaponCount, selectedWeapon);
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.ruleButton)) {
                            CloseMenuWeaponPopups();
                            rulePopupOpen = true;
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.botWeaponModeButton)) {
                            settings.botWeaponRandom = !settings.botWeaponRandom;
                            SaveSettings();
                            CloseMenuWeaponPopups();
                            handled = true;
                        }
                        if (!handled) {
                            const int countHit = HitSegmentButton(menuLayout.botCountSegment, 3, mouse);
                            if (countHit >= 0) {
                                settings.botCount = countHit + 1;
                                SaveSettings();
                                CloseMenuWeaponPopups();
                                handled = true;
                            }
                        }
                        if (!handled) {
                            const int diffHit =
                                HitSegmentButton(menuLayout.botDifficultySegment, 3, mouse);
                            if (diffHit >= 0) {
                                settings.botDifficulty = diffHit;
                                SaveSettings();
                                CloseMenuWeaponPopups();
                                handled = true;
                            }
                        }
                        if (!handled && PointInRect(mouse, menuLayout.startBotButton)) {
                            StartSession(settings.botCount);
                            nameEdit = false;
                            CloseMenuWeaponPopups();
                            handled = true;
                        }
                        if (!handled && !settings.botWeaponRandom &&
                            PointInRect(mouse, menuLayout.botWeaponButton)) {
                            release_ui::CloseCustomizePopups(menuCustomize);
                            release_ui::OpenWeaponPopup(botWeaponCustomize,
                                                        menuLayout.botWeaponPopup, weaponCount,
                                                        selectedBotWeapon);
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.createLan)) {
                            dialogPort = "27015";
                            dialogHost.clear();
                            dialogFocus = 0;
                            dialogStatus.clear();
                            bindingCapture = -1;
                            menuModal = MenuModal::CreateLan;
                            CloseMenuWeaponPopups();
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.joinLan)) {
                            dialogPort = "27015";
                            dialogHost.clear();
                            dialogFocus = 0;
                            dialogStatus.clear();
                            bindingCapture = -1;
                            menuModal = MenuModal::JoinLan;
                            CloseMenuWeaponPopups();
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.settingsButton)) {
                            settingsPanelOpen = true;
                            languagePopupOpen = false;
                            rulePopupOpen = false;
                            handled = true;
                        }
                        if (!handled && PointInRect(mouse, menuLayout.quitButton)) {
                            quitRequested = true;
                            handled = true;
                        }
                    }
                }
            }

            if (phase == ReleasePhase::Menu) {
                acc += frameDt;
                int steps = 0;
                InputCmd zeros[MAX_ACTORS] = {};
                while (acc >= kTickDt && steps < 64) {
                    previewWorld.tune = tune;
                    SimStep(previewWorld, zeros);
                    acc -= kTickDt;
                    ++steps;
                }
                if (acc > kTickDt) {
                    acc = 0.0;
                }
            }
        } else if (phase == ReleasePhase::LanRoom) {
            if (IsKeyPressed(KEY_ESCAPE)) {
                LeaveLanToMenu(sessionMode == SessionMode::LanHost ? Tr("lan.msg.room_closed")
                                                                   : Tr("lan.msg.left_room"));
            } else if (sessionMode == SessionMode::LanHost) {
                const LanRoomLayout L = ComputeLanRoomLayout(lw, lh, true);
                if (leftClick) {
                    if (PointInRect(mouse, L.leaveBtn)) {
                        LeaveLanToMenu(Tr("lan.msg.room_closed"));
                    } else if (PointInRect(mouse, L.startBtn) && CountConnectedLan() >= 2) {
                        StartLanMatch();
                    }
                }
            } else if (sessionMode == SessionMode::LanClient) {
                const LanRoomLayout L = ComputeLanRoomLayout(lw, lh, false);
                if (leftClick && PointInRect(mouse, L.leaveBtn)) {
                    LeaveLanToMenu(Tr("lan.msg.left_room"));
                }
            }
        } else if (sessionMode == SessionMode::LanClient) {
            auto PanelVisible = [&]() {
                return (lanHostPaused && !clientPauseDismissed) || clientLocalPanelOpen;
            };
            if (IsKeyPressed(KEY_ESCAPE)) {
                if (!PanelVisible()) {
                    clientLocalPanelOpen = true;
                    clientPauseDismissed = false;
                    release_ui::CloseCustomizePopups(pauseCustomize);
                } else if (pauseCustomize.weaponPopupOpen || pauseCustomize.headgearPopupOpen) {
                    release_ui::CloseCustomizePopups(pauseCustomize);
                } else {
                    clientLocalPanelOpen = false;
                    clientPauseDismissed = true;
                    release_ui::CloseCustomizePopups(pauseCustomize);
                }
                ResetInputState();
            }

            if (PanelVisible()) {
                const ReleasePauseLayout pl = ComputePauseLayout(lw, lh, weaponCount);
                if (pauseCustomize.headgearPopupOpen) {
                    const HeadgearPopupUpdate ev = UpdateHeadgearPopup(
                        pauseCustomize, pl.headgearPopup, mouse, wheelMove, leftClick, leftDown);
                    if (leftClick) {
                        if (ev.clickedHeadgear >= 0) {
                            ApplyHeadgearChoice(ev.clickedHeadgear);
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        } else if (!ev.keepOpen) {
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        }
                    }
                } else if (pauseCustomize.weaponPopupOpen) {
                    const release_ui::WeaponPopupUpdate ev = release_ui::UpdateWeaponPopup(
                        pauseCustomize, pl.weaponPopup, weaponCount, mouse, wheelMove, leftClick,
                        leftDown);
                    if (leftClick) {
                        if (ev.clickedWeapon >= 0) {
                            if (ev.clickedWeapon != selectedWeapon) {
                                SelectWeapon(ev.clickedWeapon, true);
                            }
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        } else if (!ev.keepOpen) {
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        }
                    }
                } else if (leftClick) {
                    const int colorHit = release_ui::HitColorSwatch(pl.swatches, mouse);
                    if (colorHit >= 0) {
                        ApplyColorChoice(colorHit);
                    } else if (PointInPreviewHeadHalo(previewWorld, pl.preview, s, mouse)) {
                        OpenHeadgearPopupAt(pauseCustomize, pl.headgearPopup,
                                            settings.headgearIndex);
                    } else if (PointInRect(mouse, pl.weaponButton)) {
                        release_ui::OpenWeaponPopup(pauseCustomize, pl.weaponPopup, weaponCount,
                                                    selectedWeapon);
                    } else if (PointInRect(mouse, pl.continueBtn)) {
                        clientLocalPanelOpen = false;
                        clientPauseDismissed = true;
                        release_ui::CloseCustomizePopups(pauseCustomize);
                        ResetInputState();
                    } else if (PointInRect(mouse, pl.exitBtn)) {
                        LeaveLanToMenu(Tr("lan.msg.left_match"));
                    }
                }
            }

            acc += frameDt;
            int steps = 0;
            while (acc >= kTickDt && steps < 64) {
                acc -= kTickDt;
                ++steps;
                const InputCmd cmd = ConsumeInput();
                const AimInput aim = ConsumeAimInput();
                const bool panel = PanelVisible();
                if (panel || lanHostPaused) {
                    lan.ClientSendInput(0, AimInput{});
                } else {
                    lan.ClientSendInput(cmd.buttons, aim);
                }
            }
            if (acc < 0.0) {
                acc = 0.0;
            }
            if (!lanHostPaused) {
                UpdateHitEffects(static_cast<float>(frameDt));
            }
        } else {
            // Bot match or LAN host match.
            if (IsKeyPressed(KEY_ESCAPE)) {
                if (paused) {
                    if (pauseCustomize.weaponPopupOpen || pauseCustomize.headgearPopupOpen) {
                        release_ui::CloseCustomizePopups(pauseCustomize);
                    } else {
                        paused = false;
                        if (sessionMode == SessionMode::LanHost) {
                            lan.HostSendPause(false);
                            lan.HostClearInputs();
                        }
                        ResetInputState();
                    }
                } else {
                    paused = true;
                    if (sessionMode == SessionMode::LanHost) {
                        lan.HostSendPause(true);
                        lan.HostClearInputs();
                    }
                    release_ui::CloseCustomizePopups(pauseCustomize);
                    ResetInputState();
                }
            }

            if (paused) {
                const ReleasePauseLayout pl = ComputePauseLayout(lw, lh, weaponCount);
                if (pauseCustomize.headgearPopupOpen) {
                    const HeadgearPopupUpdate ev = UpdateHeadgearPopup(
                        pauseCustomize, pl.headgearPopup, mouse, wheelMove, leftClick, leftDown);
                    if (leftClick) {
                        if (ev.clickedHeadgear >= 0) {
                            ApplyHeadgearChoice(ev.clickedHeadgear);
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        } else if (!ev.keepOpen) {
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        }
                    }
                } else if (pauseCustomize.weaponPopupOpen) {
                    const release_ui::WeaponPopupUpdate ev = release_ui::UpdateWeaponPopup(
                        pauseCustomize, pl.weaponPopup, weaponCount, mouse, wheelMove, leftClick,
                        leftDown);
                    if (leftClick) {
                        if (ev.clickedWeapon >= 0) {
                            if (ev.clickedWeapon != selectedWeapon) {
                                SelectWeapon(ev.clickedWeapon, true);
                            }
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        } else if (!ev.keepOpen) {
                            release_ui::CloseCustomizePopups(pauseCustomize);
                        }
                    }
                } else if (leftClick) {
                    const int colorHit = release_ui::HitColorSwatch(pl.swatches, mouse);
                    if (colorHit >= 0) {
                        ApplyColorChoice(colorHit);
                    } else if (PointInPreviewHeadHalo(previewWorld, pl.preview, s, mouse)) {
                        OpenHeadgearPopupAt(pauseCustomize, pl.headgearPopup,
                                            settings.headgearIndex);
                    } else if (PointInRect(mouse, pl.weaponButton)) {
                        release_ui::OpenWeaponPopup(pauseCustomize, pl.weaponPopup, weaponCount,
                                                    selectedWeapon);
                    } else if (PointInRect(mouse, pl.continueBtn)) {
                        paused = false;
                        if (sessionMode == SessionMode::LanHost) {
                            lan.HostSendPause(false);
                            lan.HostClearInputs();
                        }
                        release_ui::CloseCustomizePopups(pauseCustomize);
                        ResetInputState();
                    } else if (PointInRect(mouse, pl.exitBtn)) {
                        if (sessionMode == SessionMode::LanHost) {
                            LeaveLanToMenu(Tr("lan.msg.match_ended"));
                        } else {
                            ReturnToMenu();
                        }
                    }
                }
            }

            if (phase != ReleasePhase::Menu && !paused) {
                acc += frameDt;
                int steps = 0;
                while (acc >= kTickDt && steps < 64) {
                    acc -= kTickDt;
                    ++steps;
                    if (sessionMode == SessionMode::LanHost) {
                        if (phase == ReleasePhase::Countdown) {
                            if (--countdownTicks <= 0) {
                                countdownTicks = 0;
                                phase = ReleasePhase::Playing;
                                ResetInputState();
                                lan.HostClearInputs();
                            }
                        } else if (phase == ReleasePhase::Playing) {
                            StepLanHostTick();
                            ProcessLanDeaths();
                            if (aliveCount <= 1) {
                                roundWinner = -1;
                                for (int i = 0; i < MAX_ACTORS; ++i) {
                                    const Actor& actor = world.actors[i];
                                    if (actor.active != 0 && actor.dead == 0) {
                                        roundWinner = i;
                                        break;
                                    }
                                }
                                if (roundWinner >= 0) {
                                    const int winnerSlot = HostSlotForActor(roundWinner);
                                    if (winnerSlot >= 0) {
                                        ++lanWins[winnerSlot];
                                    }
                                }
                                roundOverTicks = kRoundOverTicks;
                                phase = ReleasePhase::RoundOver;
                            }
                        } else if (phase == ReleasePhase::RoundOver) {
                            StepLanHostTick();
                            if (--roundOverTicks <= 0) {
                                roundOverTicks = 0;
                                StartLanRound();
                                lan.HostSendRoster(lanRoster);
                            }
                        }
                        lan.HostSendSnapshot(world, BuildHostMeta());
                    } else {
                        if (phase == ReleasePhase::Countdown) {
                            if (--countdownTicks <= 0) {
                                countdownTicks = 0;
                                phase = ReleasePhase::Playing;
                                ResetInputState();
                            }
                        } else if (phase == ReleasePhase::Playing) {
                            StepWorldTick();

                            for (int i = 0; i < MAX_ACTORS; ++i) {
                                const Actor& actor = world.actors[i];
                                if (actor.active == 0 || prevDead[i] || actor.dead == 0) {
                                    continue;
                                }
                                prevDead[i] = true;
                                if (aliveCount > 0) {
                                    --aliveCount;
                                }
                                const int killer = static_cast<int>(actor.lastAttacker);
                                if (killer >= 0 && killer < MAX_ACTORS && killer != i &&
                                    world.actors[killer].active != 0) {
                                    if (killer == 0) {
                                        ++stats.playerKills;
                                    } else {
                                        ++stats.botKills;
                                    }
                                }
                            }

                            const bool playerDead =
                                world.actors[0].active != 0 && world.actors[0].dead != 0;
                            if (phase == ReleasePhase::Playing && aliveCount <= 1) {
                                roundWinner = -1;
                                for (int i = 0; i < MAX_ACTORS; ++i) {
                                    const Actor& actor = world.actors[i];
                                    if (actor.active != 0 && actor.dead == 0) {
                                        roundWinner = i;
                                        break;
                                    }
                                }
                                if (roundWinner == 0) {
                                    ++stats.playerWins;
                                } else if (roundWinner > 0) {
                                    ++stats.botWins;
                                }
                                roundOverTicks = kRoundOverTicks;
                                phase = ReleasePhase::RoundOver;
                            } else if (phase == ReleasePhase::Playing && playerDead) {
                                // 人机模式：玩家阵亡立即进入本局结算，不再等待剩余机器人互相清场。
                                roundWinner = -1;
                                ++stats.botWins;
                                roundOverTicks = kRoundOverTicks;
                                phase = ReleasePhase::RoundOver;
                            }
                        } else if (phase == ReleasePhase::RoundOver) {
                            // 清场后等待下一局的 3 秒内继续推进模拟。
                            StepWorldTick();
                            if (--roundOverTicks <= 0) {
                                roundOverTicks = 0;
                                StartRound();
                            }
                        }
                    }
                }
                if (acc < 0.0) {
                    acc = 0.0;
                }

                UpdateHitEffects(static_cast<float>(frameDt));
                ProcessWorldHitEvents();
            }
        }

        SetMouseCursor(pointerHover ? MOUSE_CURSOR_POINTING_HAND : MOUSE_CURSOR_DEFAULT);
        BeginDrawing();
        ClearBackground(Color{228, 239, 250, 255});

        if (phase == ReleasePhase::Menu) {
            DrawBlurredBackground(bgTexture, screenW, screenH);
            const bool dialogOpen = menuModal != MenuModal::None;

            const float centerX = lw * 0.5f;
            const float iconLogical = std::min(184.0f, std::min(lw, lh) * 0.22f);
            const float iconTop = lh * 0.235f;
            if (iconTexture.id != 0) {
                const float iconPx = iconLogical * s;
                const float scale =
                    iconPx / static_cast<float>(std::max(iconTexture.width, iconTexture.height));
                const float iw = static_cast<float>(iconTexture.width) * scale;
                const float ih = static_cast<float>(iconTexture.height) * scale;
                const float iy = (iconTop + (iconLogical - ih / s) * 0.5f) * s;
                DrawTextureEx(iconTexture, {centerX * s - iw * 0.5f, iy}, 0.0f, scale, WHITE);
            }
            const float titleY = iconTop + iconLogical + 20.0f;
            DrawTextCentered("StickFight", centerX + 3.0f, titleY + 4.0f, 74.0f,
                             Color{255, 255, 255, 190}, s);
            DrawTextCentered("StickFight", centerX, titleY, 74.0f, Color{24, 58, 112, 255}, s);
            DrawTextCentered(Tr("title.subtitle"), centerX, titleY + 98.0f, 18.0f,
                             Color{68, 98, 142, 235}, s);
            {
                DrawTextCentered(titleLayout.versionAuthor.c_str(), centerX, titleY + 130.0f, 13.0f,
                                 Color{84, 104, 134, 232}, s);
                const int repoFs = std::max(1, static_cast<int>(std::lround(12.0f * s)));
                const int labelW = MeasureLocalizedText(titleLayout.repoLabel.c_str(), repoFs);
                const int urlW = MeasureLocalizedText(titleLayout.repoUrl.c_str(), repoFs);
                const int startX =
                    static_cast<int>(std::lround(centerX * s)) - (labelW + urlW) / 2;
                const int repoY = static_cast<int>(std::lround((titleY + 151.0f) * s));
                DrawLocalizedText(titleLayout.repoLabel.c_str(), startX, repoY, repoFs,
                                  Color{112, 134, 166, 225});
                const Color urlColor =
                    titleLayout.repoClickable
                        ? (repoHovered ? Color{26, 88, 196, 255} : Color{44, 108, 206, 240})
                        : Color{112, 134, 166, 225};
                DrawLocalizedText(titleLayout.repoUrl.c_str(), startX + labelW, repoY, repoFs,
                                  urlColor);
                if (titleLayout.repoClickable) {
                    const float underlineH = std::max(1.0f, std::round(1.5f * s));
                    DrawRectangleRec({static_cast<float>(startX + labelW),
                                      static_cast<float>(repoY + repoFs + 2),
                                      static_cast<float>(urlW), underlineH},
                                     urlColor);
                }
            }

            // Left panel: customization.
            DrawGlassPanel(menuLayout.leftCard, s, kPanelFill, kPanelBorder, 0.06f, 2.0f);
            DrawTextLeft(Tr("menu.name"), menuLayout.leftCard.x + 18.0f,
                         menuLayout.leftCard.y + 16.0f, 14.0f, kUiTextSecondary, s);
            DrawGlassPanel(menuLayout.nameBox, s,
                           nameEdit ? Color{238, 247, 255, 250} : Color{255, 255, 255, 225},
                           nameEdit ? kAccentBlue : Color{180, 206, 234, 255}, 0.20f,
                           nameEdit ? 2.4f : 1.4f);
            const int nameFs = std::max(1, static_cast<int>(std::lround(20.0f * s)));
            const float nameTextY = menuLayout.nameBox.y + (menuLayout.nameBox.height - 20.0f) * 0.5f;
            if (settings.name.empty()) {
                DrawTextLeft(Tr("menu.name_placeholder"), menuLayout.nameBox.x + 12.0f, nameTextY,
                             20.0f, Color{150, 166, 188, 255}, s);
            } else {
                DrawTextLeft(settings.name.c_str(), menuLayout.nameBox.x + 12.0f, nameTextY, 20.0f,
                             kUiTextPrimary, s);
            }
            if (nameEdit && std::fmod(static_cast<float>(GetTime()), 1.0f) < 0.5f) {
                const int tw = MeasureLocalizedText(settings.name.c_str(), nameFs);
                const float caretX = (menuLayout.nameBox.x + 12.0f) * s + static_cast<float>(tw) + 2.0f * s;
                DrawRectangleRec({caretX, (menuLayout.nameBox.y + 8.0f) * s, 2.0f * s,
                                  (menuLayout.nameBox.height - 16.0f) * s},
                                 kUiTextPrimary);
            }

            const bool menuHeadgearHot =
                menuCustomize.headgearPopupOpen ||
                PointInPreviewHeadHalo(previewWorld, menuLayout.preview, s, mouse);
            DrawPreview(previewWorld, MakePlayerLook(settings), menuLayout.preview, s,
                        menuHeadgearHot);

            DrawTextLeft(Tr("menu.color"), menuLayout.leftCard.x + 18.0f, menuLayout.colorLabelY,
                         14.0f, kUiTextSecondary, s);
            release_ui::DrawColorSwatches(menuLayout.colors, settings.colorIndex, mouse, s);

            DrawTextLeft(Tr("menu.weapon"), menuLayout.leftCard.x + 18.0f, menuLayout.weaponLabelY,
                         14.0f, kUiTextSecondary, s);
            release_ui::DrawWeaponSelector(
                menuLayout.weaponButton, weapons, selectedWeapon, PlayerColor(settings.colorIndex),
                PointInRect(mouse, menuLayout.weaponButton) || menuCustomize.weaponPopupOpen,
                menuCustomize.weaponPopupOpen, s);

            // Right panel: rule selection, bot setup and LAN entry.
            DrawGlassPanel(menuLayout.rightCard, s, kPanelFill, kPanelBorder, 0.06f, 2.0f);
            DrawTextLeft(Tr("menu.mode"), menuLayout.rightCard.x + 18.0f,
                         menuLayout.rightCard.y + 20.0f, 20.0f, kUiTextPrimary, s);
            const char* ruleLabels[kGameRuleCount] = {
                Tr("rule.normal"), Tr("rule.dark_forest"), Tr("rule.invisible"),
                Tr("rule.lifesteal")};
            const int selectedRule = std::clamp(settings.gameRule, 0, kGameRuleCount - 1);
            DrawRuleSelector(menuLayout.ruleButton, ruleLabels[selectedRule],
                             PointInRect(mouse, menuLayout.ruleButton) && !dialogOpen,
                             rulePopupOpen && !dialogOpen, s);
            DrawTextLeft(Tr("menu.bot_count"), menuLayout.rightCard.x + 18.0f,
                         menuLayout.botCountLabelY, 13.0f, kUiTextSecondary, s);
            {
                const char* countLabels[3] = {Tr("menu.bot_count_1"), Tr("menu.bot_count_2"),
                                              Tr("menu.bot_count_3")};
                DrawSegmentButton(menuLayout.botCountSegment, countLabels, 3,
                                  std::clamp(settings.botCount, 1, 3) - 1, mouse, s, 15.0f);
            }
            DrawTextLeft(Tr("menu.bot_difficulty"), menuLayout.rightCard.x + 18.0f,
                         menuLayout.botDifficultyLabelY, 13.0f, kUiTextSecondary, s);
            {
                const char* difficultyLabels[3] = {Tr("menu.difficulty_default"),
                                                   Tr("menu.difficulty_advance"),
                                                   Tr("menu.difficulty_master")};
                DrawSegmentButton(menuLayout.botDifficultySegment, difficultyLabels, 3,
                                  std::clamp(settings.botDifficulty, 0, 2), mouse, s, 13.0f);
            }
            DrawButton(menuLayout.startBotButton, Tr("menu.start_bot_match"),
                       PointInRect(mouse, menuLayout.startBotButton), true, false, s, 17.0f);
            DrawTextLeft(Tr("menu.bot_weapon"), menuLayout.rightCard.x + 18.0f,
                         menuLayout.botWeaponLabelY, 13.0f, kUiTextSecondary, s);
            DrawButton(menuLayout.botWeaponModeButton,
                       settings.botWeaponRandom ? Tr("menu.random") : Tr("menu.specified"),
                       PointInRect(mouse, menuLayout.botWeaponModeButton),
                       !settings.botWeaponRandom, false, s, 16.0f);
            if (!settings.botWeaponRandom) {
                DrawTextLeft(Tr("menu.specified_weapon"), menuLayout.rightCard.x + 18.0f,
                             menuLayout.botWeaponLabelYFixed, 13.0f, kUiTextSecondary, s);
                release_ui::DrawWeaponSelector(
                    menuLayout.botWeaponButton, weapons, selectedBotWeapon, kEnemyRed,
                    PointInRect(mouse, menuLayout.botWeaponButton) ||
                        botWeaponCustomize.weaponPopupOpen,
                    botWeaponCustomize.weaponPopupOpen, s);
            }
            DrawTextLeft(Tr("menu.lan_multiplayer"), menuLayout.rightCard.x + 18.0f,
                         menuLayout.createLan.y - 28.0f, 13.0f, kUiTextSecondary, s);
            DrawButton(menuLayout.createLan, Tr("menu.create_lan"),
                       PointInRect(mouse, menuLayout.createLan), true, false, s, 16.0f);
            DrawButton(menuLayout.joinLan, Tr("menu.join_lan"), PointInRect(mouse, menuLayout.joinLan),
                       false, false, s, 16.0f);

            const bool fullscreenNow = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
            DrawButton(menuLayout.settingsButton, Tr("menu.settings"),
                       PointInRect(mouse, menuLayout.settingsButton), settingsPanelOpen, false, s,
                       15.0f);
            DrawDangerButton(menuLayout.quitButton, Tr("menu.quit"),
                             PointInRect(mouse, menuLayout.quitButton), s, 15.0f);

            if (rulePopupOpen && !dialogOpen) {
                DrawRulePopup(menuLayout.rulePopup, selectedRule, ruleLabels, mouse, s);
            }
            if (menuCustomize.headgearPopupOpen && !dialogOpen) {
                DrawHeadgearPopup(menuCustomize, menuLayout.headgearPopup,
                                  settings.headgearIndex, PlayerColor(settings.colorIndex), mouse,
                                  s);
            }
            if (menuCustomize.weaponPopupOpen && weaponCount > 0 && !dialogOpen) {
                release_ui::DrawWeaponPopup(menuCustomize, menuLayout.weaponPopup, weapons,
                                            selectedWeapon, PlayerColor(settings.colorIndex), mouse,
                                            s);
            }
            if (botWeaponCustomize.weaponPopupOpen && weaponCount > 0 && !dialogOpen) {
                release_ui::DrawWeaponPopup(botWeaponCustomize, menuLayout.botWeaponPopup, weapons,
                                            selectedBotWeapon, kEnemyRed, mouse, s);
            }
            if (settingsPanelOpen && !dialogOpen) {
                const Rectangle& P = menuLayout.settingsPanel;
                DrawGlassPanel(P, s, Color{249, 252, 255, 248}, Color{136, 180, 236, 255}, 0.08f,
                               2.0f);
                DrawTextLeft(Tr("settings.title"), P.x + 16.0f, P.y + 9.0f, 14.0f, kUiTextPrimary,
                             s);
                DrawTextLeft(Tr("settings.display_mode"), P.x + 16.0f, menuLayout.displayModeLabelY,
                             11.0f, kUiTextSecondary, s);
                DrawButton(menuLayout.windowedButton, Tr("settings.windowed"),
                           PointInRect(mouse, menuLayout.windowedButton) && !languagePopupOpen,
                           !fullscreenNow, false, s, 14.0f);
                DrawButton(menuLayout.fullscreenButton, Tr("settings.fullscreen"),
                           PointInRect(mouse, menuLayout.fullscreenButton) && !languagePopupOpen,
                           fullscreenNow, false, s, 14.0f);
                DrawTextLeft(Tr("settings.language"), menuLayout.languageButton.x,
                             menuLayout.languageLabelY, 11.0f, kUiTextSecondary, s);
                DrawLanguageSelector(menuLayout.languageButton, settings.language,
                                     PointInRect(mouse, menuLayout.languageButton) &&
                                         !languagePopupOpen,
                                     languagePopupOpen, s);
                DrawTextLeft(Tr("settings.controls"), P.x + 16.0f, menuLayout.controlsLabelY, 11.0f,
                             kUiTextSecondary, s);
                DrawButton(menuLayout.keyBindingsButton, Tr("settings.key_bindings"),
                           PointInRect(mouse, menuLayout.keyBindingsButton) && !languagePopupOpen,
                           false, false, s, 14.0f);
                if (languagePopupOpen) {
                    DrawLanguagePopup(menuLayout.languagePopup, settings.language, mouse, s);
                }
            }

            if (toastTimer > 0.0f && !toastText.empty()) {
                const int fs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
                const float twPx =
                    static_cast<float>(MeasureLocalizedText(toastText.c_str(), fs)) / s;
                const float boxW = twPx + 42.0f;
                const float toastY = menuLayout.settingsButton.y - 54.0f;
                DrawGlassPanel({centerX - boxW * 0.5f, toastY, boxW, 40.0f}, s,
                               Color{22, 36, 58, 220}, Color{124, 170, 228, 230}, 0.24f, 1.5f);
                DrawTextCentered(toastText.c_str(), centerX, toastY + 11.0f, 15.0f, kHudText, s);
            }

            if (dialogOpen) {
                if (menuModal == MenuModal::Controls) {
                    DrawControlsDialog(ComputeControlsDialogLayout(lw, lh), settings,
                                       bindingCapture, mouse, screenW, screenH, s);
                } else {
                    const bool join = menuModal == MenuModal::JoinLan;
                    const LanDialogLayout D = ComputeLanDialogLayout(join, lw, lh);
                    DrawLanDialog(D, join, dialogPort, dialogHost, dialogFocus,
                                  lanConnecting ? std::string() : dialogStatus, lanConnecting,
                                  mouse, s);
                }
            }
        } else if (phase == ReleasePhase::LanRoom) {
            DrawBlurredBackground(bgTexture, screenW, screenH);
            const bool isHost = sessionMode == SessionMode::LanHost;
            const LanRoomLayout L = ComputeLanRoomLayout(lw, lh, isHost);
            DrawLanRoomScene(L, lanRoster, isHost, lanPort, hostIps, weapons, localLobbySlot,
                             mouse, s, lw);
            if (toastTimer > 0.0f && !toastText.empty()) {
                const int fs = std::max(1, static_cast<int>(std::lround(15.0f * s)));
                const float twPx =
                    static_cast<float>(MeasureLocalizedText(toastText.c_str(), fs)) / s;
                const float boxW = twPx + 42.0f;
                const float cx = lw * 0.5f;
                DrawGlassPanel({cx - boxW * 0.5f, lh - 66.0f, boxW, 40.0f}, s,
                               Color{22, 36, 58, 220}, Color{124, 170, 228, 230}, 0.24f, 1.5f);
                DrawTextCentered(toastText.c_str(), cx, lh - 55.0f, 15.0f, kHudText, s);
            }
        } else {
            float alpha = 1.0f;
            if (sessionMode == SessionMode::LanClient) {
                if (phase == ReleasePhase::Playing || phase == ReleasePhase::RoundOver) {
                    alpha = Clamp(static_cast<float>((now - clientSnapshotTime) / kTickDt), 0.0f,
                                  1.0f);
                }
            } else if (phase == ReleasePhase::Playing || phase == ReleasePhase::RoundOver) {
                alpha = Clamp(static_cast<float>(acc / kTickDt), 0.0f, 1.0f);
            }

            Camera cam{};
            cam.screenW = screenW;
            cam.screenH = screenH;
            if (mapTestMode) {
                cam.FitWorld(static_cast<float>(std::max(world.map.width, 1) * TILE_SIZE),
                             static_cast<float>(std::max(world.map.height, 1) * TILE_SIZE));
            } else {
                float targetCx = 0.0f;
                float targetCy = 0.0f;
                float targetW = kDynamicViewWidth;
                float targetH = kDynamicViewHeight;
                if (sessionMode == SessionMode::Bot) {
                    // 回合结束时镜头对准胜者，阵亡玩家也能看到胜者。
                    const int followIndex =
                        (phase == ReleasePhase::RoundOver && roundWinner >= 0 &&
                         roundWinner < MAX_ACTORS)
                            ? roundWinner
                            : 0;
                    const Actor& player = world.actors[followIndex];
                    const sf::Vec2 center =
                        player.active != 0 ? sf::Lerp(player.prevPos, player.pos, alpha) : player.pos;
                    targetCx = center.x;
                    targetCy = center.y;
                } else {
                    bool hasPlayer = false;
                    float minX = 0.0f;
                    float minY = 0.0f;
                    float maxX = 0.0f;
                    float maxY = 0.0f;
                    for (int i = 0; i < MAX_ACTORS; ++i) {
                        const Actor& actor = world.actors[i];
                        if (actor.active == 0 || actor.dead != 0) {
                            continue; // 阵亡人物不参与联机镜头范围计算
                        }
                        const sf::Vec2 p = sf::Lerp(actor.prevPos, actor.pos, alpha);
                        const float x0 = p.x - ACTOR_HALF_W;
                        const float x1 = p.x + ACTOR_HALF_W;
                        const float y0 = p.y - ACTOR_HALF_H;
                        const float y1 = p.y + ACTOR_HALF_H;
                        if (!hasPlayer) {
                            minX = x0;
                            minY = y0;
                            maxX = x1;
                            maxY = y1;
                            hasPlayer = true;
                        } else {
                            minX = std::min(minX, x0);
                            minY = std::min(minY, y0);
                            maxX = std::max(maxX, x1);
                            maxY = std::max(maxY, y1);
                        }
                    }
                    if (hasPlayer) {
                        minX -= kLanViewMargin;
                        minY -= kLanViewMargin;
                        maxX += kLanViewMargin;
                        maxY += kLanViewMargin;
                        targetCx = (minX + maxX) * 0.5f;
                        targetCy = (minY + maxY) * 0.5f;
                        targetW = std::max(kDynamicViewWidth, maxX - minX);
                        targetH = std::max(kDynamicViewHeight, maxY - minY);
                    } else {
                        const float worldW =
                            static_cast<float>(std::max(world.map.width, 1) * TILE_SIZE);
                        const float worldH =
                            static_cast<float>(std::max(world.map.height, 1) * TILE_SIZE);
                        targetCx = worldW * 0.5f;
                        targetCy = worldH * 0.5f;
                        targetW = worldW;
                        targetH = worldH;
                    }
                }
                dynamicView.Update(targetCx, targetCy, targetW, targetH,
                                   static_cast<float>(frameDt));
                cam.FocusView(dynamicView.centerX, dynamicView.centerY, dynamicView.viewW,
                              dynamicView.viewH);
            }
            lastCam = cam;

            if (sessionMode == SessionMode::LanHost) {
                const int actor = lanRoster.entries[0].actorIndex;
                if (actor >= 0 && actor < MAX_ACTORS) {
                    localActorIndex = actor;
                } else {
                    localActorIndex = 0;
                }
            } else if (sessionMode == SessionMode::LanClient && clientHasSnapshot) {
                const int actor = clientMeta.actorIndex[localLobbySlot];
                if (actor >= 0 && actor < MAX_ACTORS) {
                    localActorIndex = actor;
                } else {
                    localActorIndex = 0;
                }
            } else {
                localActorIndex = 0;
            }

            WorldRenderStyle style{};
            style.viewerActor = localActorIndex;
            if (sessionMode == SessionMode::Bot) {
                style.overrideActorColor[0] = true;
                style.actorColors[0] = PlayerColor(settings.colorIndex);
                style.overrideActorHeadgear[0] = true;
                style.actorHeadgear[0] = StickHeadgearFromIndex(settings.headgearIndex);
            } else if (sessionMode == SessionMode::LanHost) {
                for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
                    const lan::RosterEntry& entry = lanRoster.entries[slot];
                    const int actorIndex = entry.actorIndex;
                    if (entry.connected != 0 && actorIndex >= 0 && actorIndex < MAX_ACTORS) {
                        style.overrideActorColor[actorIndex] = true;
                        style.actorColors[actorIndex] = PlayerColor(entry.colorIndex);
                        style.overrideActorHeadgear[actorIndex] = true;
                        style.actorHeadgear[actorIndex] = StickHeadgearFromIndex(entry.headgear);
                    }
                }
            } else if (sessionMode == SessionMode::LanClient && clientHasSnapshot) {
                for (int slot = 0; slot < lan::kMaxPlayers; ++slot) {
                    const lan::RosterEntry& entry = lanRoster.entries[slot];
                    const int actorIndex = clientMeta.actorIndex[slot];
                    if (entry.connected != 0 && actorIndex >= 0 && actorIndex < MAX_ACTORS) {
                        style.overrideActorColor[actorIndex] = true;
                        style.actorColors[actorIndex] = PlayerColor(entry.colorIndex);
                        style.overrideActorHeadgear[actorIndex] = true;
                        style.actorHeadgear[actorIndex] = StickHeadgearFromIndex(entry.headgear);
                    }
                }
            }
            const bool lanSession = sessionMode == SessionMode::LanHost ||
                                    (sessionMode == SessionMode::LanClient && clientHasSnapshot);
            if (lanSession && (phase == ReleasePhase::Countdown ||
                              (phase == ReleasePhase::Playing && world.tick < kLanIntroHighlightTicks))) {
                float strength = 1.0f;
                if (phase == ReleasePhase::Playing) {
                    const int remain = kLanIntroHighlightTicks - world.tick;
                    strength = std::clamp(static_cast<float>(remain) / static_cast<float>(TICK_RATE), 0.0f, 1.0f);
                }
                style.highlightActor = localActorIndex;
                style.highlightColor = style.overrideActorColor[localActorIndex]
                                        ? style.actorColors[localActorIndex]
                                        : PlayerColor(settings.colorIndex);
                style.highlightStrength = strength;
            }
            DrawWorld(world, alpha, cam, &style);
            DrawHitEffects(cam);
            if (phase == ReleasePhase::RoundOver && roundWinner >= 0) {
                DrawCrownOverhead(world, roundWinner, alpha, cam);
            }
            if (world.match.gameRule == GAME_RULE_DARK_FOREST) {
                // 回合结束时所有观察者的光圈汇聚到胜者。
                const int visionFocus =
                    (phase == ReleasePhase::RoundOver && roundWinner >= 0 &&
                     roundWinner < MAX_ACTORS)
                        ? roundWinner
                        : localActorIndex;
                DrawDarkForestOverlay(world, alpha, cam, visionFocus);
            }

            HudInfo hud{};
            hud.fps = GetFPS();
            hud.tick = world.tick;
            {
                const Actor& player = world.actors[localActorIndex];
                const bool playerAlive = (player.active != 0 && player.dead == 0);
                const bool smallBusy =
                    player.weaponThrown != 0 ||
                    (player.weaponKind == WeaponKind::Katana && player.katanaRushTicks > 0);
                hud.playerAlive = playerAlive;
                hud.smallSkillReady = playerAlive && player.skillCooldown == 0 && !smallBusy;
                hud.ultimateReady = playerAlive && player.ultimateCooldown == 0;
                hud.smallCooldown = std::max(0, player.skillCooldown);
                hud.smallCooldownTotal = std::max(1, player.weaponSkills.skillCooldownTicks);
                hud.ultimateCooldown = std::max(0, player.ultimateCooldown);
                hud.ultimateCooldownTotal = std::max(1, player.weaponSkills.ultimateCooldownTicks);
            }
            const std::string smallKeyLabel = ShortBindingLabel(settings.skillBinding);
            const std::string ultimateKeyLabel = ShortBindingLabel(settings.ultBinding);
            hud.smallSkillKeyLabel = smallKeyLabel.c_str();
            hud.ultimateKeyLabel = ultimateKeyLabel.c_str();
            DrawHud(hud, cam, s);
            if (world.match.gameRule == GAME_RULE_INVISIBLE) {
                const int nextInvisible = NextInvisibleActor(world);
                if (nextInvisible >= 0) {
                    const std::string nextName = ActorDisplayName(nextInvisible);
                    if (!nextName.empty()) {
                        std::string banner;
                        if (CurrentInvisibleActor(world) >= 0) {
                            const int secondsLeft =
                                std::max(1, (std::max(1, world.invisTicksLeft) + TICK_RATE - 1) /
                                                TICK_RATE);
                            banner = TrFormat("hud.invisible_countdown", secondsLeft,
                                              nextName.c_str());
                        } else {
                            banner = TrFormat("hud.invisible_next", nextName.c_str());
                        }
                        const float fs = 15.0f;
                        const int fsPx = std::max(1, static_cast<int>(std::lround(fs * s)));
                        const float twPx = static_cast<float>(MeasureLocalizedText(banner.c_str(), fsPx));
                        const float panelW = twPx / s + 36.0f;
                        const float panelH = 34.0f;
                        const float panelX = lw * 0.5f - panelW * 0.5f;
                        const float panelY = 12.0f;
                        DrawGlassPanel({panelX, panelY, panelW, panelH}, s,
                                       Color{22, 36, 58, 220}, Color{124, 170, 228, 230}, 0.24f,
                                       1.5f);
                        DrawTextCentered(banner.c_str(), lw * 0.5f, panelY + 9.0f, fs, kHudText,
                                         s);
                    }
                }
            }
            if (sessionMode == SessionMode::Bot) {
                DrawMatchStats(stats, settings, lw, lh, s);
            } else if (sessionMode == SessionMode::LanHost) {
                DrawLanStats(lanRoster, lanKills, lanWins, 0, lh, s);
            } else {
                DrawLanStats(lanRoster, clientMeta.kills, clientMeta.wins, localLobbySlot, lh, s);
            }

            std::string controlHint;
            if (settings.mouseControl) {
                controlHint = Tr("hint.mouse_aim");
            } else {
                controlHint = Tr("hint.move");
            }
            controlHint += ShortBindingLabel(settings.jumpBinding) + Tr("hint.charge_jump");
            if (!settings.mouseControl) {
                controlHint += Tr("hint.drop");
            }
            controlHint += ShortBindingLabel(settings.skillBinding) + Tr("hint.skill") +
                           ShortBindingLabel(settings.ultBinding) + Tr("hint.ult");
            DrawTextLeft(controlHint.c_str(), 22.0f, 18.0f, 14.0f, Color{54, 78, 112, 235}, s);
            DrawTextRight(currentMapLabel.c_str(), lw - 22.0f, 18.0f, 14.0f,
                          Color{54, 78, 112, 235}, s);

            if (phase == ReleasePhase::Countdown) {
                DrawCountdownOverlay(countdownTicks, screenH, lw, lh, s);
            } else if (phase == ReleasePhase::RoundOver) {
                DrawRoundOverBanner(roundOverTicks, lw, lh, s);
            }

            bool showPausePanel = false;
            const char* pauseHint = nullptr;
            const char* exitLabel = nullptr;
            if (sessionMode == SessionMode::LanClient) {
                const bool visible = (lanHostPaused && !clientPauseDismissed) || clientLocalPanelOpen;
                if (visible) {
                    showPausePanel = true;
                    exitLabel = Tr("pause.exit_lan");
                    pauseHint = lanHostPaused ? Tr("pause.hint_host_paused")
                                              : Tr("pause.hint_client");
                }
            } else if (paused) {
                showPausePanel = true;
                if (sessionMode == SessionMode::LanHost) {
                    exitLabel = Tr("pause.exit_lan");
                    pauseHint = Tr("pause.hint_lan_host");
                }
            }
            if (showPausePanel) {
                DrawPauseModal(ComputePauseLayout(lw, lh, weaponCount), pauseCustomize,
                               previewWorld, MakePlayerLook(settings), weapons, selectedWeapon,
                               settings, mouse, screenW, screenH, s, pauseHint, exitLabel);
            }
        }

        EndDrawing();
    }

    SetImeSuppressed(false);
    if (sessionMode == SessionMode::LanHost) {
        lan.HostSendEndSession(0);
    } else if (sessionMode == SessionMode::LanClient) {
        lan.ClientLeave();
    }
    lan.Stop();
    botHost.DestroyAll();
    if (iconTexture.id != 0) {
        UnloadTexture(iconTexture);
    }
    if (bgTexture.id != 0) {
        UnloadRenderTexture(bgTexture);
    }
    ShutdownLocalization();
    return 0;
}

} // namespace sf::front
