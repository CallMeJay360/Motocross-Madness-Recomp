// Native renderer: spreads work on many separate things, such as a frame's draws, over a
// few processor cores.

#pragma once

#include <cstddef>
#include <functional>

namespace moto::native {

// Calls work(first, last) for parts of 0 to count, at most `part` long, at the same time
// on this thread and some helpers. Returns when all of it is done. The parts must not
// write to the same things. GPU thread only, and not from within work.
void ParallelFor(size_t count, size_t part, const std::function<void(size_t, size_t)>& work);

}  // namespace moto::native
