#include <doctest/doctest.h>

#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Detail/RootHolder.hpp>
#include <Lambda/UI/Element.hpp>
#include <Lambda/UI/EnvironmentBinding.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/MountRoot.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/UI/Views/Grid.hpp>
#include <Lambda/UI/Views/HStack.hpp>
#include <Lambda/UI/Views/Rectangle.hpp>
#include <Lambda/UI/Views/ScrollView.hpp>
#include <Lambda/UI/Views/Text.hpp>
#include <Lambda/UI/Views/VStack.hpp>
#include <Lambda/UI/Views/ZStack.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

class MeasuringTextSystem final : public lambdaui::TextSystem {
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
    return {80.f, 16.f};
  }

  lambdaui::Size measure(std::string_view text, lambdaui::Font const&, lambdaui::Color const&, float,
                         lambdaui::TextLayoutOptions const&) override {
    return {std::max(24.f, static_cast<float>(text.size()) * 6.f), 16.f};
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

lambdaui::LayoutConstraints fixedConstraints(lambdaui::Size size) {
  return lambdaui::LayoutConstraints{
      .maxWidth = std::max(0.f, size.width),
      .maxHeight = std::max(0.f, size.height),
      .minWidth = std::max(0.f, size.width),
      .minHeight = std::max(0.f, size.height),
  };
}

struct ElementRoot {
  lambdaui::Element element;

  lambdaui::Element body() const {
    return element;
  }
};

struct ConstraintProbe {
  lambdaui::LayoutConstraints* seen = nullptr;

  lambdaui::Size measure(lambdaui::MeasureContext&, lambdaui::LayoutConstraints const& constraints,
                         lambdaui::LayoutHints const&, lambdaui::TextSystem&) const {
    if (seen) {
      *seen = constraints;
    }
    return {
        std::max(0.f, constraints.maxWidth),
        std::max(0.f, constraints.maxHeight),
    };
  }

  std::unique_ptr<lambdaui::scenegraph::SceneNode> mount(lambdaui::MountContext&) const {
    return nullptr;
  }
};

struct CountingLeaf {
  int* measures = nullptr;
  lambdaui::Size size{10.f, 10.f};

  lambdaui::Size measure(lambdaui::MeasureContext& ctx, lambdaui::LayoutConstraints const&,
                         lambdaui::LayoutHints const&, lambdaui::TextSystem&) const {
    if (measures) {
      ++*measures;
    }
    ctx.advanceChildSlot();
    return size;
  }

  std::unique_ptr<lambdaui::scenegraph::SceneNode> mount(lambdaui::MountContext&) const {
    return nullptr;
  }
};

struct WidthResponsiveLeaf {
  int* measures = nullptr;
  std::vector<lambdaui::ComponentKey>* keys = nullptr;

  lambdaui::Size measure(lambdaui::MeasureContext& ctx,
                         lambdaui::LayoutConstraints const& constraints,
                         lambdaui::LayoutHints const&, lambdaui::TextSystem&) const {
    if (measures) {
      ++*measures;
    }
    if (keys) {
      keys->push_back(ctx.currentElementKey());
    }
    ctx.advanceChildSlot();
    float const width = std::isfinite(constraints.maxWidth)
                            ? std::max(0.f, constraints.maxWidth)
                            : 10.f;
    return {width, width * 0.25f};
  }

  std::unique_ptr<lambdaui::scenegraph::SceneNode> mount(lambdaui::MountContext&) const {
    return nullptr;
  }
};

struct NodeSnapshot {
  lambdaui::Point position{};
  lambdaui::Size size{};
};

void collectSnapshots(lambdaui::scenegraph::SceneNode const& node,
                      std::vector<NodeSnapshot>& snapshots) {
  snapshots.push_back(NodeSnapshot{.position = node.position(), .size = node.size()});
  for (auto const& child : node.children()) {
    collectSnapshots(*child, snapshots);
  }
}

std::vector<NodeSnapshot> snapshotTree(lambdaui::scenegraph::SceneNode const& root) {
  std::vector<NodeSnapshot> snapshots;
  collectSnapshots(root, snapshots);
  return snapshots;
}

void checkSameSnapshots(std::vector<NodeSnapshot> const& before,
                        std::vector<NodeSnapshot> const& after) {
  REQUIRE(after.size() == before.size());
  for (std::size_t i = 0; i < before.size(); ++i) {
    CAPTURE(i);
    CHECK(after[i].position.x == doctest::Approx(before[i].position.x).epsilon(0.01));
    CHECK(after[i].position.y == doctest::Approx(before[i].position.y).epsilon(0.01));
    CHECK(after[i].size.width == doctest::Approx(before[i].size.width).epsilon(0.01));
    CHECK(after[i].size.height == doctest::Approx(before[i].size.height).epsilon(0.01));
  }
}

void checkRelayoutParity(lambdaui::Element element, lambdaui::Size viewport = {240.f, 180.f}) {
  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<ElementRoot>>(
          std::in_place, ElementRoot{std::move(element)}),
      textSystem,
      testEnvironment(),
      viewport,
  };

  root.mount(sceneGraph);
  std::vector<NodeSnapshot> const before = snapshotTree(sceneGraph.root());

  sceneGraph.root().relayout(fixedConstraints(viewport));

  checkSameSnapshots(before, snapshotTree(sceneGraph.root()));
}

