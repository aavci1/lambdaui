#pragma once

#include <Lambda/Reactive/AnimationClock.hpp>
#include <Lambda/Reactive/Interpolatable.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/Reactive/Transition.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <concepts>
#include <memory>
#include <utility>

namespace lambdaui {

struct AnimationOptions {
  static constexpr int kRepeatForever = -1;

  Transition transition = Transition::ease();
  int repeat = 1;
  bool autoreverse = false;
};

class AnimationBase {
public:
  virtual ~AnimationBase() = default;
  virtual bool tick(double nowSeconds) = 0;
};

namespace detail {

inline float applyTimelineEasing(Transition const& transition, float progress) {
  float t = std::clamp(progress, 0.f, 1.f);
  if (transition.isSpring()) {
    return Easing::evaluateSpring(t, transition.springStiffness, transition.springDamping);
  }
  if (transition.easing) {
    return std::clamp(transition.easing(t), 0.f, 1.f);
  }
  return t;
}

enum class TimelinePhase {
  Pending,
  Running,
  Finished,
};

struct TimelineEvaluation {
  TimelinePhase phase = TimelinePhase::Pending;
  double activeElapsed = 0.0;
  float progress = 0.f;
  float easedProgress = 0.f;
  int repeat = 1;
  int iteration = 0;
};

inline int normalizedTimelineRepeat(int repeat) {
  return repeat == 0 ? 1 : repeat;
}

inline float finalTimelineProgress(int repeat, bool autoreverse) {
  int const normalizedRepeat = normalizedTimelineRepeat(repeat);
  if (autoreverse &&
      normalizedRepeat != AnimationOptions::kRepeatForever &&
      (normalizedRepeat % 2) == 0) {
    return 0.f;
  }
  return 1.f;
}

inline TimelineEvaluation evaluateTimeline(double elapsed,
                                           double duration,
                                           double delay,
                                           Transition const& transition,
                                           int repeat,
                                           bool autoreverse) {
  TimelineEvaluation result{};
  result.repeat = normalizedTimelineRepeat(repeat);
  result.activeElapsed = elapsed - delay;
  if (result.activeElapsed < 0.0) {
    return result;
  }

  if (duration <= 0.0) {
    result.phase = TimelinePhase::Finished;
    result.progress = finalTimelineProgress(result.repeat, autoreverse);
    result.easedProgress = applyTimelineEasing(transition, result.progress);
    return result;
  }

  if (result.repeat != AnimationOptions::kRepeatForever &&
      result.activeElapsed >= duration * static_cast<double>(result.repeat)) {
    result.phase = TimelinePhase::Finished;
    result.progress = finalTimelineProgress(result.repeat, autoreverse);
    result.easedProgress = applyTimelineEasing(transition, result.progress);
    return result;
  }

  result.phase = TimelinePhase::Running;
  result.iteration = static_cast<int>(std::floor(result.activeElapsed / duration));
  double const local =
      result.activeElapsed - static_cast<double>(result.iteration) * duration;
  result.progress = static_cast<float>(std::clamp(local / duration, 0.0, 1.0));
  if (autoreverse && (result.iteration % 2) == 1) {
    result.progress = 1.f - result.progress;
  }
  result.easedProgress = applyTimelineEasing(transition, result.progress);
  return result;
}

template<typename T>
bool animationValuesEqual(T const& lhs, T const& rhs) {
  if constexpr (std::equality_comparable<T>) {
    return lhs == rhs;
  } else {
    return false;
  }
}

} // namespace detail

template<Interpolatable T>
class Animated {
public:
  Animated()
      : Animated(T{}) {}

  explicit Animated(T initial)
      : state_(std::make_shared<State>(std::move(initial))) {
    if (Reactive::detail::currentOwner()) {
      std::weak_ptr<State> weakState = state_;
      Reactive::onCleanup([weakState = std::move(weakState)] {
        if (auto locked = weakState.lock()) {
          if (locked->running) {
            AnimationClock::instance().unregisterAnimation(locked.get());
            locked->running = false;
          }
        }
      });
    }
  }

  T const& get() const { return state().value.get(); }
  T const& evaluate() const { return get(); }
  T const& operator()() const { return get(); }
  T const& peek() const { return state().value.peek(); }
  T const& operator*() const { return get(); }
  operator T() const { return get(); }

  Reactive::Signal<T> signal() const { return state().value; }

  void set(T value, Transition transition = Transition::instant()) const {
    play(std::move(value), AnimationOptions{.transition = std::move(transition)});
  }

  Animated const& operator=(T value) const {
    set(std::move(value), Transition::instant());
    return *this;
  }

  void play(T target, Transition transition) const {
    play(std::move(target), AnimationOptions{.transition = std::move(transition)});
  }

  void play(T target, AnimationOptions options = {}) const {
    State& self = state();
    if (self.running) {
      AnimationClock::instance().unregisterAnimation(&self);
    }
    self.start = self.value.peek();
    self.target = std::move(target);
    self.options = std::move(options);
    if (self.options.transition.duration <= 0.f ||
        detail::animationValuesEqual(self.start, self.target)) {
      self.running = false;
      self.value.set(self.target);
      return;
    }
    self.running = true;
    self.startTime = AnimationClock::nowSeconds();
    AnimationClock::instance().registerAnimation(&self);
  }

  void stop() const {
    State& self = state();
    if (self.running) {
      AnimationClock::instance().unregisterAnimation(&self);
    }
    self.running = false;
  }

  bool isRunning() const { return state().running; }

#if defined(LAMBDAUI_TESTING)
  void testSetStartTime(double startTime) const { state().startTime = startTime; }
  bool testTick(double nowSeconds) const { return state().tick(nowSeconds); }
#endif

private:
  struct State final : AnimationBase {
    explicit State(T initial)
        : value(std::move(initial))
        , start(value.peek())
        , target(value.peek()) {}

    ~State() override {
      if (running) {
        AnimationClock::instance().unregisterAnimation(this);
      }
    }

    bool tick(double nowSeconds) override {
      if (!running || value.disposed()) {
        running = false;
        return false;
      }
      double const duration = std::max(0.000001, static_cast<double>(options.transition.duration));
      detail::TimelineEvaluation const timeline = detail::evaluateTimeline(
          nowSeconds - startTime,
          duration,
          static_cast<double>(options.transition.delay),
          options.transition,
          options.repeat,
          options.autoreverse);
      if (timeline.phase == detail::TimelinePhase::Pending) {
        if (!detail::animationValuesEqual(value.peek(), start)) {
          value.set(start);
        }
        return true;
      }

      if (timeline.phase == detail::TimelinePhase::Finished) {
        running = false;
        value.set(finalValueForOptions());
        return false;
      }

      value.set(lerp(start, target, timeline.easedProgress));
      return true;
    }

    T finalValueForOptions() const {
      if (detail::finalTimelineProgress(options.repeat, options.autoreverse) == 0.f) {
        return start;
      }
      return target;
    }

    Reactive::Signal<T> value{T{}};
    T start{};
    T target{};
    AnimationOptions options{};
    bool running = false;
    double startTime = 0.0;
  };

  State& state() const {
    assert(state_ && "using an empty Animated handle");
    return *state_;
  }

  std::shared_ptr<State> state_;
};

} // namespace lambdaui
