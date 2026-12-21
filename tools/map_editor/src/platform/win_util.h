#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sf::maped {

std::wstring Utf8ToWide(std::string_view text);
std::string WideToUtf8(std::wstring_view text);

std::filesystem::path ExecutablePath();
std::vector<std::string> CommandLineArgsUtf8();
std::filesystem::path DefaultMapDir();
std::filesystem::path DefaultMapPath();

struct EditorFonts {
    std::filesystem::path normal;
    std::filesystem::path bold;
};
std::optional<EditorFonts> FindEditorFonts(std::string* error = nullptr);

void ShowError(const std::string& title, const std::string& message);
void ShowWarning(const std::string& title, const std::string& message);
void ShowInfo(const std::string& title, const std::string& message);
// 返回 1=是，0=否，-1=取消（与 Windows IDYES/IDNO/IDCANCEL 对应）。
int AskYesNoCancel(const std::string& title, const std::string& message);

std::optional<std::filesystem::path> OpenMapDialog(const std::filesystem::path& initial_dir);
std::optional<std::filesystem::path> SaveMapDialog(const std::filesystem::path& initial_dir,
                                                   const std::string& initial_file);

} // namespace sf::maped
