// Keeps the bikes' crash checks, air control and the HUD's animations right when the game updates more than 30 times a second.
//
// The game works out how sharply a bike's speed changes (acceleration, then jerk) from
// one update to the next, and throws the rider off above a fixed limit. A landing changes
// the speed within one short physics step, so half as long an update reads it as twice
// the acceleration and up to four times the jerk. Here those are measured over the last
// 1/30 second instead, as the game was made to, and the game is shown the result only once
// in that time. At 30 updates a second nothing changes.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <mutex>
#include <unordered_map>

#include "generated/default/motocross_funcs.h"

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_clock.h"

namespace {

using rex::u32;

constexpr float kGameUpdateMs = 1000.0f / 30.0f;
constexpr int kMostUpdates = 8;  // in 1/30 second: up to 240 updates a second

// What a bike keeps of the last update to measure changes against: velocity, a second
// vector in the bike's own directions, and the rate of change of both.
constexpr u32 kStateOffset = 656;
using State = std::array<u32, 12>;

struct History {
  struct Sample {
    float ms;
    State state;
  };
  std::array<Sample, kMostUpdates> samples{};  // newest at `newest`
  int newest = 0;
  int count = 0;
  float since_shown = 0.0f;  // ms since the game was last given the jerk

  const Sample& Back(int updates) const {
    return samples[(newest + kMostUpdates - updates) % kMostUpdates];
  }
  void Add(float ms, const State& state) {
    newest = (newest + 1) % kMostUpdates;
    samples[newest] = {ms, state};
    count = std::min(count + 1, kMostUpdates);
  }
};

thread_local float t_time_scale = 1.0f;  // of the update time the bike's code reads
thread_local float t_update_ms = kGameUpdateMs;
thread_local bool t_show_jerk = true;  // for the bike being updated

State ReadState(u32 bike) {
  State state;
  for (u32 i = 0; i < state.size(); ++i) {
    state[i] = xe::load_and_swap<u32>(xe::GuestPointer(bike + kStateOffset + i * 4));
  }
  return state;
}

void WriteState(u32 bike, const State& state) {
  for (u32 i = 0; i < state.size(); ++i) {
    xe::store_and_swap<u32>(xe::GuestPointer(bike + kStateOffset + i * 4), state[i]);
  }
}

// A HUD movie moves on one of its frames for each call, made for 30 calls a second.
struct MovieSteps {
  std::chrono::steady_clock::time_point next{};
  double seconds = 0.0;  // of the calls left out
};

}  // namespace

// Moves a HUD movie on (r3 = movie, f1 = seconds). While the game updates faster than
// 30 times a second, only every 1/30 second, with the time of the calls left out.
REX_HOOK_RAW(sub_8233C800) {
  const float update_ms = moto::DrawnUpdateTime();
  if (update_ms <= 0.0f || update_ms > 30.0f) {  // about 30 a second or slower
    __imp__sub_8233C800(ctx, base);
    return;
  }
  using clock = std::chrono::steady_clock;
  constexpr auto kStep = std::chrono::duration_cast<clock::duration>(
      std::chrono::duration<double>(1.0 / 30.0));
  static std::mutex mutex;
  static std::unordered_map<u32, MovieSteps> movies;
  {
    std::lock_guard<std::mutex> lock(mutex);
    MovieSteps& movie = movies[ctx.r3.u32];
    movie.seconds += ctx.f1.f64;
    const auto now = clock::now();
    // Half an update early still counts, so uneven updates don't lose steps.
    const auto slack = std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<float, std::milli>(update_ms / 2.0f));
    if (now + slack < movie.next) return;
    movie.next = std::max(movie.next + kStep, now);
    ctx.f1.f64 = static_cast<float>(movie.seconds);
    movie.seconds = 0.0;
  }
  __imp__sub_8233C800(ctx, base);
}

// The game's update time in milliseconds, as its code reads it.
REX_HOOK_RAW(sub_82321928) {
  __imp__sub_82321928(ctx, base);
  t_update_ms = static_cast<float>(ctx.f1.f64);
  ctx.f1.f64 = static_cast<float>(t_update_ms * t_time_scale);
}

// A bike's acceleration and jerk (r3 = bike). The crash checks read the jerk.
REX_HOOK_RAW(sub_830641B0) {
  const u32 bike = ctx.r3.u32;
  static std::mutex mutex;
  static std::unordered_map<u32, History> histories;
  std::lock_guard<std::mutex> lock(mutex);
  History& history = histories[bike];

  // A new or reset bike: what was kept is someone else's.
  if (history.count && ReadState(bike) != history.Back(0).state) history.count = 0;

  PPCContext query = ctx;  // keeps this function's arguments intact
  __imp__sub_823213B8(query, base);
  __imp__sub_82321928(query, base);
  const float ms = static_cast<float>(query.f1.f64);

  t_time_scale = 1.0f;
  if (ms > 0.0f && history.count) {
    // As many updates as make 1/30 second: they aren't all equally long at every rate.
    int updates = 1;
    float span = ms;
    while (updates < history.count && span < kGameUpdateMs - ms / 2.0f) {
      span += history.Back(updates - 1).ms;
      ++updates;
    }
    if (updates > 1) {
      WriteState(bike, history.Back(updates - 1).state);
      t_time_scale = span / ms;
    }
  }
  __imp__sub_830641B0(ctx, base);
  t_time_scale = 1.0f;

  // Overlapping 1/30 seconds would catch the sharpest moment of a hit, which 30 updates a
  // second mostly don't, and throw the rider off more easily.
  history.since_shown += ms;
  t_show_jerk = history.since_shown > kGameUpdateMs - ms / 2.0f;
  if (t_show_jerk) history.since_shown = 0.0f;

  // The game zeroes these while it places a bike itself (byte 888 of its settings).
  const u32 settings = xe::load_and_swap<u32>(xe::GuestPointer(bike + 28));
  if (*xe::GuestPointer(settings + 888)) history.count = 0;
  history.Add(ms, ReadState(bike));
}

