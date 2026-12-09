#pragma once
#include <filesystem>
#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace ll {
std::string utf8(const std::wstring &s);
std::wstring wide(const std::string &s);
std::wstring lower(std::wstring s);
std::wstring quoteArg(const std::wstring &s);
std::wstring expandPath(std::wstring s, const std::filesystem::path &base);
std::wstring hotkeyText(int key, int modifiers);
std::wstring absoluteTarget(std::wstring value, const std::filesystem::path &base);
bool scriptTarget(const std::wstring &target);
std::wstring terminalScript(const std::wstring &target, const std::wstring &arguments,
                            const std::wstring &directory, const std::wstring &shell = L"pwsh.exe");
std::wstring commandScript(const std::wstring &target, const std::wstring &command,
                           const std::wstring &directory);
std::wstring terminalArguments(const std::wstring &format, const std::wstring &shell,
                               const std::wstring &shellArgs);
std::wstring encodePowerShell(const std::wstring &script);
struct Category {
  int id = 1;
  std::wstring name = L"常用";
  int view = -1;
};
struct Item {
  int id = 0, category = 1, parent = 0;
  std::wstring name, target, arguments, directory, icon, keywords, command;
  std::string kind = "app";
  bool admin = false;
  int terminal = 0; // 0 automatic (.py/.pyw/.jar), 1 system association, 2 terminal
};
enum TextRegion { CategoryText, ItemText, SearchText, HeaderText, StatusText, TextRegionCount };
struct TextStyle {
  std::wstring face = L"Microsoft YaHei UI";
  int points = 14, color = -1, weight = FW_NORMAL;
  bool italic = false, underline = false, strikeout = false;
};
enum ThemeColor { ThemeHeader, ThemeSidebar, ThemeBody, ThemeText, ThemeSelected, ThemeHover,
                  ThemeSearchFocused, ThemeSearchIdle, ThemeCategoryText, ThemeColorCount };
struct Settings {
  int hotkey = VK_SPACE, modifiers = MOD_CONTROL, view = 0, iconSize = 32, lines = 2;
  int sidebarWidth = 164, searchDelay = 150;
  bool lockSize = false, lockPosition = false, smoothInput = true;
  std::array<TextStyle, TextRegionCount> textStyles{
      TextStyle{}, TextStyle{L"Microsoft YaHei UI", 10}, TextStyle{}, TextStyle{},
      TextStyle{L"Microsoft YaHei UI", 9}};
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT, width = 900, height = 670;
  bool hideAfter = true, hideBlur = false, doubleClick = false, topmost = false,
       startHidden = false, lockLayout = false, relative = false, fullscreenDnd = true;
  std::wstring theme, background;
  std::array<int, ThemeColorCount> themeColors{-1, -1, -1, -1, -1, -1, -1, -1, -1};
  std::wstring terminalPath, terminalShell;
  std::wstring terminalFormat = L"-w 0 new-tab %SHELL% %SHELL_ARGS%";
  int backgroundOpacity = 24;
};
struct Model {
  std::vector<Category> categories{{}};
  std::vector<Item> items;
  Settings settings;
  int nextId = 2;
  // Store positions rather than pointers: vector reallocations cannot invalidate the index.
  mutable std::unordered_map<int, size_t> itemIndex;
  mutable size_t indexedSize = size_t(-1);
  void rebuildItemIndex() const;
  Item *find(int id);
  const Item *find(int id) const;
  bool descendant(int id, int ancestor) const;
  bool move(int id, int category, int parent);
  void erase(int id);
  void sortByName(int category, int parent);
  int add(Item item);
};
std::string serialize(const Model &m);
Model deserialize(const std::string &text);
bool atomicSave(const std::filesystem::path &path, const std::string &text, std::wstring &error);
Model load(const std::filesystem::path &path, std::wstring &warning);
struct SearchResultGroup {
  int category;
  std::wstring name;
  std::vector<int> items;
};
struct SearchIndex {
  std::unordered_map<wchar_t, std::wstring> pinyin;
  void loadPinyin(const std::filesystem::path &path);
  std::vector<int> search(const Model &model, const std::wstring &query) const;
  std::vector<SearchResultGroup> searchGrouped(const Model &model, const std::wstring &query) const;
};
} // namespace ll
