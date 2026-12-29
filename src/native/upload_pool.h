// Native renderer: buffers for data that is made anew for every picture.
//
// Creating a buffer is slow, and at high frame rates the renderer needs
// thousands a second. The pool gives out the same ones again once the GPU has
// finished with them.

#pragma once

#include <cstdint>
#include <vector>

#include <rex/gpu/native_rhi.h>

namespace moto::native {

class UploadPool {
 public:
  explicit UploadPool(rex::gpu::nrhi::BufferBindClass bind_class) : bind_class_(bind_class) {}

  struct Upload {
    rex::gpu::nrhi::Buffer* buffer = nullptr;  // nullptr: out of memory
    uint8_t* data = nullptr;                   // write only: reading it is slow
  };
  // At least size bytes, with old contents, for commands of the current
  // submission. Nothing has to be given back.
  Upload Take(rex::gpu::nrhi::Device& device, uint64_t size);

  // The same for many small ones: a part of a large buffer.
  struct Piece {
    rex::gpu::nrhi::Buffer* buffer = nullptr;  // nullptr: out of memory
    uint64_t offset = 0;                       // in the buffer; a multiple of 512
    uint8_t* data = nullptr;                   // at offset
  };
  Piece TakePiece(rex::gpu::nrhi::Device& device, uint64_t size);

 private:
  struct Entry {
    Upload upload;
    uint64_t size;
    uint64_t submission;  // the last that uses it
  };
  rex::gpu::nrhi::BufferBindClass bind_class_;
  std::vector<Entry> entries_;
  // The buffer that TakePiece is dividing, and for which submission.
  Upload shared_;
  uint64_t shared_used_ = 0;
  uint64_t shared_submission_ = 0;
};

}  // namespace moto::native
