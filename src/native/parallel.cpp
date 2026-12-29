#include "native/parallel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace moto::native {
namespace {

struct Job {
  size_t count, part;
  const std::function<void(size_t, size_t)>& work;
  std::atomic<size_t> next = 0;

  void Run() {
    for (size_t first; (first = next.fetch_add(part)) < count;) {
      work(first, std::min(first + part, count));
    }
  }
};

class Helpers {
 public:
  Helpers() {
    // The game, the emulator and the graphics driver need cores too.
    constexpr unsigned kMost = 3;
    const unsigned cores = std::thread::hardware_concurrency() / 2;
    for (unsigned i = 0; i < std::clamp(cores, 2u, kMost + 1) - 1; ++i) {
      std::thread([this] { Help(); }).detach();
    }
  }

  void Run(Job& job) {
    {
      std::lock_guard lock(mutex_);
      job_ = &job;
      ++jobs_;
    }
    start_.notify_all();
    job.Run();
    // A helper that comes too late finds no job, and isn't waited for.
    std::unique_lock lock(mutex_);
    job_ = nullptr;
    done_.wait(lock, [this] { return helping_ == 0; });
  }

 private:
  void Help() {
    uint64_t seen = 0;
    std::unique_lock lock(mutex_);
    for (;;) {
      start_.wait(lock, [&] { return jobs_ != seen; });
      seen = jobs_;
      if (!job_) continue;
      Job& job = *job_;
      ++helping_;
      lock.unlock();
      job.Run();
      lock.lock();
      if (--helping_ == 0) done_.notify_one();
    }
  }

  std::mutex mutex_;
  std::condition_variable start_, done_;
  Job* job_ = nullptr;
  uint64_t jobs_ = 0;  // so far
  int helping_ = 0;
};

}  // namespace

void ParallelFor(size_t count, size_t part, const std::function<void(size_t, size_t)>& work) {
  if (count == 0) return;
  if (count <= part) {
    work(0, count);
    return;
  }
  // Never destroyed: the helpers wait in it until the program ends.
  static Helpers& helpers = *new Helpers;
  Job job{count, part, work};
  helpers.Run(job);
}

}  // namespace moto::native
