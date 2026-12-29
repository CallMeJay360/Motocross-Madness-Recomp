// Native renderer: memory for the game's index buffers. See index_memory.h.

#include "native/index_memory.h"

#include <algorithm>

#include "native/release_queue.h"

namespace moto::native {

namespace nrhi = rex::gpu::nrhi;

struct IndexMemory::Block {
  nrhi::Buffer* buffer = nullptr;
  uint8_t* memory = nullptr;  // stays mapped
  uint64_t size = 0;
  uint64_t used = 0;
  uint32_t pieces = 0;  // not freed yet
};

IndexMemory::Piece IndexMemory::Allocate(nrhi::Device& device, uint32_t size) {
  constexpr uint64_t kBlockBytes = 2 * 1024 * 1024;
  constexpr uint64_t kAlignment = 16;
  if (!newest_ || newest_->used + size > newest_->size) {
    nrhi::BufferDesc desc;
    desc.size = std::max<uint64_t>(kBlockBytes, size);
    desc.heap = nrhi::HeapKind::kUpload;
    desc.bind_class = nrhi::BufferBindClass::kVertexIndex;
    nrhi::Buffer* buffer = device.CreateBuffer(desc);
    void* memory = buffer ? device.Map(buffer) : nullptr;
    if (!memory) {
      if (buffer) device.DestroyDeferred(buffer);
      return {};
    }
    // The one before goes with its last piece.
    newest_ = new Block{buffer, static_cast<uint8_t*>(memory), desc.size};
  }
  Block& block = *newest_;
  const Piece piece{block.buffer, block.used, block.memory + block.used, &block};
  block.used = (block.used + size + kAlignment - 1) / kAlignment * kAlignment;
  ++block.pieces;
  return piece;
}

void IndexMemory::Free(Piece& piece) {
  Block* block = piece.block;
  piece = {};
  if (!block || --block->pieces) return;
  if (block == newest_) newest_ = nullptr;
  ReleaseLater(block->buffer);
  delete block;
}

}  // namespace moto::native
