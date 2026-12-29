// Native renderer: delayed freeing of GPU resources.
//
// A prepared frame is drawn later, possibly more than once (see
// ScenePass::Prepare), and Device::DestroyDeferred frees the object itself at
// once: only the GPU memory waits. So anything a prepared frame may still
// point to is freed through here, a few frames later. GPU thread only.

#pragma once

#include <rex/gpu/native_rhi.h>

namespace moto::native {

void ReleaseLater(rex::gpu::nrhi::Buffer* buffer);
void ReleaseLater(rex::gpu::nrhi::Texture* texture);
void ReleaseLater(rex::gpu::nrhi::TextureView* view);

// Once per game frame: frees what no prepared frame can use any more.
void FreeReleased(rex::gpu::nrhi::Device& device);

}  // namespace moto::native
