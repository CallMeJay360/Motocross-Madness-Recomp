// Native renderer: memory for each game frame's big lists. See frame_vector.h.

#include "native/frame_vector.h"

#include <array>
#include <bit>
#include <cstdlib>
#include <mutex>

namespace moto::native {
namespace {

constexpr size_t kLeastKept = 64 * 1024;  // bytes; smaller blocks are cheap to get

// Blocks not in use, by the power of two they are big.
struct Kept {
  std::mutex mutex;
  std::array<std::vector<void*>, 64> blocks;
};

// Never destroyed: lists may still give memory back while the program ends.
Kept& KeptBlocks() {
  static Kept& kept = *new Kept;
  return kept;
}

}  // namespace

void* TakeFrameMemory(size_t bytes) {
  void* memory = nullptr;
  if (bytes >= kLeastKept) {
    const size_t rounded = std::bit_ceil(bytes);
    Kept& kept = KeptBlocks();
    {
      std::lock_guard<std::mutex> lock(kept.mutex);
      std::vector<void*>& blocks = kept.blocks[std::countr_zero(rounded)];
      if (!blocks.empty()) {
        memory = blocks.back();
        blocks.pop_back();
        return memory;
      }
    }
    memory = std::malloc(rounded);
  } else {
    memory = std::malloc(bytes);
  }
  if (!memory) throw std::bad_alloc();
  return memory;
}

void GiveBackFrameMemory(void* memory, size_t bytes) {
  if (bytes < kLeastKept) {
    std::free(memory);
    return;
  }
  Kept& kept = KeptBlocks();
  std::lock_guard<std::mutex> lock(kept.mutex);
  kept.blocks[std::countr_zero(std::bit_ceil(bytes))].push_back(memory);
}

}  // namespace moto::native
