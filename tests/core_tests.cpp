#include "model.hpp"
#include "json.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace ll;
void check(bool b, const char *message) {
  if (!b)
    throw std::runtime_error(message);
}
int wmain(int argc, wchar_t **argv) {
  try {
    if (argc == 3 && std::wstring(argv[1]) == L"--validate") {
      std::ifstream input(std::filesystem::path(argv[2]), std::ios::binary);
      if (!input) throw std::runtime_error("Cannot open data file");
      auto model = deserialize(std::string(std::istreambuf_iterator<char>(input), {}));
      check(serialize(deserialize(serialize(model))) == serialize(model), "data round trip");
      std::cout << "PASS: " << model.categories.size() << " categories, "
                << model.items.size() << " items; schema, hierarchy and round trip\n";
      return 0;
    }
    check(wide(utf8(L"中文 空格 🚀")) == L"中文 空格 🚀", "UTF8 round trip");
    check(quoteArg(L"C:\\Program Files\\app.exe") == L"\"C:\\Program Files\\app.exe\"",
          "quote spaced path");
    check(quoteArg(L"a\"b") == L"\"a\\\"b\"", "quote embedded quote");
    check(quoteArg(L"C:\\") == L"\"C:\\\\\"", "quote trailing slash");
    Model m;
    check(m.settings.lines == 2 && m.settings.iconSize == 32 &&
              m.settings.textStyles[ItemText].points == 10, "reference label/icon proportions");
    for (int size : {16, 20, 24, 28, 32, 72}) {
      Model compact;
      compact.settings.iconSize = size;
      check(deserialize(serialize(compact)).settings.iconSize == size, "small icon size persists");
    }
    check(m.settings.smoothInput && m.settings.searchDelay == 150 &&
              m.settings.sidebarWidth == 164 && !m.settings.lockSize && !m.settings.lockPosition,
          "interaction defaults");
    m.settings.sidebarWidth = 220;
    m.settings.searchDelay = 350;
    m.settings.lockSize = m.settings.lockPosition = true;
    m.settings.smoothInput = false;
    m.settings.textStyles[CategoryText] = {L"宋体", 16, (int)RGB(10, 20, 30), FW_BOLD, true};
    m.settings.textStyles[ItemText].points = 12;
    m.settings.terminalPath = L"D:\\终端\\wt.exe";
    m.settings.terminalShell = L"C:\\Program Files\\PowerShell\\7\\pwsh.exe";
    check(!m.settings.relative && m.settings.fullscreenDnd,
          "absolute paths and fullscreen DND default");
    check(hotkeyText('L', MOD_CONTROL | MOD_ALT) == L"Ctrl + Alt + L", "custom hotkey display");
    check(hotkeyText(VK_F11, MOD_ALT) == L"Alt + F11", "function hotkey display");
    check(absoluteTarget(L"..\\应用\\tool.exe", L"D:\\launcher\\bin") ==
              L"D:\\launcher\\应用\\tool.exe",
          "normalize absolute path");
    check(absoluteTarget(L"https://example.com/a", L"D:\\launcher") == L"https://example.com/a",
          "URL unchanged");
    check(absoluteTarget(L"mailto:test@example.com", L"D:\\launcher") == L"mailto:test@example.com",
          "URI unchanged");
    check(absoluteTarget(L"notepad.exe", L"D:\\launcher") == L"notepad.exe",
          "PATH commands preserved");
    check(scriptTarget(L"D:\\app.JAR") && scriptTarget(L"demo.py") &&
              !scriptTarget(L"https://example.com/a.py"),
          "terminal auto selection");
    check(encodePowerShell(L"A") == L"QQA=", "PowerShell UTF16LE encoding");
    Item folder;
    folder.kind = "folder";
    folder.name = L"工具";
    int f = m.add(folder);
    Item child;
    child.parent = f;
    child.name = L"记事本";
    child.target = L"%windir%\\notepad.exe";
    child.arguments = L"\"D:\\我的文档.txt\"";
    child.terminal = 2;
    child.command = L"python %FILE% -h";
    m.settings.terminalFormat = L"-w 0 new-tab %SHELL% %SHELL_ARGS%";
    int c = m.add(child);
    check(!m.move(f, 1, c), "reject cyclic move");
    m.categories.push_back({m.nextId++, L"办公"});
    int target = m.categories.back().id;
    check(m.move(f, target, 0), "move folder");
    check(m.find(c)->category == target, "move descendants");
    {
      Model tree;
      tree.categories.push_back({50000, L"目标"});
      Item node;
      node.kind = "folder";
      int rootId = tree.add(node), parentId = rootId;
      for (int n = 0; n < 3000; ++n) {
        node.parent = parentId;
        parentId = tree.add(node);
      }
      node.parent = 0;
      int siblingId = tree.add(node);
      check(!tree.move(rootId, 1, parentId), "reject deep cyclic move");
      check(tree.move(rootId, 50000, 0), "move deep subtree without recursion");
      check(tree.find(parentId)->category == 50000 && tree.find(siblingId)->category == 1,
            "deep descendants move but siblings remain");
      tree.erase(0);
      tree.erase(-1);
      check(tree.items.size() == 3002, "missing IDs cannot erase roots");
      tree.erase(rootId);
      check(tree.items.size() == 1 && tree.items.front().id == siblingId,
            "erase entire deep subtree and preserve sibling");
    }
    auto copy = deserialize(serialize(m));
    check(copy.find(c)->command == child.command && copy.settings.terminalFormat == m.settings.terminalFormat,
          "terminal command and adapter persist");
    check(terminalArguments(L"new %SHELL% %SHELL_ARGS%", L"C:\\Program Files\\pwsh.exe", L"-NoExit") ==
              L"new \"C:\\Program Files\\pwsh.exe\" -NoExit", "terminal adapter quoting");
    check(copy.settings.sidebarWidth == 220 && copy.settings.searchDelay == 350 &&
              copy.settings.lockSize && copy.settings.lockPosition && !copy.settings.smoothInput,
          "interaction settings persist");
    check(copy.settings.textStyles[CategoryText].face == L"宋体" &&
              copy.settings.textStyles[CategoryText].points == 16 &&
              copy.settings.textStyles[CategoryText].color == RGB(10, 20, 30) &&
              copy.settings.textStyles[CategoryText].italic &&
              copy.settings.textStyles[ItemText].points == 12 &&
              copy.settings.textStyles[SearchText].color == -1,
          "independent font settings persist");
    auto legacy = nlohmann::json::parse(serialize(m));
    legacy["settings"].erase("textStyles");
    legacy["settings"]["lines"] = 3;
    legacy["settings"]["iconSize"] = 48;
    auto upgraded = deserialize(legacy.dump());
    check(upgraded.settings.lines == 2 && upgraded.settings.iconSize == 32,
          "legacy layout migration");
    auto invalid = nlohmann::json::parse(serialize(m));
    invalid["settings"]["sidebarWidth"] = 9999;
    invalid["settings"]["searchDelay"] = -50;
    check(deserialize(invalid.dump()).settings.sidebarWidth == 420 &&
              deserialize(invalid.dump()).settings.searchDelay == 0,
          "interaction bounds");
    invalid["settings"]["textStyles"][0]["points"] = 200;
    check(deserialize(invalid.dump()).settings.textStyles[CategoryText].points == 24,
          "font size bounds");
    check(copy.settings.terminalPath == m.settings.terminalPath &&
              copy.settings.terminalShell == m.settings.terminalShell,
          "global terminal configuration round trip");
    check(copy.find(c)->terminal == 2 && copy.settings.fullscreenDnd, "new options round trip");
    check(copy.find(c)->name == L"记事本" && copy.find(c)->arguments == child.arguments,
          "model round trip");
    SearchIndex idx;
    idx.pinyin = {{L'记', L"ji"}, {L'事', L"shi"}, {L'本', L"ben"}};
    check(idx.search(m, L"jsb") == std::vector<int>{c}, "pinyin initials");
    check(idx.search(m, L"jishiben") == std::vector<int>{c}, "full pinyin");
    check(idx.search(m, L"不存在").empty(), "no false match");
    Model searchModel;
    searchModel.categories = {{10, L"首组"}, {20, L"空组"}, {30, L"末组"}};
    auto addSearchItem = [&](int category, const wchar_t *name, const wchar_t *keywords = L"",
                             const char *kind = "app") {
      Item item;
      item.category = category;
      item.name = name;
      item.keywords = keywords;
      item.kind = kind;
      return searchModel.add(item);
    };
    // Interleave categories and match priorities to detect unstable regrouping.
    int keyword = addSearchItem(30, L"别名", L"JSB");
    int phonetic = addSearchItem(10, L"记事本");
    int prefix = addSearchItem(10, L"JSB tools");
    int exact = addSearchItem(30, L"jsb");
    int substring = addSearchItem(10, L"my jsb tools");
    int samePriority = addSearchItem(10, L"another JSB tool");
    addSearchItem(20, L"jsb", L"", "title");
    addSearchItem(20, L"jsb", L"", "spacer");
    check(idx.search(searchModel, L"JsB") ==
              std::vector<int>{exact, prefix, keyword, substring, samePriority, phonetic},
          "search priority and stable ties");
    auto grouped = idx.searchGrouped(searchModel, L"JSB");
    check(grouped.size() == 2 && grouped[0].category == 10 && grouped[0].name == L"首组" &&
              grouped[0].items == std::vector<int>{prefix, substring, samePriority, phonetic} &&
              grouped[1].category == 30 && grouped[1].items == std::vector<int>{exact, keyword},
          "category order, empty groups and within-group ranking");
    std::swap(searchModel.categories[0], searchModel.categories[2]);
    searchModel.find(exact)->name = L"renamed";
    check(searchModel.move(prefix, 30, 0), "move search result between categories");
    grouped = idx.searchGrouped(searchModel, L"jsb");
    check(grouped[0].category == 30 && grouped[0].items == std::vector<int>{prefix, keyword},
          "grouped search reflects edits, moves and category reordering");
    searchModel.erase(prefix);
    check(idx.searchGrouped(searchModel, L"jsb")[0].items == std::vector<int>{keyword},
          "grouped search reflects deletion");
    check(idx.searchGrouped(searchModel, L"不存在").empty(), "empty grouped search");
    auto beforeSort = searchModel.items;
    std::vector<int> expectedOrder;
    for (auto &item : beforeSort)
      if (item.category == 10 && item.parent == 0) expectedOrder.push_back(item.id);
    std::stable_sort(expectedOrder.begin(), expectedOrder.end(), [&](int a, int b) {
      return lower(searchModel.find(a)->name) < lower(searchModel.find(b)->name);
    });
    searchModel.sortByName(10, 0);
    size_t sorted = 0;
    for (size_t n = 0; n < beforeSort.size(); ++n) {
      if (beforeSort[n].category == 10 && beforeSort[n].parent == 0)
        check(searchModel.items[n].id == expectedOrder[sorted++], "current folder sorted");
      else
        check(searchModel.items[n].id == beforeSort[n].id, "other categories keep original order");
    }
    auto hierarchyOrder = copy.items;
    copy.sortByName(target, 0);
    check(copy.items[1].id == hierarchyOrder[1].id && copy.items[1].parent == f,
          "sorting root does not reorder folder contents");
    idx.pinyin[L'记'] = L"";
    check(idx.search(searchModel, L"jishiben").empty(), "empty pinyin entry is safe");
    m.erase(f);
    check(m.items.empty(), "recursive delete");
    bool rejected = false;
    try {
      deserialize("{\"version\":99}");
    } catch (...) {
      rejected = true;
    }
    check(rejected, "reject unsupported schema");
    auto root = std::filesystem::temp_directory_path() /
                (L"LightLauncherTests-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(root);
    auto path = root / L"launcher.json";
    std::wstring error;
    std::wstring warning = L"old warning";
    check(load(path, warning).items.empty() && warning.empty(), "first run without data or backup");
    check(atomicSave(path, serialize(copy), error), "first atomic save");
    copy.find(c)->name = L"修改后";
    check(atomicSave(path, serialize(copy), error), "replacement atomic save");
    check(std::filesystem::exists(path.wstring() + L".bak"), "backup exists");
    warning = L"old warning";
    check(load(path, warning).find(c)->name == L"修改后" && warning.empty(),
          "valid main file takes precedence over backup");
    {
      std::ofstream bad(path);
      bad << "broken";
    }
    auto restored = load(path, warning);
    check(restored.find(c)->name == L"记事本" && !warning.empty(), "backup recovery");
    check(!std::filesystem::exists(path), "corrupt file preserved under different name");
    restored = load(path, warning);
    check(restored.find(c) && restored.find(c)->name == L"记事本" && !warning.empty(),
          "restart after recovery before saving recovers missing main from backup");
    check(atomicSave(path, serialize(restored), error), "save recovered data");
    check(load(path, warning).find(c)->name == L"记事本" && warning.empty(),
          "recovered data survives save and reload");
    std::filesystem::remove(path);
    {
      std::ofstream bad(path.wstring() + L".bak");
      bad << "broken backup";
    }
    rejected = false;
    try {
      load(path, warning);
    } catch (const std::exception &) {
      rejected = true;
    }
    check(rejected && !std::filesystem::exists(path),
          "missing main and invalid backup must not silently create an empty model");
    {
      std::ofstream bad(path);
      bad << "broken main";
    }
    rejected = false;
    try {
      load(path, warning);
    } catch (const std::exception &) {
      rejected = true;
    }
    check(rejected && std::filesystem::exists(path), "two corrupt files remain untouched");
    check(expandPath(L"%mp%\\app.exe", root) == root.wstring() + L"\\app.exe",
          "portable path expansion");
    // Delete only this process-specific temporary test directory.
    std::filesystem::remove_all(root);
    std::cout << "PASS: UTF-8, quoting, hierarchy, serialization, search, "
                 "atomic save, recovery, portable paths\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
