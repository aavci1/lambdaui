#include <Lambda/Reactive/Easing.hpp>

#include <algorithm>
#include <cmath>

namespace lambdaui::Easing {

float linear(float t) {
  return t;
}

float easeIn(float t) {
  t = std::clamp(t, 0.f, 1.f);
  return t * t * t;
}

float easeOut(float t) {
  t = std::clamp(t, 0.f, 1.f);
  float const u = 1.f - t;
  return 1.f - u * u * u;
}

float easeInOut(float t) {
  t = std::clamp(t, 0.f, 1.f);
  if (t < 0.5f) {
    return 4.f * t * t * t;
  }
  float const u = -2.f * t + 2.f;
  return 1.f - (u * u * u) / 2.f;
}

float evaluateSpring(float t, float stiffness, float damping) noexcept {
  float const clamped = std::clamp(t, 0.f, 1.f);
  if (clamped <= 0.f) {
    return 0.f;
  }
  if (stiffness <= 0.f) {
    return clamped;
  }
  double const dt = static_cast<double>(clamped);
  double const k = static_cast<double>(stiffness);
  double const d = static_cast<double>(damping);
  double const disc = d * d - 4.0 * k;
  double const alpha = 0.5 * d;
  double u = 0.0;
  if (disc < -1e-6) {
    double const omega = 0.5 * std::sqrt(-disc);
    u = std::exp(-alpha * dt) * (std::cos(omega * dt) + (alpha / omega) * std::sin(omega * dt));
  } else if (disc > 1e-6) {
    double const s = 0.5 * std::sqrt(disc);
    double const r1 = -alpha + s;
    double const r2 = -alpha - s;
    u = (r2 * std::exp(r1 * dt) - r1 * std::exp(r2 * dt)) / (r2 - r1);
  } else {
    u = std::exp(-alpha * dt) * (1.0 + alpha * dt);
  }
  return static_cast<float>(1.0 - u);
}

} // namespace lambdaui::Easing
