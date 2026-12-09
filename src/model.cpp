#include "model.hpp"
#include "json.hpp"
#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
namespace ll {
using nlohmann::json;
std::string utf8(const std::wstring &s) {
  if (s.empty())
    return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
  std::string r(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n, nullptr, nullptr);
  return r;
}
std::wstring wide(const std::string &s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
  if (!n)
    throw std::runtime_error("Invalid UTF-8");
  std::wstring r(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n);
  return r;
}
std::wstring lower(std::wstring s) {
  if (!s.empty())
    CharLowerBuffW(s.data(), (DWORD)s.size());
  return s;
}
std::wstring quoteArg(const std::wstring &s) {
  std::wstring r = L"\"";
  size_t slashes = 0;
  for (auto c : s) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    if (c == L'\"') {
      r.append(slashes * 2 + 1, L'\\');
      r += c;
    } else {
      r.append(slashes, L'\\');
      r += c;
    }
    slashes = 0;
  }
  r.append(slashes * 2, L'\\');
  return r + L'\"';
}
std::wstring expandPath(std::wstring s, const std::filesystem::path &base) {
  auto replace = [&](const std::wstring &a, const std::wstring &b) {
    size_t p = 0;
    while ((p = s.find(a, p)) != s.npos) {
      s.replace(p, a.size(), b);
      p += b.size();
    }
  };
  replace(L"%mp%", base.wstring());
  replace(L"%mr%", base.root_name().wstring());
  DWORD n = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
  if (n) {
    std::wstring r(n, 0);
    ExpandEnvironmentStringsW(s.c_str(), r.data(), n);
    r.resize(n - 1);
    s = std::move(r);
  }
  return s;
}
void Model::rebuildItemIndex() const {
  itemIndex.clear();
  itemIndex.reserve(items.size());
  for (size_t n = 0; n < items.size(); ++n)
    itemIndex.emplace(items[n].id, n);
  indexedSize = items.size();
}
Item *Model::find(int id) {
  return const_cast<Item *>(static_cast<const Model &>(*this).find(id));
}
const Item *Model::find(int id) const {
  if (indexedSize != items.size())
    rebuildItemIndex();
  auto found = itemIndex.find(id);
  if (found != itemIndex.end() && found->second < items.size() && items[found->second].id == id)
    return &items[found->second];
  // Public item storage also permits reordering/replacement without changing its size.
  // Validate the position before use and repair the shared index on such mutations.
  rebuildItemIndex();
  found = itemIndex.find(id);
  return found == itemIndex.end() ? nullptr : &items[found->second];
}
bool Model::descendant(int id, int ancestor) const {
  std::set<int> seen;
  while (id) {
    if (id == ancestor)
      return true;
    if (!seen.insert(id).second)
      return true;
    auto p = find(id);
    if (!p)
      break;
    id = p->parent;
  }
  return false;
}
namespace {
// Build once per operation, so wide or deep folder trees take linear time.
std::unordered_set<int> subtree(const std::vector<Item> &items, int root) {
  std::unordered_map<int, std::vector<int>> children;
  children.reserve(items.size());
  for (const auto &item : items)
    children[item.parent].push_back(item.id);
  std::unordered_set<int> result;
  std::vector<int> pending{root};
  while (!pending.empty()) {
    int id = pending.back();
    pending.pop_back();
    if (!result.insert(id).second)
      continue;
    auto it = children.find(id);
    if (it != children.end())
      pending.insert(pending.end(), it->second.begin(), it->second.end());
  }
  return result;
}
} // namespace
bool Model::move(int id, int category, int parent) {
  auto p = find(id);
  if (!p || descendant(parent, id))
    return false;
  if (parent) {
    auto f = find(parent);
    if (!f || f->kind != "folder" || f->category != category)
      return false;
  }
  if (std::none_of(categories.begin(), categories.end(), [&](auto &c) { return c.id == category; }))
    return false;
  auto children = subtree(items, id);
  p->parent = parent;
  for (auto &item : items)
    if (children.contains(item.id))
      item.category = category;
  return true;
}
void Model::erase(int id) {
  if (!find(id))
    return;
  auto remove = subtree(items, id);
  std::erase_if(items, [&](auto &i) { return remove.contains(i.id); });
}
int Model::add(Item item) {
  item.id = nextId++;
  items.push_back(std::move(item));
  return items.back().id;
}
void Model::sortByName(int category, int parent) {
  std::vector<Item> siblings;
  for (auto &item : items)
    if (item.category == category && item.parent == parent)
      siblings.push_back(item);
  std::stable_sort(siblings.begin(), siblings.end(),
                   [](auto &a, auto &b) { return lower(a.name) < lower(b.name); });
  size_t n = 0;
  for (auto &item : items)
    if (item.category == category && item.parent == parent)
      item = std::move(siblings[n++]);
}
std::string serialize(const Model &m) {
  json j;
  j["version"] = 1;
  j["nextId"] = m.nextId;
  j["categories"] = json::array();
  j["items"] = json::array();
  for (auto &c : m.categories)
    j["categories"].push_back({{"id", c.id}, {"name", utf8(c.name)}, {"view", c.view}});
  for (auto &i : m.items)
    j["items"].push_back({{"id", i.id},
                          {"category", i.category},
                          {"parent", i.parent},
                          {"kind", i.kind},
                          {"name", utf8(i.name)},
                          {"target", utf8(i.target)},
                          {"arguments", utf8(i.arguments)},
                          {"directory", utf8(i.directory)},
                          {"icon", utf8(i.icon)},
                          {"keywords", utf8(i.keywords)},
                          {"admin", i.admin},
                          {"terminal", i.terminal},
                          {"command", utf8(i.command)}});
  auto &s = m.settings;
  j["settings"] = {{"hotkey", s.hotkey},
                   {"sidebarWidth", s.sidebarWidth},
                   {"searchDelay", s.searchDelay},
                   {"lockSize", s.lockSize},
                   {"lockPosition", s.lockPosition},
                   {"smoothInput", s.smoothInput},
                   {"modifiers", s.modifiers},
                   {"view", s.view},
                   {"iconSize", s.iconSize},
                   {"lines", s.lines},
                   {"x", s.x},
                   {"y", s.y},
                   {"width", s.width},
                   {"height", s.height},
                   {"hideAfter", s.hideAfter},
                   {"hideBlur", s.hideBlur},
                   {"doubleClick", s.doubleClick},
                   {"topmost", s.topmost},
                   {"startHidden", s.startHidden},
                   {"lockLayout", s.lockLayout},
                   {"relative", s.relative},
                   {"pathPolicy", 2},
                   {"fullscreenDnd", s.fullscreenDnd},
                   {"terminalPath", utf8(s.terminalPath)},
                   {"terminalShell", utf8(s.terminalShell)},
                   {"terminalFormat", utf8(s.terminalFormat)},
                   {"theme", utf8(s.theme)},
                   {"background", utf8(s.background)},
                   {"backgroundOpacity", s.backgroundOpacity}};
  j["settings"]["themeColors"] = s.themeColors;
  j["settings"]["textStyles"] = json::array();
  for (auto &style : s.textStyles)
    j["settings"]["textStyles"].push_back({{"face", utf8(style.face)},
                                           {"points", style.points},
                                           {"color", style.color},
                                           {"weight", style.weight},
                                           {"italic", style.italic},
                                           {"underline", style.underline},
                                           {"strikeout", style.strikeout}});
  return j.dump(2);
}
Model deserialize(const std::string &text) {
  auto j = json::parse(text);
  if (j.value("version", 0) != 1)
    throw std::runtime_error("Unsupported data version");
  Model m;
  m.categories.clear();
  m.nextId = 2;
  std::set<int> ids;
  for (auto &v : j.at("categories")) {
    Category c;
    c.id = v.at("id").get<int>();
    c.name = wide(v.at("name").get<std::string>());
    c.view = std::clamp(v.value("view", -1), -1, 2);
    if (c.id <= 0 || !ids.insert(c.id).second)
      throw std::runtime_error("Duplicate category");
    m.nextId = std::max(m.nextId, c.id + 1);
    m.categories.push_back(c);
  }
  if (m.categories.empty())
    throw std::runtime_error("No category");
  for (auto &v : j.at("items")) {
    Item i;
    i.id = v.at("id").get<int>();
    i.category = v.at("category").get<int>();
    i.parent = v.value("parent", 0);
    i.kind = v.value("kind", std::string("app"));
    if (i.kind != "app" && i.kind != "folder" && i.kind != "title" && i.kind != "spacer")
      throw std::runtime_error("Unknown item type");
    i.name = wide(v.value("name", std::string()));
    i.target = wide(v.value("target", std::string()));
    i.arguments = wide(v.value("arguments", std::string()));
    i.directory = wide(v.value("directory", std::string()));
    i.icon = wide(v.value("icon", std::string()));
    i.keywords = wide(v.value("keywords", std::string()));
    i.admin = v.value("admin", false);
    i.terminal = std::clamp(v.value("terminal", 0), 0, 2);
    i.command = wide(v.value("command", std::string()));
    if (i.id <= 0 || !ids.insert(i.id).second)
      throw std::runtime_error("Duplicate item");
    if (std::none_of(m.categories.begin(), m.categories.end(),
                     [&](auto &c) { return c.id == i.category; }))
      throw std::runtime_error("Missing category");
    m.nextId = std::max(m.nextId, i.id + 1);
    m.items.push_back(i);
  }
  for (auto &i : m.items)
    if (i.parent) {
      auto p = m.find(i.parent);
      if (!p || p->kind != "folder" || p->category != i.category || m.descendant(i.parent, i.id))
        throw std::runtime_error("Invalid folder hierarchy");
    }
  auto s = j.value("settings", json::object());
  auto &t = m.settings;
#define INT(k) t.k = s.value(#k, t.k)
#define BOOL(k) t.k = s.value(#k, t.k)
  INT(hotkey);
  INT(modifiers);
  INT(view);
  INT(iconSize);
  INT(sidebarWidth);
  INT(searchDelay);
  BOOL(lockSize);
  BOOL(lockPosition);
  BOOL(smoothInput);
  INT(lines);
  INT(x);
  INT(y);
  INT(width);
  INT(height);
  INT(backgroundOpacity);
  BOOL(hideAfter);
  BOOL(hideBlur);
  BOOL(doubleClick);
  BOOL(topmost);
  BOOL(startHidden);
  BOOL(lockLayout);
  BOOL(fullscreenDnd);
  // Old releases enabled relative paths implicitly. New imports default to absolute.
  t.relative = s.value("pathPolicy", 0) >= 2 && s.value("relative", false);
#undef INT
#undef BOOL
  t.terminalPath = wide(s.value("terminalPath", std::string()));
  t.terminalShell = wide(s.value("terminalShell", std::string()));
  t.terminalFormat = wide(s.value("terminalFormat", utf8(t.terminalFormat)));
  t.theme = wide(s.value("theme", std::string()));
  if (s.contains("themeColors")) {
    const auto &colors = s["themeColors"];
    if (!colors.is_array()) throw std::runtime_error("Invalid theme colors");
    for (size_t n = 0; n < t.themeColors.size() && n < colors.size(); ++n) {
      auto color = colors[n].get<int>();
      if (color < -1 || color > 0xffffff) throw std::runtime_error("Invalid theme color");
      t.themeColors[n] = color;
    }
  }
  t.background = wide(s.value("background", std::string()));
  if (s.contains("textStyles")) {
    auto &styles = s["textStyles"];
    if (!styles.is_array())
      throw std::runtime_error("Invalid text styles");
    for (size_t n = 0; n < t.textStyles.size() && n < styles.size(); ++n) {
      auto &style = t.textStyles[n];
      auto &value = styles[n];
      style.face = wide(value.value("face", utf8(style.face)));
      if (style.face.empty())
        style.face = L"Microsoft YaHei UI";
      style.points = std::clamp(value.value("points", style.points), 8, 24);
      style.color = std::clamp(value.value("color", -1), -1, 0xffffff);
      style.weight = std::clamp(value.value("weight", FW_NORMAL), 100, 900);
      style.italic = value.value("italic", false);
      style.underline = value.value("underline", false);
      style.strikeout = value.value("strikeout", false);
    }
  } else {
    if (t.iconSize == 48)
      t.iconSize = 32;
    if (t.lines == 1)
      t.lines = 2;
  }
  t.view = std::clamp(t.view, 0, 2);
  t.iconSize = std::clamp(t.iconSize, 16, 72);
  t.sidebarWidth = std::clamp(t.sidebarWidth, 100, 420);
  t.searchDelay = std::clamp(t.searchDelay, 0, 2000);
  t.lines = std::clamp(t.lines, 0, 2);
  t.width = std::clamp(t.width, 560, 2400);
  t.height = std::clamp(t.height, 360, 1600);
  t.backgroundOpacity = std::clamp(t.backgroundOpacity, 0, 100);
  t.hotkey = std::clamp(t.hotkey, 1, 254);
  t.modifiers &= MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
  return m;
}
bool atomicSave(const std::filesystem::path &path, const std::string &text, std::wstring &error) {
  auto tmp = path;
  tmp += L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    error = L"无法写入数据目录（错误 " + std::to_wstring(GetLastError()) + L"）";
    return false;
  }
  DWORD wrote = 0;
  bool ok = WriteFile(f, text.data(), (DWORD)text.size(), &wrote, nullptr) &&
            wrote == text.size() && FlushFileBuffers(f);
  CloseHandle(f);
  if (!ok) {
    error = L"数据写入失败";
    DeleteFileW(tmp.c_str());
    return false;
  }
  if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
    ok = ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr) != FALSE;
  } else
    ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
  if (!ok) {
    error = L"数据替换失败（错误 " + std::to_wstring(GetLastError()) + L"）";
    DeleteFileW(tmp.c_str());
  }
  return ok;
}
Model load(const std::filesystem::path &path, std::wstring &warning) {
  warning.clear();
  if (!std::filesystem::exists(path))
    return {};
  auto read = [](auto &p) {
    std::ifstream f(p, std::ios::binary);
    if (!f)
      throw std::runtime_error("Read failed");
    return deserialize(std::string(std::istreambuf_iterator<char>(f), {}));
  };
  try {
    return read(path);
  } catch (...) {
    throw std::runtime_error("Main data cannot be read; refusing to overwrite");
  }
}
void SearchIndex::loadPinyin(const std::filesystem::path &path) {
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    auto pos = line.find('\t');
    if (pos == line.npos)
      continue;
    try {
      auto cp = std::stoul(line.substr(0, pos), nullptr, 16);
      if (cp <= 0xffff)
        pinyin[(wchar_t)cp] = wide(line.substr(pos + 1));
    } catch (...) {
    }
  }
}
static std::array<std::vector<const Item *>, 4>
rankMatches(const Model &m, const std::unordered_map<wchar_t, std::wstring> &pinyin,
            const std::wstring &query) {
  auto q = lower(query);
  // Four stable buckets preserve model order within each match priority.
  std::array<std::vector<const Item *>, 4> ranked;
  for (auto &i : m.items) {
    if (i.kind == "spacer" || i.kind == "title")
      continue;
    auto name = lower(i.name), keys = lower(i.keywords);
    int score = 100;
    if (name == q)
      score = 0;
    else if (name.starts_with(q))
      score = 1;
    else if (name.find(q) != name.npos || keys.find(q) != keys.npos)
      score = 2;
    else {
      std::wstring full, initial;
      for (auto c : name) {
        auto p = pinyin.find(c);
        if (p != pinyin.end() && !p->second.empty()) {
          full += p->second;
          initial += p->second[0];
        } else {
          full += c;
          initial += c;
        }
      }
      if (full.find(q) != full.npos || initial.find(q) != initial.npos)
        score = 3;
    }
    if (score < 100)
      ranked[score].push_back(&i);
  }
  return ranked;
}
std::vector<int> SearchIndex::search(const Model &m, const std::wstring &query) const {
  auto ranked = rankMatches(m, pinyin, query);
  std::vector<int> r;
  size_t count = 0;
  for (auto &bucket : ranked)
    count += bucket.size();
  r.reserve(count);
  for (auto &bucket : ranked)
    for (auto item : bucket)
      r.push_back(item->id);
  return r;
}
std::vector<SearchResultGroup> SearchIndex::searchGrouped(const Model &m,
                                                        const std::wstring &query) const {
  std::unordered_map<int, size_t> categoryPositions;
  std::vector<SearchResultGroup> groups;
  categoryPositions.reserve(m.categories.size());
  groups.reserve(m.categories.size());
  for (auto &category : m.categories) {
    categoryPositions.emplace(category.id, groups.size());
    groups.push_back({category.id, category.name, {}});
  }
  // Item pointers are used only during this call; no index can outlive a model edit.
  for (auto &bucket : rankMatches(m, pinyin, query))
    for (auto item : bucket) {
      auto category = categoryPositions.find(item->category);
      if (category != categoryPositions.end())
        groups[category->second].items.push_back(item->id);
    }
  std::erase_if(groups, [](const auto &group) { return group.items.empty(); });
  return groups;
}
} // namespace ll
