// The performance log (the setup window's checkbox, or --perf.gpu_timing=true): one
// line a second with the frame rate and where the GPU's time went.
#pragma once

#include <rex/gpu/native_rhi.h>

namespace moto {

// GPU thread, once per game frame.
void UpdatePerfLog(rex::gpu::nrhi::Device& device);

}  // namespace moto
