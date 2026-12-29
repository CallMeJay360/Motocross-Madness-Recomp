// Native renderer: memory for the game's index buffers.
//
// When a part of the track comes into view, hundreds of meshes are new in one frame. A GPU
// buffer for each took 0.15 ms to create, up to 90 ms together. So they share large ones,
// and a new mesh only costs the copy. GPU thread only.
#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

namespace moto::native {

class IndexMemory {
 public:
  struct Block;
  struct Piece {
    rex::gpu::nrhi::Buffer* buffer = nullptr;  // nullptr: none
    uint64_t offset = 0;
    uint8_t* memory = nullptr;  // to write the indices to
    Block* block = nullptr;
  };

  // Returns a piece without a buffer if there's no memory left.
  Piece Allocate(rex::gpu::nrhi::Device& device, uint32_t size);
  // Prepared frames may still draw with it: its memory is never handed out again. A block
  // is freed as a whole, once all of its pieces are.
  void Free(Piece& piece);

 private:
  Block* newest_ = nullptr;  // the one that new pieces come from
};

}  // namespace moto::native
