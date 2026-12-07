#include <Lambda/Reactive/Easing.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace lambdaui::Easing {

namespace {

constexpr int kSpringSampleCount = 256;
constexpr std::size_t kMaxSpringCacheEntries = 64;

struct SpringTable {
  std::array<float, kSpringSampleCount + 1> values{};
};

using SpringKey = std::pair<float, float>;

std::mutex gSpringCacheMutex;
std::map<SpringKey, std::shared_ptr<SpringTable const>> gSpringCache;

#if defined(LAMBDAUI_TESTING)
std::atomic<std::size_t> gSpringIntegrationSteps{0};
#endif

void countSpringIntegrationStep() {
#if defined(LAMBDAUI_TESTING)
  gSpringIntegrationSteps.fetch_add(1, std::memory_order_relaxed);
#endif
}

std::shared_ptr<SpringTable const> buildSpringTable(float stiffness, float damping) {
  auto table = std::make_shared<SpringTable>();
  float x = 0.f;
  float v = 0.f;
  table->values[0] = x;
  constexpr float dt = 1.f / static_cast<float>(kSpringSampleCount);
  auto accel = [stiffness, damping](float px, float pv) noexcept {
    return stiffness * (1.f - px) - damping * pv;
  };
  for (int i = 1; i <= kSpringSampleCount; ++i) {
    float const k1x = v;
    float const k1v = accel(x, v);
    float const k2x = v + 0.5f * dt * k1v;
    float const k2v = accel(x + 0.5f * dt * k1x, k2x);
    float const k3x = v + 0.5f * dt * k2v;
    float const k3v = accel(x + 0.5f * dt * k2x, k3x);
    float const k4x = v + dt * k3v;
    float const k4v = accel(x + dt * k3x, k4x);
    x += (dt / 6.f) * (k1x + 2.f * k2x + 2.f * k3x + k4x);
    v += (dt / 6.f) * (k1v + 2.f * k2v + 2.f * k3v + k4v);
    table->values[static_cast<std::size_t>(i)] = x;
    countSpringIntegrationStep();
  }
  return table;
}

std::shared_ptr<SpringTable const> springTable(float stiffness, float damping) {
  SpringKey const key{stiffness, damping};
  {
    std::lock_guard lock(gSpringCacheMutex);
    if (auto found = gSpringCache.find(key); found != gSpringCache.end()) {
      return found->second;
    }
  }
  auto table = buildSpringTable(stiffness, damping);
  std::lock_guard lock(gSpringCacheMutex);
  if (auto found = gSpringCache.find(key); found != gSpringCache.end()) {
    return found->second;
  }
  if (gSpringCache.size() >= kMaxSpringCacheEntries) {
    gSpringCache.erase(gSpringCache.begin());
  }
  gSpringCache.emplace(key, table);
  return table;
}

float sampleSpringTable(SpringTable const& table, float t) {
  t = std::clamp(t, 0.f, 1.f);
  float const scaled = t * static_cast<float>(kSpringSampleCount);
  int const index = std::clamp(static_cast<int>(std::floor(scaled)), 0, kSpringSampleCount - 1);
  float const fraction = scaled - static_cast<float>(index);
  float const a = table.values[static_cast<std::size_t>(index)];
  float const b = table.values[static_cast<std::size_t>(index + 1)];
  return a + (b - a) * fraction;
}

} // namespace

float linear(float t) {
  return t;
}

float easeIn(float t) {
  t = std::clamp(t, 0.f, 1.f);
  return t * t * t;
}

float easeOut(float t) {
  t = std::clamp(t, 0.f, 1.f);
  const float u = 1.f - t;
  return 1.f - u * u * u;
}

float easeInOut(float t) {
  t = std::clamp(t, 0.f, 1.f);
  if (t < 0.5f) {
    return 4.f * t * t * t;
  }
  const float u = -2.f * t + 2.f;
  return 1.f - (u * u * u) / 2.f;
}

SpringEasingFn spring(float stiffness, float damping) {
  auto table = springTable(stiffness, damping);
  return [table = std::move(table)](float t) {
    return sampleSpringTable(*table, t);
  };
}

#if defined(LAMBDAUI_TESTING)
std::size_t debugSpringIntegrationStepCount() {
  return gSpringIntegrationSteps.load(std::memory_order_relaxed);
}

void debugResetSpringIntegrationStepCount() {
  gSpringIntegrationSteps.store(0, std::memory_order_relaxed);
}

void debugClearSpringCacheForTesting() {
  std::lock_guard lock(gSpringCacheMutex);
  gSpringCache.clear();
}
#endif

} // namespace lambdaui::Easing
