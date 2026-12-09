#include "platform.hpp"
#include <commdlg.h>
#include <fstream>
#include <shellapi.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <shlwapi.h>
#include <appmodel.h>
namespace ll {
static std::wstring searchExecutable(const std::wstring &name) {
  wchar_t path[32768]{};
  DWORD size = SearchPathW(nullptr, name.c_str(), nullptr, 32768, path, nullptr);
  return size && size < 32768 ? path : L"";
}
std::wstring defaultTerminalPath() {
  // Query the registered Preview package instead of baking its versioned folder into the app.
  UINT32 count = 0, length = 0;
  const wchar_t *family = L"Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe";
  if (GetPackagesByPackageFamily(family, &count, nullptr, &length, nullptr) ==
      ERROR_INSUFFICIENT_BUFFER) {
    std::vector<wchar_t *> names(count);
    std::vector<wchar_t> buffer(length);
    if (GetPackagesByPackageFamily(family, &count, names.data(), &length, buffer.data()) ==
        ERROR_SUCCESS) {
      for (UINT32 index = 0; index < count; ++index) {
        UINT32 size = 0;
        if (GetPackagePathByFullName(names[index], &size, nullptr) != ERROR_INSUFFICIENT_BUFFER)
          continue;
        std::wstring path(size, 0);
        if (GetPackagePathByFullName(names[index], &size, path.data()) != ERROR_SUCCESS)
          continue;
        path.resize(size - 1);
        auto exe = (std::filesystem::path(path) / L"wt.exe").wstring();
        if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES)
          return exe;
      }
    }
  }
  return searchExecutable(L"wt.exe");
}
std::wstring defaultTerminalShell() {
  auto path = searchExecutable(L"pwsh.exe");
  if (!path.empty())
    return path;
  wchar_t programFiles[32768]{};
  if (GetEnvironmentVariableW(L"ProgramFiles", programFiles, 32768)) {
    path = (std::filesystem::path(programFiles) / L"PowerShell/7/pwsh.exe").wstring();
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
      return path;
  }
  return L"pwsh.exe";
}
bool fullscreenWindow(HWND window) {
  if (!window || !IsWindowVisible(window) || IsIconic(window) || window == GetDesktopWindow() ||
      window == GetShellWindow())
    return false;
  wchar_t cls[128]{};
  GetClassNameW(window, cls, 128);
  if (!wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"Shell_TrayWnd") ||
      !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
    return false;
  DWORD cloaked = 0;
  DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  if (cloaked)
    return false;
  // A normally maximized document window is not a fullscreen session.
  if (IsZoomed(window) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION))
    return false;
  RECT rect{};
  if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))))
    GetWindowRect(window, &rect);
  MONITORINFO monitor{sizeof(monitor)};
  if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
    return false;
  const auto &m = monitor.rcMonitor;
  return rect.left <= m.left + 2 && rect.top <= m.top + 2 && rect.right >= m.right - 2 &&
         rect.bottom >= m.bottom - 2;
}
bool suppressHotkey(HWND launcher) {
  HWND foreground = GetForegroundWindow();
  if (foreground == launcher || (foreground && GetWindow(foreground, GW_OWNER) == launcher))
    return false;
  QUERY_USER_NOTIFICATION_STATE state{};
  if (SUCCEEDED(SHQueryUserNotificationState(&state)) &&
      (state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE))
    return true;
  return fullscreenWindow(foreground);
}
HICON loadItemIcon(const Item &item, const std::filesystem::path &base) {
  auto resolve = [&](const std::wstring &value) {
    auto path = absoluteTarget(value, base);
    if (!PathIsURLW(path.c_str()) && std::filesystem::path(path).is_relative()) {
      wchar_t found[32768]{};
      if (SearchPathW(nullptr, path.c_str(), nullptr, 32768, found, nullptr))
        path = found;
      else
        path = (base / path).lexically_normal().wstring();
    }
    return path;
  };
  auto path = resolve(item.icon.empty() ? item.target : item.icon);
  HICON icon = nullptr;
  auto ext = lower(std::filesystem::path(path).extension().wstring());
  if (!item.icon.empty()) {
    if (ext == L".ico")
      icon = (HICON)LoadImageW(nullptr, path.c_str(), IMAGE_ICON, 48, 48, LR_LOADFROMFILE);
    else if (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp") {
      Gdiplus::Bitmap image(path.c_str());
      if (image.GetLastStatus() == Gdiplus::Ok)
        image.GetHICON(&icon);
    } else
      ExtractIconExW(path.c_str(), 0, &icon, nullptr, 1);
  }
  if (!icon && ext == L".lnk") {
    IShellLinkW *link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&link)))) {
      IPersistFile *file = nullptr;
      if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        if (SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
          wchar_t source[32768]{};
          int index = 0;
          if (SUCCEEDED(link->GetIconLocation(source, 32768, &index)) && *source) {
            auto resolved = resolve(source);
            ExtractIconExW(resolved.c_str(), index, &icon, nullptr, 1);
          }
          if (!icon && SUCCEEDED(link->GetPath(source, 32768, nullptr, SLGP_RAWPATH)) && *source) {
            auto resolved = resolve(source);
            SHFILEINFOW info{};
            if (SHGetFileInfoW(resolved.c_str(), 0, &info, sizeof(info),
                               SHGFI_ICON | SHGFI_LARGEICON))
              icon = info.hIcon;
          }
        }
        file->Release();
      }
      link->Release();
    }
  }
  if (!icon) {
    // A broken custom icon should fall back to the program's icon.
    if (!item.icon.empty())
      path = resolve(item.target);
    SHFILEINFOW info{};
    if (SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON))
      icon = info.hIcon;
  }
  return icon;
}
std::wstring executablePath() {
  std::wstring p(32768, 0);
  p.resize(GetModuleFileNameW(nullptr, p.data(), (DWORD)p.size()));
  return p;
}
std::wstring errorText(DWORD code) {
  wchar_t *p = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                     FORMAT_MESSAGE_IGNORE_INSERTS,
                 nullptr, code, 0, (wchar_t *)&p, 0, nullptr);
  std::wstring text = p ? p : L"未知错误";
  if (p)
    LocalFree(p);
  return text;
}
IconWorker::IconWorker(HWND hwnd, const std::filesystem::path &base)
    : state(std::make_shared<State>()) {
  state->hwnd = hwnd;
  state->base = base;
  std::thread([s = state] {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput startup;
    Gdiplus::GdiplusStartup(&token, &startup, nullptr);
    for (;;) {
      Item i;
      {
        std::unique_lock lock(s->mutex);
        s->cv.wait(lock, [&] { return !s->alive || !s->tasks.empty(); });
        if (!s->alive)
          break;
        i = std::move(s->tasks.front());
        s->tasks.pop_front();
        s->active = i;
      }
      HICON icon = nullptr;
      auto path = expandPath(i.icon.empty() ? i.target : i.icon, s->base);
      if (i.kind == "background") {
        if (std::filesystem::path(path).is_relative())
          path = (s->base / path).wstring();
        HBITMAP bitmap = nullptr;
        {
          Gdiplus::Bitmap image(path.c_str());
          if (image.GetLastStatus() == Gdiplus::Ok)
            image.GetHBITMAP(Gdiplus::Color(255, 255, 255), &bitmap);
        }
        std::lock_guard lock(s->mutex);
        s->active.reset();
        if (s->alive) {
          auto r = new BackgroundResult{i.id, bitmap};
          if (PostMessageW(s->hwnd, WM_BACKGROUND_READY, 0, (LPARAM)r))
            bitmap = nullptr;
          else
            delete r;
        }
        if (bitmap)
          DeleteObject(bitmap);
        continue;
      }
      icon = loadItemIcon(i, s->base);
      {
        std::lock_guard lock(s->mutex);
        s->active.reset();
        if (s->alive) {
          auto r = new IconResult{i.id, icon, i.target, i.icon};
          if (PostMessageW(s->hwnd, WM_ICON_READY, 0, (LPARAM)r))
            icon = nullptr;
          else
            delete r;
        }
      }
      if (icon)
        DestroyIcon(icon);
    }
    Gdiplus::GdiplusShutdown(token);
    CoUninitialize();
  }).detach();
}
void IconWorker::request(const Item &item) {
  std::lock_guard lock(state->mutex);
  state->tasks.push_back(item);
  state->cv.notify_one();
}
// Replace queued icon work with the viewport and adjacent rows. Background work is retained.
void IconWorker::prioritize(const std::vector<Item> &items) {
  std::lock_guard lock(state->mutex);
  std::erase_if(state->tasks, [](const Item &item) { return item.kind != "background"; });
  for (const auto &item : items) {
    const auto &active = state->active;
    if (!active || active->id != item.id || active->kind != item.kind ||
        active->target != item.target || active->icon != item.icon)
      state->tasks.push_back(item);
  }
  state->cv.notify_one();
}
IconWorker::~IconWorker() {
  std::lock_guard lock(state->mutex);
  state->alive = false;
  state->cv.notify_one();
}
Saver::Saver(HWND w, std::filesystem::path p) : hwnd(w), path(std::move(p)) {
  thread = std::thread([this] {
    for (;;) {
      std::string data;
      {
        std::unique_lock lock(mutex);
        cv.wait(lock, [&] { return stopping || pending; });
        if (!pending && stopping)
          break;
        if (!stopping) {
          auto current = revision;
          while (cv.wait_for(lock, std::chrono::milliseconds(200),
                             [&] { return stopping || revision != current; }) && !stopping)
            current = revision;
        }
        if (hasSaved && text == lastSaved) {
          pending = false;
          continue;
        }
        data = std::move(text);
        pending = false;
      }
      std::wstring error;
      if (!atomicSave(path, data, error)) {
        auto e = new std::wstring(error);
        if (!PostMessageW(hwnd, WM_SAVE_RESULT, 0, (LPARAM)e))
          delete e;
      } else {
        std::lock_guard lock(mutex);
        lastSaved = std::move(data);
        hasSaved = true;
      }
    }
  });
}
Saver::~Saver() {
  {
    std::lock_guard lock(mutex);
    stopping = true;
    cv.notify_one();
  }
  if (thread.joinable())
    thread.join();
}
void Saver::submit(std::string data) {
  std::lock_guard lock(mutex);
  if (pending && text == data)
    return;
  text = std::move(data);
  ++revision;
  pending = true;
  cv.notify_one();
}
HotkeyBroker::HotkeyBroker(HWND w) : hwnd(w) {
  ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  thread = std::thread([this] {
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    tid = GetCurrentThreadId();
    SetEvent(ready);
    int activeId = 0, key = 0, mods = 0;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      if (msg.message == WM_APP) {
        int wantedKey = (int)msg.wParam, wantedMods = (int)msg.lParam;
        bool ok = activeId && key == wantedKey && mods == wantedMods;
        DWORD error = 0;
        if (!ok) {
          int candidate = activeId == 1 ? 2 : 1;
          if (RegisterHotKey(nullptr, candidate, wantedMods | MOD_NOREPEAT, wantedKey)) {
            if (activeId)
              UnregisterHotKey(nullptr, activeId);
            activeId = candidate;
            key = wantedKey;
            mods = wantedMods;
            ok = true;
          } else
            error = GetLastError();
        }
        auto r = new HotkeyResult{ok, error, wantedKey, wantedMods, key, mods};
        if (!PostMessageW(hwnd, WM_HOTKEY_STATE, 0, (LPARAM)r))
          delete r;
      } else if (msg.message == WM_HOTKEY) {
        PostMessageW(hwnd, WM_TOGGLE, 1, 0);
      }
    }
    if (activeId)
      UnregisterHotKey(nullptr, activeId);
  });
  WaitForSingleObject(ready, INFINITE);
  CloseHandle(ready);
}
HotkeyBroker::~HotkeyBroker() {
  PostThreadMessageW(tid, WM_QUIT, 0, 0);
  if (thread.joinable())
    thread.join();
}
void HotkeyBroker::simulateForTest() { PostThreadMessageW(tid, WM_HOTKEY, 0, 0); }
void HotkeyBroker::configure(int key, int modifiers) {
  PostThreadMessageW(tid, WM_APP, key, modifiers);
}
static bool startWorker(const Item &i, const std::filesystem::path &base, const std::wstring &verb,
                        const Settings *settings = nullptr) {
  auto exe = executablePath();
  std::wstring cmd = quoteArg(exe) + L" --launch " + quoteArg(expandPath(i.target, base)) + L" " +
                     quoteArg(expandPath(i.arguments, base)) + L" " +
                     quoteArg(expandPath(i.directory, base)) + L" " + quoteArg(verb) + L" " +
                     quoteArg(base.wstring());
  if (settings)
    cmd += L" " + quoteArg(settings->terminalPath) + L" " + quoteArg(settings->terminalShell) +
           L" " + quoteArg(i.command) + L" " + quoteArg(settings->terminalFormat);
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      base.c_str(), &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}
bool launch(const Item &i, const std::filesystem::path &base, bool admin, bool location,
            bool terminal, const Settings *settings) {
  bool term = terminal || i.terminal == 2 ||
              (i.terminal == 0 && (scriptTarget(i.target) || !i.command.empty()));
  return startWorker(i, base,
                     location ? L"location"
                     : term   ? (admin || i.admin ? L"terminal-runas" : L"terminal")
                              : (admin || i.admin ? L"runas" : L"open"),
                     settings);
}
bool shellMenu(const Item &i, const std::filesystem::path &base) {
  return startWorker(i, base, L"context");
}

