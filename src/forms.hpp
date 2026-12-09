#pragma once
#include "model.hpp"
#include <functional>

struct Field {
  std::wstring label, value;
  int type = 0; // text, checkbox, choice, path, font, color, preview, action
  std::vector<std::wstring> choices;
  HWND control = nullptr;
  ll::TextStyle style;
  COLORREF inheritedColor = RGB(87, 87, 87), previewBackground = RGB(246, 248, 251);
  bool searchPreview = false;
  std::function<void(HDC, RECT)> paintPreview;
  std::wstring section, hint;
  int page = 0, dependsOn = -1;
  bool required = false, imagePicker = false;
  std::optional<std::pair<int, int>> range;
  std::vector<std::wstring> requiredTokens;
};
std::wstring textOf(HWND window);
bool form(HWND owner, HFONT font, const std::wstring &title, std::vector<Field> &fields,
          bool stacked = false, bool test = false,
          const std::vector<std::wstring> &pages = {}, int initialPage = 0,
          std::function<void(std::vector<Field> &, int)> onChange = {});
