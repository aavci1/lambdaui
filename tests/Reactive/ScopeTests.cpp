#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/UI/Hooks.hpp>

#include <doctest/doctest.h>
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
    REQUIRE(lambdaui::detail::ownerInteractionSignals().find(state) !=
            lambdaui::detail::ownerInteractionSignals().end());

    hover.set(true);
    CHECK(hover.peek());
    scope.dispose();
    CHECK(lambdaui::detail::ownerInteractionSignals().find(state) ==
          lambdaui::detail::ownerInteractionSignals().end());

    Scope freshScope;
    Signal<bool> freshHover = withOwner(freshScope, [] {
      return lambdaui::useHover();
    });
    CHECK_FALSE(freshHover.peek());
    freshScope.dispose();
  }
}
