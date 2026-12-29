#include "native/shader_cache.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>

#include <rex/gpu/native_rhi.h>
#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

namespace moto::native {
namespace {

std::filesystem::path g_folder;

std::filesystem::path FileFor(uint64_t key) { return g_folder / std::format("{:016X}.dxil", key); }

// The files read ahead, by name without the ending.
struct Ahead {
  std::mutex mutex;
  std::unordered_map<std::string, std::vector<uint8_t>> files;
};

// Never destroyed: its thread may still be reading when the program ends.
Ahead& ReadFiles() {
  static Ahead& ahead = *new Ahead;
  return ahead;
}

// Empty if there is no such file or it isn't whole.
std::vector<uint8_t> ReadShader(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return {};
  std::vector<uint8_t> bytecode(size_t(std::max<std::streamoff>(0, file.tellg())));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(bytecode.data()), std::streamsize(bytecode.size()));
  // The container starts with its name and has its size at byte 24.
  constexpr size_t kSizeAt = 24;
  uint32_t size = 0;
  if (!file || bytecode.size() < kSizeAt + sizeof(size)) return {};
  std::memcpy(&size, bytecode.data() + kSizeAt, sizeof(size));
  if (size != bytecode.size() || std::memcmp(bytecode.data(), "DXBC", 4) != 0) return {};
  return bytecode;
}

void ReadAhead(const std::filesystem::path& folder) {
  const auto start = std::chrono::steady_clock::now();
  Ahead& ahead = ReadFiles();
  size_t count = 0;
  std::error_code error;
  for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end;
       it.increment(error)) {
    if (it->path().extension() != ".dxil") continue;
    std::vector<uint8_t> bytecode = ReadShader(it->path());
    if (bytecode.empty()) continue;
    ++count;
    std::lock_guard lock(ahead.mutex);
    ahead.files.emplace(it->path().stem().string(), std::move(bytecode));
  }
  REXLOG_INFO("Native renderer: {} shaders read ahead in {} ms", count,
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start).count());
}

uint64_t Hash(std::string_view text) {
  return rex::HashXXH3(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

}  // namespace

void StartShaderCache() {
  g_folder = rex::platform::GetExecutableFolder() / "shader_cache";
  std::error_code error;
  std::filesystem::create_directories(g_folder, error);
  if (error) {
    REXLOG_WARN("Native renderer: no shader cache: {}", error.message());
    g_folder.clear();
    return;
  }
  rex::gpu::nrhi::SetShaderBytecodeCacheDirectory(g_folder.string().c_str());
  std::thread(ReadAhead, g_folder).detach();
}

uint64_t CachedShaderKey(std::string_view source, std::string_view options) {
  return Hash(source) ^ (Hash(options) * 0x9E3779B97F4A7C15ull);
}

bool LoadCachedShader(uint64_t key, std::vector<uint8_t>& bytecode) {
  if (g_folder.empty()) return false;
  const std::filesystem::path path = FileFor(key);
  {
    Ahead& ahead = ReadFiles();
    std::lock_guard lock(ahead.mutex);
    const auto found = ahead.files.find(path.stem().string());
    if (found != ahead.files.end()) {
      bytecode = found->second;
      return true;
    }
  }
  bytecode = ReadShader(path);  // not read yet, or made since the start
  return !bytecode.empty();
}

void StoreCachedShader(uint64_t key, const std::vector<uint8_t>& bytecode) {
  if (g_folder.empty()) return;
  // Renamed when complete, so that a crash leaves no half file behind.
  const std::filesystem::path path = FileFor(key);
  std::filesystem::path unfinished = path;
  unfinished += ".tmp";
  std::error_code error;
  bool written = false;
  {
    std::ofstream file(unfinished, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytecode.data()), std::streamsize(bytecode.size()));
    written = file.good();
  }
  if (written) std::filesystem::rename(unfinished, path, error);
  if (!written || error) std::filesystem::remove(unfinished, error);
}

}  // namespace moto::native
