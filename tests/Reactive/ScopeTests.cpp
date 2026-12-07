#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/UI/Hooks.hpp>

#include <doctest/doctest.h>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace lambdaui::Reactive;

TEST_CASE("Reactive Scope owns effects and cleanup callbacks") {
  Signal<int> source(0);
  int runs = 0;
  std::vector<int> cleanupOrder;

  Scope scope;
  withOwner(scope, [&] {
    onCleanup([&] {
      cleanupOrder.push_back(1);
    });
    onCleanup([&] {
      cleanupOrder.push_back(2);
    });
    Effect([&] {
      (void)source.get();
      ++runs;
    });
  });

  CHECK(runs == 1);
  source.set(1);
  CHECK(runs == 2);

  scope.dispose();
  CHECK(scope.disposed());
  REQUIRE(cleanupOrder.size() == 2);
  CHECK(cleanupOrder[0] == 2);
  CHECK(cleanupOrder[1] == 1);

  source.set(2);
  CHECK(runs == 2);
}

TEST_CASE("Reactive withOwner explicitly owns created signals") {
  Scope owner;
  Signal<int> ownedSignal = withOwner(owner, [] {
    return Signal<int>(42);
  });

  CHECK(ownedSignal.get() == 42);
  owner.dispose();
  CHECK(ownedSignal.disposed());
}

TEST_CASE("UI hook owner side tables are erased when scopes dispose") {
  for (int i = 0; i < 128; ++i) {
    Scope scope;
    Signal<bool> hover = withOwner(scope, [] {
      return lambdaui::useHover();
    });
    auto* state = scope.state();
    auto const* hookData = lambdaui::detail::findScopeHookData(state);
    REQUIRE(hookData != nullptr);
    REQUIRE(hookData->interactionSignals.has_value());

    hover.set(true);
    CHECK(hover.peek());
    scope.dispose();
    CHECK(lambdaui::detail::findScopeHookData(state) == nullptr);

    Scope freshScope;
    Signal<bool> freshHover = withOwner(freshScope, [] {
      return lambdaui::useHover();
    });
    CHECK_FALSE(freshHover.peek());
    freshScope.dispose();
  }
}

TEST_CASE("Scope dispose still disposes owned nodes and hookData when a cleanup throws") {
  Scope scope;
  Signal<bool> hover = withOwner(scope, [&] {
    onCleanup([] { throw std::runtime_error("cleanup boom"); });
    return lambdaui::useHover();
  });
  auto* state = scope.state();
  REQUIRE(lambdaui::detail::findScopeHookData(state) != nullptr);
  CHECK_THROWS_AS(scope.dispose(), std::runtime_error);
  CHECK(hover.disposed());
  CHECK(lambdaui::detail::findScopeHookData(state) == nullptr);
}

TEST_CASE("Throwing effect does not permanently stall sibling effects") {
  Signal<int> source(0);
  bool shouldThrow = false;
  int siblingRuns = 0;

  Scope scope;
  withOwner(scope, [&] {
    // Registered first -> placed after the second effect in LIFO subscriber propagation.
    Effect([&] {
      (void)source.get();
      ++siblingRuns;
    });
    Effect([&] {
      int v = source.get();
      if (shouldThrow && v == 1) {
        throw std::runtime_error("effect boom");
      }
    });
  });

  CHECK(siblingRuns == 1);
  shouldThrow = true;
  CHECK_THROWS_AS(source.set(1), std::runtime_error);
  CHECK(siblingRuns == 1);
  shouldThrow = false;
  source.set(2);
  CHECK(siblingRuns == 2);
}

TEST_CASE("LinkSlabPool handles cross-thread link deallocation safely") {
  auto scope = std::make_shared<Scope>();
  auto source = std::make_shared<Signal<int>>(0);
  withOwner(*scope, [&] {
    Effect([s = *source] { (void)s.get(); });
  });
  std::thread t([scope = std::move(scope), source = std::move(source)]() mutable {
    scope->dispose();
    scope.reset();
    source.reset();
  });
  t.join();
  CHECK(true);
}

TEST_CASE("SmallFn handles void return adaptation and null function pointers") {
  void (*nullFn)() = nullptr;
  SmallFn<void()> emptyFromNull(nullFn);
  CHECK_FALSE(static_cast<bool>(emptyFromNull));

  int counter = 0;
  SmallFn<void()> adapted([&]() -> int {
    ++counter;
    return 42;
  });
  REQUIRE(static_cast<bool>(adapted));
  adapted();
  CHECK(counter == 1);
}
