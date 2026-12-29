// Native renderer: a std::vector for the big lists that every game frame makes anew.
//
// A frame's shader constants take 10 MB or more. Getting that much memory from Windows
// and giving it back each frame costs milliseconds, so it's kept for the next frame.
// Also, resize leaves new numbers unset instead of zeroing them: they are filled anyway.
#pragma once

#include <cstddef>
#include <new>
#include <utility>
#include <vector>

namespace moto::native {

// Any thread. bytes: the same for both.
void* TakeFrameMemory(size_t bytes);
void GiveBackFrameMemory(void* memory, size_t bytes);

template <typename T>
struct FrameAllocator {
  using value_type = T;

  FrameAllocator() = default;
  template <typename U>
  FrameAllocator(const FrameAllocator<U>&) {}

  T* allocate(size_t count) { return static_cast<T*>(TakeFrameMemory(count * sizeof(T))); }
  void deallocate(T* memory, size_t count) { GiveBackFrameMemory(memory, count * sizeof(T)); }

  template <typename U>
  void construct(U* at) {
    ::new (static_cast<void*>(at)) U;
  }
  template <typename U, typename... Args>
  void construct(U* at, Args&&... args) {
    ::new (static_cast<void*>(at)) U(std::forward<Args>(args)...);
  }

  bool operator==(const FrameAllocator&) const { return true; }
};

template <typename T>
using FrameVector = std::vector<T, FrameAllocator<T>>;

}  // namespace moto::native