lambdaui::Element box(float width, float height) {
  return lambdaui::Rectangle{}.size(width, height);
}

lambdaui::Size measureElement(lambdaui::Element element,
                              lambdaui::LayoutConstraints constraints,
                              lambdaui::LayoutHints hints = {}) {
  MeasuringTextSystem textSystem;
  lambdaui::MeasureContext ctx{textSystem, testEnvironment()};
  return element.measure(ctx, constraints, hints, textSystem);
}

lambdaui::Element nestedNonFlexHStack(int depth, int* measures) {
  if (depth <= 0) {
    return lambdaui::Element{CountingLeaf{.measures = measures}};
  }
  return lambdaui::Element{lambdaui::HStack{
      .children = lambdaui::children(
          nestedNonFlexHStack(depth - 1, measures),
          nestedNonFlexHStack(depth - 1, measures)),
  }};
}

struct RelayoutProbeFrame {
  lambdaui::Element child;
  int* relayouts = nullptr;

  lambdaui::Size measure(lambdaui::MeasureContext& ctx, lambdaui::LayoutConstraints const&,
                         lambdaui::LayoutHints const&, lambdaui::TextSystem&) const {
    ctx.advanceChildSlot();
    return {40.f, 30.f};
  }

  std::unique_ptr<lambdaui::scenegraph::SceneNode> mount(lambdaui::MountContext& ctx) const {
    auto group = std::make_unique<lambdaui::scenegraph::SceneNode>(
        lambdaui::Rect{0.f, 0.f, 40.f, 30.f});
    lambdaui::MountContext childCtx = ctx.childWithSharedScope(fixedConstraints({40.f, 30.f}), ctx.hints());
    auto childNode = child.mount(childCtx);
    lambdaui::scenegraph::SceneNode* rawChild = childNode.get();
    if (childNode) {
      group->appendChild(std::move(childNode));
    }
    auto* rawGroup = group.get();
    rawGroup->setLayoutConstraints(ctx.constraints());
    rawGroup->setRelayout([rawGroup, rawChild, relayouts = relayouts](
                              lambdaui::LayoutConstraints const&) {
      if (relayouts) {
        ++*relayouts;
      }
      if (rawChild) {
        rawChild->relayout(fixedConstraints({40.f, 30.f}));
      }
      rawGroup->setSize({40.f, 30.f});
    });
    return group;
  }
};

struct CollapsedMountedBox {
  static constexpr bool mountsWhenCollapsed = true;

  lambdaui::Size mountedSize{};

  lambdaui::Size measure(lambdaui::MeasureContext&, lambdaui::LayoutConstraints const&,
                         lambdaui::LayoutHints const&, lambdaui::TextSystem&) const {
    return {};
  }

  std::unique_ptr<lambdaui::scenegraph::SceneNode> mount(lambdaui::MountContext&) const {
    return std::make_unique<lambdaui::scenegraph::SceneNode>(
        lambdaui::Rect{0.f, 0.f, mountedSize.width, mountedSize.height});
  }
};

} // namespace

