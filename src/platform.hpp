#pragma once
#include "model.hpp"
#include <objbase.h>
#include <objidl.h>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <deque>
#include <set>
#include <thread>
namespace ll {
constexpr UINT WM_ICON_READY = WM_APP + 1, WM_SAVE_RESULT = WM_APP + 2,
               WM_HOTKEY_STATE = WM_APP + 3, WM_TOGGLE = WM_APP + 4, WM_TRAY = WM_APP + 5,
               WM_BACKGROUND_READY = WM_APP + 6;
struct BackgroundResult {
  int generation;
  HBITMAP bitmap;
};
struct IconResult {
  int id;
  HICON icon;
  std::wstring target, source;
};
struct HotkeyResult {
  bool ok;
  DWORD error;
  int key, modifiers, activeKey, activeModifiers;
};
struct IconWorker {
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Item> tasks;
    bool alive = true;
    std::optional<Item> active;
    HWND hwnd;
    std::filesystem::path base;
  };
  std::shared_ptr<State> state;
  explicit IconWorker(HWND hwnd, const std::filesystem::path &base);
  void request(const Item &item);
  void prioritize(const std::vector<Item> &items);
  ~IconWorker();
};
class Saver {
  std::mutex mutex;
  std::condition_variable cv;
  std::thread thread;
  bool stopping = false, pending = false;
  std::string text, lastSaved;
  bool hasSaved = false;
  size_t revision = 0;
  HWND hwnd;
  std::filesystem::path path;

public:
  Saver(HWND w, std::filesystem::path p);
  ~Saver();
  void submit(std::string data);
};
class HotkeyBroker {
  std::thread thread;
  std::atomic<DWORD> tid = 0;
  HWND hwnd;
  HANDLE ready;

public:
  HotkeyBroker(HWND w);
  ~HotkeyBroker();
  void configure(int key, int modifiers);
  void simulateForTest();
};
std::wstring executablePath();
bool launch(const Item &item, const std::filesystem::path &base, bool admin = false,
            bool location = false, bool terminal = false, const Settings *settings = nullptr);
std::wstring defaultTerminalPath();
std::wstring defaultTerminalShell();
bool fullscreenWindow(HWND window);
bool suppressHotkey(HWND launcher);
HICON loadItemIcon(const Item &item, const std::filesystem::path &base);
bool shellMenu(const Item &item, const std::filesystem::path &base);
int launchWorker(int argc, wchar_t **argv);
bool startupEnabled();
bool setStartup(bool enabled);
std::wstring browse(HWND owner, bool image = false);
std::wstring errorText(DWORD error);
} // namespace ll
