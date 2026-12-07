#include <Lambda/Debug/PerfCounters.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace lambdaui::debug::perf {

namespace {

struct IntervalCounters {
  static constexpr std::size_t kMaxFrameBudgetSamples = 512;

  std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
  std::uint64_t frames = 0;
  std::array<std::uint64_t, static_cast<std::size_t>(RenderCounterKind::Count)> drawCalls{};
  std::array<std::uint64_t, static_cast<std::size_t>(RenderCounterKind::Count)> uploadBytes{};
  std::uint64_t recorderCapacityGrowths = 0;
  std::uint64_t recorderCapacityGrowthBytes = 0;
  std::uint64_t glyphAtlasGrowths = 0;
  std::uint64_t glyphAtlasGrowPixels = 0;
  std::uint64_t renderPasses = 0;
  std::uint64_t nodesVisited = 0;
  std::uint64_t quickRejects = 0;
  std::uint64_t preparedReplaySuccesses = 0;
  std::uint64_t preparedReplayFailures = 0;
  std::uint64_t preparedPrepareCalls = 0;
  std::uint64_t preparedReplayCalls = 0;
  std::uint64_t textLayoutCalls = 0;
  std::uint64_t textLayoutCacheHits = 0;
  std::uint64_t textLayoutCacheMisses = 0;
  std::array<std::uint64_t, static_cast<std::size_t>(TimedMetric::Count)> durationsNs{};
  std::array<std::uint64_t, kMaxFrameBudgetSamples> frameBudgetSamplesNs{};
  std::size_t frameBudgetSampleCount = 0;

