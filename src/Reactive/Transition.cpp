#include <Lambda/Reactive/Transition.hpp>

#include <utility>

namespace lambdaui {

Transition Transition::instant() {
  Transition t{};
  t.duration = 0.f;
  return t;
}

Transition Transition::linear(float dur) {
  Transition t{};
  t.duration = dur;
  t.easing = Easing::linear;
  return t;
}

Transition Transition::ease(float dur) {
  Transition t{};
  t.duration = dur;
  t.easing = Easing::easeInOut;
  return t;
}

Transition Transition::custom(EasingFn easing, float dur) {
  Transition t{};
  t.duration = dur;
  t.easing = easing ? easing : Easing::linear;
  return t;
}

Transition Transition::spring(float k, float d, float dur) {
  Transition t{};
  t.duration = dur;
  t.delay = 0.f;
  t.easing = Easing::linear;
  t.springStiffness = k;
  t.springDamping = d;
  return t;
}

Transition Transition::delayed(float seconds) const {
  Transition t = *this;
  t.delay = seconds;
  return t;
}

} // namespace lambdaui
