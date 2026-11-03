#pragma once
#include "model.hpp"
namespace ll {
int textLineHeight(HDC dc);
// maxLines == 0 means unlimited. Truncated final lines always end with three dots.
std::vector<std::wstring> wrapLabel(HDC dc, std::wstring text, int width, int maxLines = 0);
void paintLabel(HDC dc, const std::vector<std::wstring> &lines, RECT rect, bool center,
                bool verticallyCenter = true);
HFONT createTextFont(const TextStyle &style, int dpi);
} // namespace ll
