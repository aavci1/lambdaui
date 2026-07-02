#include <Lambda/Reactive/Animation.hpp>
#include <Lambda/Reactive/Computed.hpp>
#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>

#include <doctest/doctest.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

using namespace lambdaui::Reactive;

TEST_CASE("Reactive Effect runs once per source write") {
  Signal<int> source(1);
  Computed<int> doubled([&] {
    return source.get() * 2;
  });

  int runs = 0;
  int observed = 0;
  Effect effect([&] {
    ++runs;
    observed = doubled.get();
  });

  CHECK(runs == 1);
  CHECK(observed == 2);

  source.set(5);
  CHECK(runs == 2);
  CHECK(observed == 10);

  effect.dispose();
  source.set(6);
  CHECK(runs == 2);
}

TEST_CASE("Reactive Effect updates dynamic subscriptions") {
  Signal<bool> chooseLeft(true);
  Signal<int> left(1);
  Signal<int> right(10);
  int observed = 0;
  int runs = 0;
  Effect effect([&] {
    ++runs;
    observed = chooseLeft.get() ? left.get() : right.get();
  });

  CHECK(observed == 1);
  right.set(11);
  CHECK(runs == 1);

  chooseLeft.set(false);
  CHECK(runs == 2);
  CHECK(observed == 11);

  left.set(2);
  CHECK(runs == 2);
}

TEST_CASE("Reactive Effect sweeps sources dropped between runs") {
  Signal<bool> useLeft(true);
  Signal<int> left(1);
  Signal<int> right(10);
  int observed = 0;
  int runs = 0;

  Effect effect([&] {
    ++runs;
    observed = useLeft() ? left() : right();
  });

  CHECK(runs == 1);
  CHECK(observed == 1);

  right.set(11);
  CHECK(runs == 1);

  left.set(2);
  CHECK(runs == 2);
  CHECK(observed == 2);

  useLeft = false;
  CHECK(runs == 3);
  CHECK(observed == 11);

  left.set(3);
  CHECK(runs == 3);

  right.set(12);
  CHECK(runs == 4);
  CHECK(observed == 12);

  useLeft = true;
  CHECK(runs == 5);
  CHECK(observed == 3);

  right.set(13);
  CHECK(runs == 5);

  left.set(4);
  CHECK(runs == 6);
  CHECK(observed == 4);
}

TEST_CASE("Reactive Effect ignores stale source writes during a rerun") {
  Signal<bool> useLeft(true);
  Signal<int> left(1);
  Signal<int> right(10);
  int runs = 0;
  int observed = 0;

  Effect effect([&] {
    ++runs;
    if (useLeft()) {
      observed = left();
      return;
    }
    left = left.peek() + 1;
    observed = right();
  });

  CHECK(runs == 1);
  CHECK(observed == 1);

  useLeft = false;

  CHECK(runs == 2);
  CHECK(observed == 10);
  CHECK(left.peek() == 2);
}

TEST_CASE("Reactive Effect flushes shallower graph dependencies first") {
  Signal<int> source(1);
  Computed<int> first([&] {
    return source() + 1;
  });
  Computed<int> second([&] {
    return first() + 1;
  });
  std::vector<int> order;

  Effect deeper([&] {
    (void)second();
    order.push_back(2);
  });
  Effect shallower([&] {
    (void)first();
    order.push_back(1);
  });

  order.clear();
  source = 2;

  CHECK(order == std::vector<int>{1, 2});
}

#if LAMBDAUI_PROFILE_REACTIVE
TEST_CASE("Reactive Effect batch scheduling sorts one flush wave") {
  constexpr std::size_t kEffectCount = 256;
  std::vector<Signal<int>> sources;
  sources.reserve(kEffectCount);
  for (std::size_t i = 0; i < kEffectCount; ++i) {
    sources.emplace_back(0);
  }

  std::vector<int> runs(kEffectCount, 0);
  std::vector<Effect> effects;
  effects.reserve(kEffectCount);
  for (std::size_t i = 0; i < kEffectCount; ++i) {
    effects.emplace_back([&sources, &runs, i] {
      (void)sources[i].get();
      ++runs[i];
    });
  }

  detail::debugResetEffectQueueSortComparisonCount();
  {
    detail::BatchGuard batch;
    for (Signal<int> const& source : sources) {
      source.set(1);
    }
  }

  for (int runCount : runs) {
    CHECK(runCount == 2);
  }
  std::size_t const comparisons = detail::debugEffectQueueSortComparisonCount();
  CHECK(comparisons > 0);
  CHECK(comparisons <= kEffectCount * 32u);
}
#endif

TEST_CASE("Reactive Effect flush survives signal writes from a running effect") {
  // Regression: an effect writing a signal mid-flush re-entered flushEffects
  // through the nested BatchGuard and invalidated the flush queue iteration.
  Signal<int> source(0);
  Signal<int> derived(0);

  Effect writer([&] {
    derived.set(source.get() * 10);
  });

  std::vector<int> watcherRuns(8, 0);
  std::vector<Effect> watchers;
  watchers.reserve(watcherRuns.size());
  for (std::size_t i = 0; i < watcherRuns.size(); ++i) {
    watchers.emplace_back([&watcherRuns, &source, i] {
      (void)source.get();
      ++watcherRuns[i];
    });
  }

  std::vector<int> observed;
  Effect reader([&] {
    observed.push_back(derived.get());
  });

  source.set(1);
  source.set(2);

  CHECK(observed == std::vector<int>{0, 10, 20});
  for (int runs : watcherRuns) {
    CHECK(runs == 3);
  }
}