TEST_CASE("padding larger than available size clamps child constraints non-negative") {
  MeasuringTextSystem textSystem;
  lambdaui::MeasureContext ctx{textSystem, testEnvironment()};
  lambdaui::LayoutConstraints seen{};
  lambdaui::Element element = lambdaui::Element{ConstraintProbe{.seen = &seen}}
                                  .padding(lambdaui::EdgeInsets{
                                      .top = 20.f,
                                      .right = 24.f,
                                      .bottom = 20.f,
                                      .left = 24.f,
                                  });

  lambdaui::Size const measured = element.measure(
      ctx,
      lambdaui::LayoutConstraints{
          .maxWidth = 30.f,
          .maxHeight = 28.f,
          .minWidth = 0.f,
          .minHeight = 0.f,
      },
      {},
      textSystem);

  CHECK(seen.maxWidth == doctest::Approx(0.f));
  CHECK(seen.maxHeight == doctest::Approx(0.f));
  CHECK(seen.minWidth == doctest::Approx(0.f));
  CHECK(seen.minHeight == doctest::Approx(0.f));
  CHECK(measured.width >= 0.f);
  CHECK(measured.height >= 0.f);
}

TEST_CASE("HStack and VStack flex gating matches under loose finite main-axis caps") {
  auto makeHStack = [] {
    return lambdaui::Element{lambdaui::HStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };
  auto makeVStack = [] {
    return lambdaui::Element{lambdaui::VStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };

  lambdaui::Size const horizontal = measureElement(
      makeHStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = 100.f,
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 0.f,
          .minHeight = 0.f,
      });
  lambdaui::Size const vertical = measureElement(
      makeVStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = std::numeric_limits<float>::infinity(),
          .maxHeight = 100.f,
          .minWidth = 0.f,
          .minHeight = 0.f,
      });

  CHECK(horizontal.width == doctest::Approx(vertical.height));
  CHECK(horizontal.width == doctest::Approx(10.f));
}

TEST_CASE("HStack and VStack flex gating still fills tight finite main-axis constraints") {
  auto makeHStack = [] {
    return lambdaui::Element{lambdaui::HStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };
  auto makeVStack = [] {
    return lambdaui::Element{lambdaui::VStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };

  lambdaui::Size const horizontal = measureElement(
      makeHStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = 100.f,
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 100.f,
          .minHeight = 0.f,
      });
  lambdaui::Size const vertical = measureElement(
      makeVStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = std::numeric_limits<float>::infinity(),
          .maxHeight = 100.f,
          .minWidth = 0.f,
          .minHeight = 100.f,
      });

  CHECK(horizontal.width == doctest::Approx(vertical.height));
  CHECK(horizontal.width == doctest::Approx(100.f));
}

TEST_CASE("HStack and VStack flex gating stays natural under infinite main-axis constraints") {
  auto makeHStack = [] {
    return lambdaui::Element{lambdaui::HStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };
  auto makeVStack = [] {
    return lambdaui::Element{lambdaui::VStack{
        .children = lambdaui::children(box(10.f, 10.f).flex(1.f)),
    }};
  };

  lambdaui::Size const horizontal = measureElement(
      makeHStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = std::numeric_limits<float>::infinity(),
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 0.f,
          .minHeight = 0.f,
      });
  lambdaui::Size const vertical = measureElement(
      makeVStack(),
      lambdaui::LayoutConstraints{
          .maxWidth = std::numeric_limits<float>::infinity(),
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 0.f,
          .minHeight = 0.f,
      });

  CHECK(horizontal.width == doctest::Approx(vertical.height));
  CHECK(horizontal.width == doctest::Approx(10.f));
}

TEST_CASE("HStack measures non-flex children once") {
  int firstMeasures = 0;
  int secondMeasures = 0;
  int thirdMeasures = 0;

  (void)measureElement(
      lambdaui::Element{lambdaui::HStack{
          .children = lambdaui::children(
              lambdaui::Element{CountingLeaf{.measures = &firstMeasures}},
              lambdaui::Element{CountingLeaf{.measures = &secondMeasures}},
              lambdaui::Element{CountingLeaf{.measures = &thirdMeasures}}),
      }},
      lambdaui::LayoutConstraints{
          .maxWidth = 200.f,
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 200.f,
          .minHeight = 0.f,
      });

  CHECK(firstMeasures == 1);
  CHECK(secondMeasures == 1);
  CHECK(thirdMeasures == 1);
}

