#include "install.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <vector>

#include "stfs.h"

namespace setup {
namespace {

namespace fs = std::filesystem;

constexpr const char* kPartsPackage = "FFFE07DF00000002";
constexpr const char* kDefaultsPackage = "FFFE07DF00000006";
// The one release of the game this port was built from (its program, default.xex).
constexpr uint64_t kXexSize = 19513344;
constexpr uint64_t kXexHash = 0x209CA40E5CA97B9Aull;

uint64_t Fnv1a(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  uint64_t hash = 0xCBF29CE484222325ull;
  char data[65536];
  while (in.read(data, sizeof(data)) || in.gcount()) {
    for (std::streamsize i = 0; i < in.gcount(); ++i) {
      hash = (hash ^ uint8_t(data[i])) * 0x100000001B3ull;
    }
  }
  return hash;
}

std::string Lower(std::string text) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// Unpacks every file `wanted` accepts, moving the progress bar from `from` to `to`.
// optional: it's no error if the package holds none of them.
std::string Unpack(const fs::path& package, const fs::path& folder, const std::string& what,
                   float from, float to, const Progress& progress,
                   bool (*wanted)(const std::string&), bool flat, bool optional = false) {
  StfsPackage stfs;
  if (!stfs.Open(package)) return what + ": " + stfs.error();
  std::vector<StfsFile> files;
  uint64_t total = 0;
  for (const StfsFile& file : stfs.files()) {
    if (!wanted(Lower(file.path.filename().string()))) continue;
    files.push_back(file);
    total += file.size;
  }
  if (files.empty()) return optional ? std::string() : what + ": the expected files are not in it.";
  uint64_t done = 0;
  for (StfsFile file : files) {
    if (flat) file.path = file.path.filename();
    const bool ok = stfs.Extract(file, folder, [&](uint64_t bytes) {
      progress(from + (to - from) * float(double(done + bytes) / double(std::max<uint64_t>(total, 1))),
               what);
    });
    if (!ok) return what + ": " + stfs.error();
    done += file.size;
  }
  return {};
}

}  // namespace

bool IsInstalled(const fs::path& root) {
  std::error_code ec;
  return fs::exists(root / "data" / "installed", ec);
}

fs::path FindUpdateFolder(const fs::path& picked, std::string* missing) {
  std::error_code ec;
  bool parts = false, defaults = false;
  const auto has_both = [&](const fs::path& dir) {
    const bool a = fs::is_regular_file(dir / kPartsPackage, ec);
    const bool b = fs::is_regular_file(dir / kDefaultsPackage, ec);
    parts |= a;
    defaults |= b;
    return a && b;
  };
  if (has_both(picked)) return picked;
  for (fs::recursive_directory_iterator it(picked, fs::directory_options::skip_permission_denied, ec),
       end;
       !ec && it != end; it.increment(ec)) {
    if (it.depth() >= 3) it.disable_recursion_pending();
    if (it->is_directory(ec) && has_both(it->path())) return it->path();
  }
  if (missing) {
    *missing = parts ? kDefaultsPackage
               : defaults ? kPartsPackage
                          : std::string(kPartsPackage) + " and " + kDefaultsPackage;
  }
  return {};
}

std::string Install(const fs::path& root, const fs::path& game_file, const fs::path& update_folder,
                    const Progress& progress) {
  std::error_code ec;
  const fs::path data = root / "data";
  fs::remove(data / "installed", ec);

  progress(0.0f, "Checking your files");
  std::string missing;
  const fs::path update = FindUpdateFolder(update_folder, &missing);
  if (update.empty()) return "That folder is missing " + missing + " (Xbox 360 system update).";
  const auto everything = [](const std::string&) { return true; };
  std::string error = Unpack(game_file, data / "assets", "Unpacking the game", 0.02f, 0.92f,
                             progress, everything, false);
  if (!error.empty()) return error;
  const fs::path xex = data / "assets" / "default.xex";
  if (!fs::exists(xex, ec)) return "That file is not Motocross Madness.";
  if (fs::file_size(xex, ec) != kXexSize || Fnv1a(xex) != kXexHash) {
    return "That is not the version of Motocross Madness this was built for.";
  }
  error = Unpack(update / kPartsPackage, data / "avatar" / "pack", "Unpacking the avatar parts",
                 0.92f, 0.97f, progress,
                 [](const std::string& name) { return name.ends_with(".toc"); }, true);
  if (!error.empty()) return error;
  error = Unpack(update / kDefaultsPackage, data / "avatar" / "defaults",
                 "Unpacking the default avatar", 0.97f, 1.0f, progress,
                 [](const std::string& name) {
                   return name.ends_with(".avatar") || name.ends_with(".avataranimation");
                 },
                 // Newer system updates have none; the game then makes a rider up.
                 true, true);
  if (!error.empty()) return error;
  std::ofstream(data / "installed") << "1\n";
  progress(1.0f, "Ready to play");
  return {};
}

}  // namespace setup
