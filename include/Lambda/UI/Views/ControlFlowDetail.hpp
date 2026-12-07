#pragma once

#include <Lambda/Layout/Alignment.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/Reactive/SmallFn.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Detail/MountPosition.hpp>
#include <Lambda/UI/Element.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace lambdaui {

enum class ForLayout {
  VerticalStack,
  HorizontalStack,
  Overlay,
};

namespace detail {

float controlFiniteOrZero(float value) noexcept;
Size controlAssignedSize(LayoutConstraints const& constraints) noexcept;
LayoutConstraints controlFixedConstraints(Size size) noexcept;
std::optional<Size> controlAssignedSlot(LayoutConstraints const& constraints) noexcept;
void controlRelayoutSingleChildInSlot(scenegraph::SceneNode& group,
                                      std::optional<Size> const& assignedSlot);
Size controlMeasureElement(Element const& element, EnvironmentBinding const& environment,
                           TextSystem& textSystem, LayoutConstraints const& constraints,
                           LayoutHints const& hints);
std::unique_ptr<scenegraph::SceneNode> controlMountElement(
    Element const& element, Reactive::Scope& owner, EnvironmentBinding const& environment,
    TextSystem& textSystem, LayoutConstraints const& constraints, LayoutHints const& hints,
    Reactive::SmallFn<void()> const& requestRedraw);
void controlLayoutVertical(scenegraph::SceneNode& group, Size frameSize, float spacing);
void controlLayoutHorizontal(scenegraph::SceneNode& group, Size frameSize, float spacing);
void controlLayoutSingle(scenegraph::SceneNode& group, Size frameSize);
void controlLayoutOverlay(scenegraph::SceneNode& group, Size frameSize);
Size controlStackExtents(scenegraph::SceneNode const& parent, scenegraph::LayoutFlow flow) noexcept;
void controlPropagateLayoutChange(scenegraph::SceneNode& node, Size oldSize);

/// Compiled shared state machine for reactive single-branch control flow (`Show`, `Switch`).
Size controlMeasureBranch(MeasureContext& ctx, LayoutConstraints const& constraints,
                          LayoutHints const& hints, TextSystem& textSystem,
                          Reactive::SmallFn<Element()> const& buildActive);

std::unique_ptr<scenegraph::SceneNode> controlMountBranch(
    MountContext& ctx,
    Reactive::SmallFn<std::size_t()> selectBranch,
    Reactive::SmallFn<Element(std::size_t)> buildBranch);

/// Compiled type-independent helpers for keyed list control flow (`For`).
struct ForRowData {
  std::shared_ptr<Reactive::Scope> scope;
  Element element;
  Size cachedSize{};
  LayoutConstraints cachedConstraints{};
  LayoutHints cachedHints{};
  bool hasCachedSize = false;

  ForRowData(std::shared_ptr<Reactive::Scope> scopeIn, Element elementIn)
      : scope(std::move(scopeIn))
      , element(std::move(elementIn)) {}

  ForRowData(ForRowData&&) noexcept = default;
  ForRowData& operator=(ForRowData&&) noexcept = default;
  ForRowData(ForRowData const&) = delete;
  ForRowData& operator=(ForRowData const&) = delete;
};

struct ForLayoutConfig {
  float spacing = 0.f;
  Alignment alignment = Alignment::Start;
  ForLayout layout = ForLayout::VerticalStack;
};

LayoutConstraints forRowConstraints(LayoutConstraints outer, ForLayout layout) noexcept;
LayoutHints forRowHints(ForLayoutConfig const& cfg) noexcept;
Size forClampSize(Size size, LayoutConstraints const& outer) noexcept;
bool forConstraintsEqual(LayoutConstraints const& lhs, LayoutConstraints const& rhs) noexcept;
bool forHintsEqual(LayoutHints const& lhs, LayoutHints const& rhs) noexcept;
void forApplyGroupLayout(scenegraph::SceneNode& group, ForLayoutConfig const& cfg);
Size forMeasuredStackSize(std::span<ForRowData const* const> rows, ForLayoutConfig const& cfg,
                          LayoutConstraints const& outerConstraints);
void forEnsureMeasured(ForRowData& row, EnvironmentBinding const& environment,
                       TextSystem& textSystem, LayoutConstraints const& childConstraints,
                       LayoutHints const& childHints,
                       std::optional<ComponentKey> const& parentInteractionScopeKey);
std::unique_ptr<scenegraph::SceneNode> forMountRowNode(
    ForRowData& row, EnvironmentBinding const& environment, TextSystem& textSystem,
    LayoutConstraints const& outerConstraints, LayoutHints const& childHints,
    ForLayout layout, Reactive::SmallFn<void()> const& requestRedraw,
    std::optional<ComponentKey> const& parentInteractionScopeKey);
void forRelayoutMountedRow(ForRowData& row, scenegraph::SceneNode& node,
                           LayoutConstraints const& childConstraints,
                           LayoutHints const& childHints);

template<typename Factory>
Element invokeElementFactory(Factory& factory) {
  auto result = std::invoke(factory);
  return Element{std::move(result)};
}

template<typename Factory, typename T>
Element invokeForFactory(Factory& factory, T const& item,
                         Reactive::Signal<std::size_t> const& index) {
  if constexpr (std::is_invocable_v<Factory&, T const&, Reactive::Signal<std::size_t>>) {
    auto result = std::invoke(factory, item, index);
    return Element{std::move(result)};
  } else {
    static_assert(std::is_invocable_v<Factory&, T const&>,
                  "For row factory must accept (T const&) or (T const&, Signal<size_t>).");
    auto result = std::invoke(factory, item);
    return Element{std::move(result)};
  }
}

template<typename Condition>
bool readCondition(Condition& condition) {
  if constexpr (std::is_invocable_v<Condition&>) {
    return static_cast<bool>(std::invoke(condition));
  } else {
    return static_cast<bool>(condition);
  }
}

template<typename Selector>
auto readSelector(Selector& selector) {
  if constexpr (std::is_invocable_v<Selector&>) {
    return std::invoke(selector);
  } else {
    return selector;
  }
}

} // namespace detail
} // namespace lambdaui
