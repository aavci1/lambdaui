#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/Reactive/SmallFn.hpp>
#include <Lambda/Reactive/Untrack.hpp>

#include <array>
#include <doctest/doctest.h>
#include <functional>
#include <stdexcept>

using namespace lambdaui::Reactive;

TEST_CASE("Reactive Signal reads writes and skips equal writes") {
  Signal<int> count(1);
  CHECK(count.get() == 1);
  count.set(2);
  CHECK(count.get() == 2);

  int effectRuns = 0;
  int observed = 0;
  Effect effect([&] {
    ++effectRuns;
    observed = count.get();
  });

  CHECK(effectRuns == 1);
  CHECK(observed == 2);

  count.set(2);
  CHECK(effectRuns == 1);

  count.set(3);
  CHECK(effectRuns == 2);
  CHECK(observed == 3);
}

TEST_CASE("Reactive untrack reads without subscribing") {
  Signal<int> count(3);
  int untracked = 0;
  Effect effect([&] {
    untracked = untrack([&] {
      return count.get();
    });
  });

  CHECK(untracked == 3);
  count.set(4);
  CHECK(untracked == 3);
}

TEST_CASE("Signal operator== compares handle identity") {
  Signal<int> a{42};
  Signal<int> b{42};
  Signal<int> c = a;

  CHECK(a == c);
  CHECK_FALSE(a == b);
}

TEST_CASE("Reactive SmallFn uses inline storage for small closures") {
  int captured = 7;
  SmallFn<int(int)> small([captured](int value) {
    return captured + value;
  });
  CHECK(small(5) == 12);
  CHECK_FALSE(small.usesHeapStorage());

  auto largeCapture = [payload = std::array<int, 16>{}](int value) {
    return payload[0] + value;
  };
  SmallFn<int(int)> large(largeCapture);
  CHECK(large(9) == 9);
  CHECK(large.usesHeapStorage());
}

TEST_CASE("Reactive SmallFn treats empty std::function as empty") {
  std::function<void(int)> empty;
  SmallFn<void(int)> fn(empty);
  CHECK_FALSE(fn);

  std::function<void(int)> movedEmpty;
  SmallFn<void(int)> moved(std::move(movedEmpty));
  CHECK_FALSE(moved);
}

namespace {

struct ThrowingInlineCallable {
  inline static bool throwOnCopy = false;
  inline static int live = 0;
  inline static int destroyed = 0;

  ThrowingInlineCallable() { ++live; }
  ThrowingInlineCallable(ThrowingInlineCallable const&) {
    if (throwOnCopy) {
      throw std::runtime_error("copy failed");
    }
    ++live;
  }
  ThrowingInlineCallable(ThrowingInlineCallable&&) noexcept { ++live; }
  ThrowingInlineCallable& operator=(ThrowingInlineCallable const&) = delete;
  ThrowingInlineCallable& operator=(ThrowingInlineCallable&&) = delete;
  ~ThrowingInlineCallable() {
    --live;
    ++destroyed;
  }
  void operator()() {}
};

struct ThrowingHeapCallable {
  inline static bool throwOnCopy = false;

  std::array<int, 16> payload{};

  ThrowingHeapCallable() = default;
  ThrowingHeapCallable(ThrowingHeapCallable const&) {
    if (throwOnCopy) {
      throw std::runtime_error("copy failed");
    }
  }
  ThrowingHeapCallable(ThrowingHeapCallable&&) noexcept = default;
  ThrowingHeapCallable& operator=(ThrowingHeapCallable const&) = delete;
  ThrowingHeapCallable& operator=(ThrowingHeapCallable&&) = delete;
  void operator()() {}
};

struct TrackedCallable {
  inline static int destroyed = 0;

  TrackedCallable() = default;
  TrackedCallable(TrackedCallable const&) = default;
  TrackedCallable(TrackedCallable&&) noexcept = default;
  TrackedCallable& operator=(TrackedCallable const&) = delete;
  TrackedCallable& operator=(TrackedCallable&&) = delete;
  ~TrackedCallable() { ++destroyed; }
  void operator()() {}
};

} // namespace

TEST_CASE("Reactive SmallFn copy leaves target empty when inline target copy throws") {
  ThrowingInlineCallable::throwOnCopy = false;
  ThrowingInlineCallable::live = 0;
  ThrowingInlineCallable::destroyed = 0;

  SmallFn<void()> source(ThrowingInlineCallable{});
  CHECK(ThrowingInlineCallable::live == 1);

  SmallFn<void()> target;
  ThrowingInlineCallable::throwOnCopy = true;
  CHECK_THROWS_AS(target = source, std::runtime_error);
  CHECK_FALSE(target);
  CHECK(ThrowingInlineCallable::live == 1);

  ThrowingInlineCallable::throwOnCopy = false;
}

TEST_CASE("Reactive SmallFn copy releases heap allocation when target copy throws") {
  ThrowingHeapCallable::throwOnCopy = false;
  SmallFn<void()> source(ThrowingHeapCallable{});
  CHECK(source.usesHeapStorage());

  SmallFn<void()> target;
  ThrowingHeapCallable::throwOnCopy = true;
  CHECK_THROWS_AS(target = source, std::runtime_error);
  CHECK_FALSE(target);

  ThrowingHeapCallable::throwOnCopy = false;
}

TEST_CASE("Reactive SmallFn copy assignment destroys old target once when source copy throws") {
  ThrowingInlineCallable::throwOnCopy = false;
  TrackedCallable::destroyed = 0;

  SmallFn<void()> source(ThrowingInlineCallable{});
  SmallFn<void()> target(TrackedCallable{});
  int const destroyedAfterConstruction = TrackedCallable::destroyed;

  ThrowingInlineCallable::throwOnCopy = true;
  CHECK_THROWS_AS(target = source, std::runtime_error);
  CHECK_FALSE(target);
  CHECK(TrackedCallable::destroyed == destroyedAfterConstruction + 1);

  ThrowingInlineCallable::throwOnCopy = false;
}
