#include <doctest/doctest.h>

#include <Lambda/UI/Detail/RootHolder.hpp>
#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountRoot.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/UI/Views/For.hpp>
#include <Lambda/UI/Views/Rectangle.hpp>
#include <Lambda/UI/Views/VStack.hpp>

#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace lambdaui::tests {

struct CountingKey {
  int value = 0;
  inline static std::size_t equalityComparisons = 0;

  friend bool operator==(CountingKey const& lhs, CountingKey const& rhs) {
    ++equalityComparisons;
    return lhs.value == rhs.value;
  }
};

} // namespace lambdaui::tests

namespace std {

template<>
struct hash<lambdaui::tests::CountingKey> {
  std::size_t operator()(lambdaui::tests::CountingKey key) const noexcept {
    return std::hash<int>{}(key.value);
  }
};

} // namespace std

namespace {

class FakeTextSystem final : public lambdaui::TextSystem {
public:
  std::shared_ptr<lambdaui::TextLayout const>
  layout(lambdaui::AttributedString const&, float, lambdaui::TextLayoutOptions const&) override {
    return std::make_shared<lambdaui::TextLayout>();
  }

  std::shared_ptr<lambdaui::TextLayout const>
  layout(std::string_view, lambdaui::Font const&, lambdaui::Color const&, float,
         lambdaui::TextLayoutOptions const&) override {
    return std::make_shared<lambdaui::TextLayout>();
  }

  lambdaui::Size measure(lambdaui::AttributedString const&, float,
                     lambdaui::TextLayoutOptions const&) override {
    return {0.f, 0.f};
  }

  lambdaui::Size measure(std::string_view, lambdaui::Font const&, lambdaui::Color const&, float,
                     lambdaui::TextLayoutOptions const&) override {
    return {0.f, 0.f};
  }

  std::uint32_t resolveFontId(std::string_view, float, bool) override { return 0; }

  std::vector<std::uint8_t> rasterizeGlyph(std::uint32_t, std::uint32_t, float,
                                           std::uint32_t& outWidth,
                                           std::uint32_t& outHeight,
                                           lambdaui::Point& outBearing) override {
    outWidth = 0;
    outHeight = 0;
    outBearing = {};
    return {};
  }
};

lambdaui::EnvironmentBinding testEnvironment() {
  return lambdaui::EnvironmentBinding{}.withValue<lambdaui::ThemeKey>(lambdaui::Theme::light());
}

lambdaui::scenegraph::SceneNode const& rootGroup(lambdaui::scenegraph::SceneGraph const& sceneGraph) {
  REQUIRE(sceneGraph.root().kind() == lambdaui::scenegraph::SceneNodeKind::Group);
  return sceneGraph.root();
}

} // namespace

TEST_CASE("For preserves row scopes and scene nodes across reorder") {
  struct Root {
    lambdaui::Reactive::Signal<std::vector<int>> items;
    int* created = nullptr;
    int* disposed = nullptr;

    lambdaui::Element body() const {
      return lambdaui::For(
          items,
          [](int value) { return value; },
          [created = created, disposed = disposed](int value,
                                                   lambdaui::Reactive::Signal<std::size_t> index) {
            auto local = lambdaui::useState(value * 10);
            (void)local;
            ++*created;
            lambdaui::Reactive::onCleanup([disposed] {
              ++*disposed;
            });

            lambdaui::Reactive::Bindable<float> width{[index] {
              return 20.f + static_cast<float>(index.get());
            }};
            return lambdaui::Element{lambdaui::Rectangle{}}
                .size(std::move(width), 8.f)
                .fill(lambdaui::Colors::blue);
          },
          2.f);
    }
  };

  int created = 0;
  int disposed = 0;
  lambdaui::Reactive::Signal<std::vector<int>> items{{1, 2, 3}};
  FakeTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{items, &created, &disposed}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };

  root.mount(sceneGraph);

  auto const& initial = rootGroup(sceneGraph);
  REQUIRE(initial.children().size() == 3);
  CHECK(created == 3);
  CHECK(disposed == 0);
  auto* first = initial.children()[0].get();
  auto* second = initial.children()[1].get();
  auto* third = initial.children()[2].get();

  items.set({3, 2, 1});

  auto const& reordered = rootGroup(sceneGraph);
  REQUIRE(reordered.children().size() == 3);
  CHECK(created == 3);
  CHECK(disposed == 0);
  CHECK(reordered.children()[0].get() == third);
  CHECK(reordered.children()[1].get() == second);
  CHECK(reordered.children()[2].get() == first);
  CHECK(reordered.children()[0]->size().width == doctest::Approx(20.f));
  CHECK(reordered.children()[1]->size().width == doctest::Approx(21.f));
  CHECK(reordered.children()[2]->size().width == doctest::Approx(22.f));

  items.set({3, 1});

  auto const& removed = rootGroup(sceneGraph);
  REQUIRE(removed.children().size() == 2);
  CHECK(created == 3);
  CHECK(disposed == 1);
  CHECK(removed.children()[0].get() == third);
  CHECK(removed.children()[1].get() == first);

  items.set({4, 5});

  auto const& replaced = rootGroup(sceneGraph);
  REQUIRE(replaced.children().size() == 2);
  CHECK(created == 5);
  CHECK(disposed == 3);

  root.unmount(sceneGraph);
  CHECK(disposed == 5);
}

