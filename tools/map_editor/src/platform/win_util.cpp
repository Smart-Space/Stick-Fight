#include "platform/win_util.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstdlib>

namespace sf::maped {

namespace fs = std::filesystem;

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        const int fallback = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                                 static_cast<int>(text.size()), nullptr, 0);
        if (fallback <= 0) {
            return {};
        }
        std::wstring out(static_cast<std::size_t>(fallback), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), fallback);
        return out;
    }
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string WideToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

fs::path ExecutablePath() {
    std::wstring buffer(1024, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            return {};
        }
        if (len < buffer.size()) {
            buffer.resize(len);
            return fs::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::vector<std::string> CommandLineArgsUtf8() {
    std::vector<std::string> args;
    int argc = 0;
    LPWSTR* wide_args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (wide_args == nullptr) {
        return args;
    }
    args.reserve(static_cast<std::size_t>(std::max(argc, 0)));
    for (int i = 0; i < argc; ++i) {
        args.push_back(WideToUtf8(wide_args[i]));
    }
    LocalFree(wide_args);
    return args;
}

namespace {

bool IsDirectory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec) && !ec;
}

bool IsRegularFile(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec;
}

fs::path FindRootWithAssets(const fs::path& start) {
    std::error_code ec;
    fs::path cur = start;
    for (int i = 0; i < 8; ++i) {
        if (IsDirectory(cur / "assets" / "maps")) {
            return cur;
        }
        if (!cur.has_parent_path()) {
            break;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return {};
}

} // namespace

fs::path DefaultMapDir() {
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    if (!ec) {
        if (IsDirectory(cwd / "assets" / "maps")) {
            return cwd / "assets" / "maps";
        }
        if (const fs::path root = FindRootWithAssets(cwd); !root.empty()) {
            return root / "assets" / "maps";
        }
    }
    const fs::path exe = ExecutablePath();
    if (!exe.empty()) {
        const fs::path exe_dir = exe.parent_path();
        if (IsDirectory(exe_dir / "assets" / "maps")) {
            return exe_dir / "assets" / "maps";
        }
        if (const fs::path root = FindRootWithAssets(exe_dir); !root.empty()) {
            return root / "assets" / "maps";
        }
    }
    return !ec ? cwd : fs::current_path();
}

fs::path DefaultMapPath() {
    const fs::path dir = DefaultMapDir();
    const fs::path arena = dir / "arena.tmj";
    if (IsRegularFile(arena)) {
        return arena;
    }
    return dir / "arena.tmj";
}

std::optional<EditorFonts> FindEditorFonts(std::string* error) {
    std::vector<fs::path> dirs;
    wchar_t win_dir[MAX_PATH] = {};
    const UINT win_len = GetWindowsDirectoryW(win_dir, MAX_PATH);
    if (win_len > 0 && win_len < MAX_PATH) {
        dirs.emplace_back(fs::path(win_dir) / "Fonts");
    }
    if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA"); local != nullptr && *local != L'\0') {
        dirs.emplace_back(fs::path(local) / "Microsoft" / "Windows" / "Fonts");
    }
    const wchar_t* windir_env = _wgetenv(L"WINDIR");
    if (windir_env != nullptr && *windir_env != L'\0') {
        dirs.emplace_back(fs::path(windir_env) / "Fonts");
    }

    const std::array<const wchar_t*, 7> normal_names = {
        L"msyh.ttc", L"msyh.ttf", L"simhei.ttf", L"simsun.ttc", L"Deng.ttf", L"simkai.ttf", L"msjh.ttc",
    };
    const std::array<const wchar_t*, 5> bold_names = {
        L"msyhbd.ttc", L"msyhbd.ttf", L"simhei.ttf", L"msyh.ttc", L"simsun.ttc",
    };
    auto find_first = [&dirs](const auto& names) -> fs::path {
        for (const wchar_t* name : names) {
            for (const fs::path& dir : dirs) {
                const fs::path candidate = dir / name;
                if (!IsRegularFile(candidate)) {
                    continue;
                }
                std::error_code ec;
                const auto size = fs::file_size(candidate, ec);
                if (!ec && size > 4096) {
                    return candidate;
                }
            }
        }
        return {};
    };
    EditorFonts fonts;
    fonts.normal = find_first(normal_names);
    if (fonts.normal.empty()) {
        if (error != nullptr) {
            *error = "未找到可用的中文字体（Microsoft YaHei / SimHei / SimSun / DengXian）。";
        }
        return std::nullopt;
    }
    fonts.bold = find_first(bold_names);
    if (fonts.bold.empty()) {
        fonts.bold = fonts.normal;
    }
    return fonts;
}

namespace {

int MessageBoxWithFlags(const std::string& title, const std::string& message, UINT flags) {
    const std::wstring wtitle = Utf8ToWide(title);
    const std::wstring wmessage = Utf8ToWide(message);
    return MessageBoxW(GetActiveWindow(), wmessage.c_str(), wtitle.c_str(), flags | MB_TOPMOST);
}

} // namespace

void ShowError(const std::string& title, const std::string& message) {
    MessageBoxWithFlags(title, message, MB_OK | MB_ICONERROR);
}

void ShowWarning(const std::string& title, const std::string& message) {
    MessageBoxWithFlags(title, message, MB_OK | MB_ICONWARNING);
}

void ShowInfo(const std::string& title, const std::string& message) {
    MessageBoxWithFlags(title, message, MB_OK | MB_ICONINFORMATION);
}

int AskYesNoCancel(const std::string& title, const std::string& message) {
    const int result = MessageBoxWithFlags(title, message, MB_YESNOCANCEL | MB_ICONWARNING);
    if (result == IDYES) {
        return 1;
    }
    if (result == IDNO) {
        return 0;
    }
    return -1;
}

std::optional<fs::path> OpenMapDialog(const fs::path& initial_dir) {
    std::vector<wchar_t> buffer(4096, L'\0');
    const std::wstring dir = initial_dir.wstring();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = L"Tiled JSON 地图 (*.tmj;*.json)\0*.tmj;*.json\0所有文件 (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = static_cast<DWORD>(buffer.size());
    ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    ofn.lpstrTitle = L"打开 Tiled 地图";
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) {
        return std::nullopt;
    }
    return fs::path(buffer.data());
}

std::optional<fs::path> SaveMapDialog(const fs::path& initial_dir, const std::string& initial_file) {
    std::vector<wchar_t> buffer(4096, L'\0');
    if (!initial_file.empty()) {
        const std::wstring wide_file = Utf8ToWide(initial_file);
        const std::size_t copy_len = std::min(wide_file.size(), buffer.size() - 1);
        std::copy_n(wide_file.data(), copy_len, buffer.data());
    } else {
        const std::wstring default_name = L"map.tmj";
        std::copy(default_name.begin(), default_name.end(), buffer.begin());
    }
    const std::wstring dir = initial_dir.wstring();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = L"Tiled JSON 地图 (*.tmj)\0*.tmj\0所有文件 (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = static_cast<DWORD>(buffer.size());
    ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    ofn.lpstrTitle = L"另存为 Tiled 地图";
    ofn.lpstrDefExt = L"tmj";
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) {
        return std::nullopt;
    }
    return fs::path(buffer.data());
}

} // namespace sf::maped
