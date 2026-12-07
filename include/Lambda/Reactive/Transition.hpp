#pragma once

/// \file Lambda/Reactive/Transition.hpp
///
/// Part of the Lambda public API.

#include <Lambda/Reactive/Easing.hpp>

namespace lambdaui {

struct Transition {
  float duration = 0.25f;
  float delay = 0.f;
  EasingFn easing = Easing::easeInOut;
  float springStiffness = 0.f;
  float springDamping = 0.f;

  [[nodiscard]] constexpr bool isSpring() const noexcept { return springStiffness > 0.f; }

  static Transition instant();
  static Transition linear(float dur);
  static Transition ease(float dur = 0.25f);
  static Transition custom(EasingFn easing, float dur);
  static Transition spring(float k = 300.f, float d = 20.f, float dur = 0.6f);

  [[nodiscard]] Transition delayed(float seconds) const;
};

} // namespace lambdaui
