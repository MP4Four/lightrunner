#include "forms.hpp"
#include "platform.hpp"
#include "text_layout.hpp"
#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <ColorDlg.h>
#include <gdiplus.h>
#include <windowsx.h>

namespace {
constexpr COLORREF Ink = RGB(36, 45, 61), Muted = RGB(100, 112, 130),
                   Accent = RGB(35, 100, 210), Canvas = RGB(246, 248, 251),
                   Line = RGB(225, 230, 237);
struct Form {
  std::vector<Field> &fields;
  const std::vector<std::wstring> &pages;
  bool stacked, test, done = false, ok = false;
  int dpi, page, offset = 0, viewport = 0;
  int baseViewport = 0, bodyTop = 0, bodyLeft = 0, bodyWidth = 0, scrollbarX = 0;
  std::vector<int> previewReserves;
  HFONT font = nullptr, heading = nullptr, hintFont = nullptr;
  HWND body = nullptr, nav = nullptr, navTitle = nullptr, scrollbar = nullptr, title = nullptr, error = nullptr;
  std::vector<std::vector<HWND>> controls;
  std::vector<int> heights;
  HWND subtitle = nullptr;
  std::function<void(std::vector<Field> &, int)> onChange;
  bool ready = false, dirty = false;
  std::vector<std::wstring> initialValues;
  std::vector<ll::TextStyle> initialStyles;
  std::vector<HWND> previews;
  std::vector<HFONT> previewFonts;
  int px(int n) const { return MulDiv(n, dpi, 96); }
};
void fill(HDC dc, RECT rect, COLORREF color) {
  auto brush = CreateSolidBrush(color);
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}
void scrollTo(Form &f, int next) {
  next = std::clamp(next, 0, std::max(0, f.heights[f.page] - f.viewport));
  ScrollWindowEx(f.body, 0, f.offset - next, nullptr, nullptr, nullptr, nullptr,
                 SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
  f.offset = next;
  SetScrollPos(f.scrollbar, SB_CTL, next, TRUE);
}
void selectPage(Form &f, int page) {
  if (page < 0 || page >= (int)f.controls.size())
    return;
  scrollTo(f, 0);
  f.page = page;
  int reserved = f.previewReserves.empty() ? 0 : f.previewReserves[page];
  f.viewport = f.baseViewport - reserved;
  MoveWindow(f.body, f.bodyLeft, f.bodyTop + reserved, f.bodyWidth, f.viewport, TRUE);
  MoveWindow(f.scrollbar, f.scrollbarX, f.bodyTop + reserved, f.px(17), f.viewport, TRUE);
  for (size_t n = 0; n < f.controls.size(); ++n)
    for (auto control : f.controls[n])
      ShowWindow(control, n == (size_t)page ? SW_SHOW : SW_HIDE);
  if (!f.pages.empty()) {
    SetWindowTextW(f.title, f.pages[page].c_str());
    SendMessageW(f.nav, LB_SETCURSEL, page, 0);
  }
  SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0,
                std::max(0, f.heights[page] - 1), (UINT)f.viewport, 0};
  SetScrollInfo(f.scrollbar, SB_CTL, &si, TRUE);
  ShowWindow(f.scrollbar, f.heights[page] > f.viewport ? SW_SHOW : SW_HIDE);
  InvalidateRect(f.body, nullptr, TRUE);
}
void updateDependencies(Form &f) {
  for (size_t n = 0; n < f.fields.size(); ++n) {
    auto &field = f.fields[n];
    if (field.dependsOn < 0)
      continue;
    bool enabled = SendMessageW(f.fields[field.dependsOn].control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    EnableWindow(field.control, enabled);
    if (field.type == 3)
      EnableWindow(GetDlgItem(f.body, (int)(500 + n)), enabled);
  }
}
std::wstring fieldValue(const Field &field) {
  if (field.type == 1)
    return SendMessageW(field.control, BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0";
  if (field.type == 2)
    return std::to_wstring(SendMessageW(field.control, CB_GETCURSEL, 0, 0));
  return field.type >= 4 ? field.value : textOf(field.control);
}
bool sameStyle(const ll::TextStyle &a, const ll::TextStyle &b) {
  return a.face == b.face && a.points == b.points && a.color == b.color && a.weight == b.weight &&
         a.italic == b.italic && a.underline == b.underline && a.strikeout == b.strikeout;
}
void updateDirty(Form &f) {
  if (!f.ready || f.pages.empty()) return;
  f.dirty = false;
  for (size_t n = 0; n < f.fields.size(); ++n)
    if (fieldValue(f.fields[n]) != f.initialValues[n] ||
        (f.fields[n].type == 4 && !sameStyle(f.fields[n].style, f.initialStyles[n]))) {
      f.dirty = true;
      break;
    }
  auto save = GetDlgItem(GetParent(f.body), IDOK);
  EnableWindow(save, f.dirty);
  InvalidateRect(save, nullptr, TRUE);
  SetWindowTextW(f.subtitle, f.dirty ? L"有未保存的修改 · 配色已预览，保存后保留" : L"按需调整 · 配色修改即时预览");
}
void notifyChange(Form &f, int index) {
  if (!f.ready) return;
  if (f.onChange) f.onChange(f.fields, index);
  updateDirty(f);
  for (size_t n = 0; n < f.fields.size(); ++n) {
    const auto &field = f.fields[n];
    if (field.type == 5 || field.type == 6)
      InvalidateRect(field.control, nullptr, TRUE);
    if (field.type == 4 && n < f.previews.size() && f.previews[n])
      InvalidateRect(f.previews[n], nullptr, TRUE);
  }
}
struct LiveColorPicker {
  Form &form;
  int index;
  HWND owner;
  bool test = false, accept = false, verified = false;
  int ticks = 0;
  bool syncing = false, blackVerified = false;
};
constexpr wchar_t ColorPickerProperty[] = L"LightLauncher.LiveColorPicker";
constexpr UINT_PTR ColorPreviewTimer = 0x4c43;
void previewPickerColor(HWND dialog, LiveColorPicker &picker) {
  int channels[3]{};
  const int controls[] = {COLOR_RED, COLOR_GREEN, COLOR_BLUE};
  for (int n = 0; n < 3; ++n) {
    BOOL valid = FALSE;
    channels[n] = GetDlgItemInt(dialog, controls[n], &valid, FALSE);
    // Incomplete numeric edits are left alone until all three channels are valid.
    if (!valid || channels[n] < 0 || channels[n] > 255) return;
  }
  auto &field = picker.form.fields[picker.index];
  auto value = std::to_wstring(RGB(channels[0], channels[1], channels[2]));
  if (field.value == value) return;
  field.value = std::move(value);
  notifyChange(picker.form, picker.index);
  RedrawWindow(picker.owner, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
}
void liftBlackForHueEdit(HWND dialog) {
  BOOL valid = FALSE;
  UINT lightness = GetDlgItemInt(dialog, COLOR_LUM, &valid, FALSE);
  // Hue/saturation cannot change black while lightness is zero. Keep selecting pure
  // black intact, but give an intentional hue/saturation edit a visible starting point.
  if (valid && lightness == 0) SetDlgItemInt(dialog, COLOR_LUM, 120, FALSE);
}
LRESULT CALLBACK ColorValueProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
  auto &picker = *(LiveColorPicker *)ref;
  HWND dialog = GetParent(w);
  int id = GetDlgCtrlID(w);
  if ((id == COLOR_HUE || id == COLOR_SAT) &&
      (msg == WM_CHAR || msg == WM_PASTE || msg == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN)))
    liftBlackForHueEdit(dialog);
  auto result = DefSubclassProc(w, msg, wp, lp);
  if (!picker.syncing && (msg == WM_SETTEXT || msg == WM_CHAR || msg == WM_PASTE)) {
    picker.syncing = true;
    previewPickerColor(dialog, picker);
    picker.syncing = false;
  }
  return result;
}
UINT_PTR CALLBACK LiveColorHook(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_INITDIALOG) {
    auto choose = (CHOOSECOLORW *)lp;
    SetPropW(dialog, ColorPickerProperty, (HANDLE)choose->lCustData);
    for (int id : {COLOR_RED, COLOR_GREEN, COLOR_BLUE, COLOR_HUE, COLOR_SAT, COLOR_LUM})
      if (HWND edit = GetDlgItem(dialog, id))
        SetWindowSubclass(edit, ColorValueProc, 1, (DWORD_PTR)choose->lCustData);
    // The common dialog updates its RGB edits for palette, hue and luminance changes.
    // Sample after those native updates, including while the mouse is held down.
    SetTimer(dialog, ColorPreviewTimer, 16, nullptr);
    return 0;
  }
  auto picker = (LiveColorPicker *)GetPropW(dialog, ColorPickerProperty);
  if (!picker) return 0;
  if (msg == WM_LBUTTONDOWN || msg == WM_MOUSEMOVE && (wp & MK_LBUTTON)) {
    RECT rainbow{};
    HWND control = GetDlgItem(dialog, COLOR_RAINBOW);
    if (control && GetWindowRect(control, &rainbow)) {
      POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ClientToScreen(dialog, &point);
      if (PtInRect(&rainbow, point)) liftBlackForHueEdit(dialog);
    }
  }
  if (msg == WM_TIMER && wp == ColorPreviewTimer) {
    if (picker->test && picker->ticks++ == 0) {
      SetDlgItemInt(dialog, COLOR_RED, 0, FALSE);
      SetDlgItemInt(dialog, COLOR_GREEN, 0, FALSE);
      SetDlgItemInt(dialog, COLOR_BLUE, 0, FALSE);
      previewPickerColor(dialog, *picker);
      bool blackSelected = picker->form.fields[picker->index].value == L"0";
      liftBlackForHueEdit(dialog);
      SetDlgItemInt(dialog, COLOR_HUE, 80, FALSE);
      SetDlgItemInt(dialog, COLOR_SAT, 240, FALSE);
      previewPickerColor(dialog, *picker);
      picker->blackVerified = blackSelected && picker->form.fields[picker->index].value != L"0";
      SetDlgItemInt(dialog, COLOR_RED, 18, FALSE);
      SetDlgItemInt(dialog, COLOR_GREEN, 52, FALSE);
      SetDlgItemInt(dialog, COLOR_BLUE, 86, FALSE);
    }
    previewPickerColor(dialog, *picker);
    if (picker->test) {
      picker->verified = picker->blackVerified && picker->form.fields[picker->index].value == std::to_wstring(RGB(18, 52, 86)) &&
                         picker->form.dirty && IsWindow(dialog);
      PostMessageW(dialog, WM_COMMAND, picker->accept ? IDOK : IDCANCEL, 0);
    }
  }
  if (msg == WM_COMMAND && LOWORD(wp) == IDOK)
    previewPickerColor(dialog, *picker);
  if (msg == WM_DESTROY) {
    KillTimer(dialog, ColorPreviewTimer);
    RemovePropW(dialog, ColorPickerProperty);
  }
  return 0;
}
bool pickColor(Form &form, int index, HWND owner, bool test = false, bool accept = false) {
  static COLORREF custom[16]{RGB(0, 0, 0), RGB(255, 255, 255), RGB(231, 231, 231), RGB(55, 55, 55),
      RGB(66, 133, 205), RGB(35, 100, 210), RGB(228, 237, 253), RGB(241, 241, 241),
      RGB(220, 70, 70), RGB(235, 150, 55), RGB(235, 200, 75), RGB(70, 150, 100),
      RGB(60, 170, 180), RGB(115, 90, 180), RGB(200, 100, 150), RGB(140, 100, 75)};
  auto original = form.fields[index].value;
  LiveColorPicker picker{form, index, owner, test, accept};
  CHOOSECOLORW choose{sizeof(choose)};
  choose.hwndOwner = owner;
  choose.rgbResult = (COLORREF)std::stoul(original);
  choose.lpCustColors = custom;
  choose.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ENABLEHOOK;
  choose.lpfnHook = LiveColorHook;
  choose.lCustData = (LPARAM)&picker;
  bool accepted = ChooseColorW(&choose) != FALSE;
  // The RGB preview is the active edited color; selecting/adding a custom swatch
  // must never replace it with the swatch's older stored value on confirmation.
  if (!accepted) form.fields[index].value = original;
  notifyChange(form, index);
  return !test || (picker.verified && accepted == accept);
}
void updatePreview(Form &f, size_t n) {
  if (n >= f.previews.size() || !f.previews[n]) return;
  if (f.previewFonts[n]) DeleteObject(f.previewFonts[n]);
  f.previewFonts[n] = ll::createTextFont(f.fields[n].style, f.dpi);
  InvalidateRect(f.previews[n], nullptr, TRUE);
}
void reveal(Form &f, HWND control) {
  RECT rect{};
  GetWindowRect(control, &rect);
  MapWindowPoints(nullptr, f.body, (POINT *)&rect, 2);
  int delta = rect.top < 0 ? rect.top - f.px(30)
      : rect.bottom > f.viewport ? rect.bottom - f.viewport + f.px(12) : 0;
  if (delta)
    scrollTo(f, f.offset + delta);
}
LRESULT CALLBACK ControlProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
  auto &f = *(Form *)data;
  if (msg == WM_SETFOCUS)
    reveal(f, w);
  if (msg == WM_MOUSEWHEEL && !(GetWindowLongPtrW(w, GWL_STYLE) & ES_MULTILINE))
    return SendMessageW(GetParent(f.body), msg, wp, lp);
  return DefSubclassProc(w, msg, wp, lp);
}
LRESULT CALLBACK BodyProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
  if (msg == WM_COMMAND || msg == WM_MOUSEWHEEL || msg == WM_CTLCOLORSTATIC ||
      msg == WM_CTLCOLORBTN || msg == WM_CTLCOLOREDIT || msg == WM_DRAWITEM)
    return SendMessageW(GetParent(w), msg, wp, lp);
  return DefSubclassProc(w, msg, wp, lp);
}
bool collect(Form &f) {
  for (auto &field : f.fields) {
    if (field.type == 1)
      field.value = SendMessageW(field.control, BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0";
    else if (field.type == 2)
      field.value = std::to_wstring(SendMessageW(field.control, CB_GETCURSEL, 0, 0));
    else if (field.type < 4)
      field.value = textOf(field.control);
  }
  for (auto &field : f.fields) {
    if (!IsWindowEnabled(field.control))
      continue;
    std::wstring error;
    if (field.required && field.value.find_first_not_of(L" \t\r\n") == std::wstring::npos)
      error = L"请填写" + field.label;
    if (field.range) {
      try {
        size_t end = 0;
        int value = std::stoi(field.value, &end);
        if (end != field.value.size() || value < field.range->first || value > field.range->second)
          throw std::invalid_argument("range");
      } catch (...) {
        error = field.label + L"：请输入 " + std::to_wstring(field.range->first) + L"–" +
                std::to_wstring(field.range->second);
      }
    }
    for (auto &token : field.requiredTokens)
      if (field.value.find(token) == std::wstring::npos)
        error = L"请保留参数中的 " + token;
    if (!error.empty()) {
      selectPage(f, field.page);
      SetWindowTextW(f.error, error.c_str());
      SetFocus(field.control);
      SendMessageW(field.control, EM_SETSEL, 0, -1);
      return false;
    }
  }
  SetWindowTextW(f.error, L"");
  return true;
}
LRESULT CALLBACK FormProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  auto f = (Form *)GetWindowLongPtrW(w, GWLP_USERDATA);
  if (msg == WM_NCCREATE) {
    f = (Form *)((CREATESTRUCT *)lp)->lpCreateParams;
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)f);
  }
  if (!f)
    return DefWindowProcW(w, msg, wp, lp);
  auto px = [&](int n) { return f->px(n); };
  switch (msg) {
  case WM_CREATE: {
    RECT client{};
    GetClientRect(w, &client);
    int navWidth = f->pages.empty() ? 0 : px(156);
    int headerHeight = px(78), footerHeight = px(70);
    f->viewport = client.bottom - headerHeight - footerHeight;
    f->baseViewport = f->viewport;
    f->bodyTop = headerHeight; f->bodyLeft = navWidth;
    f->bodyWidth = client.right - navWidth - px(18); f->scrollbarX = client.right - px(17);
    auto label = [&](HWND parent, const std::wstring &text, int x, int y, int width, int height, HFONT font) {
      HWND control = CreateWindowW(L"STATIC", text.c_str(), WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
          x, y, width, height, parent, nullptr, nullptr, nullptr);
      SendMessageW(control, WM_SETFONT, (WPARAM)font, TRUE);
      return control;
    };
    f->title = label(w, textOf(w), navWidth + px(24), px(15), client.right - navWidth - px(48), px(28), f->heading);
    f->subtitle = label(w, f->pages.empty() ? L"填写后保存，取消可放弃本次修改。" : L"按需调整 · 保存后统一生效",
          navWidth + px(24), px(46), client.right - navWidth - px(48), px(22), f->hintFont);
    if (!f->pages.empty()) {
      f->navTitle = label(w, L"设置", px(20), px(20), px(116), px(28), f->heading);
      f->nav = CreateWindowExW(0, L"LISTBOX", L"设置分类", WS_CHILD | WS_VISIBLE | WS_TABSTOP |
          LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
          px(10), headerHeight, navWidth - px(20), px(46 * (int)f->pages.size()), w, (HMENU)50, nullptr, nullptr);
      SendMessageW(f->nav, LB_SETITEMHEIGHT, 0, px(46));
      SendMessageW(f->nav, WM_SETFONT, (WPARAM)f->font, FALSE);
      for (auto &page : f->pages)
        SendMessageW(f->nav, LB_ADDSTRING, 0, (LPARAM)page.c_str());
    }
    f->body = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        navWidth, headerHeight, client.right - navWidth - px(18), f->viewport, w, nullptr, nullptr, nullptr);
    SetWindowSubclass(f->body, BodyProc, 1, 0);
    f->scrollbar = CreateWindowW(L"SCROLLBAR", L"", WS_CHILD | SBS_VERT,
        client.right - px(17), headerHeight, px(17), f->viewport, w, (HMENU)51, nullptr, nullptr);
    f->previews.resize(f->fields.size());
    f->previewFonts.resize(f->fields.size());
    for (const auto &field : f->fields) {
      f->initialValues.push_back(field.value);
      f->initialStyles.push_back(field.style);
    }
    f->controls.resize(std::max(size_t(1), f->pages.size()));
    f->heights.resize(f->controls.size(), px(10));
    f->previewReserves.resize(f->controls.size());
    int bodyWidth = client.right - navWidth - px(18), left = px(24), right = bodyWidth - px(24);
    HDC dc = GetDC(w);
    auto oldFont = SelectObject(dc, f->hintFont);
    for (size_t n = 0; n < f->fields.size(); ++n) {
      auto &field = f->fields[n];
      int &y = f->heights[field.page];
      auto &controls = f->controls[field.page];
      if (field.type == 6) {
        int previewHeight = std::min(px(150), std::max(px(70), f->baseViewport / 3));
        field.control = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
            navWidth + left, headerHeight + px(8), right - left, previewHeight, w,
            (HMENU)(900 + n), nullptr, nullptr);
        controls.push_back(field.control);
        f->previewReserves[field.page] = previewHeight + px(20);
        continue;
      }
      if (!field.section.empty()) {
        if (y > px(10)) y += px(12);
        controls.push_back(label(f->body, field.section, left, y, right - left, px(26), f->heading));
        y += px(38);
      }
      bool multiline = f->stacked && n > 0 && (field.type == 0 || field.type == 3);
      int controlHeight = px(field.type == 6 ? 150 : multiline ? 64 : 34);
      int controlLeft = f->stacked ? left : left + px(134);
      if (field.type == 1 || field.type == 6)
        controlLeft = left;
      else {
        controls.push_back(label(f->body, field.label, left, y + px(f->stacked ? 0 : 6),
                                 f->stacked ? right - left : px(130), px(26), f->font));
        if (f->stacked) y += px(30);
      }
      int controlWidth = right - controlLeft;
      DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
      if (field.type == 1) {
        field.control = CreateWindowW(L"BUTTON", field.label.c_str(), style | BS_AUTOCHECKBOX,
            controlLeft, y, controlWidth, controlHeight, f->body, (HMENU)(100 + n), nullptr, nullptr);
        SendMessageW(field.control, BM_SETCHECK, field.value == L"1" ? BST_CHECKED : BST_UNCHECKED, 0);
      } else if (field.type == 2) {
        field.control = CreateWindowW(L"COMBOBOX", L"", style | CBS_DROPDOWNLIST | WS_VSCROLL,
            controlLeft, y, controlWidth, px(280), f->body, (HMENU)(100 + n), nullptr, nullptr);
        for (auto &choice : field.choices)
          SendMessageW(field.control, CB_ADDSTRING, 0, (LPARAM)choice.c_str());
        SendMessageW(field.control, CB_SETCURSEL, std::stoi(field.value), 0);
      } else if (field.type == 4 || field.type == 5 || field.type == 7) {
        field.control = CreateWindowW(L"BUTTON", field.value.c_str(),
            style | (field.type == 5 ? BS_OWNERDRAW : 0),
            controlLeft, y, controlWidth, controlHeight, f->body, (HMENU)(500 + n), nullptr, nullptr);
      } else {
        field.control = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", field.value.c_str(), style |
            (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL : ES_AUTOHSCROLL),
            controlLeft, y, controlWidth - (field.type == 3 ? px(72) : 0), controlHeight,
            f->body, (HMENU)(100 + n), nullptr, nullptr);
        if (field.type == 3) {
          auto button = CreateWindowW(L"BUTTON", L"浏览…", style, right - px(64), y, px(64),
              px(34), f->body, (HMENU)(500 + n), nullptr, nullptr);
          SendMessageW(button, WM_SETFONT, (WPARAM)f->font, TRUE);
          SetWindowSubclass(button, ControlProc, 1, (DWORD_PTR)f);
          controls.push_back(button);
        }
      }
      SendMessageW(field.control, WM_SETFONT, (WPARAM)f->font, TRUE);
      SetWindowSubclass(field.control, ControlProc, 1, (DWORD_PTR)f);
      controls.push_back(field.control);
      y += controlHeight;
      if (field.type == 4) {
        // A dedicated sample uses the draft style; the main window changes only after Save.
        int sampleHeight = px(52);
        f->previews[n] = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
            controlLeft, y + px(6), controlWidth, sampleHeight, f->body,
            (HMENU)(700 + n), nullptr, nullptr);
        controls.push_back(f->previews[n]);
        updatePreview(*f, n);
        y += sampleHeight + px(12);
      }
      if (!field.hint.empty()) {
        RECT text{0, 0, right - left, 0};
        DrawTextW(dc, field.hint.c_str(), -1, &text, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        int h = text.bottom + px(2);
        controls.push_back(label(f->body, field.hint, left, y + px(4), right - left, h, f->hintFont));
        y += h + px(6);
      }
      y += px(14);
    }
    SelectObject(dc, oldFont);
    ReleaseDC(w, dc);
    for (auto &height : f->heights) height += px(10);
    f->error = label(w, L"", px(24), client.bottom - px(54), client.right - px(250), px(44), f->hintFont);
    auto ok = CreateWindowW(L"BUTTON", L"保存", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        client.right - px(214), client.bottom - px(52), px(90), px(34), w, (HMENU)IDOK, nullptr, nullptr);
    auto cancel = CreateWindowW(L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        client.right - px(112), client.bottom - px(52), px(90), px(34), w, (HMENU)IDCANCEL, nullptr, nullptr);
    SendMessageW(ok, WM_SETFONT, (WPARAM)f->font, TRUE);
    SendMessageW(cancel, WM_SETFONT, (WPARAM)f->font, TRUE);
    selectPage(*f, f->page);
    updateDependencies(*f);
    f->ready = true;
    updateDirty(*f);
    return 0;
  }
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLORBTN:
  case WM_CTLCOLOREDIT: {
    HDC dc = (HDC)wp;
    SetTextColor(dc, (HWND)lp == f->error ? RGB(183, 41, 47) :
        (HFONT)SendMessageW((HWND)lp, WM_GETFONT, 0, 0) == f->hintFont ? Muted : Ink);
    COLORREF backgroundColor = (HWND)lp == f->navTitle ? Canvas : RGB(255, 255, 255);
    SetBkColor(dc, backgroundColor);
    SetDCBrushColor(dc, backgroundColor);
    return (LRESULT)GetStockObject(DC_BRUSH);
  }
  case WM_ERASEBKGND: {
    RECT rect{};
    GetClientRect(w, &rect);
    fill((HDC)wp, rect, RGB(255, 255, 255));
    if (f->nav)
      fill((HDC)wp, {0, 0, f->px(156), rect.bottom - f->px(70)}, Canvas);
    fill((HDC)wp, {0, rect.bottom - f->px(70), rect.right, rect.bottom - f->px(70) + 1}, Line);
    return 1;
  }
  case WM_MEASUREITEM:
    ((MEASUREITEMSTRUCT *)lp)->itemHeight = px(46);
    return TRUE;
  case WM_DRAWITEM: {
    auto draw = (DRAWITEMSTRUCT *)lp;
    RECT rect = draw->rcItem;
    HDC dc = draw->hDC;
    auto old = SelectObject(dc, f->font);
    SetBkMode(dc, TRANSPARENT);
    if (draw->CtlID >= 900 && draw->CtlID < 900 + f->fields.size()) {
      auto &field = f->fields[draw->CtlID - 900];
      if (field.paintPreview) field.paintPreview(dc, rect);
    } else if (draw->CtlID >= 500 && draw->CtlID < 500 + f->fields.size() &&
               f->fields[draw->CtlID - 500].type == 5) {
      auto &field = f->fields[draw->CtlID - 500];
      COLORREF color = (COLORREF)std::stoul(field.value);
      fill(dc, rect, draw->itemState & ODS_SELECTED ? RGB(228, 237, 253) : Canvas);
      RECT swatch{rect.left + px(10), rect.top + px(6), rect.left + px(48), rect.bottom - px(6)};
      fill(dc, swatch, color);
      FrameRect(dc, &swatch, (HBRUSH)GetStockObject(GRAY_BRUSH));
      wchar_t text[80]{};
      swprintf_s(text, L"#%02X%02X%02X    RGB(%u, %u, %u)",
                 GetRValue(color), GetGValue(color), GetBValue(color),
                 GetRValue(color), GetGValue(color), GetBValue(color));
      rect.left += px(60);
      SetTextColor(dc, Ink);
      DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    } else if (draw->CtlID >= 700 && draw->CtlID < 700 + f->fields.size()) {
      size_t n = draw->CtlID - 700;
      const auto &field = f->fields[n];
      COLORREF background = field.previewBackground;
      fill(dc, rect, background);
      SelectObject(dc, f->previewFonts[n]);
      COLORREF text = field.style.color < 0 ? field.inheritedColor : field.style.color;
      SetTextColor(dc, field.searchPreview ? ll::readableTextColor(text, background) : text);
      rect.left += px(10); rect.right -= px(10);
      DrawTextW(dc, L"Aa 预览文字 · Light Launcher", -1, &rect,
                DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else if (draw->CtlID == 50 && draw->itemID != (UINT)-1) {
      fill(dc, rect, Canvas);
      InflateRect(&rect, -px(2), -px(4));
      bool selected = draw->itemState & ODS_SELECTED;
      if (selected) {
        fill(dc, rect, RGB(228, 237, 253));
        fill(dc, {rect.left, rect.top + px(8), rect.left + px(3), rect.bottom - px(8)}, Accent);
      }
      SetTextColor(dc, selected ? Accent : Ink);
      rect.left += px(14);
      DrawTextW(dc, f->pages[draw->itemID].c_str(), -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    } else if (draw->CtlID == IDOK) {
      fill(dc, rect, draw->itemState & ODS_DISABLED ? RGB(170, 183, 202) :
                     draw->itemState & ODS_SELECTED ? RGB(25, 75, 166) : Accent);
      SetTextColor(dc, RGB(255, 255, 255));
      DrawTextW(dc, L"保存", -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    }
    // 分类导航用选中底色和左侧色条标识当前页，不额外绘制焦点框。
    if (draw->CtlID != 50 && (draw->itemState & ODS_FOCUS)) {
      InflateRect(&rect, -px(3), -px(3));
      DrawFocusRect(dc, &rect);
    }
    SelectObject(dc, old);
    return TRUE;
  }
  case WM_MOUSEWHEEL:
    scrollTo(*f, f->offset - GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * px(60));
    return 0;
  case WM_VSCROLL: {
    int next = f->offset;
    SCROLLINFO si{sizeof(si), SIF_TRACKPOS};
    GetScrollInfo(f->scrollbar, SB_CTL, &si);
    switch (LOWORD(wp)) {
    case SB_LINEUP: next -= px(36); break;
    case SB_LINEDOWN: next += px(36); break;
    case SB_PAGEUP: next -= f->viewport; break;
    case SB_PAGEDOWN: next += f->viewport; break;
    case SB_THUMBTRACK: next = si.nTrackPos; break;
    }
    scrollTo(*f, next);
    return 0;
  }
  case WM_COMMAND: {
    int id = LOWORD(wp);
    if (id == 50 && HIWORD(wp) == LBN_SELCHANGE) {
      selectPage(*f, (int)SendMessageW(f->nav, LB_GETCURSEL, 0, 0));
      return 0;
    }
    if (HIWORD(wp) == BN_CLICKED) updateDependencies(*f);
    if (id >= 100 && id < 100 + (int)f->fields.size() &&
        (HIWORD(wp) == EN_CHANGE || HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == BN_CLICKED))
      notifyChange(*f, id - 100);
    if (id >= 500 && id < 500 + (int)f->fields.size()) {
      auto &field = f->fields[id - 500];
      if (field.type == 5) {
        pickColor(*f, id - 500, w);
      } else if (field.type == 7) {
        // Actions are handled by the settings callback without editing their label.
      } else if (field.type == 4) {
        LOGFONTW lf{};
        lf.lfHeight = -MulDiv(field.style.points, f->dpi, 72);
        lf.lfWeight = field.style.weight;
        lf.lfItalic = field.style.italic;
        lf.lfUnderline = field.style.underline;
        lf.lfStrikeOut = field.style.strikeout;
        wcsncpy_s(lf.lfFaceName, field.style.face.c_str(), _TRUNCATE);
        CHOOSEFONTW choose{sizeof(choose)};
        choose.hwndOwner = w;
        choose.lpLogFont = &lf;
        choose.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_EFFECTS | CF_LIMITSIZE;
        choose.nSizeMin = 8;
        choose.nSizeMax = 24;
        choose.rgbColors = field.style.color < 0 ? field.inheritedColor : field.style.color;
        if (ChooseFontW(&choose)) {
          field.style = {lf.lfFaceName, std::clamp(choose.iPointSize / 10, 8, 24),
                         (int)choose.rgbColors, lf.lfWeight, lf.lfItalic != 0,
                         lf.lfUnderline != 0, lf.lfStrikeOut != 0};
          field.value = field.style.face + L" · " + std::to_wstring(field.style.points) + L" pt";
          SetWindowTextW(field.control, field.value.c_str());
          updatePreview(*f, id - 500);
        }
      } else {
        auto path = ll::browse(w, field.imagePicker);
        if (!path.empty()) SetWindowTextW(field.control, path.c_str());
      }
      notifyChange(*f, id - 500);
      return 0;
    }
    if (id == IDOK) {
      if (!f->pages.empty() && !f->dirty && !f->test) return 0;
      if (collect(*f)) f->ok = f->done = true;
      return 0;
    }
    if (id == IDCANCEL) { f->done = true; return 0; }
    break;
  }
  case WM_CLOSE: f->done = true; return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}
void captureForm(HWND w, const std::wstring &filename) {
  UpdateWindow(w);
  RECT rect{};
  GetWindowRect(w, &rect);
  HDC dc = GetWindowDC(w), mem = CreateCompatibleDC(dc);
  HBITMAP bitmap = CreateCompatibleBitmap(dc, rect.right - rect.left, rect.bottom - rect.top);
  auto old = SelectObject(mem, bitmap);
  PrintWindow(w, mem, 0);
  SelectObject(mem, old);
  Gdiplus::Bitmap image(bitmap, nullptr);
  CLSID png{0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
  image.Save((std::filesystem::path(ll::executablePath()).parent_path() / filename).c_str(), &png);
  DeleteObject(bitmap);
  DeleteDC(mem);
  ReleaseDC(w, dc);
}
} // namespace

std::wstring textOf(HWND w) {
  int count = GetWindowTextLengthW(w);
  std::wstring text(count + 1, 0);
  GetWindowTextW(w, text.data(), count + 1);
  text.resize(count);
  return text;
}
bool form(HWND owner, HFONT, const std::wstring &title, std::vector<Field> &fields,
          bool stacked, bool test, const std::vector<std::wstring> &pages, int initialPage,
          std::function<void(std::vector<Field> &, int)> onChange) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = FormProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"LightLauncher.Form";
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&cls);
    registered = true;
  }
  Form f{fields, pages, stacked, test, false, false, (int)GetDpiForWindow(owner),
          std::clamp(initialPage, 0, std::max(0, (int)pages.size() - 1))};
  f.onChange = std::move(onChange);
  auto makeFont = [&](int size, int weight) {
    return CreateFontW(-MulDiv(size, f.dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH, L"Microsoft YaHei UI");
  };
  f.font = makeFont(10, FW_NORMAL);
  f.heading = makeFont(12, FW_SEMIBOLD);
  f.hintFont = makeFont(9, FW_NORMAL);
  MONITORINFO monitor{sizeof(monitor)};
  GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
  int height = pages.empty() ? (stacked ? 760 : 190 + (int)fields.size() * 48) : 660;
  RECT rect{0, 0, f.px(pages.empty() ? (stacked ? 700 : 580) : 800), f.px(height)};
  rect.right = std::min(rect.right, monitor.rcWork.right - monitor.rcWork.left - f.px(40));
  rect.bottom = std::min(rect.bottom, monitor.rcWork.bottom - monitor.rcWork.top - f.px(90));
  DWORD style = WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
  AdjustWindowRectExForDpi(&rect, style, 0, WS_EX_DLGMODALFRAME, f.dpi);
  RECT ownerRect{};
  GetWindowRect(owner, &ownerRect);
  int width = rect.right - rect.left;
  height = rect.bottom - rect.top;
  EnableWindow(owner, FALSE);
  HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"LightLauncher.Form",
      title.c_str(), style,
      std::clamp(ownerRect.left + (ownerRect.right - ownerRect.left - width) / 2,
                 monitor.rcWork.left, std::max(monitor.rcWork.left, monitor.rcWork.right - width)),
      std::clamp(ownerRect.top + f.px(35), monitor.rcWork.top,
                 std::max(monitor.rcWork.top, monitor.rcWork.bottom - height)),
      width, height, owner, nullptr, GetModuleHandleW(nullptr), &f);
  if (w) {
    ShowWindow(w, SW_SHOW);
    for (auto &field : fields)
      if (field.page == f.page && IsWindowEnabled(field.control)) { SetFocus(field.control); break; }
    if (test) {
      bool passed = true;
      RECT footer{}, after{};
      GetWindowRect(GetDlgItem(w, IDOK), &footer);
      if (pages.empty()) {
        RECT input{};
        GetWindowRect(fields[1].control, &input);
        passed = input.right - input.left >= f.px(500) && input.bottom - input.top >= f.px(60);
        captureForm(w, L"smoke-edit-preview.png");
        SendMessageW(w, WM_VSCROLL, SB_PAGEDOWN, 0);
        GetWindowRect(GetDlgItem(w, IDOK), &after);
        passed &= f.offset > 0 && EqualRect(&footer, &after);
        SetFocus(fields.back().control);
        captureForm(w, L"smoke-edit-bottom.png");
      } else {
        passed &= !f.dirty && !IsWindowEnabled(GetDlgItem(w, IDOK));
        for (size_t n = 0; n < fields.size(); ++n) {
          auto &field = fields[n];
          if (field.type == 1) {
            auto original = SendMessageW(field.control, BM_GETCHECK, 0, 0);
            SendMessageW(field.control, BM_SETCHECK,
                         original == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
            updateDirty(f);
            passed &= f.dirty && IsWindowEnabled(GetDlgItem(w, IDOK));
            SendMessageW(field.control, BM_SETCHECK, original, 0);
            updateDirty(f);
            passed &= !f.dirty && !IsWindowEnabled(GetDlgItem(w, IDOK));
          }
          if (field.type == 5) {
            auto original = field.value;
            if (field.label == L"标题与状态栏") {
              passed &= pickColor(f, (int)n, w, true, false);
              passed &= field.value == original && !f.dirty;
              passed &= pickColor(f, (int)n, w, true, true);
              passed &= field.value == std::to_wstring(RGB(18, 52, 86)) && f.dirty;
              field.value = original;
              notifyChange(f, (int)n);
            }
            field.value = std::to_wstring(RGB(18, 52, 86));
            notifyChange(f, (int)n);
            passed &= f.dirty && IsWindowEnabled(GetDlgItem(w, IDOK));
            field.value = original;
            notifyChange(f, (int)n);
            passed &= !f.dirty;
          }
          if (field.type == 4) {
            auto original = field.style;
            field.style.points = original.points == 24 ? 23 : original.points + 1;
            field.style.color = RGB(10, 70, 120);
            updatePreview(f, n);
            updateDirty(f);
            LOGFONTW sample{};
            GetObjectW(f.previewFonts[n], sizeof(sample), &sample);
            passed &= f.dirty && f.previews[n] &&
                      sample.lfHeight == -MulDiv(field.style.points, f.dpi, 72);
            field.style = original;
            updatePreview(f, n);
            updateDirty(f);
            passed &= !f.dirty;
          }
        }
        for (int page = 0; page < (int)pages.size(); ++page) {
          SendMessageW(f.nav, LB_SETCURSEL, page, 0);
          SendMessageW(w, WM_COMMAND, MAKEWPARAM(50, LBN_SELCHANGE), (LPARAM)f.nav);
          passed &= f.page == page;
          for (auto &field : fields)
            passed &= (IsWindowVisible(field.control) != FALSE) == (field.page == page);
          captureForm(w, L"smoke-settings-" + std::to_wstring(page) + L".png");
          RECT pinnedBefore{};
          HWND pinned = nullptr;
          for (const auto &field : fields)
            if (field.page == page && field.type == 6) {
              pinned = field.control;
              GetWindowRect(pinned, &pinnedBefore);
            }
          scrollTo(f, f.heights[page]);
          if (pinned) {
            RECT pinnedAfter{};
            GetWindowRect(pinned, &pinnedAfter);
            passed &= EqualRect(&pinnedBefore, &pinnedAfter) != FALSE;
            captureForm(w, L"smoke-settings-colors-bottom.png");
          }
          GetWindowRect(GetDlgItem(w, IDOK), &after);
          passed &= EqualRect(&footer, &after) != FALSE;
        }
        for (auto &field : fields) {
          if (field.dependsOn >= 0) {
            auto control = fields[field.dependsOn].control;
            auto previous = SendMessageW(control, BM_GETCHECK, 0, 0);
            SendMessageW(control, BM_SETCHECK, BST_UNCHECKED, 0);
            updateDependencies(f);
            passed &= !IsWindowEnabled(field.control);
            SendMessageW(control, BM_SETCHECK, BST_CHECKED, 0);
            updateDependencies(f);
            passed &= IsWindowEnabled(field.control) != FALSE;
            SendMessageW(control, BM_SETCHECK, previous, 0);
            updateDependencies(f);
          }
          if (field.range && IsWindowEnabled(field.control)) {
            auto previous = textOf(field.control);
            SetWindowTextW(field.control, L"invalid");
            SendMessageW(w, WM_COMMAND, IDOK, 0);
            passed &= !f.done && f.page == field.page && !textOf(f.error).empty();
            SetWindowTextW(field.control, previous.c_str());
          }
        }
      }
      SendMessageW(w, WM_COMMAND, IDOK, 0);
      f.ok &= passed;
      f.done = true;
    }
    MSG msg{};
    while (!f.done) {
      int result = GetMessageW(&msg, nullptr, 0, 0);
      if (result <= 0) {
        if (result == 0) PostQuitMessage((int)msg.wParam);
        break;
      }
      if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
        f.done = true;
        continue;
      }
      if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
        if (GetFocus() == f.nav) {
          for (auto &field : fields)
            if (field.page == f.page && IsWindowEnabled(field.control)) { SetFocus(field.control); break; }
          continue;
        }
        wchar_t name[32]{};
        GetClassNameW(GetFocus(), name, 32);
        if (!wcscmp(name, L"Button")) {
          SendMessageW(GetFocus(), BM_CLICK, 0, 0);
          continue;
        }
        // Enter activates focused buttons and commits an open choice list normally.
        if (wcscmp(name, L"Button") &&
            !(wcscmp(name, L"ComboBox") == 0 && SendMessageW(GetFocus(), CB_GETDROPPEDSTATE, 0, 0))) {
          SendMessageW(w, WM_COMMAND, IDOK, 0);
          continue;
        }
      }
      if (!IsDialogMessageW(w, &msg)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }
    DestroyWindow(w);
  }
  EnableWindow(owner, TRUE);
  SetForegroundWindow(owner);
  for (auto previewFont : f.previewFonts)
    if (previewFont) DeleteObject(previewFont);
  DeleteObject(f.font);
  DeleteObject(f.heading);
  DeleteObject(f.hintFont);
  return f.ok;
}
