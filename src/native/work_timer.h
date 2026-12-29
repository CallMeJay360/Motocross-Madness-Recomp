// Native renderer: how long a game frame spends on what is new in it.
//
// Something that comes into view needs shaders, pipelines, textures and
// buffers, and the frame waits for them. When that takes long enough to show as
// a stutter, one log line says what it went to. GPU thread only.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace moto::native {

// kTextures includes kTextureCreation.
enum class Work { kShaders, kPipelines, kTextures, kTextureCreation, kBuffers, kCount };

// Counts the time until it goes out of scope.
class WorkTimer {
 public:
  explicit WorkTimer(Work work) : work_(work), start_(std::chrono::steady_clock::now()) {}
  ~WorkTimer() {
    Total& total = totals_[size_t(work_)];
    total.time += std::chrono::steady_clock::now() - start_;
    ++total.count;
  }
  WorkTimer(const WorkTimer&) = delete;
  WorkTimer& operator=(const WorkTimer&) = delete;

  // Once per game frame: logs the totals if they are high, and starts over.
  static void EndFrame();

 private:
  struct Total {
    std::chrono::steady_clock::duration time{};
    uint32_t count = 0;
  };
  static std::array<Total, size_t(Work::kCount)> totals_;

  Work work_;
  std::chrono::steady_clock::time_point start_;
};

}  // namespace moto::native