// Shell extensions are hosted in the short-lived helper, never in the launcher UI.
static IContextMenu3 *context3 = nullptr;
static IContextMenu2 *context2 = nullptr;
static LRESULT CALLBACK ContextProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  if (m == WM_INITMENUPOPUP || m == WM_DRAWITEM || m == WM_MEASUREITEM || m == WM_MENUCHAR) {
    LRESULT result = 0;
    if (context3 && SUCCEEDED(context3->HandleMenuMsg2(m, wp, lp, &result)))
      return result;
    if (context2 && SUCCEEDED(context2->HandleMenuMsg(m, wp, lp)))
      return 0;
  }
  return DefWindowProcW(w, m, wp, lp);
}
static bool showShellMenu(const std::wstring &target) {
  PIDLIST_ABSOLUTE full = nullptr;
  if (FAILED(SHParseDisplayName(target.c_str(), nullptr, &full, 0, nullptr)))
    return false;
  IShellFolder *parent = nullptr;
  PCUITEMID_CHILD child = nullptr;
  HRESULT hr = SHBindToParent(full, IID_PPV_ARGS(&parent), &child);
  if (FAILED(hr)) {
    CoTaskMemFree(full);
    return false;
  }
  WNDCLASSW cls{};
  cls.lpfnWndProc = ContextProc;
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpszClassName = L"LightLauncher.ShellMenu";
  RegisterClassW(&cls);
  HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1,
                               nullptr, nullptr, cls.hInstance, nullptr);
  IContextMenu *menu = nullptr;
  hr = parent->GetUIObjectOf(owner, 1, &child, IID_IContextMenu, nullptr, (void **)&menu);
  if (SUCCEEDED(hr)) {
    menu->QueryInterface(IID_PPV_ARGS(&context3));
    menu->QueryInterface(IID_PPV_ARGS(&context2));
    HMENU popup = CreatePopupMenu();
    hr = menu->QueryContextMenu(popup, 0, 1, 0x7fff, CMF_NORMAL);
    if (SUCCEEDED(hr)) {
      POINT point{};
      GetCursorPos(&point);
      SetForegroundWindow(owner);
      int chosen = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0,
                                  owner, nullptr);
      if (chosen) {
        CMINVOKECOMMANDINFOEX invoke{sizeof(invoke)};
        invoke.fMask = CMIC_MASK_UNICODE;
        invoke.hwnd = owner;
        invoke.lpVerb = MAKEINTRESOURCEA(chosen - 1);
        invoke.lpVerbW = MAKEINTRESOURCEW(chosen - 1);
        invoke.nShow = SW_SHOWNORMAL;
        hr = menu->InvokeCommand((LPCMINVOKECOMMANDINFO)&invoke);
      }
    }
    DestroyMenu(popup);
    if (context3) {
      context3->Release();
      context3 = nullptr;
    }
    if (context2) {
      context2->Release();
      context2 = nullptr;
    }
    menu->Release();
  }
  DestroyWindow(owner);
  parent->Release();
  CoTaskMemFree(full);
  return SUCCEEDED(hr);
}
int launchWorker(int argc, wchar_t **argv) {
  if (argc != 7 && argc != 9 && argc != 11)
    return 2;
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::wstring target = argv[2], args = argv[3], dir = argv[4], verb = argv[5];
  std::filesystem::path base = argv[6];
  if (target.find(L"://") == target.npos && std::filesystem::path(target).is_relative() &&
      (target.find(L'\\') != target.npos || target.find(L'/') != target.npos))
    target = (base / target).lexically_normal().wstring();
  if (!dir.empty() && std::filesystem::path(dir).is_relative())
    dir = (base / dir).lexically_normal().wstring();
  if (verb == L"context") {
    bool ok = showShellMenu(target);
    if (!ok)
      MessageBoxW(nullptr, L"无法打开此项目的系统菜单。", L"Light Launcher",
                  MB_OK | MB_ICONWARNING);
    CoUninitialize();
    return ok ? 0 : 1;
  }
  if (verb == L"location") {
    auto pidl = ILCreateFromPathW(target.c_str());
    HRESULT hr = E_FAIL;
    if (pidl) {
      hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
      ILFree(pidl);
    }
    if (FAILED(hr))
      MessageBoxW(nullptr, L"无法打开目标所在位置。", L"Light Launcher", MB_OK | MB_ICONWARNING);
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : 1;
  }
  if (verb == L"terminal" || verb == L"terminal-runas") {
    target = absoluteTarget(target, base);
    if (dir.empty())
      dir = std::filesystem::path(target).parent_path().wstring();
    if (dir.empty())
      dir = base.wstring();
    std::wstring terminal = argc >= 9 ? argv[7] : L"";
    std::wstring powershell = argc >= 9 ? argv[8] : L"";
    std::wstring command = argc == 11 ? argv[9] : L"";
    std::wstring format = argc == 11 ? argv[10] : L"-w 0 new-tab %SHELL% %SHELL_ARGS%";
    if (terminal.empty())
      terminal = defaultTerminalPath();
    if (powershell.empty())
      powershell = defaultTerminalShell();
    auto resolveProgram = [&](std::wstring path) {
      path = absoluteTarget(path, base);
      if (std::filesystem::path(path).is_relative())
        path = searchExecutable(path);
      return path;
    };
    powershell = resolveProgram(powershell);
    if (!terminal.empty())
      terminal = resolveProgram(terminal);
    if (powershell.empty() || GetFileAttributesW(powershell.c_str()) == INVALID_FILE_ATTRIBUTES ||
        (!terminal.empty() && GetFileAttributesW(terminal.c_str()) == INVALID_FILE_ATTRIBUTES) ||
        (argc >= 9 && *argv[7] && terminal.empty())) {
      MessageBoxW(nullptr,
                  L"找不到配置的终端程序或 Shell。请在常规设置中检查终端程序和终端 "
                  L"Shell（pwsh.exe）的路径。",
                  L"终端配置无效", MB_OK | MB_ICONWARNING);
      CoUninitialize();
      return 1;
    }
    // Only an encoded payload reaches WT, so semicolons in names/arguments cannot create tabs.
    auto encoded = encodePowerShell(command.empty() ? terminalScript(target, args, dir, powershell)
                                                    : commandScript(target, command, dir));
    // std::wstring shellArgs = L"-NoLogo -NoProfile -NoExit -EncodedCommand " + encoded;
    std::wstring shellArgs = L" -NoExit -EncodedCommand " + encoded;
    args = !terminal.empty() ? terminalArguments(format, powershell, shellArgs) : shellArgs;
    target = !terminal.empty() ? terminal : powershell;
    verb = verb == L"terminal-runas" ? L"runas" : L"open";
  }
  SHELLEXECUTEINFOW se{sizeof(se)};
  se.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
  se.lpVerb = verb.c_str();
  se.lpFile = target.c_str();
  se.lpParameters = args.empty() ? nullptr : args.c_str();
  se.lpDirectory = dir.empty() ? nullptr : dir.c_str();
  se.nShow = SW_SHOWNORMAL;
  bool ok = ShellExecuteExW(&se) != FALSE;
  if (!ok) {
    auto message = L"无法启动：\n" + target + L"\n\n" + errorText(GetLastError());
    MessageBoxW(nullptr, message.c_str(), L"Light Launcher", MB_OK | MB_ICONWARNING);
  }
  CoUninitialize();
  return ok ? 0 : 1;
}
bool startupEnabled() {
  HKEY key;
  bool enabled = false;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                    KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
    enabled = RegQueryValueExW(key, L"LightLauncher", nullptr, nullptr, nullptr, nullptr) ==
              ERROR_SUCCESS;
    RegCloseKey(key);
  }
  return enabled;
}
bool setStartup(bool enabled) {
  HKEY key;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                      nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
    return false;
  LSTATUS result;
  if (enabled) {
    auto v = quoteArg(executablePath()) + L" --hidden";
    result = RegSetValueExW(key, L"LightLauncher", 0, REG_SZ, (const BYTE *)v.c_str(),
                            (DWORD)((v.size() + 1) * sizeof(wchar_t)));
  } else {
    result = RegDeleteValueW(key, L"LightLauncher");
    if (result == ERROR_FILE_NOT_FOUND)
      result = ERROR_SUCCESS;
  }
  RegCloseKey(key);
  return result == ERROR_SUCCESS;
}
std::wstring browse(HWND owner, bool image) {
  wchar_t path[32768]{};
  OPENFILENAMEW of{sizeof(of)};
  of.hwndOwner = owner;
  of.lpstrFile = path;
  of.nMaxFile = 32768;
  of.lpstrFilter = image ? L"图片或图标\0*.ico;*.png;*.jpg;*.bmp;*.exe;*.dll\0所有文件\0*.*\0"
                         : L"所有文件\0*.*\0";
  of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
  return GetOpenFileNameW(&of) ? path : L"";
}
} // namespace ll
