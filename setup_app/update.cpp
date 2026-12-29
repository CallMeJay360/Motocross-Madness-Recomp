#include "update.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <vector>

// For its decompression of zip entries (deflate).
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#include <stb_image.h>

namespace setup {
namespace {

namespace fs = std::filesystem;

// Every entry of a release is under this folder.
const std::string kFolder = "Motocross Madness/";

struct Entry {
  std::string name;  // below kFolder, with forward slashes
  uint32_t method, crc, packed, size, header;
};

class Zip {
 public:
  explicit Zip(const fs::path& path) : file_(path, std::ios::binary) {}

  // The files of a release. False if this is no zip.
  bool List(std::vector<Entry>& entries) {
    if (!file_) return false;
    // The directory's place is in the record at the end, before an optional comment.
    file_.seekg(0, std::ios::end);
    const uint64_t length = static_cast<uint64_t>(file_.tellg());
    const uint64_t tail_size = std::min<uint64_t>(length, 65557);
    std::vector<uint8_t> tail;
    if (!Read(length - tail_size, tail_size, tail) || tail.size() < 22) return false;
    size_t end = tail.size() - 22;
    while (Number(tail, end, 4) != 0x06054B50) {
      if (!end--) return false;
    }
    const uint32_t count = Number(tail, end + 10, 2);
    std::vector<uint8_t> directory;
    if (!Read(Number(tail, end + 16, 4), Number(tail, end + 12, 4), directory)) return false;
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
      if (at + 46 > directory.size() || Number(directory, at, 4) != 0x02014B50) return false;
      const size_t name_length = Number(directory, at + 28, 2);
      if (at + 46 + name_length > directory.size()) return false;
      std::string name(directory.begin() + at + 46, directory.begin() + at + 46 + name_length);
      if (name.starts_with(kFolder) && !name.ends_with('/')) {
        entries.push_back({name.substr(kFolder.size()), Number(directory, at + 10, 2),
                           Number(directory, at + 16, 4), Number(directory, at + 20, 4),
                           Number(directory, at + 24, 4), Number(directory, at + 42, 4)});
      }
      at += 46 + name_length + Number(directory, at + 30, 2) + Number(directory, at + 32, 2);
    }
    return true;
  }

  // Unpacks one file and checks it against the zip's checksum.
  bool Extract(const Entry& entry, const fs::path& target) {
    std::vector<uint8_t> header, packed;
    if (!Read(entry.header, 30, header) || Number(header, 0, 4) != 0x04034B50) return false;
    const uint64_t data = uint64_t(entry.header) + 30 + Number(header, 26, 2) + Number(header, 28, 2);
    if (!Read(data, entry.packed, packed)) return false;
    std::vector<uint8_t> plain;
    if (entry.method == 0) {
      plain = std::move(packed);
    } else if (entry.method == 8) {
      plain.resize(entry.size);
      const int got = stbi_zlib_decode_noheader_buffer(
          reinterpret_cast<char*>(plain.data()), static_cast<int>(plain.size()),
          reinterpret_cast<const char*>(packed.data()), static_cast<int>(packed.size()));
      if (got != static_cast<int>(entry.size)) return false;
    } else {
      return false;
    }
    if (plain.size() != entry.size || Crc32(plain) != entry.crc) return false;
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    std::ofstream out(target, std::ios::binary);
    out.write(reinterpret_cast<const char*>(plain.data()), plain.size());
    return out.good();
  }

 private:
  static uint32_t Number(const std::vector<uint8_t>& bytes, size_t at, int size) {
    uint32_t value = 0;
    for (int i = size - 1; i >= 0; --i) value = value << 8 | bytes[at + i];
    return value;
  }

  static uint32_t Crc32(const std::vector<uint8_t>& bytes) {
    static const std::array<uint32_t, 256> table = [] {
      std::array<uint32_t, 256> t{};
      for (uint32_t i = 0; i < 256; ++i) {
        uint32_t value = i;
        for (int bit = 0; bit < 8; ++bit) value = value >> 1 ^ (value & 1 ? 0xEDB88320u : 0);
        t[i] = value;
      }
      return t;
    }();
    uint32_t crc = ~0u;
    for (const uint8_t byte : bytes) crc = table[(crc ^ byte) & 0xFF] ^ crc >> 8;
    return ~crc;
  }

