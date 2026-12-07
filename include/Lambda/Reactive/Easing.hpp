#pragma once

/// \file Lambda/Reactive/Easing.hpp
///
/// Part of the Lambda public API.

namespace lambdaui {

using EasingFn = float (*)(float);

namespace Easing {

float linear(float t);
float easeIn(float t);
float easeOut(float t);
float easeInOut(float t);

/// Closed-form damped spring evaluator mapping t in [0,1] -> [0,~1] (may overshoot 1.0).
float evaluateSpring(float t, float stiffness = 300.f, float damping = 20.f) noexcept;

/// Returns a callable spring easing curve for callers that expect a unary functor.
inline auto spring(float stiffness = 300.f, float damping = 20.f) noexcept {
  return [stiffness, damping](float t) noexcept {
    return evaluateSpring(t, stiffness, damping);
  };
}

} // namespace Easing
} // namespace lambdaui
