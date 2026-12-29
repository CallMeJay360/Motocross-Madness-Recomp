#include "steam.h"

#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace setup {
namespace {

namespace fs = std::filesystem;

constexpr const char* kProton = "proton_experimental";
constexpr char kMap = 0, kText = 1, kNumber = 2, kEnd = 8;

std::string Utf8(const fs::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

// One key of Steam's binary format: a map holds children, the others a value.
struct Node {
  char type = kMap;
  std::string key;
  std::string value;  // text, or the 4 bytes of a number
  std::vector<Node> children;
};

bool ReadString(const std::string& in, size_t& at, std::string& out) {
  const size_t end = in.find('\0', at);
  if (end == std::string::npos) return false;
  out = in.substr(at, end - at);
  at = end + 1;
  return true;
}

bool ReadMap(const std::string& in, size_t& at, std::vector<Node>& out, int depth) {
  while (at < in.size()) {
    Node node;
    node.type = in[at++];
    if (node.type == kEnd) return true;
    if (!ReadString(in, at, node.key)) return false;
    if (node.type == kMap) {
      if (depth > 8 || !ReadMap(in, at, node.children, depth + 1)) return false;
    } else if (node.type == kText) {
      if (!ReadString(in, at, node.value)) return false;
    } else if (node.type == kNumber) {
      if (at + 4 > in.size()) return false;
      node.value = in.substr(at, 4);
      at += 4;
    } else {
      return false;
    }
    out.push_back(std::move(node));
  }
  return false;
}

void Write(std::string& out, const std::vector<Node>& nodes) {
  for (const Node& node : nodes) {
    out += node.type;
    out += node.key;
    out += '\0';
    if (node.type == kMap) {
      Write(out, node.children);
    } else {
      out += node.value;
      if (node.type == kText) out += '\0';
    }
  }
  out += kEnd;
}

Node Text(const char* key, const std::string& value) { return {kText, key, value, {}}; }

Node Number(const char* key, uint32_t value) {
  std::string bytes(4, '\0');
  for (int i = 0; i < 4; ++i) bytes[i] = char(value >> (8 * i));
  return {kNumber, key, bytes, {}};
}

std::string Quoted(const fs::path& path) { return "\"" + Utf8(path) + "\""; }

bool ReadFile(const fs::path& file, std::string& out) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

// Keeps a copy of the old file, then replaces it in one step.
bool Replace(const fs::path& file, const std::string& content) {
  std::error_code ec;
  if (fs::exists(file, ec)) {
    fs::path backup = file;
    backup += ".motocross-backup";
    fs::copy_file(file, backup, fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
  }
  fs::path part = file;
  part += ".motocross-new";
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out.write(content.data(), std::streamsize(content.size()));
    if (!out.flush()) return false;
  }
  fs::rename(part, file, ec);
  return !ec;
}

// Position of the '}' that closes the '{' at `open`, skipping quoted text.
size_t ClosingBrace(const std::string& text, size_t open) {
  int depth = 0;
  bool quoted = false;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == '\\' && quoted) {
      ++i;
    } else if (text[i] == '"') {
      quoted = !quoted;
    } else if (!quoted && text[i] == '{') {
      ++depth;
    } else if (!quoted && text[i] == '}' && !--depth) {
      return i;
    }
  }
  return std::string::npos;
}

}  // namespace

uint32_t ShortcutId(const SteamEntry& entry) {
  uint32_t crc = 0xFFFFFFFF;
  for (const unsigned char c : Quoted(entry.exe) + entry.name) {
    crc ^= c;
    for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
  }
  return ~crc | 0x80000000u;
}

std::string SteamRunUrl(const SteamEntry& entry) {
  return "steam://rungameid/" +
         std::to_string((uint64_t(ShortcutId(entry)) << 32) | 0x02000000u);
}

bool AddShortcut(std::string& file, const SteamEntry& entry) {
  std::vector<Node> root;
  if (file.empty()) {
    root.push_back({kMap, "shortcuts", {}, {}});
  } else {
    size_t at = 0;
    if (!ReadMap(file, at, root, 0) || at != file.size() || root.size() != 1 ||
        root[0].type != kMap) {
      return false;
    }
  }
  std::vector<Node>& list = root[0].children;

  // Replace our own entry from an earlier time, otherwise take the next free number.
  const std::string id = Number("appid", ShortcutId(entry)).value;
  size_t at = list.size();
  int next = 0;
  for (size_t i = 0; i < list.size(); ++i) {
    next = std::max(next, std::atoi(list[i].key.c_str()) + 1);
    for (const Node& field : list[i].children) {
      if (field.type == kNumber && field.value == id) at = i;
    }
  }
  Node node{kMap, at < list.size() ? list[at].key : std::to_string(next), {}, {}};
  node.children = {Number("appid", ShortcutId(entry)),
                   Text("AppName", entry.name),
                   Text("Exe", Quoted(entry.exe)),
                   Text("StartDir", Quoted(entry.folder)),
                   Text("icon", entry.icon.empty() ? std::string() : Utf8(entry.icon)),
                   Text("ShortcutPath", ""),
                   Text("LaunchOptions", ""),
                   Number("IsHidden", 0),
                   Number("AllowDesktopConfig", 1),
                   Number("AllowOverlay", 1),
                   Number("OpenVR", 0),
                   Number("LastPlayTime", 0),
                   {kMap, "tags", {}, {}}};
  if (at < list.size()) {
    list[at] = std::move(node);
  } else {
    list.push_back(std::move(node));
  }
  file.clear();
  Write(file, root);
  return true;
}