TEST_CASE("For duplicate keys retain encounter-order row pairing") {
  struct Item {
    int key = 0;
    int value = 0;

    bool operator==(Item const&) const = default;
  };

  struct Root {
    lambdaui::Reactive::Signal<std::vector<Item>> items;

    lambdaui::Element body() const {
      return lambdaui::For(
          items,
          [](Item const& item) { return item.key; },
          [](Item const&) {
            return lambdaui::Element{lambdaui::Rectangle{}}
                .size(20.f, 8.f)
                .fill(lambdaui::Colors::blue);
          });
    }
  };

  lambdaui::Reactive::Signal<std::vector<Item>> items{{{1, 10}, {1, 20}, {2, 30}}};
  FakeTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{items}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };

  root.mount(sceneGraph);

  auto const& initial = rootGroup(sceneGraph);
  REQUIRE(initial.children().size() == 3);
  auto* firstDuplicate = initial.children()[0].get();
  auto* secondDuplicate = initial.children()[1].get();
  auto* unique = initial.children()[2].get();

  items.set({{1, 20}, {1, 10}, {2, 30}});

  auto const& reordered = rootGroup(sceneGraph);
  REQUIRE(reordered.children().size() == 3);
  CHECK(reordered.children()[0].get() == firstDuplicate);
  CHECK(reordered.children()[1].get() == secondDuplicate);
  CHECK(reordered.children()[2].get() == unique);
}

TEST_CASE("For keyed reconciliation performs linear key comparisons") {
  constexpr std::size_t kCount = 1024;

  struct Root {
    lambdaui::Reactive::Signal<std::vector<int>> items;

    lambdaui::Element body() const {
      return lambdaui::For(
          items,
          [](int value) {
            return lambdaui::tests::CountingKey{.value = value};
          },
          [](int) {
            return lambdaui::Element{lambdaui::Rectangle{}}
                .size(20.f, 8.f)
                .fill(lambdaui::Colors::blue);
          });
    }
  };

  std::vector<int> initialItems;
  initialItems.reserve(kCount);
  for (std::size_t i = 0; i < kCount; ++i) {
    initialItems.push_back(static_cast<int>(i));
  }

  lambdaui::Reactive::Signal<std::vector<int>> items{initialItems};
  FakeTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{items}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };
  root.mount(sceneGraph);

  std::vector<int> prepended;
  prepended.reserve(kCount + 1);
  prepended.push_back(-1);
  prepended.insert(prepended.end(), initialItems.begin(), initialItems.end());

  lambdaui::tests::CountingKey::equalityComparisons = 0;
#if LAMBDAUI_PROFILE_REACTIVE
  lambdaui::detail::debugResetForMatcherLookupCount();
#endif
  items.set(prepended);

  CHECK(lambdaui::tests::CountingKey::equalityComparisons <= 4 * kCount);
#if LAMBDAUI_PROFILE_REACTIVE
  CHECK(lambdaui::detail::debugForMatcherLookupCount() <= 4 * kCount);
#endif
}

TEST_CASE("For clears partial row state when row construction throws") {
  struct Root {
    lambdaui::Reactive::Signal<std::vector<int>> items;
    bool* throwOnOne = nullptr;

    lambdaui::Element body() const {
      return lambdaui::For(
          items,
          [](int value) { return value; },
          [throwOnOne = throwOnOne](int value) {
            if (throwOnOne && *throwOnOne && value == 1) {
              throw std::runtime_error("row failed");
            }
            return lambdaui::Element{lambdaui::Rectangle{}}
                .size(20.f, 8.f)
                .fill(lambdaui::Colors::blue);
          });
    }
  };

  bool throwOnOne = true;
  lambdaui::Reactive::Signal<std::vector<int>> items{{}};
  FakeTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(
          std::in_place, Root{items, &throwOnOne}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };

  root.mount(sceneGraph);
  CHECK(rootGroup(sceneGraph).children().empty());

  CHECK_THROWS_AS(items.set({1}), std::runtime_error);
  CHECK(rootGroup(sceneGraph).children().empty());

  throwOnOne = false;
  items.set({1, 2});

  auto const& rebuilt = rootGroup(sceneGraph);
  REQUIRE(rebuilt.children().size() == 2);

  root.unmount(sceneGraph);
}