TEST_CASE("Nested non-flex HStacks measure leaves linearly") {
  int measures = 0;

  (void)measureElement(
      nestedNonFlexHStack(4, &measures),
      lambdaui::LayoutConstraints{
          .maxWidth = 500.f,
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 500.f,
          .minHeight = 0.f,
      });

  CHECK(measures == 16);
}

TEST_CASE("HStack remeasures children whose flex width changes") {
  int fixedMeasures = 0;
  int flexMeasures = 0;
  std::vector<lambdaui::ComponentKey> flexKeys;

  lambdaui::Size const measured = measureElement(
      lambdaui::Element{lambdaui::HStack{
          .spacing = 0.f,
          .children = lambdaui::children(
              lambdaui::Element{CountingLeaf{.measures = &fixedMeasures}},
              lambdaui::Element{WidthResponsiveLeaf{
                  .measures = &flexMeasures,
                  .keys = &flexKeys,
              }}.flex(1.f, 1.f, 0.f)),
      }},
      lambdaui::LayoutConstraints{
          .maxWidth = 100.f,
          .maxHeight = std::numeric_limits<float>::infinity(),
          .minWidth = 100.f,
          .minHeight = 0.f,
      });

  CHECK(fixedMeasures == 1);
  CHECK(flexMeasures == 2);
  CHECK(measured.height == doctest::Approx(22.5f));
  REQUIRE(flexKeys.size() == 2);
  CHECK(flexKeys[0] == flexKeys[1]);
}

TEST_CASE("stack, grid, and scroll mount geometry matches same-constraint relayout") {
  checkRelayoutParity(lambdaui::VStack{
      .spacing = 6.f,
      .alignment = lambdaui::Alignment::Center,
      .children = lambdaui::children(box(30.f, 12.f), box(54.f, 20.f), box(18.f, 10.f)),
  });

  checkRelayoutParity(lambdaui::HStack{
      .spacing = 7.f,
      .alignment = lambdaui::Alignment::Center,
      .children = lambdaui::children(box(20.f, 18.f), box(35.f, 12.f), box(22.f, 24.f)),
  });

  checkRelayoutParity(lambdaui::ZStack{
      .horizontalAlignment = lambdaui::Alignment::Center,
      .verticalAlignment = lambdaui::Alignment::Center,
      .children = lambdaui::children(box(80.f, 40.f), box(30.f, 16.f)),
  });

  checkRelayoutParity(lambdaui::Grid{
      .columns = 2,
      .horizontalSpacing = 5.f,
      .verticalSpacing = 9.f,
      .horizontalAlignment = lambdaui::Alignment::Center,
      .verticalAlignment = lambdaui::Alignment::Center,
      .children = lambdaui::children(box(42.f, 18.f), box(28.f, 22.f), box(34.f, 16.f)),
  });

  checkRelayoutParity(lambdaui::ScrollView{
      .axis = lambdaui::ScrollAxis::Vertical,
      .children = lambdaui::children(lambdaui::VStack{
          .spacing = 4.f,
          .alignment = lambdaui::Alignment::Stretch,
          .children = lambdaui::children(box(30.f, 24.f), box(40.f, 28.f), box(50.f, 32.f)),
      }),
  });

  checkRelayoutParity(lambdaui::VStack{
      .spacing = 10.f,
      .alignment = lambdaui::Alignment::Stretch,
      .children = lambdaui::children(
          lambdaui::HStack{
              .spacing = 3.f,
              .alignment = lambdaui::Alignment::Center,
              .children = lambdaui::children(box(24.f, 16.f), box(42.f, 20.f)),
          },
          lambdaui::ZStack{
              .horizontalAlignment = lambdaui::Alignment::End,
              .verticalAlignment = lambdaui::Alignment::Center,
              .children = lambdaui::children(box(60.f, 24.f), box(20.f, 10.f)),
          },
          lambdaui::Grid{
              .columns = 2,
              .children = lambdaui::children(box(20.f, 14.f), box(30.f, 18.f), box(26.f, 12.f)),
          }),
  });
}

