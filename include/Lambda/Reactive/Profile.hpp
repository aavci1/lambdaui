#pragma once

#include <cstdint>

#ifndef LAMBDAUI_PROFILE_REACTIVE
#define LAMBDAUI_PROFILE_REACTIVE 0
#endif

#if LAMBDAUI_PROFILE_REACTIVE
#include <chrono>
#include <cstdio>
#endif

namespace lambdaui::Reactive::detail::profile {

enum class Bucket : std::uint8_t {
  SignalSet,
  EffectRun,
  PollSourcesChanged,
  PropagatePending,
  FlushEffects,
  Count,
};

#if LAMBDAUI_PROFILE_REACTIVE

namespace detail {

inline constexpr std::uint64_t kDumpIntervalNanos = 5'000'000'000ull;

struct Counters {
  std::uint64_t buckets[static_cast<std::uint8_t>(Bucket::Count)]{};
  std::uint64_t frames = 0;
  std::uint64_t frameIntervalNanos = 0;
};

struct ActiveTimer {
  Bucket bucket = Bucket::SignalSet;
  std::uint64_t startNanos = 0;
  std::uint64_t childNanos = 0;
  ActiveTimer* parent = nullptr;
};

inline thread_local Counters counters{};
inline thread_local ActiveTimer* activeTimer = nullptr;
inline thread_local std::uint64_t startNanos = 0;
inline thread_local std::uint64_t lastDumpNanos = 0;
inline thread_local std::uint64_t lastFrameNanos = 0;

inline std::uint64_t nowNanos() {
  auto const now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

inline double percent(std::uint64_t nanos, std::uint64_t elapsedNanos) {
  return elapsedNanos == 0 ? 0.0
                           : (static_cast<double>(nanos) * 100.0) / static_cast<double>(elapsedNanos);
}

inline std::uint64_t bucketNanos(Bucket bucket) {
  return counters.buckets[static_cast<std::uint8_t>(bucket)];
}

inline std::uint64_t reactiveTotalNanos() {
  std::uint64_t total = 0;
  for (std::uint8_t index = 0; index < static_cast<std::uint8_t>(Bucket::Count); ++index) {
    total += counters.buckets[index];
  }
  return total;
}

inline void dumpAndReset(std::uint64_t now) {
  std::uint64_t const elapsedNanos = now - lastDumpNanos;
  double const elapsedSeconds = static_cast<double>(now - startNanos) / 1'000'000'000.0;

  std::fprintf(
      stderr,
      "[lambda:reactive-profile] %.0fs frames=%llu reactive_total=%.2f%% "
      "signal_set=%.2f%% effect_runs=%.2f%% poll=%.2f%% propagation=%.2f%% "
      "flush=%.2f%% frame_interval=%.1f%%\n",
      elapsedSeconds,
      static_cast<unsigned long long>(counters.frames),
      percent(reactiveTotalNanos(), elapsedNanos),
      percent(bucketNanos(Bucket::SignalSet), elapsedNanos),
      percent(bucketNanos(Bucket::EffectRun), elapsedNanos),
      percent(bucketNanos(Bucket::PollSourcesChanged), elapsedNanos),
      percent(bucketNanos(Bucket::PropagatePending), elapsedNanos),
      percent(bucketNanos(Bucket::FlushEffects), elapsedNanos),
      percent(counters.frameIntervalNanos, elapsedNanos));
  std::fflush(stderr);

  counters = Counters{};
  lastDumpNanos = now;
}

} // namespace detail

class ScopedTimer {
public:
  explicit ScopedTimer(Bucket bucket)
      : timer_{.bucket = bucket,
               .startNanos = detail::nowNanos(),
               .childNanos = 0,
               .parent = detail::activeTimer} {
    detail::activeTimer = &timer_;
  }

  ScopedTimer(ScopedTimer const&) = delete;
  ScopedTimer& operator=(ScopedTimer const&) = delete;

  ~ScopedTimer() {
    std::uint64_t const elapsedNanos = detail::nowNanos() - timer_.startNanos;
    std::uint64_t const selfNanos =
        elapsedNanos > timer_.childNanos ? elapsedNanos - timer_.childNanos : 0;
    detail::counters.buckets[static_cast<std::uint8_t>(timer_.bucket)] += selfNanos;
    detail::activeTimer = timer_.parent;
    if (timer_.parent) {
      timer_.parent->childNanos += elapsedNanos;
    }
  }

private:
  detail::ActiveTimer timer_;
};

inline void frameBoundary() {
  std::uint64_t const now = detail::nowNanos();
  if (detail::startNanos == 0) {
    detail::startNanos = now;
    detail::lastDumpNanos = now;
    detail::lastFrameNanos = now;
    detail::counters.frames = 1;
    return;
  }

  detail::counters.frameIntervalNanos += now - detail::lastFrameNanos;
  detail::lastFrameNanos = now;
  ++detail::counters.frames;

  if (now - detail::lastDumpNanos >= detail::kDumpIntervalNanos) {
    detail::dumpAndReset(now);
  }
}

#else

class ScopedTimer {
public:
  explicit constexpr ScopedTimer(Bucket) noexcept {}
};

inline void frameBoundary() {}

#endif

} // namespace lambdaui::Reactive::detail::profile
