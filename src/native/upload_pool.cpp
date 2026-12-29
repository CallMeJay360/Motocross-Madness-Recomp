#include "native/upload_pool.h"

#include <algorithm>
#include <bit>

namespace moto::native {

namespace nrhi = rex::gpu::nrhi;

UploadPool::Upload UploadPool::Take(nrhi::Device& device, uint64_t size) {
  constexpr uint64_t kSmallest = 64 * 1024;       // what Direct3D 12 allocates at least
  constexpr uint64_t kUnusedSubmissions = 2000;  // seconds, at any frame rate
  size = std::bit_ceil(std::max(size, kSmallest));  // few sizes, so they fit again
  const uint64_t current = device.CurrentSubmission();
  const uint64_t completed = device.CompletedSubmission();

  std::erase_if(entries_, [&](const Entry& entry) {
    if (entry.submission + kUnusedSubmissions > current) return false;
    device.DestroyDeferred(entry.upload.buffer);
    return true;
  });
  for (Entry& entry : entries_) {
    if (entry.size != size || entry.submission > completed) continue;
    entry.submission = current;
    return entry.upload;
  }

  nrhi::BufferDesc desc;
  desc.size = size;
  desc.heap = nrhi::HeapKind::kUpload;
  desc.bind_class = bind_class_;
  Upload upload;
  upload.buffer = device.CreateBuffer(desc);
  if (!upload.buffer) return {};
  upload.data = static_cast<uint8_t*>(device.Map(upload.buffer));  // stays mapped
  if (!upload.data) {
    device.DestroyDeferred(upload.buffer);
    return {};
  }
  entries_.push_back({upload, size, current});
  return upload;
}

UploadPool::Piece UploadPool::TakePiece(nrhi::Device& device, uint64_t size) {
  constexpr uint64_t kSharedSize = 4 * 1024 * 1024;
  constexpr uint64_t kAlignment = 512;  // what Direct3D 12 copies textures from
  if (size > kSharedSize / 4) {
    const Upload own = Take(device, size);
    return {own.buffer, 0, own.data};
  }
  size = (size + kAlignment - 1) & ~(kAlignment - 1);
  const uint64_t current = device.CurrentSubmission();
  if (!shared_.buffer || shared_submission_ != current || shared_used_ + size > kSharedSize) {
    shared_ = Take(device, kSharedSize);
    if (!shared_.buffer) return {};
    shared_used_ = 0;
    shared_submission_ = current;
  }
  const Piece piece = {shared_.buffer, shared_used_, shared_.data + shared_used_};
  shared_used_ += size;
  return piece;
}

}  // namespace moto::native