// Smooths two of the bike's vectors (offset 632), keeping 0.8 of the old value an update.
REX_HOOK_RAW(sub_83064FD0) {
  constexpr u32 kSmoothedOffset = 632, kFloats = 6;
  constexpr float kKept = 0.8f;
  const u32 bike = ctx.r3.u32;
  std::array<float, kFloats> old;
  for (u32 i = 0; i < kFloats; ++i) {
    old[i] = xe::load_and_swap<float>(xe::GuestPointer(bike + kSmoothedOffset + i * 4));
  }
  __imp__sub_83064FD0(ctx, base);
  // The jerk the crash checks read (+1084, set by this function), once every 1/30 second.
  if (!t_show_jerk) {
    for (u32 offset = 1084; offset <= 1092; offset += 4) {
      xe::store_and_swap<float>(xe::GuestPointer(bike + offset), 0.0f);
    }
  }
  const float updates = t_update_ms / kGameUpdateMs;
  if (updates <= 0.0f || std::abs(updates - 1.0f) < 0.1f) return;
  const float move = (1.0f - std::pow(kKept, updates)) / (1.0f - kKept);
  for (u32 i = 0; i < kFloats; ++i) {
    const u32 address = bike + kSmoothedOffset + i * 4;
    const float now = xe::load_and_swap<float>(xe::GuestPointer(address));
    xe::store_and_swap<float>(xe::GuestPointer(address), old[i] + (now - old[i]) * move);
  }
}

// Turns a bike in the air from the steering (r3 = bike, +828); the game calls it only once
// every wheel has been off the ground a moment. It gives the physics a fixed change of
// spin each update, not one per second, so that is cut to the share of 1/30 second the
// update lasts.
REX_HOOK_RAW(sub_83063E68) {
  const float updates = moto::DrawnUpdateTime() / kGameUpdateMs;
  if (updates <= 0.0f || std::abs(updates - 1.0f) < 0.1f) {
    __imp__sub_83063E68(ctx, base);
    return;
  }
  const u32 address = ctx.r3.u32 + 828;
  const float steering = xe::load_and_swap<float>(xe::GuestPointer(address));
  xe::store_and_swap<float>(xe::GuestPointer(address), steering * updates);
  __imp__sub_83063E68(ctx, base);
  xe::store_and_swap<float>(xe::GuestPointer(address), steering);
}

// Boosting in the air (r3 = bike, f1 = boost): pushes the bike the way it faces
// (+728 and +736, level). Another fixed change of speed each update, cut the same way.
// The direction is used only for that push here.
REX_HOOK_RAW(sub_83064510) {
  const float updates = moto::DrawnUpdateTime() / kGameUpdateMs;
  if (updates <= 0.0f || std::abs(updates - 1.0f) < 0.1f) {
    __imp__sub_83064510(ctx, base);
    return;
  }
  const u32 bike = ctx.r3.u32;
  constexpr u32 kFacing[] = {728, 736};
  float facing[2];
  for (int i = 0; i < 2; ++i) {
    facing[i] = xe::load_and_swap<float>(xe::GuestPointer(bike + kFacing[i]));
    xe::store_and_swap<float>(xe::GuestPointer(bike + kFacing[i]), facing[i] * updates);
  }
  __imp__sub_83064510(ctx, base);
  for (int i = 0; i < 2; ++i) {
    xe::store_and_swap<float>(xe::GuestPointer(bike + kFacing[i]), facing[i]);
  }
}

// Another vehicle's update, with its own air boost: the same push as above, sized by the
// boost at +584. Its other push already follows the update's length.
REX_HOOK_RAW(sub_83065E38) {
  const float updates = moto::DrawnUpdateTime() / kGameUpdateMs;
  if (updates <= 0.0f || std::abs(updates - 1.0f) < 0.1f) {
    __imp__sub_83065E38(ctx, base);
    return;
  }
  const u32 address = ctx.r3.u32 + 584;
  const float boost = xe::load_and_swap<float>(xe::GuestPointer(address));
  xe::store_and_swap<float>(xe::GuestPointer(address), boost * updates);
  __imp__sub_83065E38(ctx, base);
  xe::store_and_swap<float>(xe::GuestPointer(address), boost);
}