TEST_CASE("mounted collapsed stack children keep active siblings in the same position on relayout") {
  checkRelayoutParity(lambdaui::VStack{
      .spacing = 5.f,
      .alignment = lambdaui::Alignment::Start,
      .children = lambdaui::children(
          box(16.f, 10.f),
          CollapsedMountedBox{.mountedSize = {12.f, 14.f}},
          box(20.f, 8.f)),
  });

  checkRelayoutParity(lambdaui::HStack{
      .spacing = 6.f,
      .alignment = lambdaui::Alignment::Start,
      .children = lambdaui::children(
          box(10.f, 16.f),
          CollapsedMountedBox{.mountedSize = {18.f, 12.f}},
          box(8.f, 20.f)),
  });
}

TEST_CASE("reactive text geometry matches forced relayout geometry") {
  lambdaui::Reactive::Signal<std::string> label{"short"};
  struct Root {
    lambdaui::Reactive::Signal<std::string> label;

    lambdaui::Element body() const {
      return lambdaui::Text{
          .text = [label = label] {
            return label.get();
          },
      };
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{label}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  label.set("a much longer reactive label");
  std::vector<NodeSnapshot> const afterSignal = snapshotTree(sceneGraph.root());

  sceneGraph.root().relayout(fixedConstraints({240.f, 180.f}));

  checkSameSnapshots(afterSignal, snapshotTree(sceneGraph.root()));
}

TEST_CASE("reactive text reflow pushes HStack siblings") {
  lambdaui::Reactive::Signal<std::string> label{"a"};
  struct Root {
    lambdaui::Reactive::Signal<std::string> label;

    lambdaui::Element body() const {
      return lambdaui::HStack{
          .spacing = 4.f,
          .alignment = lambdaui::Alignment::Center,
          .children = lambdaui::children(
              lambdaui::Text{
                  .text = [label = label] {
                    return label.get();
                  },
              },
              lambdaui::Text{.text = std::string{"fixed"}}),
      };
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{label}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 2);
  float const initialSecondX = sceneGraph.root().children()[1]->position().x;

  label.set("substantially wider");

  // Mirrors kTextContentChangesTriggerReflow.
  CHECK(sceneGraph.root().children()[1]->position().x > initialSecondX);
}

TEST_CASE("reactive text reflow stays scoped to the containing stack") {
  lambdaui::Reactive::Signal<std::string> label{"a"};
  int unrelatedRelayouts = 0;
  struct Root {
    lambdaui::Reactive::Signal<std::string> label;
    int* unrelatedRelayouts = nullptr;

    lambdaui::Element body() const {
      return lambdaui::ZStack{
          .horizontalAlignment = lambdaui::Alignment::Start,
          .verticalAlignment = lambdaui::Alignment::Start,
          .children = lambdaui::children(
              lambdaui::HStack{
                  .spacing = 4.f,
                  .alignment = lambdaui::Alignment::Center,
                  .children = lambdaui::children(
                      lambdaui::Text{
                          .text = [label = label] {
                            return label.get();
                          },
                      },
                      lambdaui::Text{.text = std::string{"fixed"}}),
              },
              RelayoutProbeFrame{
                  .child = lambdaui::Element{lambdaui::Rectangle{}}
                               .size(10.f, 10.f),
                  .relayouts = unrelatedRelayouts,
              }),
      };
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(
          std::in_place, Root{label, &unrelatedRelayouts}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 2);
  unrelatedRelayouts = 0;
  label.set("substantially wider");

  CHECK(unrelatedRelayouts == 0);
}

TEST_CASE("reactive padding modifier updates wrapper size, child origin, and sibling layout") {
  lambdaui::Reactive::Signal<float> pad{4.f};
  struct Root {
    lambdaui::Reactive::Signal<float> pad;

    lambdaui::Element body() const {
      return lambdaui::HStack{
          .spacing = 0.f,
          .alignment = lambdaui::Alignment::Start,
          .children = lambdaui::children(
              lambdaui::ZStack{
                  .children = lambdaui::children(lambdaui::Rectangle{}.size(20.f, 20.f)),
              }
                  .padding([pad = pad] { return pad.get(); }),
              lambdaui::Rectangle{}.size(10.f, 10.f)),
      };
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{pad}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 2);
  auto* paddedWrapper = sceneGraph.root().children()[0].get();
  REQUIRE(paddedWrapper->children().size() == 1);
  CHECK(paddedWrapper->size().width == doctest::Approx(28.f));
  CHECK(paddedWrapper->children()[0]->position().x == doctest::Approx(4.f));
  CHECK(sceneGraph.root().children()[1]->position().x == doctest::Approx(28.f));

  pad.set(12.f);

  CHECK(paddedWrapper->size().width == doctest::Approx(44.f));
  CHECK(paddedWrapper->children()[0]->position().x == doctest::Approx(12.f));
  CHECK(sceneGraph.root().children()[1]->position().x == doctest::Approx(44.f));
}

TEST_CASE("reactive width modifier relayouts inner child without subscribing to transform") {
  lambdaui::Reactive::Signal<float> boxWidth{60.f};
  lambdaui::Reactive::Signal<float> tx{0.f};
  int childRelayouts = 0;
  struct Root {
    lambdaui::Reactive::Signal<float> boxWidth;
    lambdaui::Reactive::Signal<float> tx;
    int* childRelayouts = nullptr;

    lambdaui::Element body() const {
      return lambdaui::Element{RelayoutProbeFrame{
          .child = lambdaui::Element{lambdaui::Rectangle{}}.size(10.f, 10.f),
          .relayouts = childRelayouts,
      }}
          .width([boxWidth = boxWidth] { return boxWidth.get(); })
          .translate([tx = tx] { return lambdaui::Vec2{tx.get(), 0.f}; });
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(
          std::in_place, Root{boxWidth, tx, &childRelayouts}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 1);
  childRelayouts = 0;

  tx.set(15.f);
  CHECK(childRelayouts == 0);

  boxWidth.set(120.f);
  CHECK(childRelayouts >= 1);
  CHECK(sceneGraph.root().size().width == doctest::Approx(120.f));
  CHECK(sceneGraph.root().children()[0]->layoutConstraints().maxWidth == doctest::Approx(120.f));
}

TEST_CASE("reactive Text respects updated constraints after resize") {
  class WrappingTextSystem final : public lambdaui::TextSystem {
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
      return {80.f, 16.f};
    }
    lambdaui::Size measure(std::string_view text, lambdaui::Font const&, lambdaui::Color const&,
                           float maxWidth, lambdaui::TextLayoutOptions const&) override {
      float const rawW = std::max(8.f, static_cast<float>(text.size()) * 8.f);
      if (maxWidth > 0.f && rawW > maxWidth) {
        int const lines = static_cast<int>(std::ceil(rawW / maxWidth));
        return {maxWidth, static_cast<float>(lines) * 16.f};
      }
      return {rawW, 16.f};
    }
    std::uint32_t resolveFontId(std::string_view, float, bool) override { return 0; }
    std::vector<std::uint8_t> rasterizeGlyph(std::uint32_t, std::uint32_t, float,
                                             std::uint32_t& w, std::uint32_t& h,
                                             lambdaui::Point& b) override {
      w = 0;
      h = 0;
      b = {};
      return {};
    }
  };

  lambdaui::Reactive::Signal<std::string> label{"short"};
  struct Root {
    lambdaui::Reactive::Signal<std::string> label;

    lambdaui::Element body() const {
      return lambdaui::VStack{
          .spacing = 0.f,
          .alignment = lambdaui::Alignment::Stretch,
          .children = lambdaui::children(
              lambdaui::Text{
                  .text = [label = label] { return label.get(); },
                  .wrapping = lambdaui::TextWrapping::Wrap,
              }),
      };
    }
  };

  WrappingTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{label}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{240.f, 180.f},
  };

  root.mount(sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 1);
  sceneGraph.root().relayout(fixedConstraints({80.f, 180.f}));
  float const narrowHeight = sceneGraph.root().children()[0]->size().height;
  CHECK(narrowHeight == doctest::Approx(16.f));

  // 20 characters at 8px/char = 160px -> wraps into 2 lines (32px) at width 80px,
  // whereas stale mount-time width 240px would produce 1 line (16px).
  label.set("12345678901234567890");
  CHECK(sceneGraph.root().children()[0]->size().width <= 80.1f);
  CHECK(sceneGraph.root().children()[0]->size().height == doctest::Approx(32.f));
}

TEST_CASE("Element::withComponent preserves existing modifiers and key") {
  lambdaui::Element original = lambdaui::Element{lambdaui::Text{.text = "hello"}}
                                   .padding(6.f)
                                   .key("row-1");
  lambdaui::Text updatedText = original.as<lambdaui::Text>();
  updatedText.horizontalAlignment = lambdaui::HorizontalAlignment::Trailing;
  lambdaui::Element replaced = std::move(original).withComponent(std::move(updatedText));

  REQUIRE(replaced.is<lambdaui::Text>());
  CHECK(replaced.as<lambdaui::Text>().horizontalAlignment ==
        lambdaui::HorizontalAlignment::Trailing);
  REQUIRE(replaced.explicitKey().has_value());
  CHECK(*replaced.explicitKey() == "row-1");
  REQUIRE(replaced.modifiers() != nullptr);
  CHECK(replaced.modifiers()->padding.evaluate().left == doctest::Approx(6.f));
}

TEST_CASE("transient probe relayout does not cause subsequent final relayout to skip") {
  lambdaui::scenegraph::SceneNode node{lambdaui::Rect{0.f, 0.f, 100.f, 50.f}};
  int calls = 0;
  node.setLayoutConstraints(fixedConstraints({100.f, 50.f}));
  node.setRelayout([&](lambdaui::LayoutConstraints const& c) {
    ++calls;
    node.setSize({std::isfinite(c.maxWidth) ? c.maxWidth : 200.f,
                  std::isfinite(c.maxHeight) ? c.maxHeight : 50.f});
  });

  // Initial stored relayout clears dirty bits.
  REQUIRE(node.relayout(fixedConstraints({100.f, 50.f}), true));
  CHECK(node.size().width == doctest::Approx(100.f));
  int const callsAfterInitial = calls;

  // Transient probe changes geometry to 200 without updating stored constraints.
  REQUIRE(node.relayout(lambdaui::LayoutConstraints{.maxWidth = 200.f, .maxHeight = 50.f}, false));
  CHECK(node.size().width == doctest::Approx(200.f));
  CHECK_FALSE(node.hasLayoutConstraints());

  // Final relayout back to the previous stored constraints (100x50) MUST NOT early-out.
  REQUIRE(node.relayout(fixedConstraints({100.f, 50.f}), true));
  CHECK(calls == callsAfterInitial + 2);
  CHECK(node.size().width == doctest::Approx(100.f));
  CHECK(node.hasLayoutConstraints());
}

TEST_CASE("reactive text inside nested flex card uses resized width after outer VStack resize") {
  lambdaui::Reactive::Signal<std::string> title{"a"};
  struct Root {
    lambdaui::Reactive::Signal<std::string> title;

    lambdaui::Element body() const {
      return lambdaui::VStack{
          .spacing = 4.f,
          .alignment = lambdaui::Alignment::Stretch,
          .children = lambdaui::children(
              lambdaui::HStack{
                  .spacing = 8.f,
                  .alignment = lambdaui::Alignment::Center,
                  .children = lambdaui::children(
                      lambdaui::Rectangle{}.size(20.f, 20.f),
                      lambdaui::VStack{
                          .spacing = 2.f,
                          .alignment = lambdaui::Alignment::Stretch,
                          .children = lambdaui::children(
                              lambdaui::Text{
                                  .text = [title = title] { return title.get(); },
                              }),
                      }.flex(1.f)),
              }),
      };
    }
  };

  MeasuringTextSystem textSystem;
  lambdaui::scenegraph::SceneGraph sceneGraph;
  lambdaui::MountRoot root{
      std::make_unique<lambdaui::TypedRootHolder<Root>>(std::in_place, Root{title}),
      textSystem,
      testEnvironment(),
      lambdaui::Size{300.f, 120.f},
  };

  root.mount(sceneGraph);
  // Resize window narrower from 300 -> 140.
  root.resize(lambdaui::Size{140.f, 120.f}, sceneGraph);
  REQUIRE(sceneGraph.root().children().size() == 1);
  auto* cardHStack = sceneGraph.root().children()[0].get();
  CHECK(cardHStack->size().width == doctest::Approx(140.f));
  REQUIRE(cardHStack->children().size() == 2);
  auto* innerVStack = cardHStack->children()[1].get();
  CHECK(innerVStack->size().width == doctest::Approx(112.f));

  // Reactive text update inside innerVStack must NOT revert innerVStack to stale mount width (272px).
  title.set("longer reactive title");
  CHECK(cardHStack->size().width == doctest::Approx(140.f));
  CHECK(innerVStack->size().width == doctest::Approx(112.f));
}
