#include "json.hpp"
#include "forms.hpp"
#include "platform.hpp"
#include "text_layout.hpp"
#include <commdlg.h>
#include <algorithm>
#include <commctrl.h>
#include <dwmapi.h>
#include <fstream>
#include <gdiplus.h>
#include <map>
#include <tuple>
#include <memory>
#include <objbase.h>
#include <objidl.h>
#include <set>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windowsx.h>

using namespace ll;
namespace fs = std::filesystem;
constexpr wchar_t ClassName[] = L"LightLauncher.Main.v1";
constexpr UINT_PTR QuitTimer = 3;
constexpr UINT QuitTimeoutMs = 3000;
int scaled(int n, int dpi) { return MulDiv(n, dpi, 96); }
COLORREF mixColor(COLORREF a, COLORREF b, int shareOfA) {
  shareOfA = std::clamp(shareOfA, 0, 100);
  auto channel = [&](int x, int y) { return (x * shareOfA + y * (100 - shareOfA)) / 100; };
  return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)),
             channel(GetBValue(a), GetBValue(b)));
}
void fillSolid(HDC dc, RECT r, COLORREF color) {
  HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &r, brush);
  DeleteObject(brush);
}
// 拖动时跟随鼠标的半透明浮层内容，由拖动源写入，浮层窗口只负责绘制。
struct GhostState {
  HICON icon = nullptr;
  bool folder = false;
  std::wstring text;
  HFONT font = nullptr;
  int iconSize = 34, padding = 12, gap = 10;
  COLORREF background = RGB(255, 255, 255), border = RGB(168, 168, 168),
           textColor = RGB(64, 64, 64), folderColor = RGB(240, 189, 70);
};
void renderGhost(GhostState *g, HDC dst, int width, int height) {
  HDC dc = CreateCompatibleDC(dst);
  HBITMAP bmp =
      CreateCompatibleBitmap(dst, std::max(1, width), std::max(1, height));
  auto old = SelectObject(dc, bmp);
  RECT r{0, 0, width, height};
  SetBkMode(dc, TRANSPARENT);
  fillSolid(dc, r, g->background);
  fillSolid(dc, {r.left, r.top, r.right, r.top + 1}, g->border);
  fillSolid(dc, {r.left, r.bottom - 1, r.right, r.bottom}, g->border);
  fillSolid(dc, {r.left, r.top, r.left + 1, r.bottom}, g->border);
  fillSolid(dc, {r.right - 1, r.top, r.right, r.bottom}, g->border);
  bool glyph = g->icon != nullptr || g->folder;
  int x = g->padding, y = (height - g->iconSize) / 2;
  if (g->folder) {
    int s = g->iconSize;
    fillSolid(dc, {x, y + s / 4, x + s, y + s * 7 / 8}, g->folderColor);
    fillSolid(dc, {x, y + s / 8, x + s / 2, y + s / 3},
              mixColor(g->folderColor, RGB(255, 255, 255), 55));
  } else if (g->icon) {
    DrawIconEx(dc, x, y, g->icon, g->iconSize, g->iconSize, 0, nullptr, DI_NORMAL);
  }
  RECT text{glyph ? x + g->iconSize + g->gap : g->padding, 0, r.right - g->padding, height};
  if (text.right > text.left && !g->text.empty()) {
    SelectObject(dc, g->font);
    SetTextColor(dc, g->textColor);
    DrawTextW(dc, g->text.c_str(), -1, &text,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
  }
  BitBlt(dst, 0, 0, width, height, dc, 0, 0, SRCCOPY);
  SelectObject(dc, old);
  DeleteObject(bmp);
  DeleteDC(dc);
}
LRESULT CALLBACK DragGhostProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  auto g = (GhostState *)GetWindowLongPtrW(w, GWLP_USERDATA);
  if (m == WM_NCCREATE) {
    g = (GhostState *)((CREATESTRUCT *)lp)->lpCreateParams;
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)g);
  }
  if (!g)
    return DefWindowProcW(w, m, wp, lp);
  switch (m) {
  case WM_ERASEBKGND:
    return 1;
  case WM_NCHITTEST:
    return HTTRANSPARENT;
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    RECT r{};
    GetClientRect(w, &r);
    HDC dst = BeginPaint(w, &ps);
    renderGhost(g, dst, r.right, r.bottom);
    EndPaint(w, &ps);
    return 0;
  }
  case WM_PRINTCLIENT: {
    RECT r{};
    GetClientRect(w, &r);
    renderGhost(g, (HDC)wp, r.right, r.bottom);
    return 0;
  }
  }
  return DefWindowProcW(w, m, wp, lp);
}
struct Palette {
  COLORREF header = RGB(231, 231, 231), sidebar = RGB(233, 233, 233), body = RGB(255, 255, 255),
           text = RGB(87, 87, 87), selected = RGB(207, 207, 207), hover = RGB(241, 241, 241),
           searchBar = RGB(211, 211, 211), searchIdle = RGB(231, 231, 231), categoryText = RGB(87, 87, 87);
  bool categoryTextCustom = false;
  std::array<COLORREF *, ThemeColorCount> colors() {
    return {&header, &sidebar, &body, &text, &selected, &hover, &searchBar, &searchIdle, &categoryText};
  }
};
// 拖动落点：category 非 0 表示移动到该分类；item 非 0 表示文件夹或排序目标。
// mode：0 分类/默认，1 放入文件夹，2 插入到目标之前，3 插入到目标之后。
struct DropTarget {
  int category = 0, item = 0, mode = 0;
  bool empty() const { return !category && !item; }
  bool same(const DropTarget &o) const {
    return category == o.category && item == o.item && mode == o.mode;
  }
};
struct App {
  bool hotkeyNoticeShown = false;
  int backgroundGeneration = 0;
  int activeHotkey = 0, activeModifiers = 0;
  std::wstring wakeHint() const {
    return activeHotkey ? hotkeyText(activeHotkey, activeModifiers) + L" 唤醒"
                        : L"快捷键未生效，请在设置 → 常规中检查";
  }
  HWND hwnd = nullptr, search = nullptr, scrollbar = nullptr, categoryScrollbar = nullptr, testHost = nullptr;
  bool idleTest = false;
  HFONT font = nullptr, smallFont = nullptr;
  std::array<HFONT, TextRegionCount> regionFonts{};
  std::array<int, TextRegionCount> lineHeights{};
  std::vector<int> categoryHeights;
  std::vector<std::vector<std::wstring>> categoryLabels;
  int categoryContentHeight = 0;
  bool categoryOverflow = false;
  struct ScrollVisual { bool hovered = false, dragging = false; int grabOffset = 0; };
  ScrollVisual itemScrollVisual, categoryScrollVisual;
  int categoryScrollOpacity = 0;
  ULONGLONG categoryScrollDeadline = 0;
  COLORREF textColor(TextRegion region) const {
    if (region == CategoryText && palette.categoryTextCustom) return palette.categoryText;
    int color = model.settings.textStyles[region].color;
    return color < 0 ? palette.text : (COLORREF)color;
  }
  Model model;
  SearchIndex index;
  fs::path base, dataPath;
  std::unique_ptr<Saver> saver;
  std::unique_ptr<IconWorker> iconWorker;
  std::unique_ptr<HotkeyBroker> hotkey;
  std::vector<int> visible;
  std::vector<RECT> itemRects;
  struct SearchGroup { std::wstring label; int y; };
  std::vector<SearchGroup> searchGroups;
  std::vector<SearchResultGroup> searchResults;
  HWND tooltip = nullptr;
  std::wstring tooltipText;
  std::map<int, HICON> icons;
  std::set<int> requested, selection;
  int category = 1, folder = 0, dpi = 96, width = 900, height = 670, scroll = 0, hoverId = 0,
      downId = 0, downCat = 0, catScroll = 0;
  // 首次 WM_SIZE 得到的客户区尺寸：用于验证创建阶段就没有系统缩放边框。
  int firstClientWidth = 0, firstClientHeight = 0;
  int headerTextLeft = 0, searchTextHeight = 0;
  POINT downPoint{};
  bool inputTest = false, dragging = false, hotkeyOk = false, trayAdded = false, quitting = false,
       modal = false, smoke = false;
  int smokeStage = 0;
  ULONGLONG quitDeadline = 0;
  bool resizingSidebar = false, composing = false, trackingLeave = false;
  HWND ghost = nullptr;
  GhostState ghostState;
  HFONT ghostFont = nullptr;
  int ghostWidth = 0, ghostHeight = 0;
  POINT dragPoint{};
  DropTarget dropTarget;
  Palette palette;
  COLORREF accentColor = RGB(66, 133, 205), accentFill = RGB(228, 238, 250);
  std::wstring status, query, hoverStatus, errorStatus, hotkeyError;
  HDC paintDC = nullptr;
  HBITMAP paintBitmap = nullptr;
  HBRUSH searchBrush = nullptr;
  COLORREF searchBrushColor = CLR_INVALID;
  HGDIOBJ paintOriginal = nullptr;
  int paintWidth = 0, paintHeight = 0, captionHover = 0;
  std::map<std::tuple<std::wstring, int, int, HFONT>, std::vector<std::wstring>> labelCache;
  struct BrowseState { int scroll = 0; std::set<int> selection; };
  std::map<std::pair<int, int>, BrowseState> browseStates;
  std::pair<int, int> displayedLocation{0, 0};
  bool displayedSearch = false;
  bool savePending = false;
  UINT taskbarMessage = 0;
  ULONG_PTR gdip = 0;
  std::unique_ptr<Gdiplus::Image> background;
  int px(int n) const { return scaled(n, dpi); }
  int captionHeight() const { return std::max(px(28), lineHeights[HeaderText] + px(4)); }
  int searchHeight() const { return std::max(px(32), lineHeights[SearchText] + px(4)); }
  // 搜索条与标题行之间留出间距，使输入区与软件名在视觉上分开。
  int searchTop() const { return captionHeight() + px(8); }
  int searchBottom() const { return searchTop() + searchHeight(); }
  // 分类区和项目区直接接在搜索栏下方，不再额外留出空白色带。
  int headerHeight() const { return searchBottom(); }
  // 搜索条横向撑满整个窗口宽度（左右不留内边距），纵向位于标题行下方；
  // 左侧分类栏仍从该行下方开始。
  RECT searchField() const { return {0, searchTop(), width, searchBottom()}; }
  COLORREF searchForeground() const {
    return readableTextColor(textColor(SearchText), searchBackground());
  }
  COLORREF searchBackground() const {
    return GetFocus() == search && GetActiveWindow() == hwnd ? palette.searchBar
                                                           : palette.searchIdle;
  }
  void repaintSearch() {
    RECT field = searchField();
    InvalidateRect(hwnd, &field, FALSE);
    InvalidateRect(search, nullptr, TRUE);
  }
  int sidebar() const {
    return std::clamp(px(model.settings.sidebarWidth), px(100), std::max(px(100), width - px(300)));
  }
  bool onDivider(POINT p) const {
    return p.y >= headerHeight() && p.y < bottom() && abs(p.x - sidebar()) <= px(4);
  }
  // 窗口边缘的缩放命中宽度。
  int resizeEdge() const { return px(6); }
  int scrollbarWidth() const { return px(12); }
  RECT rectForId(int id) const {
    for (int n = 0; n < (int)visible.size(); ++n)
      if (visible[n] == id)
        return itemRect(n);
    return {};
  }
  DropTarget dropTargetAt(POINT p) const {
    DropTarget target;
    if (!downId && !downCat)
      return target;
    int cat = catAt(p);
    if (downId) {
      if (cat) {
        target.category = cat;
        return target;
      }
      int id = itemAt(p);
      if (!id || id == downId || selection.contains(id))
        return target;
      auto item = model.find(id);
      if (!item)
        return target;
      if (item->kind == "folder") {
        target.item = id;
        target.mode = 1;
        return target;
      }
      if (!query.empty())
        return target;
      RECT r = rectForId(id);
      target.item = id;
      target.mode = p.y < r.top + (r.bottom - r.top) / 2 ? 2 : 3;
    } else if (downCat && cat && cat != downCat)
      target.category = cat;
    return target;
  }
  bool reorderItem(int moving, int anchor, bool after) {
    auto &items = model.items;
    auto src = std::find_if(items.begin(), items.end(), [&](auto &i) { return i.id == moving; });
    auto dst = std::find_if(items.begin(), items.end(), [&](auto &i) { return i.id == anchor; });
    if (src == items.end() || dst == items.end() || src == dst)
      return false;
    int from = (int)(src - items.begin()), to = (int)(dst - items.begin());
    Item item = *src;
    items.erase(items.begin() + from);
    if (from < to)
      --to;
    if (after)
      ++to;
    items.insert(items.begin() + std::clamp(to, 0, (int)items.size()), item);
    return true;
  }
  void ensureGhost() {
    if (ghost)
      return;
    static bool registered = false;
    if (!registered) {
      WNDCLASSW c{};
      c.lpfnWndProc = DragGhostProc;
      c.hInstance = GetModuleHandleW(nullptr);
      c.lpszClassName = L"LightLauncher.DragGhost";
      c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
      RegisterClassW(&c);
      registered = true;
    }
    ghost = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        L"LightLauncher.DragGhost", L"", WS_POPUP, 0, 0, 10, 10, hwnd, nullptr,
        GetModuleHandleW(nullptr), &ghostState);
    if (!ghost)
      return;
    SetLayeredWindowAttributes(ghost, 0, 198, LWA_ALPHA);
    int corner = 2;
    DwmSetWindowAttribute(ghost, 33, &corner, sizeof(corner));
  }
  void moveGhost(POINT p) {
    if (!ghost)
      return;
    POINT screen = p;
    ClientToScreen(hwnd, &screen);
    int x = screen.x + px(14), y = screen.y + px(14);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    int left = (int)monitor.rcWork.left, top = (int)monitor.rcWork.top;
    x = std::clamp(x, left, std::max(left, (int)monitor.rcWork.right - ghostWidth));
    y = std::clamp(y, top, std::max(top, (int)monitor.rcWork.bottom - ghostHeight));
    SetWindowPos(ghost, HWND_TOPMOST, x, y, ghostWidth, ghostHeight, SWP_NOACTIVATE);
  }
  void startDrag() {
    if (!downId && !downCat)
      return;
    ghostState.icon = nullptr;
    ghostState.folder = false;
    ghostState.text.clear();
    ghostState.font = ghostFont;
    ghostState.iconSize = px(34);
    ghostState.padding = px(12);
    ghostState.gap = px(10);
    ghostState.background = palette.body;
    ghostState.border = mixColor(palette.text, palette.body, 42);
    ghostState.textColor = palette.text;
    if (downId) {
      if (auto item = model.find(downId)) {
        ghostState.text = item->name;
        ghostState.folder = item->kind == "folder";
        if (item->kind == "app" || item->kind == "background")
          ghostState.icon = icons.contains(downId) ? icons[downId] : LoadIconW(nullptr, IDI_APPLICATION);
      }
    } else if (downCat) {
      for (auto &c : model.categories)
        if (c.id == downCat)
          ghostState.text = c.name;
    }
    int textWidth = 0, textHeight = px(20);
    HDC dc = GetDC(hwnd);
    auto previous = SelectObject(dc, ghostFont);
    if (!ghostState.text.empty()) {
      SIZE size{};
      GetTextExtentPoint32W(dc, ghostState.text.c_str(), (int)ghostState.text.size(), &size);
      textWidth = size.cx;
      textHeight = size.cy;
    }
    SelectObject(dc, previous);
    ReleaseDC(hwnd, dc);
    bool glyph = ghostState.icon || ghostState.folder;
    int left = ghostState.padding + (glyph ? ghostState.iconSize + ghostState.gap : 0);
    ghostWidth = std::min(px(300), left + textWidth + ghostState.padding);
    ghostHeight = std::max(px(40), textHeight + ghostState.padding * 2);
    ensureGhost();
    if (!ghost)
      return;
    InvalidateRect(ghost, nullptr, TRUE);
    moveGhost(dragPoint);
    ShowWindow(ghost, SW_SHOWNOACTIVATE);
  }
  void updateDrop(POINT p) {
    auto next = dropTargetAt(p);
    if (next.same(dropTarget))
      return;
    dropTarget = next;
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  void endDrag() {
    if (!dragging && !ghost)
      return;
    dragging = false;
    dropTarget = {};
    if (ghost && IsWindowVisible(ghost))
      ShowWindow(ghost, SW_HIDE);
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  // 以固定 alpha 把矩形压向 background，用于让被拖起的原位置淡化。
  void fadeRect(HDC dc, RECT r, COLORREF color, int alpha) {
    if (r.right <= r.left || r.bottom <= r.top)
      return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 1;
    info.bmiHeader.biHeight = 1;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HDC source = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap || !bits) {
      if (bitmap)
        DeleteObject(bitmap);
      DeleteDC(source);
      return;
    }
    *(DWORD *)bits = (DWORD)GetBValue(color) << 16 | (DWORD)GetGValue(color) << 8 | GetRValue(color);
    auto previous = SelectObject(source, bitmap);
    BLENDFUNCTION blend{AC_SRC_OVER, 0, (BYTE)std::clamp(alpha, 0, 255), 0};
    AlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, source, 0, 0, 1, 1, blend);
    SelectObject(source, previous);
    DeleteObject(bitmap);
    DeleteDC(source);
  }
  void frameRect(HDC dc, RECT r, COLORREF color, int thickness) {
    fillSolid(dc, {r.left, r.top, r.right, r.top + thickness}, color);
    fillSolid(dc, {r.left, r.bottom - thickness, r.right, r.bottom}, color);
    fillSolid(dc, {r.left, r.top, r.left + thickness, r.bottom}, color);
    fillSolid(dc, {r.right - thickness, r.top, r.right, r.bottom}, color);
  }
  void dashedRect(HDC dc, RECT r, COLORREF color) {
    HPEN pen = CreatePen(PS_DOT, 1, color);
    auto previousPen = SelectObject(dc, pen);
    auto previousBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, previousBrush);
    SelectObject(dc, previousPen);
    DeleteObject(pen);
  }
  COLORREF samplePixel(int x, int y) {
    if (x < 0 || y < 0 || x >= width || y >= height)
      return CLR_INVALID;
    HDC dc = GetDC(hwnd), memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, std::max(1, width), std::max(1, height));
    auto previous = SelectObject(memory, bitmap);
    paint(memory);
    COLORREF color = GetPixel(memory, x, y);
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(hwnd, dc);
    return color;
  }
  void scheduleSearch() {
    KillTimer(hwnd, 2);
    if (composing)
      return;
    if (textOf(search).empty() || !model.settings.smoothInput || model.settings.searchDelay == 0)
      refresh();
    else
      SetTimer(hwnd, 2, model.settings.searchDelay, nullptr);
  }
  int top() const { return headerHeight() + (query.empty() && folder == 0 ? 0 : px(38)); }
  int bottom() const { return height - std::max(px(27), lineHeights[StatusText] + px(8)); }
  int view() const {
    if (!query.empty())
      return model.settings.view;
    for (auto &c : model.categories)
      if (c.id == category && c.view >= 0)
        return c.view;
    return model.settings.view;
  }
  int columns() const {
    int minWidth =
        view() == 2
            ? std::max(px(260), px(model.settings.iconSize + 36) + lineHeights[ItemText] * 6)
            : std::max(px(79), px(model.settings.iconSize + 16));
    // px(32) = 左右各 12 px 内边距，再为右侧滚动条与缩放手柄留出 8 px。
    return view() == 1 ? 1 : std::max(1, (width - sidebar() - px(32)) / minWidth);
  }
  int cellH() const {
    int textHeight = lineHeights[ItemText] * std::clamp(model.settings.lines, 0, 2);
    if (view() == 0)
      return px(model.settings.iconSize + 22) + textHeight;
    return std::max(px(model.settings.iconSize + 16), textHeight + px(16));
  }
  RECT itemRect(int n) const {
    if (n < 0 || n >= (int)itemRects.size())
      return {};
    RECT r = itemRects[n];
    OffsetRect(&r, 0, top() - scroll);
    return r;
  }
  std::wstring itemHint(int id) {
    auto i = model.find(id);
    if (!i)
      return {};
    std::wstring hint = i->name;
    if (!i->target.empty()) {
      auto path = absoluteTarget(i->target, base);
      hint += L"\n" + path;
      if (lower(fs::path(path).extension().wstring()) == L".lnk") {
        IShellLinkW *link = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&link)))) {
          IPersistFile *file = nullptr;
          if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
            if (SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
              wchar_t resolved[32768]{};
              if (SUCCEEDED(link->GetPath(resolved, 32768, nullptr, SLGP_RAWPATH)) && *resolved)
                hint += L"\n目标：" + std::wstring(resolved);
            }
            file->Release();
          }
          link->Release();
        }
      }
    }
    return hint;
  }
  void updateHeaderTips() {
    if (!tooltip) return;
    for (int id = 2; id <= 4; ++id) {
      TOOLINFOW tip{sizeof(tip)};
      tip.hwnd = hwnd; tip.uId = id; tip.uFlags = TTF_SUBCLASS;
      tip.rect = id == 4 ? RECT{0, bottom(), width, height} : captionButton(id - 1);
      tip.lpszText = const_cast<wchar_t *>(id == 2 ? L"菜单 · Ctrl+, 打开设置" :
                           id == 3 ? L"隐藏窗口 · 使用唤醒快捷键恢复" : L"状态栏 · 出错时点击查看完整信息");
      TOOLINFOW existing{sizeof(existing)};
      existing.hwnd = hwnd; existing.uId = id;
      if (SendMessageW(tooltip, TTM_GETTOOLINFOW, 0, (LPARAM)&existing))
        SendMessageW(tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&tip);
      else
        SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&tip);
    }
  }
  void updateTooltip(int id) {
    if (!tooltip)
      return;
    SendMessageW(tooltip, TTM_POP, 0, 0);
    tooltipText = itemHint(id);
    TOOLINFOW info{sizeof(info)};
    info.hwnd = hwnd;
    info.uId = 1;
    info.lpszText = tooltipText.data();
    for (int n = 0; n < (int)visible.size(); ++n)
      if (visible[n] == id) {
        info.rect = itemRect(n);
        info.rect.top = std::max(info.rect.top, (LONG)top());
        info.rect.bottom = std::min(info.rect.bottom, (LONG)bottom());
        break;
      }
    SendMessageW(tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&info);
    SendMessageW(tooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&info);
    SendMessageW(tooltip, TTM_ACTIVATE, TRUE, 0);
  }
  int itemAt(POINT p) const {
    if (p.y < top() || p.y >= bottom() || p.x < sidebar())
      return 0;
    for (int n = 0; n < (int)visible.size(); n++) {
      auto r = itemRect(n);
      if (PtInRect(&r, p))
        return visible[n];
    }
    return 0;
  }
  int catAt(POINT p) const {
    if (p.x >= sidebar() || p.y < headerHeight() || p.y >= bottom())
      return 0;
    int y = headerHeight() - catScroll;
    for (size_t n = 0; n < categoryHeights.size(); ++n) {
      if (p.y >= y && p.y < y + categoryHeights[n])
        return model.categories[n].id;
      y += categoryHeights[n];
    }
    return 0;
  }
  const std::vector<std::wstring> &cachedLabel(HDC dc, const std::wstring &text, int availableWidth,
                                               int maxLines = 0) {
    auto key = std::make_tuple(text, availableWidth, maxLines, (HFONT)GetCurrentObject(dc, OBJ_FONT));
    auto found = labelCache.find(key);
    if (found != labelCache.end())
      return found->second;
    if (labelCache.size() >= 4096)
      labelCache.clear();
    return labelCache.emplace(std::move(key), wrapLabel(dc, text, availableWidth, maxLines)).first->second;
  }
  void invalidateItem(int id) {
    auto found = std::find(visible.begin(), visible.end(), id);
    if (found == visible.end()) return;
    RECT rect = itemRect((int)(found - visible.begin()));
    RECT viewport{sidebar(), top(), width, bottom()}, clipped{};
    if (IntersectRect(&clipped, &rect, &viewport))
      InvalidateRect(hwnd, &clipped, FALSE);
  }
  void invalidateStatus() {
    RECT rect{0, bottom(), width, height};
    InvalidateRect(hwnd, &rect, FALSE);
  }
  const std::wstring &statusText() const {
    return !errorStatus.empty() ? errorStatus : hoverStatus.empty() ? status : hoverStatus;
  }
  void reportError(const std::wstring &text) {
    errorStatus = text;
    invalidateStatus();
  }
  RECT captionButton(int button) const {
    return {width - px(button == 1 ? 115 : 58), 0,
            button == 1 ? width - px(58) : width, captionHeight()};
  }
  void setCaptionHover(int button) {
    if (captionHover == button) return;
    for (int id : {captionHover, button})
      if (id) { auto rect = captionButton(id); InvalidateRect(hwnd, &rect, FALSE); }
    captionHover = button;
  }
  void releasePaintBuffer() {
    if (paintDC) {
      SelectObject(paintDC, paintOriginal);
      DeleteObject(paintBitmap);
      DeleteDC(paintDC);
    }
    paintDC = nullptr;
    paintBitmap = nullptr;
  }
  void requestViewportIcons() {
    if (!iconWorker) return;
    std::vector<Item> tasks;
    // First the viewport, then one screen of nearby content. Queue replacement drops stale work.
    int page = std::max(1, bottom() - top());
    for (int pass = 0; pass < 2; ++pass)
      for (size_t n = 0; n < visible.size(); ++n) {
        RECT rect = itemRect((int)n);
        bool onScreen = rect.bottom > top() && rect.top < bottom();
        bool nearby = rect.bottom > top() - page && rect.top < bottom() + page;
        if ((pass == 0 ? !onScreen : onScreen || !nearby) || icons.contains(visible[n])) continue;
        auto item = model.find(visible[n]);
        if (item && item->kind == "app") {
          requested.insert(item->id);
          tasks.push_back(*item);
        }
      }
    iconWorker->prioritize(tasks);
  }
  void fonts() {
    labelCache.clear();
    if (font)
      DeleteObject(font);
    if (smallFont)
      DeleteObject(smallFont);
    font = CreateFontW(-px(19), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                       L"Microsoft YaHei UI");
    smallFont = CreateFontW(-px(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (ghostFont)
      DeleteObject(ghostFont);
    ghostFont = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH, L"Microsoft YaHei UI");
    ghostState.font = ghostFont;
    HDC dc = GetDC(hwnd);
    for (int n = 0; n < TextRegionCount; ++n) {
      auto old = regionFonts[n];
      regionFonts[n] = createTextFont(model.settings.textStyles[n], dpi);
      auto previous = SelectObject(dc, regionFonts[n]);
      lineHeights[n] = textLineHeight(dc);
      SelectObject(dc, previous);
      if (n == SearchText && search)
        SendMessageW(search, WM_SETFONT, (WPARAM)regionFonts[n], TRUE);
      if (old)
        DeleteObject(old);
    }
    ReleaseDC(hwnd, dc);
    applySearchMetrics();
  }
  // 在原有半字符缩进上增加一个空格的宽度。编辑框边距同时作用于输入文字
  // 和 cue banner，不往实际查询或占位文本中插入空格；字体变化后重新计算。
  void applySearchMetrics() {
    if (!search)
      return;
    HDC dc = GetDC(search);
    TEXTMETRICW tm{};
    SIZE space{};
    auto previous = SelectObject(dc, regionFonts[SearchText]);
    int indent = px(4);
    if (GetTextMetricsW(dc, &tm) && tm.tmAveCharWidth > 0)
      indent = std::max(px(1), (int)tm.tmAveCharWidth / 2);
    if (GetTextExtentPoint32W(dc, L" ", 1, &space))
      indent += std::max(1L, space.cx);
    else
      indent += px(4);
    SelectObject(dc, previous);
    ReleaseDC(search, dc);
    headerTextLeft = indent;
    searchTextHeight = std::max(1L, tm.tmHeight);
    SendMessageW(search, EM_SETMARGINS, EC_LEFTMARGIN, MAKELPARAM(indent, 0));
  }
  void save() {
    if (!saver) return;
    savePending = true;
    if (smoke) flushSave();
    else SetTimer(hwnd, 4, 250, nullptr);
  }
  void flushSave() {
    KillTimer(hwnd, 4);
    if (!saver || !savePending) return;
    savePending = false;
    try {
      saver->submit(serialize(model));
    } catch (...) {
      reportError(L"无法保存配置");
      InvalidateRect(hwnd, nullptr, FALSE);
    }
  }
  void refresh(bool reset = true) {
    KillTimer(hwnd, 2);
    setHover(0);
    updateTooltip(0);
    BrowseState previousBrowse{scroll, selection};
    if (reset) {
      scroll = 0;
      selection.clear();
    }
    auto nextQuery = textOf(search);
    auto location = std::make_pair(category, folder);
    bool navigating = displayedLocation != location || displayedSearch != !nextQuery.empty();
    if (navigating && !displayedSearch && displayedLocation.first) {
      // refresh() may reset the view, so use the saved pre-reset state below.
      browseStates[displayedLocation] = previousBrowse;
    }
    query = std::move(nextQuery);
    if (navigating && query.empty()) {
      auto found = browseStates.find(location);
      if (found != browseStates.end()) { scroll = found->second.scroll; selection = found->second.selection; }
    }
    displayedLocation = location;
    displayedSearch = !query.empty();
    visible.clear();
    searchResults.clear();
    if (!query.empty()) {
      searchResults = index.searchGrouped(model, query);
      for (auto &group : searchResults)
        visible.insert(visible.end(), group.items.begin(), group.items.end());
    }
    else
      for (auto &i : model.items)
        if (i.category == category && i.parent == folder)
          visible.push_back(i.id);
    model.rebuildItemIndex();
    std::erase_if(selection, [&](int id) {
      return std::find(visible.begin(), visible.end(), id) == visible.end();
    });
    layout();
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  // 选中第 pos 个项目，并在必要时滚动，让该项完整落在可见区域内。
  void selectAndReveal(int pos) {
    if (visible.empty())
      return;
    pos = std::clamp(pos, 0, (int)visible.size() - 1);
    selection = {visible[pos]};
    auto r = itemRect(pos);
    if (r.bottom > bottom())
      scroll += r.bottom - bottom();
    if (r.top < top())
      scroll = std::max(0, scroll + (int)r.top - top());
    layout();
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  // Tab / Shift+Tab 在搜索结果之间循环移动选中项。结果不足两个时不动，
  // 由调用方吞掉按键，避免编辑框插入制表符或系统发出提示音。
  void tabNavigate(bool backward) {
    if (composing)
      return;
    // 输入平滑期间结果可能仍是上一轮文本，先让结果与搜索框同步。
    if (textOf(search) != query)
      refresh();
    int count = (int)visible.size();
    if (query.empty() || count < 2)
      return;
    int step = backward ? -1 : 1;
    int pos = -1;
    if (!selection.empty()) {
      auto found = std::find(visible.begin(), visible.end(), *selection.begin());
      if (found != visible.end())
        pos = (int)(found - visible.begin());
    }
    if (pos < 0)
      pos = step > 0 ? 0 : count - 1;
    else
      pos = (pos + step + count) % count;
    selectAndReveal(pos);
  }
  // 底部状态栏优先显示鼠标悬停项目的名称；离开该项目后回落为常规状态文本。
  void setHover(int id) {
    if (hoverId != id) { invalidateItem(hoverId); invalidateItem(id); invalidateStatus(); }
    hoverId = id;
    hoverStatus.clear();
    const Item *item = id ? model.find(id) : nullptr;
    if (item)
      hoverStatus = item->name;
  }
  ScrollVisual &scrollVisual(HWND bar) {
    return bar == categoryScrollbar ? categoryScrollVisual : itemScrollVisual;
  }
  RECT scrollThumb(HWND bar) {
    RECT rect{};
    GetClientRect(bar, &rect);
    SCROLLINFO info{sizeof(info), SIF_ALL};
    GetScrollInfo(bar, SB_CTL, &info);
    int track = std::max(1L, rect.bottom - px(8));
    int total = std::max(1, info.nMax - info.nMin + 1);
    int thumb = std::clamp(MulDiv(track, (int)info.nPage, total), std::min(px(24), track), track);
    int range = std::max(0, info.nMax - (int)info.nPage + 1 - info.nMin);
    int y = px(4) + (range ? MulDiv(info.nPos - info.nMin, track - thumb, range) : 0);
    int size = px(scrollVisual(bar).hovered || scrollVisual(bar).dragging ? 8 : 6);
    int x = (rect.right - size) / 2;
    return {x, y, x + size, y + thumb};
  }
  void revealCategoryScrollbar() {
    if (!categoryOverflow || !categoryScrollbar) return;
    categoryScrollOpacity = 100;
    categoryScrollDeadline = GetTickCount64() + 1000;
    ShowWindow(categoryScrollbar, SW_SHOWNOACTIVATE);
    InvalidateRect(categoryScrollbar, nullptr, FALSE);
    SetTimer(hwnd, 5, 40, nullptr);
  }
  void tickCategoryScrollbar() {
    if (categoryScrollVisual.dragging || categoryScrollVisual.hovered) {
      categoryScrollDeadline = GetTickCount64() + 1000;
      return;
    }
    if (GetTickCount64() < categoryScrollDeadline) return;
    categoryScrollOpacity = std::max(0, categoryScrollOpacity - 16);
    if (!categoryScrollOpacity) {
      ShowWindow(categoryScrollbar, SW_HIDE);
      KillTimer(hwnd, 5);
    } else
      InvalidateRect(categoryScrollbar, nullptr, FALSE);
  }
  void scrollBarTo(HWND bar, int next) {
    if (bar == categoryScrollbar) setCategoryScroll(next, true);
    else {
      scroll = next;
      layout();
      RECT rect{sidebar(), top(), width, bottom()};
      InvalidateRect(hwnd, &rect, FALSE);
    }
    InvalidateRect(bar, nullptr, FALSE);
  }
  void setCategoryScroll(int next, bool reveal = false) {
    int page = std::max(1, bottom() - headerHeight());
    catScroll = std::clamp(next, 0, std::max(0, categoryContentHeight - page));
    if (categoryScrollbar) {
      SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0,
                     std::max(0, categoryContentHeight - 1), (UINT)page, catScroll, 0};
      SetScrollInfo(categoryScrollbar, SB_CTL, &info, FALSE);
    }
    if (reveal) revealCategoryScrollbar();
    RECT rect{0, headerHeight(), sidebar(), bottom()};
    InvalidateRect(hwnd, &rect, FALSE);
  }
  void layout() {
    setHover(0);
    if (tooltip)
      SendMessageW(tooltip, TTM_POP, 0, 0);
    RECT r{};
    GetClientRect(hwnd, &r);
    width = r.right;
    height = r.bottom;
    // 搜索框独占一行并贯穿窗口宽度：左侧分类栏从搜索行下方开始，
    // 搜索行左侧不再留出与分类栏同宽的空白区域。
    RECT field = searchField();
    // 单行 EDIT 的文字从顶部绘制：将控件本身按字体高度置于搜索色块中央，
    // 使输入文字和原生 Placeholder 都有相等的上下留白。
    int editHeight = std::min((int)(field.bottom - field.top), searchTextHeight);
    int editTop = field.top + (field.bottom - field.top - editHeight) / 2;
    MoveWindow(search, field.left, editTop, field.right - field.left, editHeight, TRUE);
    HDC dc = GetDC(hwnd);
    auto previous = SelectObject(dc, regionFonts[CategoryText]);
    auto measureCategories = [&](int reservedWidth) {
      categoryHeights.clear();
      categoryLabels.clear();
      categoryContentHeight = 0;
      for (auto &entry : model.categories) {
        auto lines = cachedLabel(dc, entry.name, sidebar() - px(20) - reservedWidth);
        int h = std::max(px(44), (int)lines.size() * lineHeights[CategoryText] + px(16));
        categoryHeights.push_back(h);
        categoryLabels.push_back(std::move(lines));
        categoryContentHeight += h;
      }
    };
    int categoryPage = std::max(1, bottom() - headerHeight());
    measureCategories(0);
    categoryOverflow = categoryContentHeight > categoryPage;
    if (categoryOverflow) measureCategories(scrollbarWidth() + px(1));
    SelectObject(dc, previous);
    ReleaseDC(hwnd, dc);
    setCategoryScroll(catScroll);
    if (categoryScrollbar) {
      MoveWindow(categoryScrollbar, sidebar() - scrollbarWidth() - px(1), headerHeight(),
                 scrollbarWidth(), categoryPage, TRUE);
      if (!categoryOverflow) {
        categoryScrollOpacity = 0;
        categoryScrollVisual = {};
        KillTimer(hwnd, 5);
      }
      ShowWindow(categoryScrollbar, categoryOverflow && categoryScrollOpacity ? SW_SHOWNOACTIVATE : SW_HIDE);
      InvalidateRect(categoryScrollbar, nullptr, FALSE);
    }
    itemRects.clear();
    searchGroups.clear();
    int cols = columns(), cw = (width - sidebar() - px(32)) / cols;
    if (view() == 0)
      cw = std::min(cw, std::max(px(79), px(model.settings.iconSize + 16)));
    int y = px(8), column = 0;
    size_t groupIndex = 0, nextGroupStart = 0;
    for (size_t n = 0; n < visible.size(); ++n) {
      if (groupIndex < searchResults.size() && n == nextGroupStart) {
        if (column) { y += cellH(); column = 0; }
        const auto &group = searchResults[groupIndex++];
        searchGroups.push_back({group.name + L" · " + std::to_wstring(group.items.size()), y});
        nextGroupStart += group.items.size();
        y += std::max(px(38), lineHeights[CategoryText] + px(12));
      }
      auto entry = model.find(visible[n]);
      if (entry && entry->kind == "title") {
        if (column) { y += cellH(); column = 0; }
        int headingHeight = std::max(px(38), lineHeights[CategoryText] + px(14));
        itemRects.push_back({sidebar() + px(12), y, width - px(20), y + headingHeight});
        y += headingHeight;
        continue;
      }
      itemRects.push_back({sidebar() + px(12) + column * cw, y,
                           sidebar() + px(12) + (column + 1) * cw, y + cellH()});
      if (++column == cols) { column = 0; y += cellH(); }
    }
    int total = y + (column ? cellH() : 0) + px(8);
    int page = std::max(1, bottom() - top());
    scroll = std::clamp(scroll, 0, std::max(0, total - page));
    SCROLLINFO si{
        sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, std::max(0, total - 1), (UINT)page, scroll,
        0};
    if (scrollbar) {
      MoveWindow(scrollbar, width - scrollbarWidth(), top(), scrollbarWidth(), page, TRUE);
      SetScrollInfo(scrollbar, SB_CTL, &si, FALSE);
      ShowWindow(scrollbar, total > page ? SW_SHOW : SW_HIDE);
      InvalidateRect(scrollbar, nullptr, FALSE);
    }
    requestViewportIcons();
    updateHeaderTips();
  }
  void applyPaletteOverrides(Palette &result, const Settings &settings) {
    auto channels = result.colors();
    for (size_t n = 0; n < channels.size(); ++n)
      if (settings.themeColors[n] >= 0) *channels[n] = (COLORREF)settings.themeColors[n];
    if (settings.themeColors[ThemeCategoryText] >= 0) result.categoryTextCustom = true;
    if (!result.categoryTextCustom)
      result.categoryText = settings.textStyles[CategoryText].color >= 0
                              ? (COLORREF)settings.textStyles[CategoryText].color : result.text;
  }
  Palette readPalette(const Settings &settings) {
    Palette result;
    if (!settings.theme.empty()) {
      std::ifstream input(base / L"themes" / settings.theme);
      auto data = nlohmann::json::parse(input);
      if (data.contains("launcherPalette")) {
        const auto &values = data.at("launcherPalette");
        if (!values.is_array() || values.size() != ThemeColorCount)
          throw std::runtime_error("Invalid palette scheme");
        auto channels = result.colors();
        for (size_t n = 0; n < channels.size(); ++n) {
          int color = values[n].get<int>();
          if (color < 0 || color > 0xffffff) throw std::runtime_error("Invalid palette color");
          *channels[n] = (COLORREF)color;
        }
        result.categoryTextCustom = true;
      } else {
        auto color = [&](const char *key, COLORREF fallback) {
          auto value = data.value(key, 0u);
          return value ? RGB(value & 255, (value >> 8) & 255, (value >> 16) & 255) : fallback;
        };
        result.header = color("top_bj", result.header);
        result.sidebar = color("left_bj_nil", result.sidebar);
        result.body = color("right_bj_nil", result.body);
        result.text = color("global_text", result.text);
        result.selected = mixColor(result.sidebar, result.text, 75);
        result.hover = RGB((GetRValue(result.body) * 7 + GetRValue(result.text)) / 8,
                           (GetGValue(result.body) * 7 + GetGValue(result.text)) / 8,
                           (GetBValue(result.body) * 7 + GetBValue(result.text)) / 8);
      }
    }
    applyPaletteOverrides(result, settings);
    return result;
  }
  bool savePaletteScheme(const Palette &colors, const std::wstring &name,
                         const fs::path &path, std::wstring &error) {
    auto snapshot = colors;
    nlohmann::json data{{"displayName", utf8(name)}, {"launcherPalette", nlohmann::json::array()}};
    for (auto color : snapshot.colors()) data["launcherPalette"].push_back(*color);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) { error = L"无法创建主题目录。"; return false; }
    return atomicSave(path, data.dump(2), error);
  }
  void repaintPalette() {
    InvalidateRect(hwnd, nullptr, FALSE);
    repaintSearch();
    if (scrollbar) InvalidateRect(scrollbar, nullptr, FALSE);
    if (categoryScrollbar) InvalidateRect(categoryScrollbar, nullptr, FALSE);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
  }
  void applyTheme() {
    try { palette = readPalette(model.settings); }
    catch (...) { palette = {}; reportError(L"主题读取失败，已使用默认外观"); }
    background.reset();
    ++backgroundGeneration;
    DWORD tint = 0;
    BOOL opaque = FALSE;
    COLORREF raw = RGB(66, 133, 205);
    if (SUCCEEDED(DwmGetColorizationColor(&tint, &opaque)))
      raw = RGB((tint >> 16) & 0xFF, (tint >> 8) & 0xFF, tint & 0xFF);
    // 系统强调色接近灰色时（关闭了颜色着色等），补足彩度，否则拖放高亮几乎看不出来。
    int high = std::max({(int)GetRValue(raw), (int)GetGValue(raw), (int)GetBValue(raw)});
    int low = std::min({(int)GetRValue(raw), (int)GetGValue(raw), (int)GetBValue(raw)});
    if (high - low < 48)
      raw = mixColor(raw, RGB(0, 103, 192), 60);
    accentColor = mixColor(raw, palette.text, 70);
    accentFill = mixColor(raw, palette.body, 22);
    if (!model.settings.background.empty()) {
      Item task;
      task.id = backgroundGeneration;
      task.kind = "background";
      task.target = model.settings.background;
      iconWorker->request(task);
    }
    InvalidateRect(hwnd, nullptr, TRUE);
  }
  void addTray() {
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd = hwnd;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
    wcscpy_s(n.szTip, L"Light Launcher — 轻量启动器");
    trayAdded = Shell_NotifyIconW(NIM_ADD, &n) != FALSE;
    if (trayAdded) {
      n.uVersion = NOTIFYICON_VERSION_4;
      Shell_NotifyIconW(NIM_SETVERSION, &n);
    } else {
      reportError(L"托盘不可用，关闭按钮将最小化窗口");
    }
  }
  void hide() {
    if (modal)
      return;
    endDrag();
    if (trayAdded)
      ShowWindow(hwnd, SW_HIDE);
    else
      ShowWindow(hwnd, SW_MINIMIZE);
  }
  void show() {
    ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    SetFocus(search);
  }
  void toggle(bool fromHotkey = false) {
    if (fromHotkey && model.settings.fullscreenDnd && suppressHotkey(hwnd))
      return;
    if (modal) {
      SetForegroundWindow(GetLastActivePopup(hwnd));
      return;
    }
    if (IsWindowVisible(hwnd) && GetForegroundWindow() == hwnd)
      hide();
    else
      show();
  }
  void run(int id, bool admin = false, bool location = false, bool terminal = false) {
    if (composing)
      return;
    if (textOf(search) != query) {
      refresh();
      return;
    }
    auto i = model.find(id);
    if (!i)
      return;
    if (i->kind == "folder") {
      folder = id;
      category = i->category;
      SetWindowTextW(search, L"");
      refresh(false);
      return;
    }
    if (i->kind != "app")
      return;
    if (!launch(*i, base, admin, location, terminal, &model.settings)) {
      reportError(L"启动请求失败：" + errorText(GetLastError()));
      InvalidateRect(hwnd, nullptr, FALSE);
      return;
    }
    if (model.settings.hideAfter && !location)
      hide();
  }
  void rememberPosition() {
    if (IsIconic(hwnd) || IsZoomed(hwnd))
      return;
    RECT r{};
    GetWindowRect(hwnd, &r);
    model.settings.x = r.left;
    model.settings.y = r.top;
    model.settings.width = MulDiv(r.right - r.left, 96, dpi);
    model.settings.height = MulDiv(r.bottom - r.top, 96, dpi);
  }
  bool dialog(const std::wstring &title, std::vector<Field> &f, bool stacked = false) {
    modal = true;
    bool result = form(hwnd, font, title, f, stacked);
    modal = false;
    return result;
  }
  void editItem(int id, std::string kind = "app", std::wstring target = L"") {
    Item i;
    if (auto old = model.find(id))
      i = *old;
    else {
      i.category = category;
      i.parent = folder;
      i.kind = kind;
      i.target = target;
      i.name = target.empty() ? (kind == "folder" ? L"新建文件夹" : L"")
                              : fs::path(target).stem().wstring();
    }
    std::vector<Field> f{{L"名称", i.name}};
    if (i.kind == "app") {
      f.push_back({L"目标 / 网址", i.target, 3});
      f.push_back({L"启动参数", i.arguments});
      f.push_back({L"起始目录", i.directory});
      f.push_back({L"图标文件", i.icon, 3});
      f.push_back({L"搜索别名", i.keywords});
      f.push_back({L"管理员运行", i.admin ? L"1" : L"0", 1});
      f.push_back({L"启动方式",
                   std::to_wstring(i.terminal),
                   2,
                   {L"自动（Python / JAR 使用终端）", L"系统默认方式", L"在终端中运行"}});
      f.push_back({L"终端命令（可选，完整命令；%FILE% 为目标）", i.command});
      f[1].required = true;
      f[1].hint = L"支持程序、文件、文件夹与网址。也可直接拖入主窗口添加。";
      f[4].imagePicker = true;
      f[7].section = L"启动行为";
      f[8].hint = L"例如 python %FILE% -h；%FILE% 自动替换为带引号的目标路径。";
    }
    f[0].required = i.kind != "spacer";
    if (!dialog(id ? L"编辑项目" : L"添加项目", f, true))
      return;
    if (f[0].value.empty() && i.kind != "spacer") {
      MessageBoxW(hwnd, L"名称不能为空。", L"Light Launcher", MB_OK);
      return;
    }
    i.name = f[0].value;
    if (i.kind == "app") {
      i.target = f[1].value;
      i.arguments = f[2].value;
      i.directory = f[3].value;
      i.icon = f[4].value;
      i.keywords = f[5].value;
      i.admin = f[6].value == L"1";
      i.terminal = std::stoi(f[7].value);
      i.command = f[8].value;
      // Wrapped display is visual only; strip pasted line breaks from path fields.
      for (auto value : {&i.target, &i.directory, &i.icon}) {
        std::erase(*value, L'\r');
        std::erase(*value, L'\n');
      }
      if (i.target.empty()) {
        MessageBoxW(hwnd, L"请填写目标路径或网址。", L"Light Launcher", MB_OK);
        return;
      }
      makeRelative(i);
    }
    if (id) {
      *model.find(id) = i;
      if (icons.contains(id)) {
        DestroyIcon(icons[id]);
        icons.erase(id);
      }
      requested.erase(id);
    } else
      model.add(i);
    save();
    refresh();
  }
  void makeRelative(Item &i) {
    if (!model.settings.relative) {
      i.target = absoluteTarget(i.target, base);
      i.directory = absoluteTarget(i.directory, base);
      i.icon = absoluteTarget(i.icon, base);
      return;
    }
    auto convert = [&](std::wstring &v) {
      if (v.empty() || v.find(L"://") != v.npos || v.find(L'%') != v.npos)
        return;
      fs::path p = v;
      if (p.is_absolute()) {
        auto rel = p.lexically_relative(base);
        if (!rel.empty())
          v = L".\\" + rel.wstring();
      }
    };
    convert(i.target);
    convert(i.directory);
    convert(i.icon);
  }
  void addPaths(HDROP drop) {
    UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    for (UINT n = 0; n < count; n++) {
      UINT len = DragQueryFileW(drop, n, nullptr, 0);
      std::wstring path(len + 1, 0);
      DragQueryFileW(drop, n, path.data(), len + 1);
      path.resize(len);
      Item i;
      i.category = category;
      i.parent = folder;
      i.target = path;
      i.name = fs::path(path).stem().wstring();
      if (i.name.empty())
        i.name = path;
      makeRelative(i);
      model.add(i);
    }
    DragFinish(drop);
    save();
    refresh();
  }
  void editCategory(bool create, int id = 0) {
    if (!id)
      id = category;
    std::wstring name = L"新分类";
    for (auto &c : model.categories)
      if (c.id == id && !create)
        name = c.name;
    std::vector<Field> f{{L"分类名称", name}};
    if (!dialog(create ? L"新建分类" : L"重命名分类", f) || f[0].value.empty())
      return;
    if (create) {
      Category c;
      c.id = model.nextId++;
      c.name = f[0].value;
      model.categories.push_back(c);
      category = c.id;
      folder = 0;
    } else
      for (auto &c : model.categories)
        if (c.id == id)
          c.name = f[0].value;
    save();
    refresh();
  }
  void deleteItems() {
    if (selection.empty())
      return;
    modal = true;
    int ok = MessageBoxW(hwnd,
                         L"删除选中的启动项目？\n只删除启动器记录，不删除磁盘文"
                         L"件。虚拟文件夹内的记录也会删除。",
                         L"删除项目", MB_YESNO | MB_ICONQUESTION);
    modal = false;
    if (ok != IDYES)
      return;
    auto ids = selection;
    for (int id : ids)
      model.erase(id);
    save();
    refresh();
  }
  bool settings(int initialPage = 0, bool test = false) {
    const auto original = model.settings;
    auto draft = original;
    bool oldStartup = startupEnabled();
    std::vector<int> mods{MOD_CONTROL, MOD_ALT, MOD_CONTROL | MOD_ALT, MOD_CONTROL | MOD_SHIFT,
                          MOD_WIN | MOD_ALT};
    std::vector<std::wstring> modNames{L"Ctrl", L"Alt", L"Ctrl + Alt", L"Ctrl + Shift", L"Win + Alt"};
    if (std::find(mods.begin(), mods.end(), draft.modifiers) == mods.end()) {
      mods.push_back(draft.modifiers);
      modNames.push_back(L"当前组合（保留）");
    }
    int mi = (int)(std::find(mods.begin(), mods.end(), draft.modifiers) - mods.begin());
    std::vector<int> keys{VK_SPACE};
    std::vector<std::wstring> keyNames{L"Space（空格）"};
    for (int key = 'A'; key <= 'Z'; ++key) {
      keys.push_back(key);
      keyNames.push_back(std::wstring(1, (wchar_t)key));
    }
    for (int key = 0; key < 12; ++key) {
      keys.push_back(VK_F1 + key);
      keyNames.push_back(L"F" + std::to_wstring(key + 1));
    }
    if (std::find(keys.begin(), keys.end(), draft.hotkey) == keys.end()) {
      keys.push_back(draft.hotkey);
      keyNames.push_back(hotkeyText(draft.hotkey, 0));
    }
    int ki = (int)(std::find(keys.begin(), keys.end(), draft.hotkey) - keys.begin());
    std::vector<std::wstring> themes{L"默认浅色"}, files{L""};
    std::error_code ec;
    for (auto &entry : fs::directory_iterator(base / L"themes", ec))
      if (entry.path().extension() == L".json") files.push_back(entry.path().filename().wstring());
    std::sort(files.begin() + 1, files.end());
    for (size_t n = 1; n < files.size(); ++n) {
      std::wstring name = fs::path(files[n]).stem().wstring();
      try {
        std::ifstream input(base / L"themes" / files[n]);
        auto data = nlohmann::json::parse(input);
        if (data.contains("displayName")) name = L"自定义 · " + wide(data.at("displayName").get<std::string>());
      } catch (...) { /* Keep malformed themes visible so the user can select another. */ }
      themes.push_back(name);
    }
    auto theme = std::find(files.begin(), files.end(), draft.theme);
    if (theme == files.end()) {
      files.push_back(draft.theme);
      themes.push_back(draft.theme + L"（文件缺失）");
    }
    int ti = (int)(std::find(files.begin(), files.end(), draft.theme) - files.begin());
    std::vector<Field> fields;
    auto add = [&](int page, const wchar_t *label, std::wstring value, int type = 0,
                   const wchar_t *section = L"", const wchar_t *hint = L"",
                   std::vector<std::wstring> choices = {}) {
      Field field{label, std::move(value), type, std::move(choices)};
      field.page = page;
      field.section = section;
      field.hint = hint;
      fields.push_back(std::move(field));
      return (int)fields.size() - 1;
    };
    auto flag = [](bool value) { return value ? L"1" : L"0"; };
    int modifiers = add(0, L"组合键", std::to_wstring(mi), 2, L"唤醒快捷键",
                        L"在其他应用中也可用，用于显示或隐藏启动器。", modNames);
    int key = add(0, L"按键", std::to_wstring(ki), 2, L"", L"", keyNames);
    int dnd = add(0, L"全屏时不响应唤醒快捷键", flag(draft.fullscreenDnd), 1, L"",
                  L"避免打断游戏或演示；仍可点击托盘图标打开。 ");
    int startup = add(0, L"登录 Windows 后自动启动", flag(oldStartup), 1, L"启动与打开",
                      L"自动启动时仅显示托盘图标，不弹出主窗口。");
    int hidden = add(0, L"手动启动时也隐藏主窗口", flag(draft.startHidden), 1);
    int doubleClick = add(0, L"双击打开项目", flag(draft.doubleClick), 1, L"",
                          L"关闭时，单击即可打开。");
    int relative = add(0, L"使用便携相对路径", flag(draft.relative), 1, L"便携使用",
                       L"适合将启动器与目标文件一起移动。默认保存绝对路径。");
    int hideAfter = add(1, L"打开项目后隐藏窗口", flag(draft.hideAfter), 1, L"窗口行为");
    int hideBlur = add(1, L"切换到其他应用时隐藏", flag(draft.hideBlur), 1);
    int topmost = add(1, L"窗口置顶", flag(draft.topmost), 1, L"", L"窗口内按 Ctrl+T 可快速切换。");
    int lockSize = add(1, L"锁定窗口尺寸", flag(draft.lockSize), 1, L"锁定与布局");
    int lockPosition = add(1, L"锁定窗口位置", flag(draft.lockPosition), 1);
    int lockLayout = add(1, L"锁定项目与分类的拖动排序", flag(draft.lockLayout), 1);
    int sidebar = add(1, L"分类栏宽度", std::to_wstring(draft.sidebarWidth), 0, L"",
                      L"100–420 逻辑像素；也可拖动主窗口的分隔线。");
    fields[sidebar].range = {{100, 420}};
    int smooth = add(1, L"输入停顿后再搜索", flag(draft.smoothInput), 1, L"搜索",
                     L"减少连续输入时的刷新。Ctrl+L 聚焦搜索框。");
    int delay = add(1, L"等待时间（ms）", std::to_wstring(draft.searchDelay), 0, L"",
                    L"0–2000；推荐 150 ms，设为 0 则立即搜索。");
    fields[delay].range = {{0, 2000}};
    fields[delay].dependsOn = smooth;
    int viewMode = add(2, L"默认视图", std::to_wstring(draft.view), 2, L"项目显示",
                       L"分类可通过右键菜单单独选择视图。", {L"图标", L"列表", L"平铺"});
    std::vector<int> iconSizes{16, 20, 24, 28, 32, 40, 48, 56, 64, 72};
    if (std::find(iconSizes.begin(), iconSizes.end(), draft.iconSize) == iconSizes.end())
      iconSizes.push_back(draft.iconSize);
    std::vector<std::wstring> sizeNames;
    for (int size : iconSizes) sizeNames.push_back(std::to_wstring(size) + (size == 32 ? L" px（默认）" : L" px"));
    int sizeIndex = (int)(std::find(iconSizes.begin(), iconSizes.end(), draft.iconSize) - iconSizes.begin());
    int iconSize = add(2, L"图标尺寸", std::to_wstring(sizeIndex), 2, L"", L"", sizeNames);
    int lines = add(2, L"项目名称", std::to_wstring(draft.lines), 2, L"", L"",
                    {L"隐藏名称", L"一行", L"最多两行"});
    int themeIndex = add(2, L"配色主题", std::to_wstring(ti), 2, L"主题与背景", L"", themes);
    int backgroundField = add(2, L"背景图片", draft.background, 3, L"", L"留空使用纯色背景。");
    fields[backgroundField].imagePicker = true;
    int opacity = add(2, L"图片不透明度 %", std::to_wstring(draft.backgroundOpacity), 0, L"",
                      L"0 为完全透明，100 为完全显示图片。");
    fields[opacity].range = {{0, 100}};
    const wchar_t *regionNames[] = {L"分类区", L"项目区", L"搜索框", L"标题栏", L"状态栏"};
    int fontStart = (int)fields.size();
    for (int n = 0; n < TextRegionCount; ++n) {
      auto style = draft.textStyles[n];
      int field = add(3, regionNames[n], style.face + L" · " + std::to_wstring(style.points) + L" pt", 4,
                      n == 0 ? L"区域字体" : L"", n == 0 ? L"点击右侧按钮选择字体、字号和文字颜色。" : L"");
      fields[field].style = style;
      fields[field].inheritedColor = palette.text;
      fields[field].searchPreview = n == SearchText;
      fields[field].previewBackground = n == SearchText ? palette.searchIdle :
          n == CategoryText ? palette.sidebar : n == ItemText ? palette.body : palette.header;
    }
    int themeText = add(3, L"保存时让所有文字颜色跟随主题", L"0", 1, L"恢复默认");
    int resetFonts = add(3, L"保存时恢复全部默认字体", L"0", 1, L"", L"上述操作在点击“保存”后生效。");
    int terminalPath = add(4, L"终端程序", draft.terminalPath, 3, L"终端程序与 Shell",
                           L"选择 Windows Terminal 或其他终端；留空重新自动查找。");
    int terminalShell = add(4, L"PowerShell", draft.terminalShell, 3, L"",
                            L"使用 PowerShell / pwsh，保留个人 Profile 和 PATH 设置。");
    int terminalFormat = add(4, L"新标签页参数", draft.terminalFormat, 0, L"终端适配",
                             L"Windows Terminal：-w 0 new-tab %SHELL% %SHELL_ARGS%\n其他终端须按其参数格式配置，并保留这两个占位符。");
    fields[terminalFormat].requiredTokens = {L"%SHELL%", L"%SHELL_ARGS%"};
    auto previewSettings = original;
    Palette originalPalette = palette, previewPalette = palette, presetPalette;
    auto presetSettings = original;
    presetSettings.themeColors.fill(-1);
    try { presetPalette = readPalette(presetSettings); } catch (...) { presetPalette = {}; }
    auto originalAccent = accentColor, originalAccentFill = accentFill;
    int colorThemeIndex = add(5, L"配色主题", std::to_wstring(ti), 2, L"主题预设", L"选择现有主题后可继续微调下方颜色。", themes);
    int colorPreview = add(5, L"", L"", 6, L"实时预览",
        L"选择颜色后立即预览，无需保存；取消或关闭设置会恢复原配色。保存后下次启动继续使用。");
    fields[colorPreview].paintPreview = [&](HDC dc, RECT rect) {
      auto &p = previewPalette;
      fill(dc, rect, p.body);
      int row = px(28), left = rect.left, right = rect.right;
      auto text = [&](const wchar_t *label, RECT area, COLORREF color) {
        SetTextColor(dc, color);
        area.left += px(10);
        DrawTextW(dc, label, -1, &area, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
      };
      RECT title{left, rect.top, right, rect.top + row};
      fill(dc, title, p.header); text(L"Light Launcher", title, p.text);
      RECT searchArea{left, title.bottom, right, title.bottom + row};
      RECT idleArea = searchArea, focusedArea = searchArea;
      idleArea.right = (left + right) / 2;
      focusedArea.left = idleArea.right;
      fill(dc, idleArea, p.searchIdle); text(L"未聚焦 · 输入搜索…", idleArea, readableTextColor(p.text, p.searchIdle));
      fill(dc, focusedArea, p.searchBar); text(L"聚焦 · 输入搜索…", focusedArea, readableTextColor(p.text, p.searchBar));
      RECT sidebarArea{left, searchArea.bottom, left + px(110), rect.bottom};
      fill(dc, sidebarArea, p.sidebar); text(L"常用分类", sidebarArea, p.categoryText);
      RECT selectedArea{sidebarArea.right + px(8), searchArea.bottom + px(8), right - px(8), searchArea.bottom + row + px(8)};
      fill(dc, selectedArea, p.selected); text(L"选中项目", selectedArea, p.text);
      RECT hoverArea = selectedArea; OffsetRect(&hoverArea, 0, row + px(6));
      fill(dc, hoverArea, p.hover); text(L"悬停项目", hoverArea, p.text);
    };
    const wchar_t *colorNames[] = {L"标题与状态栏", L"分类区背景", L"项目区背景", L"默认文字",
                                  L"选中项目背景", L"悬停项目背景", L"搜索框聚焦背景", L"搜索框未聚焦背景", L"分类区文字"};
    int colorStart = (int)fields.size();
    auto initialColors = previewPalette.colors();
    for (int n = 0; n < ThemeColorCount; ++n)
      add(5, colorNames[n], std::to_wstring(*initialColors[n]), 5, n == 0 ? L"颜色编辑" : L"");
    fields[colorStart + ThemeCategoryText].hint = L"此处设置优先于字体页的分类文字颜色；恢复主题默认配色后重新跟随字体设置。";
    int saveScheme = add(5, L"保存方案", L"保存为自定义配色方案…", 7, L"配色方案",
                         L"将当前预览颜色另存为命名方案，原有主题不受影响。");
    int resetColors = add(5, L"恢复配色", L"恢复此主题默认配色", 7);
    bool liveColorVerified = false;
    const auto previewOriginalData = test ? serialize(model) : std::string();
    auto previewChanged = [&](std::vector<Field> &values, int changed) {
      if (changed == saveScheme) {
        HWND settingsWindow = GetAncestor(values[saveScheme].control, GA_ROOT);
        std::vector<Field> nameFields{{L"方案名称", L"我的配色"}};
        nameFields[0].required = true;
        if (!form(settingsWindow, font, L"保存自定义配色方案", nameFields)) return;
        std::wstring name = nameFields[0].value;
        if (name.size() > 80) {
          MessageBoxW(settingsWindow, L"方案名称请控制在 80 个字符以内。", L"保存方案", MB_OK);
          return;
        }
        FILETIME time{}; GetSystemTimeAsFileTime(&time);
        ULARGE_INTEGER stamp{}; stamp.LowPart = time.dwLowDateTime; stamp.HighPart = time.dwHighDateTime;
        auto filename = L"Custom-" + std::to_wstring(stamp.QuadPart) + L".json";
        std::wstring error;
        if (!savePaletteScheme(previewPalette, name, base / L"themes" / filename, error)) {
          MessageBoxW(settingsWindow, error.c_str(), L"保存方案失败", MB_OK | MB_ICONERROR);
          return;
        }
        files.push_back(filename); themes.push_back(L"自定义 · " + name);
        int index = (int)files.size() - 1;
        for (int field : {themeIndex, colorThemeIndex}) {
          values[field].choices.push_back(themes.back());
          SendMessageW(values[field].control, CB_ADDSTRING, 0, (LPARAM)themes.back().c_str());
          SendMessageW(values[field].control, CB_SETCURSEL, index, 0);
        }
      }
      if (changed == colorThemeIndex)
        SendMessageW(values[themeIndex].control, CB_SETCURSEL,
                     SendMessageW(values[colorThemeIndex].control, CB_GETCURSEL, 0, 0), 0);
      else if (changed == themeIndex)
        SendMessageW(values[colorThemeIndex].control, CB_SETCURSEL,
                     SendMessageW(values[themeIndex].control, CB_GETCURSEL, 0, 0), 0);
      int selectedTheme = (int)SendMessageW(values[themeIndex].control, CB_GETCURSEL, 0, 0);
      if (selectedTheme < 0 || selectedTheme >= (int)files.size()) return;
      auto next = previewSettings;
      bool reset = next.theme != files[selectedTheme] || changed == resetColors;
      next.theme = files[selectedTheme];
      if (reset) next.themeColors.fill(-1);
      else if (changed >= colorStart && changed < colorStart + ThemeColorCount)
        next.themeColors[changed - colorStart] = std::stoi(values[changed].value);
      try {
        if (reset) {
          auto preset = next;
          preset.themeColors.fill(-1);
          presetPalette = readPalette(preset);
        }
        previewPalette = presetPalette;
        applyPaletteOverrides(previewPalette, next);
      } catch (...) { reportError(L"主题读取失败，无法预览该主题"); return; }
      previewSettings = next;
      auto colors = previewPalette.colors();
      for (int n = 0; n < ThemeColorCount; ++n)
        values[colorStart + n].value = std::to_wstring(*colors[n]);
      for (int n = 0; n < TextRegionCount; ++n) {
        values[fontStart + n].inheritedColor = n == CategoryText ? previewPalette.categoryText : previewPalette.text;
        values[fontStart + n].previewBackground = n == SearchText ? previewPalette.searchIdle :
            n == CategoryText ? previewPalette.sidebar : n == ItemText ? previewPalette.body : previewPalette.header;
      }
      palette = previewPalette;
      accentFill = mixColor(accentColor, palette.body, 22);
      if (test && changed >= colorStart && changed < colorStart + ThemeColorCount) {
        auto live = palette.colors();
        liveColorVerified |= *live[changed - colorStart] == (COLORREF)std::stoul(values[changed].value) &&
                             serialize(model) == previewOriginalData;
      }
      repaintPalette();
    };
    const std::vector<std::wstring> pages{L"常规", L"窗口与搜索", L"外观", L"字体", L"终端", L"配色"};
    modal = true;
    bool accepted = form(hwnd, font, L"设置 · Light Launcher · 主窗口按两次 Ctrl+Q 退出",
                         fields, false, test, pages, initialPage, previewChanged);
    modal = false;
    if (test || !accepted) {
      palette = originalPalette;
      accentColor = originalAccent; accentFill = originalAccentFill;
      repaintPalette();
      return accepted && (!test || liveColorVerified);
    }
    auto checked = [&](int n) { return fields[n].value == L"1"; };
    auto number = [&](int n) { return std::stoi(fields[n].value); };
    draft.modifiers = mods[number(modifiers)];
    draft.hotkey = keys[number(key)];
    draft.fullscreenDnd = checked(dnd);
    draft.startHidden = checked(hidden);
    draft.doubleClick = checked(doubleClick);
    draft.relative = checked(relative);
    draft.hideAfter = checked(hideAfter);
    draft.hideBlur = checked(hideBlur);
    draft.topmost = checked(topmost);
    draft.lockSize = checked(lockSize);
    draft.lockPosition = checked(lockPosition);
    draft.lockLayout = checked(lockLayout);
    draft.sidebarWidth = number(sidebar);
    draft.smoothInput = checked(smooth);
    // Disabled controls retain the last valid value.
    draft.searchDelay = draft.smoothInput ? number(delay) : original.searchDelay;
    draft.view = number(viewMode);
    draft.iconSize = iconSizes[number(iconSize)];
    draft.lines = number(lines);
    draft.theme = files[number(themeIndex)];
    draft.themeColors = previewSettings.themeColors;
    draft.background = fields[backgroundField].value;
    draft.backgroundOpacity = number(opacity);
    for (int n = 0; n < TextRegionCount; ++n) draft.textStyles[n] = fields[fontStart + n].style;
    if (checked(resetFonts)) draft.textStyles = Settings{}.textStyles;
    if (checked(themeText))
      for (auto &style : draft.textStyles) style.color = -1;
    draft.terminalPath = fields[terminalPath].value.empty() ? defaultTerminalPath()
                        : absoluteTarget(fields[terminalPath].value, base);
    draft.terminalShell = fields[terminalShell].value.empty() ? defaultTerminalShell()
                         : absoluteTarget(fields[terminalShell].value, base);
    draft.terminalFormat = fields[terminalFormat].value;
    if (oldStartup != checked(startup) && !setStartup(checked(startup)))
      MessageBoxW(hwnd, L"开机启动设置失败，其他设置已保留。", L"设置", MB_OK | MB_ICONWARNING);
    model.settings = draft;
    if (draft.relative != original.relative)
      for (auto &item : model.items) makeRelative(item);
    SetWindowPos(hwnd, draft.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (draft.hotkey != original.hotkey || draft.modifiers != original.modifiers)
      hotkey->configure(draft.hotkey, draft.modifiers);
    fonts();
    applyTheme();
    save();
    refresh(false);
    return true;
  }
  void appearance() { settings(2); }
  void fontSettings() { settings(3); }
  void interactionSettings() { settings(1); }
  void terminalSettings() { settings(4); }
  HMENU createMenu(POINT point, bool header = false, bool tray = false) {
    HMENU menu = CreatePopupMenu();
    int id = itemAt(point), cat = catAt(point);
    bool locked = model.settings.lockLayout;
    auto separator = [](HMENU target) { AppendMenuW(target, MF_SEPARATOR, 0, nullptr); };
    auto entry = [](HMENU target, UINT command, const wchar_t *label, bool enabled = true) {
      AppendMenuW(target, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), command, label);
    };
    auto views = [&](int categoryId) {
      HMENU choices = CreatePopupMenu();
      entry(choices, 40, L"跟随全局设置");
      separator(choices);
      entry(choices, 41, L"图标");
      entry(choices, 42, L"列表");
      entry(choices, 43, L"平铺");
      int selected = -1;
      for (auto &category : model.categories)
        if (category.id == categoryId) selected = category.view;
      CheckMenuRadioItem(choices, 40, 43, selected + 41, MF_BYCOMMAND);
      AppendMenuW(menu, MF_POPUP, (UINT_PTR)choices, L"分类视图");
    };
    if (header || tray) {
      entry(menu, tray ? 1 : 54, tray ? L"显示主窗口" : L"隐藏到托盘");
      HMENU add = CreatePopupMenu();
      entry(add, 2, L"程序、文件或网址…");
      entry(add, 15, L"虚拟文件夹…");
      entry(add, 3, L"分类…");
      AppendMenuW(menu, MF_POPUP, (UINT_PTR)add, L"新建");
      separator(menu);
      AppendMenuW(menu, MF_STRING | (model.settings.topmost ? MF_CHECKED : 0), 52, L"窗口置顶\tCtrl+T");
      AppendMenuW(menu, MF_STRING | (locked ? MF_CHECKED : 0), 53, L"锁定拖动排序");
      separator(menu);
      entry(menu, 4, L"设置…\tCtrl+,");
      HMENU help = CreatePopupMenu();
      entry(help, 6, L"重新注册唤醒快捷键");
      entry(help, 7, L"关于 Light Launcher");
      AppendMenuW(menu, MF_POPUP, (UINT_PTR)help, L"帮助");
      separator(menu);
      entry(menu, 8, L"退出启动器\tCtrl+Q ×2");
    } else if (point.x >= 0 && point.x < sidebar() && point.y >= headerHeight()) {
      entry(menu, 3, L"新建分类…");
      if (cat) {
        entry(menu, 30, L"重命名分类…");
        separator(menu);
        auto position = std::find_if(model.categories.begin(), model.categories.end(),
                                    [&](auto &category) { return category.id == cat; });
        entry(menu, 32, L"向上移动", !locked && position != model.categories.begin());
        entry(menu, 33, L"向下移动", !locked && position + 1 != model.categories.end());
        views(cat);
        separator(menu);
        entry(menu, 31, L"删除分类…", model.categories.size() > 1);
      }
    } else if (id) {
      if (!selection.contains(id)) selection = {id};
      auto item = model.find(id);
      bool multiple = selection.size() > 1;
      bool fileTarget = item && item->kind == "app" && !PathIsURLW(item->target.c_str());
      if (multiple) {
        auto label = L"已选中 " + std::to_wstring(selection.size()) + L" 项";
        entry(menu, 0, label.c_str(), false);
      } else if (item) {
        if (item->kind == "app" || item->kind == "folder") {
          entry(menu, 10, item->kind == "folder" ? L"进入文件夹\tEnter" : L"打开\tEnter");
          SetMenuDefaultItem(menu, 10, FALSE);
        }
        if (fileTarget) {
          entry(menu, 21, L"在终端中运行");
          entry(menu, 11, L"以管理员身份运行");
          separator(menu);
          entry(menu, 12, L"打开所在位置");
          entry(menu, 20, L"Windows 系统菜单…");
        }
        if (item->kind != "spacer") {
          if (GetMenuItemCount(menu)) separator(menu);
          entry(menu, 13, item->kind == "folder" ? L"重命名文件夹…" : L"编辑…");
        }
        if (item->kind == "app") entry(menu, 19, L"刷新此图标");
      }
      HMENU move = CreatePopupMenu(), copy = CreatePopupMenu();
      for (size_t n = 0; n < model.categories.size(); ++n) {
        auto label = model.categories[n].name;
        // Escape literal ampersands, which native menus interpret as access keys.
        for (size_t pos = 0; (pos = label.find(L'&', pos)) != label.npos; pos += 2) label.insert(pos, 1, L'&');
        entry(move, (UINT)(1000 + n), label.c_str(), !locked);
        entry(copy, (UINT)(2000 + n), label.c_str());
      }
      AppendMenuW(menu, MF_POPUP | (locked ? MF_GRAYED : 0), (UINT_PTR)move, L"移动到分类");
      AppendMenuW(menu, MF_POPUP, (UINT_PTR)copy, L"复制到分类");
      separator(menu);
      auto remove = multiple ? L"从启动器移除 " + std::to_wstring(selection.size()) + L" 项…\tDel"
                             : std::wstring(L"从启动器移除…\tDel");
      entry(menu, 14, remove.c_str());
    } else {
      entry(menu, 2, L"添加程序、文件或网址…");
      entry(menu, 15, L"新建虚拟文件夹…");
      HMENU elements = CreatePopupMenu();
      entry(elements, 16, L"标题…");
      entry(elements, 17, L"空白占位");
      AppendMenuW(menu, MF_POPUP, (UINT_PTR)elements, L"添加布局元素");
      separator(menu);
      if (query.empty()) views(category);
      entry(menu, 18, L"当前文件夹按名称排序", !locked && query.empty());
      entry(menu, 19, L"刷新全部图标");
      separator(menu);
      entry(menu, 4, L"设置…\tCtrl+,");
    }
    return menu;
  }
  void menu(POINT point, bool header = false, bool tray = false) {
    modal = true;
    int id = itemAt(point), cat = catAt(point);
    HMENU m = createMenu(point, header, tray);
    POINT screen = point;
    if (tray)
      GetCursorPos(&screen);
    else
      ClientToScreen(hwnd, &screen);
    SetForegroundWindow(hwnd);
    int command =
        TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, hwnd, nullptr);
    DestroyMenu(m);
    modal = false;
    if (command >= 1000 && command < 1000 + (int)model.categories.size() && !model.settings.lockLayout) {
      int c = model.categories[command - 1000].id;
      auto selected = selection;
      for (int v : selected)
        model.move(v, c, 0);
      save();
      refresh();
    } else if (command >= 2000 && command < 2000 + (int)model.categories.size()) {
      int c = model.categories[command - 2000].id;
      std::vector<Item> copies;
      std::map<int, int> mapping;
      for (auto &i : model.items) {
        bool include = false;
        for (int v : selection)
          if (model.descendant(i.id, v)) {
            include = true;
            break;
          }
        if (include)
          copies.push_back(i);
      }
      for (auto &i : copies) {
        mapping[i.id] = model.nextId++;
      }
      for (auto i : copies) {
        i.id = mapping[i.id];
        i.parent = mapping.contains(i.parent) ? mapping[i.parent] : 0;
        i.category = c;
        model.items.push_back(i);
      }
      save();
      refresh();
    } else
      switch (command) {
      case 1:
        show();
        break;
      case 2:
        editItem(0);
        break;
      case 3:
        editCategory(true);
        break;
      case 4:
        settings();
        break;
      case 5:
        appearance();
        break;
      case 9:
        fontSettings();
        break;
      case 50:
        interactionSettings();
        break;
      case 51:
        terminalSettings();
        break;
      case 52:
        localShortcut('T', true);
        break;
      case 53:
        model.settings.lockLayout = !model.settings.lockLayout;
        save();
        break;
      case 54:
        hide();
        break;
      case 6:
        hotkey->configure(model.settings.hotkey, model.settings.modifiers);
        break;
      case 7:
        MessageBoxW(hwnd,
                    (L"Light Launcher 0.3\nC++ / Win32\n\n" + wakeHint() +
                     L"；可在设置 → 常规中改键。\n数据保存在程序目录 data\\launcher.json。"
                     L"\n关闭窗口隐藏到托盘；通过菜单退出。")
                        .c_str(),
                    L"关于", MB_OK);
        break;
      case 8:
        quitting = true;
        DestroyWindow(hwnd);
        break;
      case 10:
        run(id);
        break;
      case 21:
        run(id, false, false, true);
        break;
      case 11:
        run(id, true);
        break;
      case 12:
        run(id, false, true);
        break;
      case 13:
        editItem(id);
        break;
      case 14:
        deleteItems();
        break;
      case 15:
        editItem(0, "folder");
        break;
      case 16:
        editItem(0, "title");
        break;
      case 17: {
        Item i;
        i.category = category;
        i.parent = folder;
        i.kind = "spacer";
        model.add(i);
        save();
        refresh();
        break;
      }
      case 18:
        if (!model.settings.lockLayout && query.empty()) {
          model.sortByName(category, folder);
          save();
          refresh();
        }
        break;
      case 19:
        if (id && !header && !tray) {
          if (icons.contains(id)) { DestroyIcon(icons[id]); icons.erase(id); }
          requested.erase(id);
        } else {
          for (auto &p : icons) DestroyIcon(p.second);
          icons.clear();
          requested.clear();
        }
        refresh(false);
        break;
      case 20:
        if (auto item = model.find(id); item && item->kind == "app")
          shellMenu(*item, base);
        break;
      case 30:
        editCategory(false, cat);
        break;
      case 31:
        if (model.categories.size() > 1) {
          if (MessageBoxW(hwnd, L"删除分类及其中全部启动器记录？磁盘文件不会删除。", L"删除分类",
                          MB_YESNO | MB_ICONQUESTION) == IDYES) {
            std::erase_if(model.items, [&](auto &i) { return i.category == cat; });
            std::erase_if(model.categories, [&](auto &c) { return c.id == cat; });
            category = model.categories.front().id;
            folder = 0;
            save();
            refresh();
          }
        } else
          MessageBoxW(hwnd, L"至少保留一个分类。", L"Light Launcher", MB_OK);
        break;
      case 32:
      case 33:
        if (!model.settings.lockLayout) {
          for (size_t n = 0; n < model.categories.size(); n++)
            if (model.categories[n].id == cat) {
              int next = (int)n + (command == 32 ? -1 : 1);
              if (next >= 0 && next < (int)model.categories.size())
                std::swap(model.categories[n], model.categories[next]);
              break;
            }
          save();
          refresh(false);
        }
        break;
      case 40:
      case 41:
      case 42:
      case 43:
        for (auto &c : model.categories)
          if (c.id == (cat ? cat : category))
            c.view = command - 41;
        save();
        refresh(false);
        break;
      }
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  void drawText(HDC dc, const std::wstring &text, RECT r,
                UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS) {
    DrawTextW(dc, text.c_str(), (int)text.size(), &r, flags | DT_NOPREFIX);
  }
  void fill(HDC dc, RECT r, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color);
    FillRect(dc, &r, b);
    DeleteObject(b);
  }
  void paint(HDC supplied = nullptr) {
    PAINTSTRUCT ps{};
    bool dragActive = dragging && (downId || downCat);
    HRGN updateRegion = nullptr;
    if (!supplied) {
      updateRegion = CreateRectRgn(0, 0, 0, 0);
      GetUpdateRgn(hwnd, updateRegion, FALSE);
    }
    HDC dst = supplied ? supplied : BeginPaint(hwnd, &ps);
    if (!paintDC || paintWidth != width || paintHeight != height) {
      releasePaintBuffer();
      paintDC = CreateCompatibleDC(dst);
      paintBitmap = CreateCompatibleBitmap(dst, std::max(1, width), std::max(1, height));
      paintOriginal = SelectObject(paintDC, paintBitmap);
      paintWidth = width; paintHeight = height;
    }
    HDC dc = paintDC;
    int savedDC = SaveDC(dc);
    RECT dirty = supplied ? RECT{0, 0, width, height} : ps.rcPaint;
    if (updateRegion) {
      SelectClipRgn(dc, updateRegion);
      DeleteObject(updateRegion);
    } else
      IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, font);
    SetTextColor(dc, palette.text);
    fill(dc, {0, 0, width, height}, palette.body);
    fill(dc, {0, 0, width, headerHeight()}, palette.header);
    // 搜索条不使用描边，改为 d3d3d3 的整行色块；色块由子窗口背景色共用，
    // 因此单行输入始终看起来是一整条浅灰长条。
    RECT field = searchField();
    fill(dc, field, searchBackground());
    fill(dc, {0, headerHeight(), sidebar(), height}, palette.sidebar);
    if (background) {
      Gdiplus::Graphics g(dc);
      Gdiplus::ColorMatrix mat = {1,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  1,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  1,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  (float)model.settings.backgroundOpacity / 100,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  1};
      Gdiplus::ImageAttributes attr;
      attr.SetColorMatrix(&mat);
      g.DrawImage(
          background.get(), Gdiplus::Rect(sidebar(), top(), width - sidebar(), bottom() - top()), 0,
          0, (INT)background->GetWidth(), (INT)background->GetHeight(), Gdiplus::UnitPixel, &attr);
    }
    SelectObject(dc, regionFonts[HeaderText]);
    SetTextColor(dc, textColor(HeaderText));
    fill(dc, {sidebar() - px(1), headerHeight(), sidebar(), bottom()}, palette.selected);
    SelectObject(dc, regionFonts[HeaderText]);
    if (captionHover) fill(dc, captionButton(captionHover), palette.hover);
    drawText(dc, L"Light Launcher", {headerTextLeft, 0, width - px(120), captionHeight()});
    HPEN pen = CreatePen(PS_SOLID, px(1), palette.text);
    auto oldPen = SelectObject(dc, pen);
    int captionCenter = captionHeight() / 2;
    for (int j = 0; j < 3; j++) {
      MoveToEx(dc, width - px(93), captionCenter + px((j - 1) * 5), nullptr);
      LineTo(dc, width - px(73), captionCenter + px((j - 1) * 5));
    }
    MoveToEx(dc, width - px(39), captionCenter - px(6), nullptr);
    LineTo(dc, width - px(27), captionCenter + px(6));
    MoveToEx(dc, width - px(27), captionCenter - px(6), nullptr);
    LineTo(dc, width - px(39), captionCenter + px(6));
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    SelectObject(dc, regionFonts[CategoryText]);
    SetTextColor(dc, textColor(CategoryText));
    int categoryClip = SaveDC(dc);
    IntersectClipRect(dc, 0, headerHeight(), sidebar(), bottom());
    int categoryY = headerHeight() - catScroll;
    for (size_t n = 0; n < categoryHeights.size(); ++n) {
      RECT r{0, categoryY, sidebar(), categoryY + categoryHeights[n]};
      categoryY = r.bottom;
      if (r.bottom <= headerHeight() || r.top >= bottom())
        continue;
      bool isCategoryTarget = dragActive && dropTarget.category == model.categories[n].id;
      bool isCategorySource = dragActive && downCat && model.categories[n].id == downCat;
      if (model.categories[n].id == category)
        fill(dc, r, palette.selected);
      if (isCategoryTarget)
        fill(dc, r, accentFill);
      RECT row = r;
      r.left += px(10);
      r.right -= px(10) + (categoryOverflow ? scrollbarWidth() + px(1) : 0);
      paintLabel(dc, categoryLabels[n], r, true);
      if (isCategorySource) {
        RECT inner{row.left + px(2), row.top + px(2), row.right - px(2), row.bottom - px(2)};
        fadeRect(dc, inner, palette.sidebar, 168);
        dashedRect(dc, inner, mixColor(palette.text, palette.sidebar, 45));
      }
      if (isCategoryTarget) {
        RECT frame{r.left - px(7), r.top, r.right + px(7), r.bottom};
        frameRect(dc, frame, accentColor, px(2));
      }
    }
    RestoreDC(dc, categoryClip);
    SetTextColor(dc, palette.text);
    if (top() > headerHeight()) {
      SelectObject(dc, smallFont);
      std::wstring nav;
      if (!query.empty())
        nav = L"搜索结果 · " + std::to_wstring(visible.size());
      else {
        nav = L"‹ 返回上一级   /   ";
        if (auto f = model.find(folder))
          nav += f->name;
      }
      drawText(dc, nav, {sidebar() + px(18), headerHeight(), width - px(14), top()});
      SelectObject(dc, font);
    }
    SelectObject(dc, regionFonts[ItemText]);
    SetTextColor(dc, textColor(ItemText));
    int saved = SaveDC(dc);
    IntersectClipRect(dc, sidebar(), top(), width, bottom());
    SelectObject(dc, regionFonts[CategoryText]);
    SetTextColor(dc, textColor(CategoryText));
    for (auto &group : searchGroups) {
      int y = top() + group.y - scroll;
      int h = std::max(px(38), lineHeights[CategoryText] + px(12));
      RECT heading{sidebar() + px(12), y, width - px(18), y + h};
      fill(dc, heading, palette.hover);
      heading.left += px(8);
      drawText(dc, group.label, heading);
    }
    SelectObject(dc, regionFonts[ItemText]);
    SetTextColor(dc, textColor(ItemText));
    for (int k = 0; k < (int)visible.size(); k++) {
      auto r = itemRect(k);
      if (r.bottom < top() || r.top > bottom() || !RectVisible(dc, &r))
        continue;
      auto i = model.find(visible[k]);
      if (!i)
        continue;
      RECT box = r;
      InflateRect(&box, -px(3), -px(3));
      bool isSource = dragActive && downId && selection.contains(i->id);
      bool foldTarget = dragActive && dropTarget.item == i->id && dropTarget.mode == 1;
      if (selection.contains(i->id)) {
        fill(dc, box, palette.selected);
        fill(dc, {box.left, box.top + px(3), box.left + px(3), box.bottom - px(3)}, accentColor);
      }
      else if (hoverId == i->id && !dragActive)
        fill(dc, box, palette.hover);
      if (foldTarget)
        fill(dc, box, accentFill);
      if (i->kind != "spacer") {
        if (i->kind == "title") {
          auto headingFont = SelectObject(dc, regionFonts[CategoryText]);
          SetTextColor(dc, textColor(CategoryText));
          RECT label = box;
          label.left += px(8);
          drawText(dc, i->name, label);
          fill(dc, {label.left, box.bottom - px(1), box.right - px(8), box.bottom}, palette.selected);
          SelectObject(dc, headingFont);
          SetTextColor(dc, textColor(ItemText));
        } else {
          int size = px(model.settings.iconSize),
              x = view() == 0 ? (r.left + r.right - size) / 2 : r.left + px(12),
              y = view() == 0 ? r.top + px(12) : (r.top + r.bottom - size) / 2;
          if (i->kind == "folder") {
            fill(dc, {x, y + size / 4, x + size, y + size * 7 / 8}, RGB(240, 189, 70));
            fill(dc, {x, y + size / 8, x + size / 2, y + size / 3}, RGB(247, 201, 93));
          } else {
            HICON ico = icons.contains(i->id) ? icons[i->id] : LoadIconW(nullptr, IDI_APPLICATION);
            DrawIconEx(dc, x, y, ico, size, size, 0, nullptr, DI_NORMAL);
          }
          if (model.settings.lines > 0) {
            RECT label =
                view() == 0 ? RECT{r.left + px(5), y + size + px(6), r.right - px(5), r.bottom - px(4)}
                            : RECT{x + size + px(14), r.top + px(5), r.right - px(8), r.bottom - px(5)};
            const auto &lines = cachedLabel(dc, i->name, label.right - label.left,
                                   std::clamp(model.settings.lines, 1, 2));
            paintLabel(dc, lines, label, view() == 0, view() != 0);
          }
        }
      }
      // 原位置淡化：整格压向背景色，并留虚线框表示“已被拖走”。
      if (isSource) {
        fadeRect(dc, box, palette.body, 168);
        dashedRect(dc, box, mixColor(palette.text, palette.body, 45));
      }
      if (foldTarget)
        frameRect(dc, box, accentColor, px(2));
      if (dragActive && dropTarget.item == i->id && dropTarget.mode >= 2) {
        int edge = dropTarget.mode == 2 ? box.top : box.bottom;
        fill(dc, {box.left, edge - px(2), box.right, edge + px(2)}, accentColor);
      }
    }
    if (visible.empty()) {
      SelectObject(dc, font);
      drawText(dc, query.empty() ? L"拖入程序、文件或文件夹，即可添加" : L"没有匹配的项目",
               {sidebar() + px(20), top() + px(70), width - px(20), top() + px(110)},
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      SelectObject(dc, smallFont);
      drawText(
          dc, query.empty() ? L"右键添加网址 · " + wakeHint() : L"支持名称、别名、拼音和拼音首字母",
          {sidebar() + px(20), top() + px(115), width - px(20), top() + px(145)},
          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    RestoreDC(dc, saved);
    fill(dc, {0, bottom(), width, height}, palette.header);
    SelectObject(dc, regionFonts[StatusText]);
    SetTextColor(dc, textColor(StatusText));
    // 悬停项目时状态栏临时显示该项目名称，移开鼠标后恢复常规提示。
    drawText(dc, quitDeadline ? L"再次按 Ctrl+Q 退出启动器（3 秒内）"
                              : (hoverStatus.empty() ? status : hoverStatus),
             {px(12), bottom(), width - px(12), height});
    RestoreDC(dc, savedDC);
    BitBlt(dst, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
           dc, dirty.left, dirty.top, SRCCOPY);
    if (!supplied)
      EndPaint(hwnd, &ps);
  }
  void cancelQuit() {
    if (!quitDeadline)
      return;
    quitDeadline = 0;
    KillTimer(hwnd, QuitTimer);
    InvalidateRect(hwnd, nullptr, FALSE);
  }
  bool localShortcut(WPARAM key, bool control, bool repeat = false) {
    if (modal || !control || (key != 'L' && key != 'T' && key != 'Q' && key != VK_OEM_COMMA))
      return false;
    if (key == 'Q') {
      if (!repeat) {
        auto now = GetTickCount64();
        if (now < quitDeadline) {
          quitting = true;
          DestroyWindow(hwnd);
        } else {
          quitDeadline = now + QuitTimeoutMs;
          SetTimer(hwnd, QuitTimer, QuitTimeoutMs, nullptr);
          InvalidateRect(hwnd, nullptr, FALSE);
        }
      }
    } else if (key == 'L') {
      SetFocus(search);
      SendMessageW(search, EM_SETSEL, 0, -1);
    } else if (key == VK_OEM_COMMA) {
      // Ctrl+, 打开统一设置窗口；按住不放不重复打开。
      if (!repeat)
        settings(0);
    } else if (!repeat) {
      bool wanted = !model.settings.topmost;
      if (SetWindowPos(hwnd, wanted ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        model.settings.topmost = wanted;
        status = wanted ? L"窗口已置顶 · Ctrl+T 取消置顶" : L"窗口已取消置顶 · Ctrl+T 置顶";
        save();
        InvalidateRect(hwnd, nullptr, FALSE);
      }
    }
    return true;
  }
  void key(WPARAM k) {
    if (!composing && (k == VK_RETURN || k == VK_UP || k == VK_DOWN) && textOf(search) != query)
      refresh();
    if (k == VK_ESCAPE) {
      if (!textOf(search).empty()) {
        SetWindowTextW(search, L"");
        return; // Clear the query first, keeping the current input focus.
      }
      HWND focus = GetFocus();
      if (!selection.empty() || (focus && focus != hwnd && IsChild(hwnd, focus))) {
        for (int id : selection) invalidateItem(id);
        selection.clear();
        SetFocus(hwnd); // The top-level window is the neutral keyboard target.
        setHover(0);
        updateTooltip(0);
        repaintSearch();
      } else
        hide();
      return;
    }
    if (k == VK_DELETE && GetFocus() != search) {
      deleteItems();
      return;
    }
    if (k == VK_RETURN) {
      if (!selection.empty())
        run(*selection.begin());
      else if (!visible.empty())
        run(visible.front());
      return;
    }
    if (k == VK_TAB) {
      tabNavigate((GetKeyState(VK_SHIFT) & 0x8000) != 0);
      return;
    }
    if (k == VK_DOWN || k == VK_UP || k == VK_LEFT || k == VK_RIGHT) {
      int pos = -1;
      if (!selection.empty()) {
        auto it = std::find(visible.begin(), visible.end(), *selection.begin());
        if (it != visible.end())
          pos = (int)(it - visible.begin());
      }
      int step = k == VK_DOWN ? columns() : k == VK_UP ? -columns() : k == VK_LEFT ? -1 : 1;
      if (!query.empty() && pos >= 0 && (k == VK_DOWN || k == VK_UP)) {
        auto current = itemRect(pos);
        int next = pos, bestY = INT_MAX, bestX = INT_MAX;
        for (int n = 0; n < (int)visible.size(); ++n) {
          auto candidate = itemRect(n);
          int dy = (candidate.top - current.top) * (k == VK_DOWN ? 1 : -1);
          int dx = abs(candidate.left - current.left);
          if (dy > 0 && (dy < bestY || (dy == bestY && dx < bestX))) {
            next = n; bestY = dy; bestX = dx;
          }
        }
        pos = next;
      } else
        pos = std::clamp(pos < 0 ? 0 : pos + step, 0, std::max(0, (int)visible.size() - 1));
      selectAndReveal(pos);
      return;
    }
    if (k == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) && GetFocus() != search) {
      selection = {visible.begin(), visible.end()};
      InvalidateRect(hwnd, nullptr, FALSE);
    }
  }
  void capture(const wchar_t *filename = L"smoke-preview.png") {
    UpdateWindow(hwnd);
    HDC dc = GetDC(hwnd), mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, width, height);
    auto old = SelectObject(mem, bmp);
    paint(mem);
    RECT editRect{};
    GetWindowRect(search, &editRect);
    MapWindowPoints(nullptr, hwnd, (POINT *)&editRect, 2);
    int saved = SaveDC(mem);
    SetViewportOrgEx(mem, editRect.left, editRect.top, nullptr);
    SendMessageW(search, WM_PRINT, (WPARAM)mem, PRF_CLIENT | PRF_ERASEBKGND);
    RestoreDC(mem, saved);
    for (HWND bar : {scrollbar, categoryScrollbar}) {
      if (!bar || !IsWindowVisible(bar)) continue;
      RECT barRect{};
      GetWindowRect(bar, &barRect);
      MapWindowPoints(nullptr, hwnd, (POINT *)&barRect, 2);
      saved = SaveDC(mem);
      SetViewportOrgEx(mem, barRect.left, barRect.top, nullptr);
      SendMessageW(bar, WM_PRINT, (WPARAM)mem, PRF_CLIENT | PRF_ERASEBKGND);
      RestoreDC(mem, saved);
    }
    SelectObject(mem, old);
    {
      Gdiplus::Bitmap image(bmp, nullptr);
      CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
      image.Save((base / filename).c_str(), &png);
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(hwnd, dc);
  }
  void captureWindow(HWND target, const wchar_t *filename) {
    if (!target)
      return;
    RECT r{};
    GetWindowRect(target, &r);
    int w = std::max<int>(1, r.right - r.left), h = std::max<int>(1, r.bottom - r.top);
    HDC dc = GetWindowDC(target), memory = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    auto previous = SelectObject(memory, bmp);
    SendMessageW(target, WM_PRINTCLIENT, (WPARAM)memory, PRF_CLIENT);
    SelectObject(memory, previous);
    {
      Gdiplus::Bitmap image(bmp, nullptr);
      CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
      image.Save((base / filename).c_str(), &png);
    }
    DeleteObject(bmp);
    DeleteDC(memory);
    ReleaseDC(target, dc);
  }
  void smokeTest() {
    auto fail = [&](const char *reason) {
      std::ofstream(base / L"smoke-result.txt") << "FAIL: " << reason;
      KillTimer(hwnd, 99);
      if (testHost)
        DestroyWindow(testHost);
      DestroyWindow(hwnd);
    };
    auto sendHotkey = [&]() {
      if (!inputTest) {
        hotkey->simulateForTest();
        return true;
      }
      INPUT in[6]{};
      WORD keys[] = {VK_CONTROL, VK_MENU, VK_F11, VK_F11, VK_MENU, VK_CONTROL};
      for (int n = 0; n < 6; n++) {
        in[n].type = INPUT_KEYBOARD;
        in[n].ki.wVk = keys[n];
        in[n].ki.dwFlags = n >= 3 ? KEYEVENTF_KEYUP : 0;
      }
      return SendInput(6, in, sizeof(INPUT)) == 6;
    };
    if (smokeStage == 0) {
      POINT caption{width / 2, px(16)}, button{width - px(30), px(16)};
      ClientToScreen(hwnd, &caption);
      ClientToScreen(hwnd, &button);
      RECT searchBounds{};
      GetWindowRect(search, &searchBounds);
      MapWindowPoints(nullptr, hwnd, (POINT *)&searchBounds, 2);
      if (SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(caption.x, caption.y)) != HTCAPTION ||
          SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(button.x, button.y)) != HTCLIENT ||
          searchBounds.top < captionHeight() + px(6) || searchBounds.bottom > headerHeight()) {
        fail("full-width caption drag band and separate search/buttons");
        return;
      }
      // 搜索条横向撑满整个窗口宽度：左右两侧不留内边距。
      if (searchBounds.left > 0 || searchBounds.right < width) {
        fail("search box spans the whole window width");
        return;
      }
      // 输入文字与占位文本共用边距：原有半字符缩进再增加一个空格宽度。
      DWORD margins = (DWORD)SendMessageW(search, EM_GETMARGINS, 0, 0);
      int indent = LOWORD(margins);
      if (indent != headerTextLeft ||
          abs((searchBounds.top - searchTop()) - (searchBottom() - searchBounds.bottom)) > 1 ||
          searchBounds.bottom - searchBounds.top != searchTextHeight) {
        fail("search text vertically centered and aligned with title");
        return;
      }
      HDC searchDc = GetDC(search);
      auto oldSearchFont = SelectObject(searchDc, regionFonts[SearchText]);
      TEXTMETRICW searchMetrics{};
      SIZE searchSpace{};
      GetTextMetricsW(searchDc, &searchMetrics);
      GetTextExtentPoint32W(searchDc, L" ", 1, &searchSpace);
      SelectObject(searchDc, oldSearchFont);
      ReleaseDC(search, searchDc);
      if (indent != std::max(px(1), (int)searchMetrics.tmAveCharWidth / 2) +
                        std::max(1L, searchSpace.cx)) {
        fail("search text indent includes one extra space");
        return;
      }
      // 失焦白框：DWM 顶层窗口边框已关闭。系统不提供该属性时跳过检查，
      // 避免在旧版 Windows 上误报。
      COLORREF borderColor = 0;
      if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &borderColor,
                                          sizeof(borderColor))) &&
          borderColor != 0xFFFFFFFE) {
        fail("dwm frame border disabled");
        return;
      }
      // 圆角已关闭：DWM 圆角会在四角露出桌面，观感上像内容没顶到边。
      int cornerPref = -1;
      if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */,
                                          &cornerPref, sizeof(cornerPref))) &&
          cornerPref != 1 /* DWMWCP_DONOTROUND */) {
        fail("square window corners");
        return;
      }
      // 客户区必须与窗口矩形完全重合：只要小一圈，首帧就会被系统按缩放
      // 边框算出内缩，四边出现一圈背景色 padding。
      RECT wr{}, cr{};
      GetWindowRect(hwnd, &wr);
      GetClientRect(hwnd, &cr);
      if (wr.right - wr.left != cr.right || wr.bottom - wr.top != cr.bottom) {
        fail("client area covers whole window");
        return;
      }
      // 首个 WM_SIZE 就必须是满幅：否则第一帧会画出一圈系统边框 padding。
      if (firstClientWidth != wr.right - wr.left || firstClientHeight != wr.bottom - wr.top) {
        fail("no system frame on the very first layout");
        return;
      }
      // 搜索条为 d3d3d3 色块：编辑框底色画刷必须是同一颜色，否则输入区会
      // 与父窗口绘制的色块出现双色分界。
      HDC probe = GetDC(hwnd);
      auto brush = (HBRUSH)SendMessageW(hwnd, WM_CTLCOLOREDIT, (WPARAM)probe, (LPARAM)search);
      LOGBRUSH logBrush{};
      bool barColor = brush && GetObjectW(brush, sizeof(logBrush), &logBrush) &&
                      logBrush.lbColor == searchBackground();
      ReleaseDC(hwnd, probe);
      if (!barColor) {
        fail("search bar background colour");
        return;
      }
      model.settings.lockPosition = true;
      bool captionLocked = SendMessageW(hwnd, WM_NCHITTEST, 0,
                                       MAKELPARAM(caption.x, caption.y)) == HTCLIENT;
      model.settings.lockPosition = false;
      if (!captionLocked) { fail("caption position lock"); return; }
      HMENU sidebarMenu = createMenu({px(10), bottom() - px(5)});
      bool canAddCategory =
          GetMenuItemCount(sidebarMenu) == 1 && GetMenuItemID(sidebarMenu, 0) == 3;
      DestroyMenu(sidebarMenu);
      if (!canAddCategory) {
        fail("empty sidebar category menu");
        return;
      }
      auto settingsBefore = serialize(model);
      if (!settings(0, true) || serialize(model) != settingsBefore) {
        fail("settings pages, validation, dependencies or uncommitted state");
        return;
      }
      Palette savedScheme = palette;
      savedScheme.categoryText = RGB(0, 0, 0);
      savedScheme.categoryTextCustom = true;
      savedScheme.header = RGB(12, 34, 56);
      auto schemePath = base / L"smoke-data" / L"theme-roundtrip-test.json";
      std::wstring schemeError;
      if (!savePaletteScheme(savedScheme, L"自定义配色测试 中文", schemePath, schemeError)) {
        fail("save named palette scheme"); return;
      }
      Settings schemeSettings = model.settings;
      schemeSettings.theme = schemePath.wstring();
      schemeSettings.themeColors.fill(-1);
      auto loadedScheme = readPalette(schemeSettings);
      auto expectedColors = savedScheme.colors(), actualColors = loadedScheme.colors();
      bool schemeMatches = loadedScheme.categoryTextCustom;
      for (size_t n = 0; n < expectedColors.size(); ++n)
        schemeMatches &= *expectedColors[n] == *actualColors[n];
      {
        std::ifstream input(schemePath);
        auto data = nlohmann::json::parse(input);
        schemeMatches &= wide(data.at("displayName").get<std::string>()) == L"自定义配色测试 中文";
      }
      fs::remove(schemePath);
      if (!schemeMatches) { fail("named palette scheme reload including black category text"); return; }
      auto beforeSchemePreview = palette;
      palette = loadedScheme;
      bool categoryOverrideApplied = textColor(CategoryText) == RGB(0, 0, 0);
      palette = beforeSchemePreview;
      if (!categoryOverrideApplied) { fail("category text palette override priority"); return; }
      auto dropPath = expandPath(L"%windir%\\system32\\notepad.exe", base);
      SIZE_T bytes = sizeof(DROPFILES) + (dropPath.size() + 2) * sizeof(wchar_t);
      HGLOBAL block = GlobalAlloc(GHND, bytes);
      auto drop = (DROPFILES *)GlobalLock(block);
      drop->pFiles = sizeof(DROPFILES);
      drop->fWide = TRUE;
      memcpy((BYTE *)drop + sizeof(DROPFILES), dropPath.c_str(), dropPath.size() * sizeof(wchar_t));
      GlobalUnlock(block);
      addPaths((HDROP)block);
      if (model.items.empty() || model.items.back().target != dropPath) {
        fail("drag-drop absolute target");
        return;
      }
      Item i;
      i.category = category;
      i.name = L"测试记事本：一个超过两行显示范围的应用程序名称";
      i.target = L"%windir%\\system32\\notepad.exe";
      model.add(i);
      i.name = L"文件资源管理器";
      i.target = L"%windir%\\explorer.exe";
      model.add(i);
      i.name = L"项目文件夹";
      i.target = base.wstring();
      model.add(i);
      Item f;
      f.kind = "folder";
      f.category = category;
      f.name = L"开发工具";
      int folderId = model.add(f);
      refresh();
      Item heading;
      heading.kind = "title";
      heading.category = category;
      heading.name = L"反汇编与反编译";
      int headingId = model.add(heading);
      Item afterHeading;
      afterHeading.category = category;
      afterHeading.name = L"分组中的应用";
      int afterHeadingId = model.add(afterHeading);
      refresh();
      auto headingRect = rectForId(headingId), nextRect = rectForId(afterHeadingId);
      if (headingRect.left != sidebar() + px(12) || headingRect.right != width - px(20) ||
          nextRect.top < headingRect.bottom || nextRect.left != headingRect.left) {
        fail("full-width section heading and following row"); return;
      }
      capture(L"smoke-sections-preview.png");
      model.erase(headingId);
      model.erase(afterHeadingId);
      refresh();
      // Repeated paints reuse the backing bitmap and wrapped text, while hover dirties
      // only its own cell and the status bar rather than the sidebar or the full window.
      HDC paintProbe = GetDC(hwnd);
      paint(paintProbe);
      HBITMAP reusable = paintBitmap;
      size_t wrappedCount = labelCache.size();
      paint(paintProbe);
      ReleaseDC(hwnd, paintProbe);
      if (paintBitmap != reusable || labelCache.size() != wrappedCount) {
        fail("paint buffer and text layout reuse"); return;
      }
      UpdateWindow(hwnd);
      setHover(visible.front());
      HRGN dirty = CreateRectRgn(0, 0, 0, 0);
      GetUpdateRgn(hwnd, dirty, FALSE);
      bool sidebarDirty = PtInRegion(dirty, sidebar() / 2, (top() + bottom()) / 2) != FALSE;
      DeleteObject(dirty);
      if (sidebarDirty) { fail("hover invalidates only cell and status"); return; }
      reportError(L"保存失败测试：点击状态栏查看完整信息");
      if (statusText() != errorStatus) { fail("errors take priority over hover names"); return; }
      errorStatus.clear();
      setHover(0);
      updateHeaderTips();
      TOOLINFOW headerTip{sizeof(headerTip)};
      headerTip.hwnd = hwnd; headerTip.uId = 2;
      if (!SendMessageW(tooltip, TTM_GETTOOLINFOW, 0, (LPARAM)&headerTip)) {
        fail("caption tooltips registered"); return;
      }
      SetFocus(search);
      selection = {visible.front()};
      key(VK_ESCAPE);
      if (GetFocus() != hwnd || !selection.empty() || !IsWindowVisible(hwnd)) {
        fail("first Escape clears input focus and selection"); return;
      }
      selection = {visible.front()};
      key(VK_ESCAPE);
      if (!selection.empty() || !IsWindowVisible(hwnd)) {
        fail("Escape clears selected item without hiding"); return;
      }
      key(VK_ESCAPE);
      if (IsWindowVisible(hwnd)) { fail("Escape hides neutral window"); return; }
      show();
      SetWindowTextW(search, L"escape clear before defocus probe");
      refresh();
      SetFocus(search);
      key(VK_ESCAPE);
      if (!textOf(search).empty() || !query.empty() || GetFocus() != search || !IsWindowVisible(hwnd)) {
        fail("first Escape clears text and preserves input focus"); return;
      }
      key(VK_ESCAPE);
      if (GetFocus() != hwnd || !selection.empty() || !IsWindowVisible(hwnd)) {
        fail("second Escape clears focus and selection without hiding"); return;
      }
      key(VK_ESCAPE);
      if (IsWindowVisible(hwnd)) { fail("third Escape hides after clearing text and focus"); return; }
      show();
      SetWindowTextW(search, L"");
      refresh(false);
      auto pointFor = [&](int itemId) {
        auto position = std::find(visible.begin(), visible.end(), itemId);
        RECT rect = itemRect((int)(position - visible.begin()));
        return POINT{rect.left + px(8), rect.top + px(8)};
      };
      auto folderMenu = createMenu(pointFor(folderId));
      bool validFolder = GetMenuState(folderMenu, 10, MF_BYCOMMAND) != (UINT)-1 &&
          GetMenuState(folderMenu, 11, MF_BYCOMMAND) == (UINT)-1 &&
          GetMenuState(folderMenu, 12, MF_BYCOMMAND) == (UINT)-1 &&
          GetMenuItemID(folderMenu, GetMenuItemCount(folderMenu) - 1) == 14;
      DestroyMenu(folderMenu);
      selection = {visible[0], visible[1]};
      auto multipleMenu = createMenu(pointFor(visible[0]));
      bool validMultiple = GetMenuState(multipleMenu, 10, MF_BYCOMMAND) == (UINT)-1 &&
          GetMenuState(multipleMenu, 13, MF_BYCOMMAND) == (UINT)-1;
      DestroyMenu(multipleMenu);
      auto headerMenu = createMenu({0, 0}, true);
      bool validHeader = GetMenuState(headerMenu, 4, MF_BYCOMMAND) != (UINT)-1 &&
          GetMenuState(headerMenu, 5, MF_BYCOMMAND) == (UINT)-1;
      DestroyMenu(headerMenu);
      selection.clear();
      if (!validFolder || !validMultiple || !validHeader) {
        fail("context menus respect item type and multi-selection");
        return;
      }
      SetWindowTextW(search, L"ceshi");
      refresh();
      if (visible.size() != 1) {
        fail("pinyin search");
        return;
      }
      SetWindowTextW(search, L"");
      model.categories[0].name = L"常用工具与日常办公应用分类";
      model.categories.push_back({model.nextId++, L"开发工具与项目管理"});
      model.categories.push_back({model.nextId++, L"文档"});
      refresh();
      if (categoryHeights[0] <= px(44) ||
          catAt({px(20), headerHeight() + categoryHeights[0] - 1}) != category ||
          catAt({px(20), headerHeight() + categoryHeights[0] + 1}) != model.categories[1].id) {
        fail("multiline category hit testing");
        return;
      }
      auto originalCategories = model.categories;
      for (int n = 0; n < 30; ++n)
        model.categories.push_back({model.nextId++, L"滚动分类测试 " + std::to_wstring(n)});
      layout();
      if (!categoryOverflow || IsWindowVisible(categoryScrollbar)) {
        fail("overflowing category scrollbar stays hidden until scrolling"); return;
      }
      SendMessageW(hwnd, WM_VSCROLL, SB_BOTTOM, (LPARAM)categoryScrollbar);
      SCROLLINFO categoryInfo{sizeof(categoryInfo), SIF_ALL};
      GetScrollInfo(categoryScrollbar, SB_CTL, &categoryInfo);
      if (!IsWindowVisible(categoryScrollbar) || catScroll <= 0 ||
          catScroll != categoryContentHeight - (bottom() - headerHeight()) ||
          categoryInfo.nPos != catScroll) {
        fail("category scrollbar bottom and range"); return;
      }
      capture(L"smoke-category-scrollbar.png");
      categoryScrollDeadline = 0;
      tickCategoryScrollbar();
      if (categoryScrollOpacity >= 100 || !IsWindowVisible(categoryScrollbar)) {
        fail("category scrollbar fades after inactivity"); return;
      }
      for (int n = 0; n < 7; ++n) tickCategoryScrollbar();
      layout();
      if (categoryScrollOpacity || IsWindowVisible(categoryScrollbar)) {
        fail("idle category scrollbar hides and layout does not reveal it"); return;
      }
      SendMessageW(hwnd, WM_VSCROLL, SB_TOP, (LPARAM)categoryScrollbar);
      SendMessageW(hwnd, WM_VSCROLL, SB_LINEDOWN, (LPARAM)categoryScrollbar);
      if (catScroll != px(44)) { fail("category scrollbar line scroll"); return; }
      POINT wheelPoint{px(30), headerHeight() + px(30)};
      ClientToScreen(hwnd, &wheelPoint);
      SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)-WHEEL_DELTA),
                   MAKELPARAM(wheelPoint.x, wheelPoint.y));
      GetScrollInfo(categoryScrollbar, SB_CTL, &categoryInfo);
      if (catScroll != px(88) || categoryInfo.nPos != catScroll) {
        fail("category wheel synchronizes scrollbar"); return;
      }
      RECT thumbProbe = scrollThumb(categoryScrollbar);
      int thumbX = (thumbProbe.left + thumbProbe.right) / 2;
      SendMessageW(categoryScrollbar, WM_LBUTTONDOWN, MK_LBUTTON,
                   MAKELPARAM(thumbX, (thumbProbe.top + thumbProbe.bottom) / 2));
      SendMessageW(categoryScrollbar, WM_MOUSEMOVE, MK_LBUTTON,
                   MAKELPARAM(thumbX, bottom() - headerHeight()));
      SendMessageW(categoryScrollbar, WM_LBUTTONUP, 0,
                   MAKELPARAM(thumbX, bottom() - headerHeight()));
      SendMessageW(categoryScrollbar, WM_MOUSELEAVE, 0, 0);
      if (catScroll != categoryContentHeight - (bottom() - headerHeight()) ||
          categoryScrollVisual.dragging || GetCapture() == categoryScrollbar) {
        fail("custom scrollbar thumb drags to bottom and releases capture"); return;
      }
      model.categories = std::move(originalCategories);
      layout();
      if (categoryOverflow || IsWindowVisible(categoryScrollbar) || catScroll) {
        fail("category scrollbar hides when content fits"); return;
      }
      int firstHeight = categoryHeights[0];
      catScroll = px(20);
      if (catAt({px(20), headerHeight() + firstHeight - px(20) + 1}) != model.categories[1].id) {
        fail("scrolled category hit testing");
        return;
      }
      catScroll = 0;
      auto last = model.items.back();
      Item second = last;
      second.category = model.categories[1].id;
      second.parent = 0;
      second.kind = "app";
      second.name = L"测试跨分类";
      second.target = L"C:\\long path\\test.exe";
      int secondId = model.add(second);
      SetWindowTextW(search, L"测试");
      refresh();
      if (searchGroups.size() != 2 || visible.size() != 2 ||
          model.find(visible[0])->category != category ||
          model.find(visible[1])->category != second.category ||
          itemRect(1).top <= itemRect(0).bottom) {
        fail("grouped search layout and order");
        return;
      }
      auto hitRect = itemRect(1);
      if (itemAt({hitRect.left + 3, hitRect.top + 3}) != secondId ||
          itemAt({hitRect.left + 3, hitRect.top - px(10)}) != 0 ||
          itemHint(secondId).find(second.target) == std::wstring::npos) {
        fail("group header hit testing and full path tooltip");
        return;
      }
      capture(L"smoke-search-groups.png");
      updateTooltip(secondId);
      TOOLINFOW hintInfo{sizeof(hintInfo)};
      wchar_t hintBuffer[32768]{};
      hintInfo.hwnd = hwnd;
      hintInfo.uId = 1;
      hintInfo.lpszText = hintBuffer;
      if (!SendMessageW(tooltip, TTM_GETTOOLINFOW, 0, (LPARAM)&hintInfo) ||
          !hintInfo.lpszText || std::wstring(hintInfo.lpszText) != itemHint(secondId) ||
          hintInfo.rect.bottom <= hintInfo.rect.top) {
        fail("tooltip text and item bounds");
        return;
      }
      // Tab / Shift+Tab 在多个搜索结果之间循环移动选中项，并保持结果可见。
      tabNavigate(false);
      bool tabFirst = selection.size() == 1 && selection.contains(visible[0]);
      tabNavigate(false);
      bool tabSecond = selection.size() == 1 && selection.contains(visible[1]);
      tabNavigate(false);
      bool tabWrapped = selection.size() == 1 && selection.contains(visible[0]);
      selection.clear();
      tabNavigate(true);
      bool shiftTabLast = selection.size() == 1 && selection.contains(visible[1]);
      if (!tabFirst || !tabSecond || !tabWrapped || !shiftTabLast) {
        fail("tab cycles search results");
        return;
      }
      // 悬停项目时底部状态栏显示应用名，移开后清空。
      setHover(secondId);
      capture(L"smoke-tab-hover.png");
      if (hoverStatus != model.find(secondId)->name) {
        fail("hover shows item name in status bar");
        return;
      }
      setHover(0);
      if (!hoverStatus.empty()) {
        fail("hover name cleared on leave");
        return;
      }
      selection = {visible.front()};
      key(VK_DOWN);
      if (!selection.contains(secondId)) {
        fail("keyboard navigation across search groups");
        return;
      }
      model.erase(secondId);
      SetWindowTextW(search, L"");
      refresh();
      std::vector<Field> editFields{{L"名称", L"spyxx_amd64"},
          {L"目标 / 网址", L"C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\Common7\\Tools\\spyxx_amd64.exe", 3},
          {L"启动参数", L"--example"}, {L"起始目录", L"C:\\Program Files\\Example"},
          {L"图标文件", L"", 3}, {L"搜索别名", L"测试"},
          {L"管理员运行", L"0", 1}, {L"启动方式", L"0", 2, {L"在终端中运行"}},
          {L"终端命令（可选，例：python %FILE% -h）", L"python %FILE% -h"}};
      if (!form(hwnd, font, L"编辑项目", editFields, true, true) ||
          editFields[1].value.find(L"spyxx_amd64.exe") == std::wstring::npos) {
        fail("large scrollable item editor");
        return;
      }
      int oldSide = model.settings.sidebarWidth;
      SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sidebar(), px(100)));
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(px(220), px(100)));
      SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(px(220), px(100)));
      if (model.settings.sidebarWidth != 220 || resizingSidebar || sidebar() != px(220)) {
        fail("sidebar resize");
        return;
      }
      model.settings.sidebarWidth = oldSide;
      layout();
      model.settings.lockSize = model.settings.lockPosition = true;
      POINT edge{1, 1}, header{px(30), px(30)};
      ClientToScreen(hwnd, &edge);
      ClientToScreen(hwnd, &header);
      if (SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(edge.x, edge.y)) != HTCLIENT ||
          SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(header.x, header.y)) != HTCLIENT) {
        fail("window size and position locks");
        return;
      }
      SendMessageW(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
      if (IsZoomed(hwnd)) {
        fail("locked maximize");
        return;
      }
      model.settings.lockSize = model.settings.lockPosition = false;
      model.settings.searchDelay = 2000;
      model.settings.smoothInput = true;
      SetFocus(hwnd);
      SendMessageW(hwnd, WM_CHAR, L'c', 0);
      if (GetFocus() != search || textOf(search) != L"c" || !query.empty()) {
        fail("type to search with debounce");
        return;
      }
      SetWindowTextW(search, L"ceshi");
      SendMessageW(hwnd, WM_TIMER, 2, 0);
      if (query != L"ceshi" || visible.size() != 1) {
        fail("delayed latest query");
        return;
      }
      SetWindowTextW(search, L"");
      model.settings.smoothInput = false;
      SetWindowTextW(search, L"ceshi");
      if (query != L"ceshi" || visible.size() != 1) {
        fail("immediate search");
        return;
      }
      SetWindowTextW(search, L"");
      SendMessageW(search, WM_IME_STARTCOMPOSITION, 0, 0);
      SetWindowTextW(search, L"ceshi");
      if (!query.empty()) {
        fail("IME intermediate search suppressed");
        return;
      }
      SendMessageW(search, WM_IME_ENDCOMPOSITION, 0, 0);
      if (query != L"ceshi") {
        fail("IME committed search");
        return;
      }
      SetWindowTextW(search, L"");
      model.settings.smoothInput = true;
      model.settings.searchDelay = 150;
      SetFocus(hwnd);
      localShortcut('L', true);
      if (GetFocus() != search) {
        fail("Ctrl+L search focus");
        return;
      }
      localShortcut('T', true);
      if (!model.settings.topmost || !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        fail("Ctrl+T topmost enable");
        return;
      }
      localShortcut('T', true, true);
      if (!model.settings.topmost) {
        fail("Ctrl+T repeat suppression");
        return;
      }
      localShortcut('T', true);
      if (model.settings.topmost || (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        fail("Ctrl+T topmost disable");
        return;
      }
      // Ctrl+, 必须是已绑定的窗口内快捷键；用 repeat 触发一次，只验证按键映射，
      // 不实际打开模态设置窗口。
      if (!localShortcut(VK_OEM_COMMA, true, true) || localShortcut(VK_OEM_COMMA, false)) {
        fail("Ctrl+, settings shortcut mapping");
        return;
      }
      // —— 窗口右边缘缩放与图标拖动反馈 ——
      SetWindowTextW(search, L"");
      refresh();
      if (visible.size() < 3) {
        fail("drag feedback setup");
        return;
      }
      RECT bar{};
      GetWindowRect(scrollbar, &bar);
      POINT barPoint{bar.left, bar.top};
      ScreenToClient(hwnd, &barPoint);
      if (barPoint.x + (bar.right - bar.left) != width) {
        fail("scrollbar is not flush with right edge");
        return;
      }
      POINT rightEdge{width - 2, (top() + bottom()) / 2};
      ClientToScreen(hwnd, &rightEdge);
      if (SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(rightEdge.x, rightEdge.y)) != HTRIGHT) {
        fail("right edge resize hit test");
        return;
      }
      // 收缩窗口并放大图标，强制出现滚动条，确认右边缘的命中仍属于主窗口而不是子窗口。
      RECT originalBox{};
      GetWindowRect(hwnd, &originalBox);
      int originalIcon = model.settings.iconSize;
      model.settings.iconSize = 72;
      SetWindowPos(hwnd, nullptr, originalBox.left, originalBox.top, px(560), px(360),
                   SWP_NOZORDER | SWP_NOACTIVATE);
      layout();
      if (IsWindowVisible(scrollbar)) {
        POINT edgeProbe{width - px(3), (top() + bottom()) / 2};
        ClientToScreen(hwnd, &edgeProbe);
        HWND hit = WindowFromPoint(edgeProbe);
        if (hit && hit != hwnd && IsChild(hwnd, hit)) {
          fail("child window owns right resize border");
          return;
        }
        capture(L"smoke-resize-edge.png");
      } else {
        fail("scrollbar visible with overflowing content");
        return;
      }
      SetWindowPos(hwnd, nullptr, originalBox.left, originalBox.top,
                   originalBox.right - originalBox.left, originalBox.bottom - originalBox.top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      model.settings.iconSize = originalIcon;
      refresh();
      auto indexIn = [&](int id) {
        for (size_t n = 0; n < visible.size(); ++n)
          if (visible[n] == id)
            return (int)n;
        return -1;
      };
      int dragId = visible[0], anchorId = visible[1];
      RECT cell = itemRect(0);
      POINT grab{cell.left + px(24), cell.top + px(20)};
      POINT centre{grab.x + px(30), grab.y + px(8)};
      SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(grab.x, grab.y));
      COLORREF plainColor = samplePixel(cell.left + px(5), cell.top + px(5));
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(centre.x, centre.y));
      if (!dragging || !ghost || !IsWindowVisible(ghost)) {
        fail("drag ghost window");
        return;
      }
      RECT ghostRect{};
      GetWindowRect(ghost, &ghostRect);
      POINT cursor = centre;
      ClientToScreen(hwnd, &cursor);
      if (ghostRect.left < cursor.x || ghostRect.left > cursor.x + px(48) ||
          ghostRect.top < cursor.y || ghostRect.top > cursor.y + px(48)) {
        fail("drag ghost follows cursor");
        return;
      }
      COLORREF fadedColor = samplePixel(cell.left + px(5), cell.top + px(5));
      captureWindow(ghost, L"smoke-drag-ghost.png");
      int plain = (int)GetRValue(plainColor) + GetGValue(plainColor) + GetBValue(plainColor);
      int faded = (int)GetRValue(fadedColor) + GetGValue(fadedColor) + GetBValue(fadedColor);
      if (plainColor == CLR_INVALID || faded <= plain + 12) {
        fail("drag source faded");
        return;
      }
      // 排序落点：目标上半区插入到之前，下半区插入到之后。
      RECT anchor = itemRect(1);
      POINT aboveAnchor{anchor.left + px(10), anchor.top + px(4)};
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(aboveAnchor.x, aboveAnchor.y));
      if (dropTarget.item != anchorId || dropTarget.mode != 2) {
        fail("insert before target");
        return;
      }
      POINT belowAnchor{anchor.left + px(10), anchor.bottom - px(4)};
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(belowAnchor.x, belowAnchor.y));
      if (dropTarget.item != anchorId || dropTarget.mode != 3) {
        fail("insert after target");
        return;
      }
      capture(L"smoke-drag-insert.png");
      SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(belowAnchor.x, belowAnchor.y));
      if (dragging || IsWindowVisible(ghost)) {
        fail("drag feedback cleared after drop");
        return;
      }
      if (indexIn(dragId) != indexIn(anchorId) + 1) {
        fail("drag reorder insert after");
        return;
      }
      // Reordering below the first screen must retain the viewport and selection.
      std::vector<int> overflowIds;
      for (int n = 0; n < 120; ++n) {
        Item item;
        item.category = category;
        item.parent = folder;
        item.name = L"滚动排序测试 " + std::to_wstring(n);
        overflowIds.push_back(model.add(item));
      }
      refresh();
      if (requested.contains(overflowIds.back())) {
        fail("offscreen icons are deferred"); return;
      }
      int scrolledId = overflowIds[40], scrolledAnchorId = overflowIds[41];
      scroll = itemRects[indexIn(scrolledId)].top;
      layout();
      int retainedScroll = scroll;
      RECT sourceRect = rectForId(scrolledId), targetRect = rectForId(scrolledAnchorId);
      POINT sourcePoint{sourceRect.left + px(20), sourceRect.top + px(20)};
      POINT targetPoint{targetRect.left + px(10), targetRect.bottom - px(4)};
      SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sourcePoint.x, sourcePoint.y));
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(targetPoint.x, targetPoint.y));
      SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(targetPoint.x, targetPoint.y));
      SCROLLINFO retainedInfo{sizeof(retainedInfo), SIF_POS};
      GetScrollInfo(scrollbar, SB_CTL, &retainedInfo);
      if (retainedScroll <= 0 || scroll != retainedScroll || retainedInfo.nPos != retainedScroll ||
          !selection.contains(scrolledId) || indexIn(scrolledId) != indexIn(scrolledAnchorId) + 1) {
        fail("scrolled drag reorder preserves viewport, scrollbar and selection");
        return;
      }
      int originalCategory = category, originalFolder = folder;
      auto retainedSelection = selection;
      category = model.categories[1].id;
      folder = 0;
      refresh(false);
      category = originalCategory; folder = originalFolder;
      refresh(false);
      if (scroll != retainedScroll || selection != retainedSelection) {
        fail("category navigation restores scroll and selection"); return;
      }
      SetWindowTextW(search, L"no matching navigation probe");
      refresh();
      SetWindowTextW(search, L"");
      refresh(false);
      if (scroll != retainedScroll || selection != retainedSelection) {
        fail("clearing search restores browsing position"); return;
      }
      std::set<int> overflowSet(overflowIds.begin(), overflowIds.end());
      std::erase_if(model.items, [&](const Item &item) { return overflowSet.contains(item.id); });
      refresh();
      // 分类落点：拖到另一个分类行，应高亮该分类并完成移动。
      if (model.categories.size() < 2) {
        fail("category drag setup");
        return;
      }
      int targetCategory = model.categories[1].id;
      POINT categoryPoint{px(20), headerHeight() + categoryHeights[0] + categoryHeights[1] / 2};
      RECT cellAgain = itemRect(indexIn(dragId));
      POINT grabAgain{cellAgain.left + px(24), cellAgain.top + px(20)};
      SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(grabAgain.x, grabAgain.y));
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(grabAgain.x + px(30), grabAgain.y));
      SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(categoryPoint.x, categoryPoint.y));
      if (dropTarget.category != targetCategory || dropTarget.item || dropTarget.mode) {
        fail("category drop highlight");
        return;
      }
      capture(L"smoke-drag.png");
      SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(categoryPoint.x, categoryPoint.y));
      auto movedItem = model.find(dragId);
      if (dragging || IsWindowVisible(ghost) || !movedItem ||
          movedItem->category != targetCategory) {
        fail("drop moves item into category");
        return;
      }
      save();
      hotkey->configure(VK_F11, MOD_CONTROL | MOD_ALT);
      smokeStage++;
    } else if (smokeStage == 1) {
      if (!hotkeyOk) {
        fail("test hotkey registration (Ctrl+Alt+F11)");
        return;
      }
      if (wakeHint() != L"Ctrl + Alt + F11 唤醒") {
        fail("updated hotkey hint");
        return;
      }
      if (icons.size() < 4) {
        fail("asynchronous program icons");
        return;
      }
      // Dispatch must not depend on whether another desktop app is fullscreen.
      // Fullscreen detection is covered independently in platform_tests.
      model.settings.fullscreenDnd = false;
      hide();
      if (!sendHotkey()) {
        fail("SendInput rejected");
        return;
      }
      smokeStage++;
    } else if (smokeStage == 2) {
      if (!IsWindowVisible(hwnd)) {
        fail("hotkey did not show window (check input restrictions if "
             "--input-test)");
        return;
      }
      capture();
      auto original = model.settings.textStyles;
      model.settings.textStyles[CategoryText].points = 18;
      model.settings.textStyles[CategoryText].color = RGB(32, 105, 85);
      model.settings.textStyles[ItemText].points = 16;
      model.settings.textStyles[ItemText].color = RGB(35, 90, 160);
      model.settings.textStyles[SearchText].points = 16;
      model.settings.textStyles[SearchText].color = RGB(140, 55, 75);
      fonts();
      layout();
      if (textColor(CategoryText) == textColor(ItemText) ||
          SendMessageW(search, WM_GETFONT, 0, 0) != (LRESULT)regionFonts[SearchText]) {
        fail("independent region font application");
        return;
      }
      capture(L"smoke-fonts-preview.png");
      model.settings.textStyles = original;
      fonts();
      layout();
      hide();
      hotkey->simulateForTest();
      smokeStage++;
    } else {
      if (!IsWindowVisible(hwnd)) {
        fail("second hotkey dispatch did not restore window");
        return;
      }
      if (!localShortcut('Q', true) || !quitDeadline || !localShortcut('Q', true, true) ||
          !IsWindow(hwnd)) {
        fail("Ctrl+Q confirmation and repeat suppression");
        return;
      }
      quitDeadline = GetTickCount64() - 1;
      SendMessageW(hwnd, WM_TIMER, QuitTimer, 0);
      if (quitDeadline || !localShortcut('Q', true) || !IsWindow(hwnd)) {
        fail("Ctrl+Q confirmation expiry");
        return;
      }
      KillTimer(hwnd, 99);
      localShortcut('Q', true);
      if (IsWindow(hwnd)) {
        fail("second Ctrl+Q did not exit");
        return;
      }
      std::ofstream(base / L"smoke-result.txt")
          << "PASS: window; full-width search box below caption; half-letter plus space text indent; d3d3d3 "
             "search bar; dwm frame "
             "border off; client area covers the whole window from the first layout; pinyin search; "
             "background save; hotkey "
             "registration; updated hint; empty sidebar menu; drag/drop; async icons; broker "
             "message dispatch; local shortcut actions (Ctrl+L / Ctrl+T / Ctrl+, / Ctrl+Q twice); topmost "
             "style/repeat; tab result navigation; hover name in status bar; category wrap/hit "
             "testing; region fonts; large editor; tooltips; grouped search; right edge resize; drag "
             "ghost/fade/drop highlight; settings pages/validation/dependencies; context menus; "
             "hide/restore; screenshots. "
             "Reusable paint buffer; dirty region painting; cached labels; viewport icon priority; "
             "browse position restoration; error priority; caption tooltips; settings dirty state and font preview. "
             "Escape clears text then focus before hiding; category overflow scrollbar and wheel synchronization. "
             "Physical keyboard verification is separate.\n";
    }
  }
};