  void reset(std::chrono::steady_clock::time_point now) {
    *this = IntervalCounters{};
    startedAt = now;
  }
};

IntervalCounters& counters() {
  static IntervalCounters value{};
  return value;
}

double perFrame(std::uint64_t total, std::uint64_t frames) {
  return frames == 0 ? 0.0 : static_cast<double>(total) / static_cast<double>(frames);
}

double nanosToMillis(std::uint64_t totalNs) {
  return static_cast<double>(totalNs) / 1'000'000.0;
}

double perFrameMillis(std::uint64_t totalNs, std::uint64_t frames) {
  return frames == 0 ? 0.0 : nanosToMillis(totalNs) / static_cast<double>(frames);
}

struct FrameBudgetPercentiles {
  double p50Ms = 0.0;
  double p99Ms = 0.0;
};

FrameBudgetPercentiles computeFrameBudgetPercentiles(IntervalCounters& interval) {
  if (interval.frameBudgetSampleCount == 0) {
    double const fallback = perFrameMillis(
        interval.durationsNs[static_cast<std::size_t>(TimedMetric::DisplayLinkToPresent)],
        interval.frames);
    return FrameBudgetPercentiles{.p50Ms = fallback, .p99Ms = fallback};
  }
  std::size_t const count = interval.frameBudgetSampleCount;
  auto const end = interval.frameBudgetSamplesNs.begin() + static_cast<std::ptrdiff_t>(count);
  std::sort(interval.frameBudgetSamplesNs.begin(), end);
  auto pick = [&](double percentile) {
    double const clamped = std::clamp(percentile, 0.0, 1.0);
    std::size_t const index =
        std::min(count - 1, static_cast<std::size_t>(std::round(clamped * (count - 1))));
    return nanosToMillis(interval.frameBudgetSamplesNs[index]);
  };
  return FrameBudgetPercentiles{.p50Ms = pick(0.50), .p99Ms = pick(0.99)};
}

double uploadKilobytesPerFrame(IntervalCounters const& interval, std::uint64_t frames) {
  std::uint64_t total = 0;
  for (std::uint64_t bytes : interval.uploadBytes) {
    total += bytes;
  }
  return perFrame(total, frames) / 1024.0;
}

void printCompactCount(FILE* out, double value) {
  double const rounded = std::round(value);
  if (std::abs(value - rounded) < 0.05) {
    std::fprintf(out, "%.0f", rounded);
  } else {
    std::fprintf(out, "%.1f", value);
  }
}

void printSummaryLine(IntervalCounters const& interval, FrameBudgetPercentiles const& budget,
                      double seconds) {
  double const fps = seconds > 0.0 ? static_cast<double>(interval.frames) / seconds : 0.0;
  std::fprintf(stderr, "[lambda:perf] %.0ffps  budget %.2fms  render %.2fms  draw",
               fps,
               budget.p50Ms,
               perFrameMillis(interval.durationsNs[static_cast<std::size_t>(TimedMetric::SceneRender)],
                              interval.frames));
  auto const printKind = [&](char label, RenderCounterKind kind) {
    double const value = perFrame(interval.drawCalls[static_cast<std::size_t>(kind)], interval.frames);
    if (value > 0.0) {
      std::fprintf(stderr, " %c", label);
      printCompactCount(stderr, value);
    }
  };
  printKind('r', RenderCounterKind::Rect);
  printKind('i', RenderCounterKind::Image);
  printKind('p', RenderCounterKind::Path);
  printKind('g', RenderCounterKind::Glyph);
  std::fprintf(stderr, "  cache ");
  printCompactCount(stderr, perFrame(interval.preparedReplaySuccesses, interval.frames));
  std::fprintf(stderr, "/");
  printCompactCount(stderr, perFrame(interval.preparedReplayFailures, interval.frames));
  std::fprintf(stderr, "  upload %.1fKB  text %llu/%llu\n",
               uploadKilobytesPerFrame(interval, interval.frames),
               static_cast<unsigned long long>(interval.textLayoutCacheHits),
               static_cast<unsigned long long>(interval.textLayoutCacheMisses));
}

void printVerboseLine(IntervalCounters const& interval, FrameBudgetPercentiles const& budget,
                      double seconds) {
  std::fprintf(
      stderr,
      "[lambda:perf:detail] %.2fs frames=%llu "
      "timing reactive=%.2fms render=%.2fms present=%.2fms drawableWait=%.2fms budget[p50/p99]=%.2f/%.2fms "
      "prepare=%llu(%.2f/f) replay=%llu(%.2f/f) "
      "scene passes=%llu(%.2f/f) nodes=%llu(%.2f/f) reject=%llu cache=%llu/%llu "
      "uploadKB/f=%.1f text layout=%llu hit=%llu miss=%llu\n",
      seconds,
      static_cast<unsigned long long>(interval.frames),
      perFrameMillis(interval.durationsNs[static_cast<std::size_t>(TimedMetric::ProcessReactiveUpdates)],
                     interval.frames),
      perFrameMillis(interval.durationsNs[static_cast<std::size_t>(TimedMetric::SceneRender)], interval.frames),
      perFrameMillis(interval.durationsNs[static_cast<std::size_t>(TimedMetric::CanvasPresent)], interval.frames),
      perFrameMillis(interval.durationsNs[static_cast<std::size_t>(TimedMetric::CanvasDrawableWait)],
                     interval.frames),
      budget.p50Ms,
      budget.p99Ms,
      static_cast<unsigned long long>(interval.preparedPrepareCalls),
      perFrame(interval.preparedPrepareCalls, interval.frames),
      static_cast<unsigned long long>(interval.preparedReplayCalls),
      perFrame(interval.preparedReplayCalls, interval.frames),
      static_cast<unsigned long long>(interval.renderPasses),
      perFrame(interval.renderPasses, interval.frames),
      static_cast<unsigned long long>(interval.nodesVisited),
      perFrame(interval.nodesVisited, interval.frames),
      static_cast<unsigned long long>(interval.quickRejects),
      static_cast<unsigned long long>(interval.preparedReplaySuccesses),
      static_cast<unsigned long long>(interval.preparedReplayFailures),
      uploadKilobytesPerFrame(interval, interval.frames),
      static_cast<unsigned long long>(interval.textLayoutCalls),
      static_cast<unsigned long long>(interval.textLayoutCacheHits),
      static_cast<unsigned long long>(interval.textLayoutCacheMisses));
}

bool shouldPrintAnomalyLine(IntervalCounters const& interval, FrameBudgetPercentiles const& budget,
                            std::uint64_t completedWindows) {
  constexpr std::uint64_t kWarmupWindows = 3;
  constexpr std::uint64_t kTextMissThreshold = 8;
  constexpr double kFrameBudgetP99TargetMs = 16.67;
  return completedWindows < kWarmupWindows ||
         interval.preparedReplayFailures > 0 ||
         interval.recorderCapacityGrowths > 0 ||
         interval.textLayoutCacheMisses > kTextMissThreshold ||
         budget.p99Ms > kFrameBudgetP99TargetMs;
}

void logIfReady() {
  IntervalCounters& interval = counters();
  static std::uint64_t completedWindows = 0;
  auto const now = std::chrono::steady_clock::now();
  auto const elapsed = now - interval.startedAt;
  if (elapsed < std::chrono::seconds(1)) {
    return;
  }
  double const seconds = std::chrono::duration_cast<std::chrono::duration<double>>(elapsed).count();
  FrameBudgetPercentiles const budget = computeFrameBudgetPercentiles(interval);
  if (!perfAnomalyOnly() || shouldPrintAnomalyLine(interval, budget, completedWindows)) {
    printSummaryLine(interval, budget, seconds);
    if (perfVerbose()) {
      printVerboseLine(interval, budget, seconds);
    }
  }
  ++completedWindows;
  interval.reset(now);
}

} // namespace

