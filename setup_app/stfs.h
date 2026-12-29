// Reads Xbox 360 LIVE/PIRS packages (STFS): the game download and the system update
// packages. Read-only packages only, which is what both are.
// Format as documented by Xenia's STFS container device (BSD).
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace setup {

struct StfsFile {
  std::filesystem::path path;  // inside the package
  uint32_t first_block = 0;
  uint32_t size = 0;
};

class StfsPackage {
 public:
  // False if the file is not a read-only LIVE or PIRS package; error() says why.
  bool Open(const std::filesystem::path& package);
  const std::vector<StfsFile>& files() const { return files_; }
  // Writes one file below `folder`. progress gets the bytes written so far.
  bool Extract(const StfsFile& file, const std::filesystem::path& folder,
               const std::function<void(uint64_t)>& progress = {});
  const std::string& error() const { return error_; }

 private:
  uint64_t BlockOffset(uint32_t block) const;
  uint32_t NextBlock(uint32_t block);
  bool ReadAt(uint64_t offset, void* out, size_t size);
  bool Fail(const char* message);

  std::ifstream in_;
  uint64_t first_offset_ = 0;
  std::vector<StfsFile> files_;
  std::string error_;
};

}  // namespace setup