LRESULT CALLBACK ScrollbarProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
  auto a = (App *)ref;
  auto &visual = a->scrollVisual(w);
  auto paint = [&](HDC dc) {
    RECT rect{};
    GetClientRect(w, &rect);
    COLORREF background = w == a->categoryScrollbar ? a->palette.sidebar : a->palette.body;
    fillSolid(dc, rect, background);
    RECT thumb = a->scrollThumb(w);
    int strength = visual.dragging ? 65 : visual.hovered ? 52 : 36;
    if (w == a->categoryScrollbar) strength = strength * a->categoryScrollOpacity / 100;
    auto brush = CreateSolidBrush(mixColor(a->palette.text, background, strength));
    auto oldBrush = SelectObject(dc, brush);
    auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, thumb.left, thumb.top, thumb.right, thumb.bottom,
              thumb.right - thumb.left, thumb.right - thumb.left);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
  };
  if (m == WM_ERASEBKGND) return 1;
  if (m == WM_PAINT) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(w, &ps);
    paint(dc);
    EndPaint(w, &ps);
    return 0;
  }
  if (m == WM_PRINTCLIENT || m == WM_PRINT) { paint((HDC)wp); return 0; }
  if (m == WM_MOUSEWHEEL) return SendMessageW(a->hwnd, m, wp, lp);
  if (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK) {
    SetFocus(w);
    RECT thumb = a->scrollThumb(w);
    POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    SCROLLINFO info{sizeof(info), SIF_ALL};
    GetScrollInfo(w, SB_CTL, &info);
    if (PtInRect(&thumb, point)) {
      visual.dragging = true;
      visual.grabOffset = point.y - thumb.top;
      SetCapture(w);
    } else
      a->scrollBarTo(w, info.nPos + (point.y < thumb.top ? -(int)info.nPage : (int)info.nPage));
    if (w == a->categoryScrollbar) a->revealCategoryScrollbar();
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  if (m == WM_MOUSEMOVE) {
    if (!visual.hovered) {
      visual.hovered = true;
      TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, w, 0};
      TrackMouseEvent(&track);
      InvalidateRect(w, nullptr, FALSE);
    }
    if (visual.dragging) {
      RECT rect{}, thumb = a->scrollThumb(w);
      GetClientRect(w, &rect);
      SCROLLINFO info{sizeof(info), SIF_ALL};
      GetScrollInfo(w, SB_CTL, &info);
      int travel = std::max(0L, rect.bottom - a->px(8) - (thumb.bottom - thumb.top));
      int offset = std::clamp(GET_Y_LPARAM(lp) - visual.grabOffset - a->px(4), 0, travel);
      int range = std::max(0, info.nMax - (int)info.nPage + 1 - info.nMin);
      a->scrollBarTo(w, info.nMin + (travel ? MulDiv(offset, range, travel) : 0));
    }
    return 0;
  }
  if (m == WM_LBUTTONUP || m == WM_CAPTURECHANGED || m == WM_CANCELMODE) {
    visual.dragging = false;
    if (GetCapture() == w) ReleaseCapture();
    if (w == a->categoryScrollbar && a->categoryOverflow) a->revealCategoryScrollbar();
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  if (m == WM_MOUSELEAVE) {
    visual.hovered = false;
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  if (m == WM_KEYDOWN) {
    if (wp == VK_ESCAPE) { if (!(lp & (1LL << 30))) a->key(wp); return 0; }
    SCROLLINFO info{sizeof(info), SIF_ALL};
    GetScrollInfo(w, SB_CTL, &info);
    int next = info.nPos;
    switch (wp) {
    case VK_UP: next -= a->px(30); break;
    case VK_DOWN: next += a->px(30); break;
    case VK_PRIOR: next -= (int)info.nPage; break;
    case VK_NEXT: next += (int)info.nPage; break;
    case VK_HOME: next = info.nMin; break;
    case VK_END: next = info.nMax; break;
    default: return DefSubclassProc(w, m, wp, lp);
    }
    a->scrollBarTo(w, next);
    return 0;
  }
  // 贴边绘制，缩放命中仍由主窗口处理。
  if (m == WM_NCHITTEST && !IsZoomed(a->hwnd) && !a->model.settings.lockSize) {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(a->hwnd, &p);
    if (a->onDivider(p) || p.x > a->width - a->resizeEdge())
      return HTTRANSPARENT;
  }
  return DefSubclassProc(w, m, wp, lp);
}
LRESULT CALLBACK SearchProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
  auto a = (App *)ref;
  if (m == WM_IME_STARTCOMPOSITION) {
    a->composing = true;
    KillTimer(a->hwnd, 2);
  } else if (m == WM_IME_ENDCOMPOSITION) {
    auto result = DefSubclassProc(w, m, wp, lp);
    a->composing = false;
    a->scheduleSearch();
    return result;
  }
  if (a->composing)
    return DefSubclassProc(w, m, wp, lp);
  if (m == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_UP || wp == VK_DOWN)) {
    a->key(wp);
    return 0;
  }
  return DefSubclassProc(w, m, wp, lp);
}
LRESULT CALLBACK MainProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  auto a = (App *)GetWindowLongPtrW(w, GWLP_USERDATA);
  if (m == WM_NCCREATE) {
    a = (App *)((CREATESTRUCT *)lp)->lpCreateParams;
    a->hwnd = w;
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)a);
  }
  if (!a)
    return DefWindowProcW(w, m, wp, lp);
  if (a->taskbarMessage && m == a->taskbarMessage) {
    a->addTray();
    return 0;
  }
  switch (m) {
  case WM_CREATE: {
    a->dpi = GetDpiForWindow(w);
    a->fonts();
    a->search =
        CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                        100, 25, w, (HMENU)100, GetModuleHandleW(nullptr), nullptr);
    a->scrollbar = CreateWindowW(L"SCROLLBAR", nullptr, WS_CHILD | SBS_VERT, 0, 0, 12, 100, w,
                                 (HMENU)101, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(a->scrollbar, ScrollbarProc, 1, (DWORD_PTR)a);
    a->categoryScrollbar = CreateWindowW(L"SCROLLBAR", nullptr, WS_CHILD | SBS_VERT,
        0, 0, 12, 100, w, (HMENU)102, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(a->categoryScrollbar, ScrollbarProc, 1, (DWORD_PTR)a);
    SendMessageW(a->search, EM_SETCUEBANNER, TRUE, (LPARAM)L"直接输入搜索…");
    SendMessageW(a->search, WM_SETFONT, (WPARAM)a->regionFonts[SearchText], TRUE);
    a->applySearchMetrics();
    SetWindowSubclass(a->search, SearchProc, 1, (DWORD_PTR)a);
    a->tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, w, nullptr, GetModuleHandleW(nullptr), nullptr);
    TOOLINFOW tip{sizeof(tip)};
    tip.uFlags = TTF_SUBCLASS;
    tip.hwnd = w;
    tip.uId = 1;
    tip.lpszText = const_cast<wchar_t *>(L"");
    SendMessageW(a->tooltip, TTM_ADDTOOLW, 0, (LPARAM)&tip);
    SendMessageW(a->tooltip, TTM_SETMAXTIPWIDTH, 0, a->px(600));
    SendMessageW(a->tooltip, TTM_SETDELAYTIME, TTDT_INITIAL, 450);
    SendMessageW(a->tooltip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    a->saver = std::make_unique<Saver>(w, a->dataPath);
    a->iconWorker = std::make_unique<IconWorker>(w, a->base);
    a->hotkey = std::make_unique<HotkeyBroker>(w);
    a->hotkey->configure(a->model.settings.hotkey, a->model.settings.modifiers);
    a->taskbarMessage = RegisterWindowMessageW(L"TaskbarCreated");
    a->addTray();
    DragAcceptFiles(w, TRUE);
    BOOL dark = FALSE;
    DwmSetWindowAttribute(w, 20, &dark, sizeof(dark));
    // 不做圆角：圆角会在四角露出桌面，视觉上像窗口内容没有顶到边缘。
    int corner = 1;  // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(w, 33, &corner, sizeof(corner));
    // 失焦时出现的白色细线来自 DWM 为顶层窗口绘制的边框（客户区已由
    // WM_NCCALCSIZE 占满，这条线不属于客户区内容）。显式关闭边框着色后
    // 窗口在激活 / 失焦之间切换不再出现该层白框。
    COLORREF borderNone = 0xFFFFFFFE;  // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(w, 34 /* DWMWA_BORDER_COLOR */, &borderNone, sizeof(borderNone));
    a->applyTheme();
    a->refresh();
    SetTimer(w, 1, 10000, nullptr);
    if (a->smoke && !a->idleTest)
      SetTimer(w, 99, 900, nullptr);
    if (a->idleTest)
      SetTimer(w, 98, 7000, nullptr);
    return 0;
  }
  case WM_NCACTIVATE:
    // 保留系统激活状态处理，但禁止 DefWindowProc 重绘原生缩放边框。
    // 否则 WS_THICKFRAME 窗口失焦时仍可能被画上一圈浅色非客户区。
    return DefWindowProcW(w, m, wp, -1);
  case WM_NCPAINT:
    // 本窗口自行绘制到整个窗口边缘，不需要系统非客户区边框。
    return 0;
  case WM_NCCALCSIZE: {
    // 创建阶段（wParam == FALSE）也必须返回 0：否则系统先按默认缩放边框
    // 算出小一圈的客户区，首帧会画成一圈系统边框，直到下一次
    // WM_NCCALCSIZE 才补成满幅。两种调用都占满，窗口自始至终没有外框。
    if (!wp)
      return 0;
    // wParam == TRUE：客户区直接等于窗口矩形；最大化时窗口矩形被系统按
    // 缩放边框外扩，改用显示器工作区，避免内容被裁到屏幕外。
    auto *params = (NCCALCSIZE_PARAMS *)lp;
    if (IsZoomed(w)) {
      MONITORINFO mi{sizeof(mi)};
      if (GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi))
        params->rgrc[0] = mi.rcWork;
    }
    return 0;
  }
  case WM_NCHITTEST: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(w, &p);
    int e = a->resizeEdge();
    if (!IsZoomed(w) && !a->model.settings.lockSize) {
      if (p.y < e)
        return p.x < e ? HTTOPLEFT : p.x > a->width - e ? HTTOPRIGHT : HTTOP;
      if (p.y > a->height - e)
        return p.x < e ? HTBOTTOMLEFT : p.x > a->width - e ? HTBOTTOMRIGHT : HTBOTTOM;
      if (p.x < e)
        return HTLEFT;
      if (p.x > a->width - e)
        return HTRIGHT;
    }
    if (p.y < a->captionHeight() && p.x < a->width - a->px(115) &&
        !a->model.settings.lockPosition)
      return HTCAPTION;
    return HTCLIENT;
  }
  case WM_SYSCOMMAND:
    if (((wp & 0xfff0) == SC_MOVE && a->model.settings.lockPosition) ||
        ((wp & 0xfff0) == SC_SIZE && a->model.settings.lockSize) ||
        ((wp & 0xfff0) == SC_MAXIMIZE &&
         (a->model.settings.lockSize || a->model.settings.lockPosition)))
      return 0;
    break;
  case WM_MOVING:
    if (a->model.settings.lockPosition) {
      GetWindowRect(w, (RECT *)lp);
      return TRUE;
    }
    break;
  case WM_SIZING:
    if (a->model.settings.lockSize) {
      GetWindowRect(w, (RECT *)lp);
      return TRUE;
    }
    if (a->model.settings.lockPosition) {
      RECT current{};
      GetWindowRect(w, &current);
      auto proposed = (RECT *)lp;
      proposed->left = current.left;
      proposed->top = current.top;
      return TRUE;
    }
    break;
  case WM_SETCURSOR: {
    POINT p{};
    GetCursorPos(&p);
    ScreenToClient(w, &p);
    if (LOWORD(lp) == HTCLIENT && (a->dragging || a->resizingSidebar || a->onDivider(p))) {
      SetCursor(LoadCursorW(nullptr, a->dragging ? IDC_SIZEALL : IDC_SIZEWE));
      return TRUE;
    }
    break;
  }
  case WM_GETMINMAXINFO: {
    auto p = (MINMAXINFO *)lp;
    p->ptMinTrackSize = {a->px(560), a->px(360)};
    return 0;
  }
  case WM_DPICHANGED:
    a->dpi = HIWORD(wp);
    a->fonts();
    {
      auto r = (RECT *)lp;
      SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    }
    a->layout();
    return 0;
  case WM_SIZE:
    if (!a->firstClientWidth) {
      a->firstClientWidth = LOWORD(lp);
      a->firstClientHeight = HIWORD(lp);
    }
    a->layout();
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  case WM_EXITSIZEMOVE:
    a->rememberPosition();
    a->save();
    return 0;
  case WM_PAINT:
    a->paint();
    return 0;
  case WM_PRINTCLIENT:
    a->paint((HDC)wp);
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_CTLCOLOREDIT: {
    HDC dc = (HDC)wp;
    SetTextColor(dc, a->searchForeground());
    COLORREF background = a->searchBackground();
    SetBkColor(dc, background);
    if (!a->searchBrush || a->searchBrushColor != background) {
      if (a->searchBrush) DeleteObject(a->searchBrush);
      a->searchBrush = CreateSolidBrush(background);
      a->searchBrushColor = background;
    }
    return (LRESULT)a->searchBrush;
  }
  case WM_COMMAND:
    if (LOWORD(wp) == 100 && (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)) {
      a->repaintSearch();
      return 0;
    }
    if (LOWORD(wp) == 100 && HIWORD(wp) == EN_CHANGE) {
      a->scheduleSearch();
      return 0;
    }
    break;
  case WM_TIMER:
    if (wp == 5) {
      a->tickCategoryScrollbar();
      return 0;
    }
    if (wp == 4) {
      a->flushSave();
      return 0;
    }
    if (wp == 98) {
      KillTimer(w, 98);
      DestroyWindow(w);
      return 0;
    }
    if (wp == 1) {
      if (!a->hotkeyOk)
        a->hotkey->configure(a->model.settings.hotkey, a->model.settings.modifiers);
    } else if (wp == 2) {
      KillTimer(w, 2);
      if (!a->composing)
        a->refresh();
    } else if (wp == QuitTimer) {
      if (GetTickCount64() >= a->quitDeadline)
        a->cancelQuit();
    } else if (wp == 99)
      a->smokeTest();
    return 0;
  case WM_POWERBROADCAST:
    if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)
      a->hotkey->configure(a->model.settings.hotkey, a->model.settings.modifiers);
    return TRUE;
  case WM_TOGGLE:
    if (wp == 1 && GetForegroundWindow() == w && a->activeModifiers == MOD_CONTROL &&
        a->localShortcut(a->activeHotkey, true))
      return 0;
    a->toggle(wp == 1);
    return 0;
  case WM_HOTKEY_STATE: {
    std::unique_ptr<HotkeyResult> r((HotkeyResult *)lp);
    a->hotkeyOk = r->ok;
    a->activeHotkey = r->activeKey;
    a->activeModifiers = r->activeModifiers;
    if (r->ok) {
      if (a->errorStatus == a->hotkeyError) a->errorStatus.clear();
      a->hotkeyError.clear();
      a->hotkeyNoticeShown = false;
      a->status = a->wakeHint() + L" · 本地保存 · 右键管理项目";
    } else {
      a->status = L"快捷键注册失败（" + std::to_wstring(r->error) +
                  L"）：可能被占用，请在设置 → 常规中改键；将自动重试。当前：" + a->wakeHint();
      a->hotkeyError = a->status;
      a->reportError(a->hotkeyError);
    }
    if (!r->ok && !a->hotkeyNoticeShown && !a->smoke && a->trayAdded) {
      NOTIFYICONDATAW notice{sizeof(notice)};
      notice.hWnd = w;
      notice.uID = 1;
      notice.uFlags = NIF_INFO;
      notice.dwInfoFlags = NIIF_WARNING;
      wcscpy_s(notice.szInfoTitle, L"唤醒快捷键注册失败");
      wcscpy_s(
          notice.szInfo,
          L"快捷键可能被其他程序占用。点击托盘图标，在“设置 → 常规”中修改组合键；程序会自动重试。");
      Shell_NotifyIconW(NIM_MODIFY, &notice);
      a->hotkeyNoticeShown = true;
    }
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  case WM_BACKGROUND_READY: {
    std::unique_ptr<BackgroundResult> r((BackgroundResult *)lp);
    if (r->generation == a->backgroundGeneration) {
      if (r->bitmap)
        a->background.reset(Gdiplus::Bitmap::FromHBITMAP(r->bitmap, nullptr));
      else
        a->reportError(L"背景图片加载失败");
    }
    if (r->bitmap)
      DeleteObject(r->bitmap);
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  case WM_ICON_READY: {
    std::unique_ptr<IconResult> r((IconResult *)lp);
    auto item = a->model.find(r->id);
    if (item && item->target == r->target && item->icon == r->source && r->icon) {
      if (a->icons.contains(r->id))
        DestroyIcon(a->icons[r->id]);
      a->icons[r->id] = r->icon;
    } else {
      if (r->icon)
        DestroyIcon(r->icon);
      if (item && item->target == r->target && item->icon == r->source)
        a->requested.erase(r->id);
    }
    a->invalidateItem(r->id);
    return 0;
  }
  case WM_SAVE_RESULT: {
    std::unique_ptr<std::wstring> e((std::wstring *)lp);
    a->reportError(*e);
    return 0;
  }
  case WM_TRAY:
    if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT)
      a->show();
    else if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_RBUTTONUP)
      a->menu({}, true, true);
    return 0;
  case WM_DROPFILES:
    a->addPaths((HDROP)wp);
    return 0;
  case WM_KEYDOWN:
    a->key(wp);
    return 0;
  case WM_CHAR:
    if (wp >= 32 && !(GetKeyState(VK_CONTROL) & 0x8000) && !a->modal) {
      SetFocus(a->search);
      SendMessageW(a->search, WM_CHAR, wp, lp);
      return 0;
    }
    break;
  case WM_ACTIVATE:
    a->repaintSearch();
    if (LOWORD(wp) == WA_INACTIVE) {
      a->cancelQuit();
      if (a->model.settings.hideBlur && !a->modal)
        a->hide();
    }
    return 0;
  case WM_LBUTTONDOWN: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (p.y >= a->bottom() && !a->errorStatus.empty()) {
      MessageBoxW(w, a->errorStatus.c_str(), L"状态详情", MB_OK | MB_ICONWARNING);
      a->errorStatus.clear();
      a->invalidateStatus();
      return 0;
    }
    if (a->onDivider(p)) {
      a->resizingSidebar = true;
      a->downId = a->downCat = 0;
      a->dragging = false;
      SetCapture(w);
      return 0;
    }
    if (p.y < a->captionHeight()) {
      if (p.x > a->width - a->px(58)) {
        a->hide();
        return 0;
      }
      if (p.x > a->width - a->px(115)) {
        a->menu(p, true);
        return 0;
      }
    }
    if (p.y >= a->headerHeight() && p.y < a->top() && p.x > a->sidebar() && a->folder && a->query.empty()) {
      auto i = a->model.find(a->folder);
      a->folder = i ? i->parent : 0;
      a->refresh();
      return 0;
    }
    SetFocus(w);
    a->downPoint = p;
    a->downId = a->itemAt(p);
    a->downCat = a->catAt(p);
    if (a->downId) {
      if (wp & MK_CONTROL) {
        if (a->selection.contains(a->downId))
          a->selection.erase(a->downId);
        else
          a->selection.insert(a->downId);
      } else
        a->selection = {a->downId};
    } else if (!a->downCat)
      a->selection.clear();
    a->endDrag();
    SetCapture(w);
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  case WM_MOUSEMOVE: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    // 跟踪鼠标离开窗口，避免光标移出后状态栏仍停留在上一次悬停的应用名。
    if (!a->trackingLeave) {
      TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, w, 0};
      TrackMouseEvent(&track);
      a->trackingLeave = true;
    }
    if (a->resizingSidebar && GetCapture() == w) {
      a->model.settings.sidebarWidth = std::clamp(MulDiv(p.x, 96, a->dpi), 100,
          std::min(420, std::max(100, MulDiv(a->width, 96, a->dpi) - 300)));
      a->layout();
      InvalidateRect(w, nullptr, FALSE);
      return 0;
    }
    if (a->dragging && GetCapture() == w) {
      a->dragPoint = p;
      a->moveGhost(p);
      a->updateDrop(p);
      SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
      return 0;
    }
    int button = p.y < a->captionHeight() && p.x >= a->width - a->px(115)
                     ? (p.x >= a->width - a->px(58) ? 2 : 1) : 0;
    a->setCaptionHover(button);
    int h = a->itemAt(p);
    if (h != a->hoverId) {
      a->setHover(h);
      a->updateTooltip(h);
      MSG relay{w, WM_MOUSEMOVE, wp, lp};
      SendMessageW(a->tooltip, TTM_RELAYEVENT, 0, (LPARAM)&relay);
    }
    if ((wp & MK_LBUTTON) && GetCapture() == w && (a->downId || a->downCat) &&
        !a->model.settings.lockLayout &&
        (abs(p.x - a->downPoint.x) > a->px(5) || abs(p.y - a->downPoint.y) > a->px(5))) {
      a->dragging = true;
      a->dragPoint = p;
      a->setHover(0);
      a->updateTooltip(0);
      a->startDrag();
      a->dropTarget = a->dropTargetAt(p);
      SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
      InvalidateRect(w, nullptr, FALSE);
    }
    return 0;
  }
  case WM_MOUSELEAVE:
    a->trackingLeave = false;
    a->setCaptionHover(0);
    a->setHover(0);
    a->updateTooltip(0);
    return 0;
  case WM_LBUTTONUP: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (a->resizingSidebar) {
      a->resizingSidebar = false;
      ReleaseCapture();
      a->save();
      return 0;
    }
    bool wasDragging = a->dragging;
    DropTarget target = wasDragging ? a->dropTargetAt(p) : DropTarget{};
    int downId = a->downId, downCat = a->downCat;
    a->endDrag();
    ReleaseCapture();
    int id = a->itemAt(p), cat = a->catAt(p);
    if (wasDragging) {
      if (downId && (target.category || target.item)) {
        if (target.category) {
          auto selected = a->selection;
          for (int v : selected)
            a->model.move(v, target.category, 0);
        } else if (auto dest = a->model.find(target.item)) {
          if (target.mode == 1) {
            auto selected = a->selection;
            for (int v : selected)
              a->model.move(v, dest->category, target.item);
          } else
            a->reorderItem(downId, target.item, target.mode == 3);
        }
        a->save();
        // Updating the same view must not reset its scroll offset or selected items.
        // layout() clamps the offset if moving items out shortened the content.
        a->refresh(false);
        std::erase_if(a->selection, [&](int selectedId) {
          return std::find(a->visible.begin(), a->visible.end(), selectedId) == a->visible.end();
        });
      } else if (downCat && target.category) {
        auto &v = a->model.categories;
        auto x = std::find_if(v.begin(), v.end(), [&](auto &c) { return c.id == downCat; });
        auto y = std::find_if(v.begin(), v.end(), [&](auto &c) { return c.id == target.category; });
        if (x != v.end() && y != v.end())
          std::iter_swap(x, y);
        a->save();
        a->refresh(false);
      }
      a->downId = a->downCat = 0;
      return 0;
    }
    if (cat) {
      a->category = cat;
      a->folder = 0;
      SetWindowTextW(a->search, L"");
      a->refresh(false);
    } else if (id && id == a->downId && !a->model.settings.doubleClick && !(wp & MK_CONTROL))
      a->run(id);
    a->downId = a->downCat = 0;
    a->dragging = false;
    return 0;
  }
  case WM_CAPTURECHANGED:
    if (a->resizingSidebar) {
      a->resizingSidebar = false;
      a->save();
    }
    if (a->dragging)
      a->endDrag();
    return 0;
  case WM_LBUTTONDBLCLK:
    if (a->onDivider({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}))
      return 0;
    if (a->model.settings.doubleClick)
      a->run(a->itemAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}));
    return 0;
  case WM_CONTEXTMENU: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (p.x == -1) {
      p = {a->sidebar() + a->px(20), a->top() + a->px(20)};
      if (!a->selection.empty()) {
        auto found = std::find(a->visible.begin(), a->visible.end(), *a->selection.begin());
        if (found != a->visible.end()) {
          RECT rect = a->itemRect((int)(found - a->visible.begin()));
          p = {rect.left + a->px(8), rect.top + a->px(8)};
        }
      }
    } else
      ScreenToClient(w, &p);
    if ((GetKeyState(VK_SHIFT) & 0x8000) && a->itemAt(p)) {
      auto item = a->model.find(a->itemAt(p));
      if (item && item->kind == "app")
        shellMenu(*item, a->base);
    } else
      a->menu(p);
    return 0;
  }
  case WM_MOUSEWHEEL: {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(w, &p);
    if (p.x < a->sidebar()) {
      a->setCategoryScroll(a->catScroll - GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * a->px(44), true);
      return 0;
    } else {
      a->scroll -= GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * a->px(65);
      a->layout();
    }
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  case WM_VSCROLL: {
    if ((HWND)lp == a->categoryScrollbar) {
      SCROLLINFO info{sizeof(info), SIF_ALL};
      GetScrollInfo(a->categoryScrollbar, SB_CTL, &info);
      int next = a->catScroll;
      switch (LOWORD(wp)) {
      case SB_LINEUP: next -= a->px(44); break;
      case SB_LINEDOWN: next += a->px(44); break;
      case SB_PAGEUP: next -= (int)info.nPage; break;
      case SB_PAGEDOWN: next += (int)info.nPage; break;
      case SB_THUMBTRACK: case SB_THUMBPOSITION: next = info.nTrackPos; break;
      case SB_TOP: next = 0; break;
      case SB_BOTTOM: next = info.nMax; break;
      }
      a->setCategoryScroll(next, true);
      return 0;
    }
    SCROLLINFO si{sizeof(si), SIF_ALL};
    GetScrollInfo(a->scrollbar, SB_CTL, &si);
    switch (LOWORD(wp)) {
    case SB_LINEUP:
      a->scroll -= a->px(30);
      break;
    case SB_LINEDOWN:
      a->scroll += a->px(30);
      break;
    case SB_PAGEUP:
      a->scroll -= (int)si.nPage;
      break;
    case SB_PAGEDOWN:
      a->scroll += (int)si.nPage;
      break;
    case SB_THUMBTRACK:
      a->scroll = si.nTrackPos;
      break;
    }
    a->layout();
    InvalidateRect(w, nullptr, FALSE);
    return 0;
  }
  case WM_CLOSE:
    a->hide();
    return 0;
  case WM_QUERYENDSESSION:
    a->rememberPosition();
    a->save();
    a->flushSave();
    return TRUE;
  case WM_ENDSESSION:
    if (wp)
      DestroyWindow(w);
    return 0;
  case WM_DESTROY: {
    a->dragPoint = {};
    a->dragging = false;
    if (a->ghost) {
      DestroyWindow(a->ghost);
      a->ghost = nullptr;
    }
    if (a->ghostFont) {
      DeleteObject(a->ghostFont);
      a->ghostFont = nullptr;
    }
    a->rememberPosition();
    a->save();
    a->flushSave();
    a->releasePaintBuffer();
    if (a->searchBrush) { DeleteObject(a->searchBrush); a->searchBrush = nullptr; }
    KillTimer(w, 1);
    KillTimer(w, 2);
    a->hotkey.reset();
    a->iconWorker.reset();
    a->saver.reset();
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd = w;
    n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
    for (auto &p : a->icons)
      DestroyIcon(p.second);
    a->icons.clear();
    MSG pending{};
    while (PeekMessageW(&pending, w, WM_ICON_READY, WM_BACKGROUND_READY, PM_REMOVE)) {
      if (pending.message == WM_ICON_READY) {
        auto r = (IconResult *)pending.lParam;
        DestroyIcon(r->icon);
        delete r;
      } else if (pending.message == WM_SAVE_RESULT)
        delete (std::wstring *)pending.lParam;
      else if (pending.message == WM_HOTKEY_STATE)
        delete (HotkeyResult *)pending.lParam;
      else if (pending.message == WM_BACKGROUND_READY) {
        auto r = (BackgroundResult *)pending.lParam;
        if (r->bitmap)
          DeleteObject(r->bitmap);
        delete r;
      }
    }
    PostQuitMessage(0);
    return 0;
  }
  }
  return DefWindowProcW(w, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
  int argc = 0;
  auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argc > 1 && std::wstring(argv[1]) == L"--launch") {
    int result = launchWorker(argc, argv);
    LocalFree(argv);
    return result;
  }
  bool smoke = false, hidden = false, inputTest = false, idleTest = false;
  for (int n = 1; n < argc; n++) {
    idleTest |= std::wstring(argv[n]) == L"--idle-test";
    smoke |= std::wstring(argv[n]) == L"--smoke-test" || std::wstring(argv[n]) == L"--input-test";
    inputTest |= std::wstring(argv[n]) == L"--input-test";
    hidden |= std::wstring(argv[n]) == L"--hidden";
  }
  smoke |= idleTest;
  LocalFree(argv);
  HANDLE singleton = CreateMutexW(
      nullptr, FALSE, smoke ? L"Local\\LightLauncher.Smoke" : L"Local\\LightLauncher.v1");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    if (auto w = FindWindowW(ClassName, nullptr); w && !hidden) {
      PostMessageW(w, WM_TOGGLE, 0, 0);
    }
    CloseHandle(singleton);
    return 0;
  }
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
  InitCommonControlsEx(&controls);
  App a;
  a.smoke = smoke;
  a.idleTest = idleTest;
  a.inputTest = inputTest;
  a.base = fs::path(executablePath()).parent_path();
  fs::path dataDir = a.base / (smoke ? L"smoke-data" : L"data");
  std::error_code ec;
  fs::create_directories(dataDir, ec);
  a.dataPath = dataDir / L"launcher.json";
  try {
    a.model = load(a.dataPath, a.status);
    if (a.model.settings.terminalPath.empty())
      a.model.settings.terminalPath = defaultTerminalPath();
    if (a.model.settings.terminalShell.empty())
      a.model.settings.terminalShell = defaultTerminalShell();
    for (auto &item : a.model.items)
      a.makeRelative(item);
    a.index.loadPinyin(a.base / L"pinyin.tsv");
  } catch (...) {
    MessageBoxW(nullptr,
                L"无法读取启动器数据。为防止覆盖，程序已停止。\n请检查 "
                L"data\\launcher.json；如有手动备份，请手动恢复。",
                L"数据读取失败", MB_OK | MB_ICONERROR);
    CloseHandle(singleton);
    CoUninitialize();
    return 1;
  }
  if (smoke)
    a.model = Model{};
  a.category = a.model.categories.front().id;
  Gdiplus::GdiplusStartupInput gi;
  Gdiplus::GdiplusStartup(&a.gdip, &gi, nullptr);
  WNDCLASSEXW c{sizeof(c)};
  c.style = CS_DBLCLKS;
  c.lpfnWndProc = MainProc;
  c.hInstance = instance;
  c.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
  c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  c.lpszClassName = ClassName;
  RegisterClassExW(&c);
  auto &s = a.model.settings;
  int dpi = (int)GetDpiForSystem();
  int x = s.x, y = s.y;
  RECT wanted{x, y, x + scaled(s.width, dpi), y + scaled(s.height, dpi)};
  if (x != CW_USEDEFAULT && !MonitorFromRect(&wanted, MONITOR_DEFAULTTONULL))
    x = y = CW_USEDEFAULT;
  HWND w = CreateWindowExW(
      WS_EX_APPWINDOW, ClassName, L"Light Launcher",
      WS_POPUP | WS_CLIPCHILDREN | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX, x,
      y, scaled(s.width, dpi), scaled(s.height, dpi), nullptr, nullptr, instance, &a);
  if (!w) {
    MessageBoxW(nullptr, errorText(GetLastError()).c_str(), L"窗口创建失败", MB_OK);
    return 1;
  }
  if (s.topmost)
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  if (smoke || !(hidden || s.startHidden) || !a.trayAdded)
    ShowWindow(w, SW_SHOW);
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && !a.modal && !a.composing &&
        (msg.hwnd == w || IsChild(w, msg.hwnd))) {
      if (!(msg.lParam & (1LL << 30))) a.key(VK_ESCAPE);
      continue;
    }
    // Tab / Shift+Tab 在搜索结果之间移动。必须早于 TranslateMessage 拦截：
    // 否则编辑框会收到 WM_CHAR(9) 而插入制表符或发出提示音。
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB && !a.modal &&
        (msg.hwnd == w || IsChild(w, msg.hwnd))) {
      a.tabNavigate((GetKeyState(VK_SHIFT) & 0x8000) != 0);
      continue;
    }
    if (msg.message == WM_KEYDOWN && msg.hwnd == w && !a.modal &&
        !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000) &&
        ((msg.wParam >= '0' && msg.wParam <= 'Z') || msg.wParam == VK_SPACE ||
         msg.wParam == VK_PROCESSKEY ||
         (msg.wParam >= VK_NUMPAD0 && msg.wParam <= VK_DIVIDE) ||
         (msg.wParam >= VK_OEM_1 && msg.wParam <= VK_OEM_8))) {
      SetFocus(a.search);
      msg.hwnd = a.search;
    }
    if (msg.message == WM_KEYDOWN && (msg.hwnd == w || IsChild(w, msg.hwnd)) &&
        !(GetKeyState(VK_MENU) & 0x8000) && !(GetKeyState(VK_SHIFT) & 0x8000) &&
        a.localShortcut(msg.wParam, (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                        (msg.lParam & (1LL << 30)) != 0))
      continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  a.background.reset();
  if (a.font)
    DeleteObject(a.font);
  if (a.smallFont)
    DeleteObject(a.smallFont);
  for (auto font : a.regionFonts)
    if (font)
      DeleteObject(font);
  Gdiplus::GdiplusShutdown(a.gdip);
  CoUninitialize();
  CloseHandle(singleton);
  return (int)msg.wParam;
}