void recordPreparedPrepareCall() {
  if (enabled()) ++counters().preparedPrepareCalls;
}

void recordPreparedReplayCall() {
  if (enabled()) ++counters().preparedReplayCalls;
}

void recordPreparedReplayResult(bool success) {
  if (!enabled()) return;
  if (success) {
    ++counters().preparedReplaySuccesses;
  } else {
    ++counters().preparedReplayFailures;
  }
}

void recordSceneRenderPass() {
  if (enabled()) ++counters().renderPasses;
}

void recordSceneNodeVisit() {
  if (enabled()) ++counters().nodesVisited;
}

void recordSceneQuickReject() {
  if (enabled()) ++counters().quickRejects;
}

void recordDrawCall(RenderCounterKind kind) {
  if (enabled()) ++counters().drawCalls[static_cast<std::size_t>(kind)];
}

void recordUploadBytes(RenderCounterKind kind, std::uint64_t bytes) {
  if (enabled()) counters().uploadBytes[static_cast<std::size_t>(kind)] += bytes;
}

void recordRecorderCapacityGrowth(std::uint64_t bytes) {
  if (!enabled()) return;
  ++counters().recorderCapacityGrowths;
  counters().recorderCapacityGrowthBytes += bytes;
}

void recordGlyphAtlasGrowth(std::uint64_t oldPixels, std::uint64_t newPixels) {
  if (!enabled()) return;
  ++counters().glyphAtlasGrowths;
  counters().glyphAtlasGrowPixels += newPixels > oldPixels ? newPixels - oldPixels : newPixels;
}

void recordTextLayoutCall() {
  if (enabled()) ++counters().textLayoutCalls;
}

void recordTextLayoutCacheHit() {
  if (enabled()) ++counters().textLayoutCacheHits;
}

void recordTextLayoutCacheMiss() {
  if (enabled()) ++counters().textLayoutCacheMisses;
}

void recordDuration(TimedMetric metric, std::chrono::nanoseconds elapsed) {
  if (!enabled()) return;
  auto& interval = counters();
  std::uint64_t const nanos = static_cast<std::uint64_t>(elapsed.count());
  interval.durationsNs[static_cast<std::size_t>(metric)] += nanos;
  if (metric == TimedMetric::DisplayLinkToPresent &&
      interval.frameBudgetSampleCount < IntervalCounters::kMaxFrameBudgetSamples) {
    interval.frameBudgetSamplesNs[interval.frameBudgetSampleCount++] = nanos;
  }
}

void recordPresentedFrame() {
  if (!enabled()) return;
  ++counters().frames;
  logIfReady();
}

} // namespace lambdaui::debug::perf