bool SetCompatTool(std::string& config, uint32_t shortcut_id, const std::string& tool) {
  const std::string key = "\"" + std::to_string(shortcut_id) + "\"";
  const std::string item = "\n" + key + "\n{\n\"name\" \"" + tool +
                           "\"\n\"config\" \"\"\n\"priority\" \"250\"\n}";
  size_t map = config.find("\"CompatToolMapping\"");
  if (map == std::string::npos) {
    // Not there yet: make it inside the "Steam" block.
    const size_t steam = config.find("\"Steam\"");
    const size_t open = steam == std::string::npos ? steam : config.find('{', steam);
    if (open == std::string::npos) return false;
    config.insert(open + 1, "\n\"CompatToolMapping\"\n{" + item + "\n}");
    return true;
  }
  const size_t open = config.find('{', map);
  const size_t close = open == std::string::npos ? open : ClosingBrace(config, open);
  if (close == std::string::npos) return false;
  const size_t old = config.find(key, open);
  if (old < close) {
    const size_t old_open = config.find('{', old);
    const size_t old_close = old_open == std::string::npos ? old_open
                                                           : ClosingBrace(config, old_open);
    if (old_close == std::string::npos) return false;
    config.replace(old, old_close + 1 - old, item.substr(1));
  } else {
    config.insert(open + 1, item);
  }
  return true;
}

bool SteamIsRunning() {
#ifdef _WIN32
  bool running = false;
  HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (list == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W process{sizeof(process)};
  for (BOOL more = Process32FirstW(list, &process); more; more = Process32NextW(list, &process)) {
    if (!_wcsicmp(process.szExeFile, L"steam.exe")) running = true;
  }
  CloseHandle(list);
  return running;
#else
  std::error_code ec;
  for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
    std::ifstream in(it->path() / "comm");
    std::string name;
    if (std::getline(in, name) && name == "steam") return true;
  }
  return false;
#endif
}

fs::path SteamFolder() {
  std::error_code ec;
#ifdef _WIN32
  wchar_t path[1024];
  DWORD size = sizeof(path);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ,
                   nullptr, path, &size) == ERROR_SUCCESS &&
      fs::exists(path, ec)) {
    return fs::path(path).make_preferred();
  }
#else
  if (const char* home = std::getenv("HOME")) {
    for (const char* tail : {".local/share/Steam", ".steam/steam",
                             ".var/app/com.valvesoftware.Steam/.local/share/Steam"}) {
      const fs::path path = fs::path(home) / tail;
      if (fs::exists(path / "userdata", ec)) return path;
    }
  }
#endif
  return {};
}

std::string AddToSteam(const fs::path& steam, const SteamEntry& entry) {
  std::error_code ec;
  // The account used last: the one whose settings changed most recently.
  fs::path user;
  fs::file_time_type newest{};
  for (fs::directory_iterator it(steam / "userdata", ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code missing;
    const auto time = fs::last_write_time(it->path() / "config" / "localconfig.vdf", missing);
    if (!missing && (user.empty() || time > newest)) {
      user = it->path();
      newest = time;
    }
  }
  if (user.empty()) return "No Steam account was found. Sign in to Steam once, then try again.";

  if (entry.use_proton) {
    const fs::path file = steam / "config" / "config.vdf";
    std::string config;
    if (!ReadFile(file, config) || !SetCompatTool(config, ShortcutId(entry), kProton) ||
        !Replace(file, config)) {
      return "Steam's settings could not be changed, so nothing was added.";
    }
  }
  const fs::path file = user / "config" / "shortcuts.vdf";
  std::string shortcuts;
  if (fs::exists(file, ec) && !ReadFile(file, shortcuts)) {
    return "Steam's shortcut list could not be read.";
  }
  if (!AddShortcut(shortcuts, entry)) {
    return "Steam's shortcut list has a form this program doesn't know. It was left unchanged.";
  }
  if (!Replace(file, shortcuts)) return "Steam's shortcut list could not be written.";
  return {};
}

}  // namespace setup