TEST_CASE("Reactive Effect constructor self-write keeps pre and post-write dependencies") {
  Signal<int> a(0);
  Signal<int> b(0);
  int runs = 0;
  int observedA = -1;
  int observedB = -1;

  Effect effect([&] {
    ++runs;
    observedA = a.get();
    if (observedA == 0) {
      a.set(1);
    }
    observedB = b.get();
  });

  CHECK(runs == 2);
  CHECK(observedA == 1);
  CHECK(observedB == 0);

  a.set(2);
  CHECK(runs == 3);
  CHECK(observedA == 2);

  b.set(3);
  CHECK(runs == 4);
  CHECK(observedB == 3);
}

TEST_CASE("Reactive Effect constructor self-write reruns after the outer body returns") {
  Signal<int> source(0);
  bool inBody = false;
  int reentrantRuns = 0;
  int runs = 0;

  Effect effect([&] {
    if (inBody) {
      ++reentrantRuns;
    }
    inBody = true;
    int const value = source.get();
    ++runs;
    if (value == 0) {
      source.set(1);
    }
    inBody = false;
  });

  CHECK(runs == 2);
  CHECK(reentrantRuns == 0);
  CHECK(source.peek() == 1);
}

#if !defined(NDEBUG) && !defined(_WIN32)
TEST_CASE("Reactive Computed asserts when its body writes a signal") {
  std::fflush(stdout);
  std::fflush(stderr);
  pid_t const child = fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    std::signal(SIGABRT, SIG_DFL);
    std::fflush(stderr);
    int const nullFd = open("/dev/null", O_WRONLY);
    if (nullFd >= 0) {
      (void)dup2(nullFd, STDERR_FILENO);
      close(nullFd);
    }
    Signal<int> source(0);
    Computed<int> invalid([&] {
      source.set(1);
      return source.get();
    });
    (void)invalid;
    std::_Exit(0);
  }

  int status = 0;
  REQUIRE(waitpid(child, &status, 0) == child);
  CHECK(WIFSIGNALED(status));
  CHECK(WTERMSIG(status) == SIGABRT);
}
#endif

TEST_CASE("Reactive Effect flush skips queued effect freed by another effect") {
  Signal<int> source(0);
  Computed<int> derived([&] {
    return source.get() * 10;
  });

  Scope childScope;
  int childRuns = 0;
  withOwner(childScope, [&] {
    Effect([&] {
      (void)derived.get();
      ++childRuns;
    });
  });

  int parentRuns = 0;
  Effect parent([&] {
    int const value = source.get();
    ++parentRuns;
    if (value > 0) {
      childScope.dispose();
    }
  });

  CHECK(parentRuns == 1);
  CHECK(childRuns == 1);

  source.set(1);

  CHECK(parentRuns == 2);
  CHECK(childRuns == 1);
  CHECK(childScope.disposed());
}

TEST_CASE("Reactive Effect flush skips effect disposed after scheduling") {
  Signal<int> source(0);
  Scope scope;
  int runs = 0;
  withOwner(scope, [&] {
    Effect([&] {
      (void)source.get();
      ++runs;
    });
  });

  CHECK(runs == 1);

  {
    detail::BatchGuard batch;
    source.set(1);
    scope.dispose();
    CHECK(runs == 1);
  }

  CHECK(runs == 1);
  CHECK(scope.disposed());
}

TEST_CASE("Reactive Effect flush caps runaway self scheduling") {
  detail::debugSetEffectFlushIterationLimitForTesting(8);
  Signal<int> source(0);
  int runs = 0;

  Effect effect([&] {
    int const value = source.get();
    ++runs;
    if (value > 0) {
      source.set(value + 1);
    }
  });

  source.set(1);

  CHECK(runs <= 9);
  CHECK(source.peek() <= 9);
  detail::debugResetEffectFlushIterationLimitForTesting();
}

TEST_CASE("Reactive Effect reruns do not inherit ambient WithTransition") {
  Signal<int> trigger(0);
  lambdaui::Animated<float> readAnimation{0.f};
  lambdaui::Animated<float> writeAnimation{0.f};
  int runs = 0;
  float observed = -1.f;

  Effect effect([&] {
    ++runs;
    observed = readAnimation.get();
    if (trigger.get() > 0) {
      writeAnimation = 5.f;
    }
  });

  CHECK(runs == 1);
  CHECK(observed == doctest::Approx(0.f));
  CHECK_FALSE(writeAnimation.isRunning());

  {
    lambdaui::WithTransition transition{lambdaui::Transition::linear(10.f)};
    readAnimation = 1.f;
    CHECK(readAnimation.isRunning());
    CHECK(readAnimation.get() == doctest::Approx(0.f));

    trigger.set(1);
  }

  CHECK(runs == 2);
  CHECK(observed == doctest::Approx(0.f));
  CHECK_FALSE(writeAnimation.isRunning());
  CHECK(writeAnimation.get() == doctest::Approx(5.f));

  Signal<int> localTrigger(0);
  lambdaui::Animated<float> scopedWrite{0.f};
  Effect scopedEffect([&] {
    if (localTrigger.get() > 0) {
      lambdaui::WithTransition transition{lambdaui::Transition::linear(10.f)};
      scopedWrite = 8.f;
    }
  });

  localTrigger.set(1);

  CHECK(scopedWrite.isRunning());
  CHECK(scopedWrite.get() == doctest::Approx(0.f));
}