  bool Read(uint64_t at, uint64_t size, std::vector<uint8_t>& bytes) {
    if (size > (1u << 30)) return false;
    bytes.resize(size);
    file_.clear();
    file_.seekg(at);
    file_.read(reinterpret_cast<char*>(bytes.data()), size);
    return static_cast<uint64_t>(file_.gcount()) == size;
  }

  std::ifstream file_;
};

// The zip's names come from outside: none may reach out of the folder, or into what is
// the player's.
bool MayReplace(const std::string& name) {
  if (name.empty() || name[0] == '/' || name.find("..") != std::string::npos ||
      name.find(':') != std::string::npos || name.find('\\') != std::string::npos) {
    return false;
  }
  return !name.starts_with("data/") && !name.starts_with("game/user/") &&
         name != "game/recomp_settings.ini" && name != "Your Avatar/avatar.bin";
}

// Windows doesn't let a running program be written to (it can be moved, which would
// leave the old one running).
bool GameIsRunning(const fs::path& root) {
#ifdef _WIN32
  const fs::path exe = root / "game" / "motocross.exe";
  std::error_code ec;
  if (!fs::exists(exe, ec)) return false;
  std::fstream file(exe, std::ios::in | std::ios::out | std::ios::binary);
  return !file;
#else
  (void)root;
  return false;
#endif
}

}  // namespace

std::string Update(const fs::path& root, const fs::path& zip_path, const Progress& progress) {
  Zip zip(zip_path);
  std::vector<Entry> entries;
  if (!zip.List(entries)) return "That file is not a zip, or it is damaged.";
  const auto has = [&](const char* name) {
    return std::ranges::any_of(entries, [&](const Entry& e) { return e.name == name; });
  };
  if (!has("game/motocross.exe") || !has("Motocross Madness.exe")) {
    return "That zip is not a Motocross Madness release.";
  }
  if (GameIsRunning(root)) return "Close the game first.";

  // Everything is unpacked aside first, so a bad zip changes nothing.
  const fs::path staging = root / "update_new";
  const fs::path previous = root / "previous_version";
  std::error_code ec;
  fs::remove_all(staging, ec);
  std::erase_if(entries, [](const Entry& e) { return !MayReplace(e.name); });
  const auto part = [&](size_t i) { return 0.9f * i / entries.size(); };
  for (size_t i = 0; i < entries.size(); ++i) {
    progress(part(i), "Unpacking the update");
    const fs::path name(std::u8string(entries[i].name.begin(), entries[i].name.end()));
    if (!zip.Extract(entries[i], staging / name)) {
      fs::remove_all(staging, ec);
      return "The zip could not be unpacked. Download it again.";
    }
  }

  // Then the old files make way for the new ones. The running launcher may be moved.
  progress(0.95f, "Replacing the files");
  fs::remove_all(previous, ec);
  std::vector<fs::path> done;
  for (const Entry& entry : entries) {
    const fs::path name(std::u8string(entry.name.begin(), entry.name.end()));
    std::error_code failed;
    fs::create_directories((root / name).parent_path(), failed);
    if (fs::exists(root / name, ec)) {
      fs::create_directories((previous / name).parent_path(), failed);
      fs::rename(root / name, previous / name, failed);
    }
    if (!failed) {
      done.push_back(name);
      fs::rename(staging / name, root / name, failed);
    }
    if (failed) {
      // Put back what was there.
      for (const fs::path& undone : done) {
        fs::remove(root / undone, ec);
        if (fs::exists(previous / undone, ec)) fs::rename(previous / undone, root / undone, ec);
      }
      fs::remove_all(staging, ec);
      return "A file could not be replaced, so nothing was changed. Close the game and try again.";
    }
  }
  fs::remove_all(staging, ec);
#ifndef _WIN32
  fs::permissions(root / "Motocross Madness Setup",
                  fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                  fs::perm_options::add, ec);
#endif
  return {};
}

}  // namespace setup
