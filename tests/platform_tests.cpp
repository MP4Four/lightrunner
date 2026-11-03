#include "platform.hpp"
#include "json.hpp"
#include "text_layout.hpp"
#include <shlobj.h>
#include <gdiplus.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace ll;
namespace fs = std::filesystem;
void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}
void runEncoded(const std::wstring &script) {
  auto exe = defaultTerminalShell();
  auto command = quoteArg(exe) + L" -NoLogo -NoProfile -EncodedCommand " + encodePowerShell(script);
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  check(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &startup, &process),
        "start encoded terminal script");
  DWORD result = WaitForSingleObject(process.hProcess, 15000);
  if (result != WAIT_OBJECT_0)
    TerminateProcess(process.hProcess, 1);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  check(result == WAIT_OBJECT_0, "terminal script timeout");
}
int main() {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ULONG_PTR token = 0;
  Gdiplus::GdiplusStartupInput input;
  Gdiplus::GdiplusStartup(&token, &input, nullptr);
  fs::path root =
      fs::temp_directory_path() / (L"LauncherPlatform-" + std::to_wstring(GetCurrentProcessId()));
  try {
    HDC dc = CreateCompatibleDC(nullptr);
    const std::wstring longName =
        L"这是一段用于验证分类名称完整换行以及项目名称两行省略的很长中文名称";
    for (int dpi : {96, 144, 192}) {
      auto font = createTextFont(TextStyle{}, dpi);
      auto old = SelectObject(dc, font);
      int width = MulDiv(130, dpi, 96);
      auto category = wrapLabel(dc, longName, width);
      std::wstring joined;
      for (auto &line : category)
        joined += line;
      check(category.size() > 2 && joined == longName,
            "category wraps without truncation at each DPI");
      auto item = wrapLabel(dc, longName, width, 2);
      check(item.size() == 2 && item.back().ends_with(L"..."), "two-line ellipsis at each DPI");
      for (auto &line : item) {
        SIZE extent{};
        GetTextExtentPoint32W(dc, line.c_str(), (int)line.size(), &extent);
        check(extent.cx <= width, "ellipsis fits available width");
      }
      check(wrapLabel(dc, L"简短名称", width, 2) == std::vector<std::wstring>{L"简短名称"},
            "short text has no ellipsis");
      auto english = wrapLabel(dc, L"VeryLongProgramNameWithoutSpaces.exe", width, 2);
      check(english.size() == 2 && english.back().ends_with(L"..."),
            "long filename wraps and truncates");
      auto emoji = wrapLabel(dc, L"🚀🚀🚀🚀🚀🚀🚀🚀", MulDiv(32, dpi, 96));
      for (auto &line : emoji)
        check(!IS_HIGH_SURROGATE(line.back()) && !IS_LOW_SURROGATE(line.front()),
              "surrogate pairs not split");
      SelectObject(dc, old);
      DeleteObject(font);
    }
    DeleteDC(dc);
    fs::create_directories(root / L"子目录");
    auto binary = fs::path(executablePath()).parent_path();
    fs::copy_file(binary / L"LightLauncher.exe", root / L"程序.exe",
                  fs::copy_options::overwrite_existing);
    Item item;
    item.target = L"..\\程序.exe";
    HICON icon = loadItemIcon(item, root / L"子目录");
    check(icon != nullptr, "normalized relative EXE icon");
    DestroyIcon(icon);
    item.icon = L"missing.ico";
    icon = loadItemIcon(item, root / L"子目录");
    check(icon != nullptr, "invalid custom icon falls back to EXE");
    DestroyIcon(icon);
    IShellLinkW *link = nullptr;
    check(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&link))),
          "create shortcut");
    link->SetPath((root / L"程序.exe").c_str());
    link->SetIconLocation((root / L"程序.exe").c_str(), 0);
    IPersistFile *file = nullptr;
    check(SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))), "shortcut persistence");
    check(SUCCEEDED(file->Save((root / L"快捷方式.lnk").c_str(), TRUE)), "save shortcut");
    file->Release();
    link->Release();
    item.target = L"..\\快捷方式.lnk";
    item.icon.clear();
    icon = loadItemIcon(item, root / L"子目录");
    check(icon != nullptr, "shortcut embedded icon");
    DestroyIcon(icon);

    // Real borderless and ordinary windows, without changing the user's foreground app.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor);
    auto r = monitor.rcMonitor;
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Launcher test",
                                  WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    check(fullscreenWindow(window), "borderless fullscreen detected");
    SetWindowPos(window, nullptr, r.left + 100, r.top + 100, 400, 300,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    check(!fullscreenWindow(window), "ordinary window not fullscreen");
    ShowWindow(window, SW_HIDE);
    check(!fullscreenWindow(window), "hidden window not fullscreen");
    DestroyWindow(window);
    check(!fullscreenWindow(GetDesktopWindow()), "desktop excluded");

    // Fake interpreters record real Windows argv, verifying Python/JAR selection and quoting.
    fs::copy_file(binary / L"launch_probe.exe", root / L"python.exe",
                  fs::copy_options::overwrite_existing);
    fs::copy_file(binary / L"launch_probe.exe", root / L"java.exe",
                  fs::copy_options::overwrite_existing);
    wchar_t oldPath[32768]{};
    GetEnvironmentVariableW(L"PATH", oldPath, 32768);
    SetEnvironmentVariableW(L"PATH", (root.wstring() + L";" + oldPath).c_str());
    auto work = root / L"中文 空格;'&目录";
    fs::create_directories(work);
    auto output = root / L"args.json";
    SetEnvironmentVariableW(L"LIGHT_LAUNCHER_TEST_OUTPUT", output.c_str());
    for (auto ext : {L".py", L".jar"}) {
      auto target = (work / (std::wstring(L"测试;'&文件") + ext)).wstring();
      auto args = quoteArg(L"中文 参数") + L" " + quoteArg(L"x; Write-Output bad & $HOME ' quote") +
                  L" " + quoteArg(L"a\"b") + L" " + quoteArg(L"C:\\tail\\") + L" \"\"";
      runEncoded(terminalScript(target, args, work.wstring()));
      std::ifstream stream(output);
      nlohmann::json data;
      stream >> data;
      stream.close();
      int offset = std::wstring(ext) == L".jar" ? 1 : 0;
      if (offset)
        check(data["args"][0] == "-jar", "java -jar prefix");
      check(data["args"][offset] == utf8(target), "runtime target path");
      check(data["args"][offset + 1] == utf8(L"中文 参数"), "Unicode spaced argument");
      check(data["args"][offset + 2] == "x; Write-Output bad & $HOME ' quote",
            "metacharacters passed literally");
      check(data["args"][offset + 3] == "a\"b", "embedded quote");
      check(data["args"][offset + 4] == "C:\\tail\\", "trailing slash");
      check(data["args"][offset + 5] == "", "empty argument");
      check(data["cwd"] == utf8(work.wstring()), "terminal working directory");
      fs::remove(output);
    }
    // User-defined commands run in the Shell, including functions/aliases supplied by its profile.
    auto customTarget = (work / L"自定义;'&$文件.py").wstring();
    runEncoded(L"function python { & " + quoteArg((root / L"python.exe").wstring()) +
               L" @args }; " + commandScript(customTarget, L"python %FILE% -h", work.wstring()));
    {
      std::ifstream stream(output);
      nlohmann::json data;
      stream >> data;
      check(data["args"][0] == utf8(customTarget) && data["args"][1] == "-h",
            "custom Shell command file substitution and args");
      check(data["cwd"] == utf8(work.wstring()), "custom command working directory");
    }
    fs::remove(output);
    runEncoded(commandScript(customTarget, L"java -jar \"%FILE%\"", work.wstring()));
    {
      std::ifstream stream(output);
      nlohmann::json data;
      stream >> data;
      check(data["args"][0] == "-jar" && data["args"][1] == utf8(customTarget),
            "quoted file placeholder is not double quoted");
    }
    fs::remove(output);
    SetEnvironmentVariableW(L"PATH", oldPath);
    SetEnvironmentVariableW(L"LIGHT_LAUNCHER_TEST_OUTPUT", nullptr);
    fs::remove_all(root);
    Gdiplus::GdiplusShutdown(token);
    CoUninitialize();
    std::cout << "PASS: EXE/shortcut/fallback icons; fullscreen detection; real Python/JAR argv "
                 "and cwd\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    Gdiplus::GdiplusShutdown(token);
    CoUninitialize();
    return 1;
  }
}
