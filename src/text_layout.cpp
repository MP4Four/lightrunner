#include "text_layout.hpp"
#include <algorithm>
#include <cwctype>
#include <cmath>
namespace ll {
COLORREF readableTextColor(COLORREF preferred, COLORREF background) {
  auto luminance = [](COLORREF color) {
    auto channel = [](int value) {
      double c = value / 255.0;
      return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(GetRValue(color)) + 0.7152 * channel(GetGValue(color)) +
           0.0722 * channel(GetBValue(color));
  };
  double a = luminance(preferred), b = luminance(background);
  if ((std::max(a, b) + 0.05) / (std::min(a, b) + 0.05) >= 4.5)
    return preferred;
  return b > 0.179 ? RGB(0, 0, 0) : RGB(255, 255, 255);
}
int textLineHeight(HDC dc) {
  TEXTMETRICW metric{};
  GetTextMetricsW(dc, &metric);
  return std::max(1L, metric.tmHeight + metric.tmExternalLeading);
}
static int fitText(HDC dc, const std::wstring &text, int width) {
  int fit = 0;
  SIZE size{};
  GetTextExtentExPointW(dc, text.c_str(), (int)text.size(), std::max(0, width), &fit, nullptr,
                        &size);
  if (fit > 0 && fit < (int)text.size() && IS_HIGH_SURROGATE(text[fit - 1]) &&
      IS_LOW_SURROGATE(text[fit]))
    --fit;
  return fit;
}
std::vector<std::wstring> wrapLabel(HDC dc, std::wstring text, int width, int maxLines) {
  std::vector<std::wstring> result;
  if (width <= 0 || text.empty())
    return result;
  for (auto &ch : text)
    if (ch == L'\r' || ch == L'\n' || ch == L'\t')
      ch = L' ';
  while (!text.empty()) {
    int fit = fitText(dc, text, width);
    if (fit >= (int)text.size()) {
      result.push_back(text);
      break;
    }
    if (maxLines > 0 && (int)result.size() == maxLines - 1) {
      SIZE dots{};
      GetTextExtentPoint32W(dc, L"...", 3, &dots);
      fit = fitText(dc, text, width - dots.cx);
      auto last = text.substr(0, fit);
      while (!last.empty() && iswspace(last.back()))
        last.pop_back();
      result.push_back(last + L"...");
      break;
    }
    // Prefer a word boundary, but split long filenames and CJK names when necessary.
    int count = fit;
    if (fit > 0 && !iswspace(text[fit])) {
      for (int index = fit - 1; index > 0; --index)
        if (iswspace(text[index])) {
          count = index;
          break;
        }
    }
    if (count <= 0)
      count = text.size() > 1 && IS_HIGH_SURROGATE(text[0]) && IS_LOW_SURROGATE(text[1]) ? 2 : 1;
    result.push_back(text.substr(0, count));
    text.erase(0, count);
    while (!text.empty() && iswspace(text.front()))
      text.erase(0, 1);
  }
  return result;
}
void paintLabel(HDC dc, const std::vector<std::wstring> &lines, RECT rect, bool center,
                bool verticallyCenter) {
  int saved = SaveDC(dc);
  IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
  int height = textLineHeight(dc);
  int y = rect.top;
  if (verticallyCenter)
    y += std::max(0, ((int)(rect.bottom - rect.top) - (int)lines.size() * height) / 2);
  for (auto &line : lines) {
    RECT row{rect.left, y, rect.right, y + height};
    DrawTextW(dc, line.c_str(), (int)line.size(), &row,
              DT_SINGLELINE | DT_NOPREFIX | (center ? DT_CENTER : DT_LEFT));
    y += height;
  }
  RestoreDC(dc, saved);
}
HFONT createTextFont(const TextStyle &style, int dpi) {
  return CreateFontW(-MulDiv(style.points, dpi, 72), 0, 0, 0, style.weight, style.italic,
                     style.underline, style.strikeout, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, style.face.c_str());
}
} // namespace ll