TEST_CASE("For empty stack child stays mounted and lays out inserted rows") {
  struct Root {
    lambdaui::Reactive::Signal<std::vector<int>> items;

    lambdaui::Element body() const {
      return lambdaui::VStack{
          .spacing = 12.f,
          .children = lambdaui::children(
              lambdaui::Element{lambdaui::Rectangle{}}
                  .size(20.f, 10.f)
                  .fill(lambdaui::Colors::red),
              lambdaui::For(
                  items,
                  [](int value) { return value; },
                  [](int) {
                    return lambdaui::Element{lambdaui::Rectangle{}}
                        .size(20.f, 8.f)
                        .fill(lambdaui::Colors::blue);
                  }),
              lambdaui::Element{lambdaui::Rectangle{}}
                  .size(20.f, 10.f)
                  .fill(lambdaui::Colors::green)),
      };
    }
  };

  lambdaui::Reactive::Signal<std::vector<int>> items{{}};
  FakeTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{items}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };

  root.mount(sceneGraph);

  auto const& hidden = rootGroup(sceneGraph);
  REQUIRE(hidden.children().size() == 3);
  CHECK(hidden.children()[1]->size().height == doctest::Approx(0.f));
  CHECK(hidden.children()[2]->position().y == doctest::Approx(22.f));

  items.set({7});

  auto const& shown = rootGroup(sceneGraph);
  REQUIRE(shown.children().size() == 3);
  CHECK(shown.children()[1]->position().y == doctest::Approx(22.f));
  CHECK(shown.children()[1]->size().height == doctest::Approx(8.f));
  CHECK(shown.children()[2]->position().y == doctest::Approx(42.f));
}

TEST_CASE("For measures retained rows without rebuilding factory output") {
  struct Root {
    lambdaui::Reactive::Signal<std::vector<int>> items;
    int* factoryCalls = nullptr;

    lambdaui::Element body() const {
      return lambdaui::VStack{
          .spacing = 12.f,
          .children = lambdaui::children(
              lambdaui::Element{lambdaui::Rectangle{}}
                  .size(20.f, 10.f)
                  .fill(lambdaui::Colors::red),
              lambdaui::For(
                  items,
                  [](int value) { return value; },
                  [factoryCalls = factoryCalls](int) {
                    ++*factoryCalls;
                    return lambdaui::Element{lambdaui::Rectangle{}}
                        .size(20.f, 8.f)
                        .fill(lambdaui::Colors::blue);
                  },
                  2.f),
              lambdaui::Element{lambdaui::Rectangle{}}
                  .size(20.f, 10.f)
                  .fill(lambdaui::Colors::green)),
      };
    }
  };

  int factoryCalls = 0;
  int measureOnlyFactoryCalls = 0;
  lambdaui::Reactive::Signal<std::vector<int>> items{{1, 2}};
  FakeTextSystem textSystem;

  {
    auto measuredOnly = lambdaui::For(
        items,
        [](int value) { return value; },
        [&measureOnlyFactoryCalls](int) {
          ++measureOnlyFactoryCalls;
          return lambdaui::Element{lambdaui::Rectangle{}}
              .size(20.f, 8.f)
              .fill(lambdaui::Colors::blue);
        },
        2.f);
    lambdaui::MeasureContext measureContext{textSystem, testEnvironment()};
    lambdaui::LayoutConstraints constraints{
        .maxWidth = 240.f,
        .maxHeight = 160.f,
        .minWidth = 0.f,
        .minHeight = 0.f,
    };
    measureContext.pushConstraints(constraints);
    CHECK(measuredOnly.measure(measureContext, constraints, {}, textSystem).height == doctest::Approx(18.f));
    CHECK(measureOnlyFactoryCalls == 2);
    CHECK(measuredOnly.measure(measureContext, constraints, {}, textSystem).height == doctest::Approx(18.f));
    measureContext.popConstraints();
  }
  CHECK(measureOnlyFactoryCalls == 2);

  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(
          std::in_place, Root{items, &factoryCalls}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 160.f},
  };

  root.mount(sceneGraph);

  auto const& mounted = rootGroup(sceneGraph);
  REQUIRE(mounted.children().size() == 3);
  CHECK(factoryCalls == 2);
  CHECK(mounted.children()[1]->position().y == doctest::Approx(22.f));
  CHECK(mounted.children()[1]->size().height == doctest::Approx(18.f));
  CHECK(mounted.children()[2]->position().y == doctest::Approx(52.f));

  root.resize(lambdaui::Size{260.f, 180.f}, sceneGraph);

  auto const& resized = rootGroup(sceneGraph);
  REQUIRE(resized.children().size() == 3);
  CHECK(factoryCalls == 2);
  CHECK(resized.children()[1]->position().y == doctest::Approx(22.f));
  CHECK(resized.children()[1]->size().height == doctest::Approx(18.f));
  CHECK(resized.children()[2]->position().y == doctest::Approx(52.f));
}
