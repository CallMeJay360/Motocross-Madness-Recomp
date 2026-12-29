#include "stfs.h"

#include <algorithm>
#include <cstring>

namespace setup {
namespace {

constexpr uint32_t kBlock = 0x1000;
constexpr uint32_t kPerHashTable = 170;       // data blocks one hash table covers
constexpr uint32_t kPerSecondTable = 28900;   // 170 * 170
constexpr uint32_t kEndOfChain = 0xFFFFFF;

uint32_t Big32(const uint8_t* p) { return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t Little24(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16; }

}  // namespace

bool StfsPackage::Fail(const char* message) {
  error_ = message;
  return false;
}

bool StfsPackage::ReadAt(uint64_t offset, void* out, size_t size) {
  in_.clear();
  in_.seekg(std::streamoff(offset));
  in_.read(static_cast<char*>(out), std::streamsize(size));
  return size_t(in_.gcount()) == size;
}

// Data blocks are interleaved with hash tables: one before every 170 blocks, and one
// before every 28900 and 4913000.
uint64_t StfsPackage::BlockOffset(uint32_t block) const {
  uint64_t index = block;
  uint64_t covers = kPerHashTable;
  for (int level = 0; level < 3; ++level) {
    index += (block + covers) / covers;
    if (block < covers) break;
    covers *= kPerHashTable;
  }
  return first_offset_ + index * kBlock;
}

uint32_t StfsPackage::NextBlock(uint32_t block) {
  // The position of the hash table that lists this block.
  uint64_t table = 0;
  if (block >= kPerHashTable) {
    table = uint64_t(block / kPerHashTable) * (kPerHashTable + 1) + block / kPerSecondTable + 1;
    if (block >= kPerSecondTable) table += 1;
  }
  uint8_t info[4];
  const uint64_t entry = first_offset_ + table * kBlock + (block % kPerHashTable) * 0x18 + 0x14;
  if (!ReadAt(entry, info, sizeof(info))) return kEndOfChain;
  return Big32(info) & 0xFFFFFF;
}

bool StfsPackage::Open(const std::filesystem::path& package) {
  files_.clear();
  in_.close();
  in_.open(package, std::ios::binary);
  if (!in_) return Fail("The file can't be opened.");

  uint8_t header[0x3AD];
  if (!ReadAt(0, header, sizeof(header)) ||
      (std::memcmp(header, "LIVE", 4) && std::memcmp(header, "PIRS", 4))) {
    return Fail("This is not an Xbox 360 package (LIVE or PIRS).");
  }
  const uint8_t* volume = header + 0x379;
  if (Big32(header + 0x3A9) != 0 || !(volume[2] & 1)) {
    return Fail("This kind of Xbox 360 package is not supported.");
  }
  first_offset_ = (uint64_t(Big32(header + 0x340)) + kBlock - 1) / kBlock * kBlock;

  const uint32_t table_blocks = volume[3] | volume[4] << 8;
  uint32_t block = Little24(volume + 5);
  std::vector<std::filesystem::path> paths;  // by entry index, for parent folders
  for (uint32_t i = 0; i < table_blocks && block != kEndOfChain; ++i) {
    uint8_t data[kBlock];
    if (!ReadAt(BlockOffset(block), data, kBlock)) return Fail("The package is cut off.");
    for (uint32_t at = 0; at < kBlock; at += 0x40) {
      const uint8_t* e = data + at;
      const uint32_t length = e[0x28] & 0x3F;
      if (!length) break;
      const std::string name(reinterpret_cast<const char*>(e), std::min(length, 40u));
      // A name must stay inside the folder it is unpacked into.
      if (name == "." || name == ".." || name.find_first_of("/\\:") != std::string::npos) {
        return Fail("The package has an unsafe file name.");
      }
      const uint32_t parent = e[0x32] << 8 | e[0x33];
      if (parent != 0xFFFF && parent >= paths.size()) return Fail("The package is damaged.");
      const std::filesystem::path path =
          parent == 0xFFFF ? std::filesystem::path(name) : paths[parent] / name;
      paths.push_back(path);
      if (e[0x28] & 0x80) continue;  // a folder
      files_.push_back({path, Little24(e + 0x2F), Big32(e + 0x34)});
    }
    block = NextBlock(block);
  }
  return files_.empty() ? Fail("The package holds no files.") : true;
}

bool StfsPackage::Extract(const StfsFile& file, const std::filesystem::path& folder,
                          const std::function<void(uint64_t)>& progress) {
  std::error_code ec;
  const std::filesystem::path target = folder / file.path;
  std::filesystem::create_directories(target.parent_path(), ec);
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) return Fail("A file can't be written. Is the folder read-only or the disk full?");

  uint8_t data[kBlock];
  uint32_t block = file.first_block;
  for (uint64_t done = 0; done < file.size;) {
    if (block == kEndOfChain || !ReadAt(BlockOffset(block), data, kBlock)) {
      return Fail("The package is cut off.");
    }
    const size_t part = size_t(std::min<uint64_t>(kBlock, file.size - done));
    out.write(reinterpret_cast<const char*>(data), std::streamsize(part));
    done += part;
    if (progress && !(done & 0xFFFFF)) progress(done);
    block = NextBlock(block);
  }
  out.flush();
  if (progress) progress(file.size);
  return out ? true : Fail("A file can't be written. Is the disk full?");
}

}  // namespace setup
