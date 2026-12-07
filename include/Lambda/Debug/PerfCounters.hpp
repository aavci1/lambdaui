#pragma once

#include <Lambda/Debug/DebugFlags.hpp>

#include <chrono>
#include <cstdint>

namespace lambdaui::debug::perf {

enum class TimedMetric : std::uint8_t {
  ProcessReactiveUpdates = 0,
  SceneRender,
  CanvasPresent,
  CanvasDrawableWait,
  DisplayLinkToPresent,
  Count,
};

enum class RenderCounterKind : std::uint8_t {
  Rect = 0,
  Image,
  Path,
  Glyph,
  Count,
};

inline bool enabled() {
  return perfEnabled();
}

void recordPreparedPrepareCall();
void recordPreparedReplayCall();
void recordPreparedReplayResult(bool success);
void recordSceneRenderPass();
void recordSceneNodeVisit();
void recordSceneQuickReject();
void recordDrawCall(RenderCounterKind kind);
void recordUploadBytes(RenderCounterKind kind, std::uint64_t bytes);
void recordRecorderCapacityGrowth(std::uint64_t bytes);
void recordGlyphAtlasGrowth(std::uint64_t oldPixels, std::uint64_t newPixels);
void recordTextLayoutCall();
void recordTextLayoutCacheHit();
void recordTextLayoutCacheMiss();
void recordDuration(TimedMetric metric, std::chrono::nanoseconds elapsed);
void recordGpuExecutionNanos(std::uint64_t nanos);
void recordGpuAllocatedBytes(std::uint64_t bytes);
void recordPresentedFrame();

class ScopedTimer {
public:
  explicit ScopedTimer(TimedMetric metric)
      : metric_(metric)
      , enabled_(perf::enabled())
      , startedAt_(enabled_ ? std::chrono::steady_clock::now()
                            : std::chrono::steady_clock::time_point{}) {}

  ~ScopedTimer() {
    if (enabled_) {
      recordDuration(metric_, std::chrono::steady_clock::now() - startedAt_);
    }
  }

  ScopedTimer(ScopedTimer const&) = delete;
  ScopedTimer& operator=(ScopedTimer const&) = delete;

private:
  TimedMetric metric_;
  bool enabled_ = false;
  std::chrono::steady_clock::time_point startedAt_{};
};

} // namespace lambdaui::debug::perf
