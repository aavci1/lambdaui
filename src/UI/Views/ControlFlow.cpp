#include <Lambda/UI/Views/ControlFlowDetail.hpp>

#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace lambdaui::detail {

namespace {

bool controlIsPositiveSize(Size size) noexcept {
  constexpr float epsilon = 0.01f;
  return size.width > epsilon && size.height > epsilon;
}

bool controlIsFixedAxis(float minValue, float maxValue) noexcept {
  constexpr float epsilon = 0.01f;
  return std::isfinite(maxValue) && std::abs(maxValue - minValue) <= epsilon;
}

bool controlClipsContents(scenegraph::SceneNode const& node) noexcept {
  return node.kind() == scenegraph::SceneNodeKind::Rect &&
         static_cast<scenegraph::RectNode const&>(node).clipsContents();
}

Size controlChildExtents(scenegraph::SceneNode const& parent) noexcept {
  Size extents{};
  for (auto const& child : parent.children()) {
    if (!child) {
      continue;
    }
    Point const position = child->position();
    Size const size = child->size();
    extents.width = std::max(extents.width, position.x + size.width);
    extents.height = std::max(extents.height, position.y + size.height);
  }
  return extents;
}

struct BranchHostState {
  Reactive::SmallFn<std::size_t()> selectBranch;
  Reactive::SmallFn<Element(std::size_t)> buildBranch;
  Size frameSize{};
  EnvironmentBinding environment;
  TextSystem& textSystem;
  LayoutConstraints constraints;
  LayoutHints hints;
  Reactive::SmallFn<void()> requestRedraw;
  std::optional<ComponentKey> parentInteractionScopeKey;
  std::optional<Size> assignedSlot;
  std::optional<std::size_t> activeBranch;
  std::shared_ptr<Reactive::Scope> branchScope;

  BranchHostState(Reactive::SmallFn<std::size_t()> selectBranchIn,
                  Reactive::SmallFn<Element(std::size_t)> buildBranchIn,
                  EnvironmentBinding environmentIn, TextSystem& textSystemIn,
                  LayoutConstraints constraintsIn, LayoutHints hintsIn,
                  Reactive::SmallFn<void()> requestRedrawIn,
                  std::optional<ComponentKey> parentInteractionScopeKeyIn)
      : selectBranch(std::move(selectBranchIn))
      , buildBranch(std::move(buildBranchIn))
      , environment(std::move(environmentIn))
      , textSystem(textSystemIn)
      , constraints(constraintsIn)
      , hints(hintsIn)
      , requestRedraw(std::move(requestRedrawIn))
      , parentInteractionScopeKey(std::move(parentInteractionScopeKeyIn)) {}

  ~BranchHostState() { disposeBranch(); }

  void disposeBranch() {
    if (branchScope) {
      branchScope->dispose();
      branchScope.reset();
    }
    activeBranch.reset();
  }

  std::unique_ptr<scenegraph::SceneNode> mountBranch(std::size_t branch) {
    return Reactive::untrack([&] {
      LayoutConstraints const branchConstraints =
          assignedSlot ? controlFixedConstraints(*assignedSlot) : constraints;
      branchScope = std::make_shared<Reactive::Scope>();
      return Reactive::withOwner(*branchScope, [&] {
        MeasureContext factoryMeasureContext{textSystem, environment};
        MountContext factoryMountContext{*branchScope, textSystem, factoryMeasureContext,
                                         branchConstraints, hints, requestRedraw, environment};
        std::optional<Element> element;
        Size measured{};
        {
          CurrentMountContextScope const currentMountContext{factoryMountContext};
          ScopedInteractionScopeKey const parentScope{parentInteractionScopeKey};
          HookInteractionSignalScope const branchInteractionScope{*branchScope};
          element.emplace(buildBranch(branch));
          measured = controlMeasureElement(*element, environment, textSystem, branchConstraints, hints);
        }
        ScopedInteractionScopeKey const parentScope{parentInteractionScopeKey};
        return controlMountElement(*element, *branchScope, environment, textSystem,
                                   controlFixedConstraints(measured), hints, requestRedraw);
      });
    });
  }

  void reconcile(scenegraph::SceneNode& group) {
    std::size_t const nextBranch = selectBranch();
    if (activeBranch && *activeBranch == nextBranch) {
      return;
    }

    Size const oldSize = group.size();
    disposeBranch();
    (void)group.releaseChildren();
    activeBranch = nextBranch;

    if (auto node = mountBranch(nextBranch)) {
      std::vector<std::unique_ptr<scenegraph::SceneNode>> children;
      children.push_back(std::move(node));
      group.replaceChildren(std::move(children));
    }
    controlRelayoutSingleChildInSlot(group, assignedSlot);
    frameSize = assignedSlot.value_or(controlAssignedSize(constraints));
    controlLayoutSingle(group, frameSize);
    controlPropagateLayoutChange(group, oldSize);
    if (requestRedraw) {
      requestRedraw();
    }
  }

  void relayout(scenegraph::SceneNode& group, LayoutConstraints const& nextConstraints) {
    if (scenegraph::detail::isTransientRelayout()) {
      assignedSlot = controlAssignedSlot(nextConstraints);
    } else {
      constraints = nextConstraints;
      assignedSlot.reset();
    }
    frameSize = controlAssignedSize(nextConstraints);
    auto children = group.children();
    if (!children.empty() && children.front()) {
      (void)children.front()->relayout(nextConstraints);
      children.front()->setLayoutConstraints(nextConstraints);
    }
    controlLayoutSingle(group, frameSize);
  }
};

} // namespace

float controlFiniteOrZero(float value) noexcept {
  return std::isfinite(value) ? std::max(0.f, value) : 0.f;
}

Size controlAssignedSize(LayoutConstraints const& constraints) noexcept {
  Size size{};
  size.width = std::isfinite(constraints.maxWidth)
      ? std::max(constraints.minWidth, constraints.maxWidth)
      : std::max(0.f, constraints.minWidth);
  size.height = std::isfinite(constraints.maxHeight)
      ? std::max(constraints.minHeight, constraints.maxHeight)
      : std::max(0.f, constraints.minHeight);
  return size;
}

LayoutConstraints controlFixedConstraints(Size size) noexcept {
  return LayoutConstraints{
      .maxWidth = std::max(0.f, size.width),
      .maxHeight = std::max(0.f, size.height),
      .minWidth = std::max(0.f, size.width),
      .minHeight = std::max(0.f, size.height),
  };
}

std::optional<Size> controlAssignedSlot(LayoutConstraints const& constraints) noexcept {
  if (!controlIsFixedAxis(constraints.minWidth, constraints.maxWidth) ||
      !controlIsFixedAxis(constraints.minHeight, constraints.maxHeight)) {
    return std::nullopt;
  }
  Size const size = controlAssignedSize(constraints);
  if (!controlIsPositiveSize(size)) {
    return std::nullopt;
  }
  return size;
}

void controlRelayoutSingleChildInSlot(scenegraph::SceneNode& group,
                                      std::optional<Size> const& assignedSlot) {
  if (!assignedSlot) {
    return;
  }
  auto children = group.children();
  if (!children.empty() && children.front()) {
    (void)children.front()->relayout(controlFixedConstraints(*assignedSlot), false);
  }
}

Size controlMeasureElement(Element const& element, EnvironmentBinding const& environment,
                           TextSystem& textSystem, LayoutConstraints const& constraints,
                           LayoutHints const& hints) {
  MeasureContext measureContext{textSystem, environment};
  measureContext.pushConstraints(constraints, hints);
  Size const measured = element.measure(measureContext, constraints, hints, textSystem);
  measureContext.popConstraints();
  return measured;
}

std::unique_ptr<scenegraph::SceneNode> controlMountElement(
    Element const& element, Reactive::Scope& owner, EnvironmentBinding const& environment,
    TextSystem& textSystem, LayoutConstraints const& constraints, LayoutHints const& hints,
    Reactive::SmallFn<void()> const& requestRedraw) {
  MeasureContext measureContext{textSystem, environment};
  MountContext mountContext{owner, textSystem, measureContext, constraints,
                            hints, requestRedraw, environment};
  return Reactive::withOwner(owner, [&] {
    CurrentMountContextScope const currentMountContext{mountContext};
    HookInteractionSignalScope const interactionScope{owner};
    return element.mount(mountContext);
  });
}

void controlLayoutVertical(scenegraph::SceneNode& group, Size frameSize, float spacing) {
  float y = 0.f;
  float width = frameSize.width;
  auto children = group.children();
  for (std::size_t i = 0; i < children.size(); ++i) {
    auto& child = children[i];
    child->setPosition(Point{0.f, y});
    Size const childSize = child->size();
    width = std::max(width, childSize.width);
    y += childSize.height;
    if (i + 1 < children.size()) {
      y += spacing;
    }
  }
  group.setSize(Size{controlFiniteOrZero(width), controlFiniteOrZero(std::max(frameSize.height, y))});
}

void controlLayoutHorizontal(scenegraph::SceneNode& group, Size frameSize, float spacing) {
  float x = 0.f;
  float height = frameSize.height;
  auto children = group.children();
  for (std::size_t i = 0; i < children.size(); ++i) {
    auto& child = children[i];
    child->setPosition(Point{x, 0.f});
    Size const childSize = child->size();
    height = std::max(height, childSize.height);
    x += childSize.width;
    if (i + 1 < children.size()) {
      x += spacing;
    }
  }
  group.setSize(Size{controlFiniteOrZero(std::max(frameSize.width, x)), controlFiniteOrZero(height)});
}

void controlLayoutSingle(scenegraph::SceneNode& group, Size frameSize) {
  Size size = frameSize;
  auto children = group.children();
  if (!children.empty()) {
    Size const childSize = children.front()->size();
    size.width = std::max(size.width, childSize.width);
    size.height = std::max(size.height, childSize.height);
  }
  group.setSize(Size{controlFiniteOrZero(size.width), controlFiniteOrZero(size.height)});
}

void controlLayoutOverlay(scenegraph::SceneNode& group, Size frameSize) {
  Size const extents = controlChildExtents(group);
  group.setSize(Size{controlFiniteOrZero(std::max(frameSize.width, extents.width)),
                     controlFiniteOrZero(std::max(frameSize.height, extents.height))});
}

Size controlStackExtents(scenegraph::SceneNode const& parent,
                         scenegraph::LayoutFlow flow) noexcept {
  constexpr float epsilon = 0.01f;
  Size extents{};
  for (auto const& child : parent.children()) {
    if (!child) {
      continue;
    }
    Point const position = child->position();
    Size const size = child->size();
    if (flow == scenegraph::LayoutFlow::VerticalStack) {
      extents.width = std::max(extents.width, position.x + size.width);
      if (size.height > epsilon) {
        extents.height = std::max(extents.height, position.y + size.height);
      }
    } else if (flow == scenegraph::LayoutFlow::HorizontalStack) {
      if (size.width > epsilon) {
        extents.width = std::max(extents.width, position.x + size.width);
      }
      extents.height = std::max(extents.height, position.y + size.height);
    }
  }
  return extents;
}

void controlPropagateLayoutChange(scenegraph::SceneNode& node, Size oldSize) {
  constexpr float epsilon = 0.01f;
  scenegraph::SceneNode* child = &node;
  Size childOldSize = oldSize;
  Size childNewSize = child->size();

  while (scenegraph::SceneNode* parent = child->parent()) {
    if (controlClipsContents(*parent)) {
      for (scenegraph::SceneNode* owner = parent; owner; owner = owner->parent()) {
        owner->invalidateSubtreeLayout();
        if (owner->relayoutStoredConstraints()) {
          break;
        }
      }
      break;
    }

    Size const parentOldSize = parent->size();
    Point const childPosition = child->position();
    Size parentNewSize = parentOldSize;

    switch (parent->layoutFlow()) {
    case scenegraph::LayoutFlow::VerticalStack: {
      float delta = childNewSize.height - childOldSize.height;
      if (childOldSize.height <= epsilon && childNewSize.height > epsilon) {
        delta += parent->layoutSpacing();
      } else if (childOldSize.height > epsilon && childNewSize.height <= epsilon) {
        delta -= parent->layoutSpacing();
      }
      if (std::abs(delta) > epsilon) {
        bool afterChild = false;
        for (auto& sibling : parent->children()) {
          if (sibling.get() == child) {
            afterChild = true;
            continue;
          }
          if (afterChild && sibling->position().y >= childPosition.y - epsilon) {
            Point position = sibling->position();
            position.y += delta;
            sibling->setPosition(position);
          }
        }
      }
      Size const extents = controlStackExtents(*parent, parent->layoutFlow());
      parentNewSize.width = std::max(parentNewSize.width, extents.width);
      parentNewSize.height = extents.height;
      break;
    }
    case scenegraph::LayoutFlow::HorizontalStack: {
      float delta = childNewSize.width - childOldSize.width;
      if (childOldSize.width <= epsilon && childNewSize.width > epsilon) {
        delta += parent->layoutSpacing();
      } else if (childOldSize.width > epsilon && childNewSize.width <= epsilon) {
        delta -= parent->layoutSpacing();
      }
      if (std::abs(delta) > epsilon) {
        bool afterChild = false;
        for (auto& sibling : parent->children()) {
          if (sibling.get() == child) {
            afterChild = true;
            continue;
          }
          if (afterChild && sibling->position().x >= childPosition.x - epsilon) {
            Point position = sibling->position();
            position.x += delta;
            sibling->setPosition(position);
          }
        }
      }
      Size const extents = controlStackExtents(*parent, parent->layoutFlow());
      parentNewSize.width = extents.width;
      parentNewSize.height = std::max(parentNewSize.height, extents.height);
      break;
    }
    case scenegraph::LayoutFlow::None: {
      float const trailingRight =
          std::max(0.f, parentOldSize.width - (childPosition.x + childOldSize.width));
      float const trailingBottom =
          std::max(0.f, parentOldSize.height - (childPosition.y + childOldSize.height));
      Size const extents = controlChildExtents(*parent);
      parentNewSize.width =
          std::max(extents.width, childPosition.x + childNewSize.width + trailingRight);
      parentNewSize.height =
          std::max(extents.height, childPosition.y + childNewSize.height + trailingBottom);
      break;
    }
    }

    if (!parent->parent()) {
      break;
    }
    parent->setSize(Size{controlFiniteOrZero(parentNewSize.width),
                         controlFiniteOrZero(parentNewSize.height)});
    child = parent;
    childOldSize = parentOldSize;
    childNewSize = parent->size();
  }
}

Size controlMeasureBranch(MeasureContext& ctx, LayoutConstraints const& constraints,
                          LayoutHints const& hints, TextSystem& textSystem,
                          Reactive::SmallFn<Element()> const& buildActive) {
  ctx.advanceChildSlot();
  EnvironmentBinding const environment = ctx.environmentBinding();
  Reactive::Scope measureScope;
  return Reactive::untrack([&] {
    return Reactive::withOwner(measureScope, [&] {
      Element element = buildActive();
      return controlMeasureElement(element, environment, textSystem, constraints, hints);
    });
  });
}

std::unique_ptr<scenegraph::SceneNode> controlMountBranch(
    MountContext& ctx,
    Reactive::SmallFn<std::size_t()> selectBranch,
    Reactive::SmallFn<Element(std::size_t)> buildBranch) {
  auto group = std::make_unique<scenegraph::SceneNode>(Rect{});
  auto controlScope = std::make_shared<Reactive::Scope>();

  auto state = std::make_shared<BranchHostState>(
      std::move(selectBranch), std::move(buildBranch), ctx.environmentBinding(),
      ctx.textSystem(), ctx.constraints(), ctx.hints(), ctx.redrawCallback(),
      currentInteractionScopeKeyCopy());
  ctx.owner().onCleanup([controlScope, state] {
    state->disposeBranch();
    controlScope->dispose();
  });

  scenegraph::SceneNode* rawGroup = group.get();
  rawGroup->setLayoutConstraints(ctx.constraints());
  rawGroup->setRelayout([state, rawGroup](LayoutConstraints const& constraints) {
    state->relayout(*rawGroup, constraints);
  });
  Reactive::withOwner(*controlScope, [state, rawGroup] {
    Reactive::Effect([state, rawGroup] {
      state->reconcile(*rawGroup);
    });
  });

  return group;
}

LayoutConstraints forRowConstraints(LayoutConstraints outer, ForLayout layout) noexcept {
  outer.minWidth = 0.f;
  outer.minHeight = 0.f;
  if (layout == ForLayout::VerticalStack) {
    outer.maxHeight = std::numeric_limits<float>::infinity();
  } else if (layout == ForLayout::HorizontalStack) {
    outer.maxWidth = std::numeric_limits<float>::infinity();
  }
  return outer;
}

LayoutHints forRowHints(ForLayoutConfig const& cfg) noexcept {
  LayoutHints hints{};
  if (cfg.layout == ForLayout::HorizontalStack) {
    hints.hStackCrossAlign = cfg.alignment;
  } else {
    hints.vStackCrossAlign = cfg.alignment;
  }
  return hints;
}

Size forClampSize(Size size, LayoutConstraints const& outer) noexcept {
  size.width = std::max(size.width, outer.minWidth);
  size.height = std::max(size.height, outer.minHeight);
  if (std::isfinite(outer.maxWidth)) {
    size.width = std::min(size.width, outer.maxWidth);
  }
  if (std::isfinite(outer.maxHeight)) {
    size.height = std::min(size.height, outer.maxHeight);
  }
  return size;
}

bool forConstraintsEqual(LayoutConstraints const& lhs, LayoutConstraints const& rhs) noexcept {
  return lhs.maxWidth == rhs.maxWidth &&
         lhs.maxHeight == rhs.maxHeight &&
         lhs.minWidth == rhs.minWidth &&
         lhs.minHeight == rhs.minHeight;
}

bool forHintsEqual(LayoutHints const& lhs, LayoutHints const& rhs) noexcept {
  return lhs.hStackCrossAlign == rhs.hStackCrossAlign &&
         lhs.vStackCrossAlign == rhs.vStackCrossAlign &&
         lhs.zStackHorizontalAlign == rhs.zStackHorizontalAlign &&
         lhs.zStackVerticalAlign == rhs.zStackVerticalAlign;
}

void forApplyGroupLayout(scenegraph::SceneNode& group, ForLayoutConfig const& cfg) {
  if (cfg.layout == ForLayout::Overlay) {
    controlLayoutOverlay(group, Size{});
  } else if (cfg.layout == ForLayout::HorizontalStack) {
    controlLayoutHorizontal(group, Size{}, cfg.spacing);
  } else {
    controlLayoutVertical(group, Size{}, cfg.spacing);
  }
}

Size forMeasuredStackSize(std::span<ForRowData const* const> rows, ForLayoutConfig const& cfg,
                          LayoutConstraints const& outerConstraints) {
  Size size{};
  if (cfg.layout == ForLayout::Overlay) {
    for (ForRowData const* row : rows) {
      float x = 0.f;
      float y = 0.f;
      if (ElementModifiers const* mods = row->element.modifiers()) {
        x = mods->positionX.evaluate();
        y = mods->positionY.evaluate();
      }
      size.width = std::max(size.width, x + row->cachedSize.width);
      size.height = std::max(size.height, y + row->cachedSize.height);
    }
    return forClampSize(size, outerConstraints);
  }
  if (cfg.layout == ForLayout::HorizontalStack) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      size.width += rows[i]->cachedSize.width;
      size.height = std::max(size.height, rows[i]->cachedSize.height);
      if (i + 1 < rows.size()) {
        size.width += cfg.spacing;
      }
    }
    return forClampSize(size, outerConstraints);
  }
  for (std::size_t i = 0; i < rows.size(); ++i) {
    size.width = std::max(size.width, rows[i]->cachedSize.width);
    size.height += rows[i]->cachedSize.height;
    if (i + 1 < rows.size()) {
      size.height += cfg.spacing;
    }
  }
  return forClampSize(size, outerConstraints);
}

void forEnsureMeasured(ForRowData& row, EnvironmentBinding const& environment,
                       TextSystem& textSystem, LayoutConstraints const& childConstraints,
                       LayoutHints const& childHints,
                       std::optional<ComponentKey> const& parentInteractionScopeKey) {
  if (row.hasCachedSize &&
      forConstraintsEqual(row.cachedConstraints, childConstraints) &&
      forHintsEqual(row.cachedHints, childHints)) {
    return;
  }
  ScopedInteractionScopeKey const parentScope{parentInteractionScopeKey};
  HookInteractionSignalScope const rowInteractionScope{*row.scope};
  row.cachedSize = controlMeasureElement(row.element, environment, textSystem,
                                         childConstraints, childHints);
  row.cachedConstraints = childConstraints;
  row.cachedHints = childHints;
  row.hasCachedSize = true;
}

std::unique_ptr<scenegraph::SceneNode> forMountRowNode(
    ForRowData& row, EnvironmentBinding const& environment, TextSystem& textSystem,
    LayoutConstraints const& outerConstraints, LayoutHints const& childHints,
    ForLayout layout, Reactive::SmallFn<void()> const& requestRedraw,
    std::optional<ComponentKey> const& parentInteractionScopeKey) {
  if (!row.hasCachedSize) {
    forEnsureMeasured(row, environment, textSystem,
                      forRowConstraints(outerConstraints, layout), childHints,
                      parentInteractionScopeKey);
  }
  ScopedInteractionScopeKey const parentScope{parentInteractionScopeKey};
  return controlMountElement(row.element, *row.scope, environment, textSystem,
                             controlFixedConstraints(row.cachedSize), childHints, requestRedraw);
}

void forRelayoutMountedRow(ForRowData& row, scenegraph::SceneNode& node,
                           LayoutConstraints const& childConstraints,
                           LayoutHints const& childHints) {
  (void)node.relayout(childConstraints);
  row.cachedSize = node.size();
  row.cachedConstraints = childConstraints;
  row.cachedHints = childHints;
  row.hasCachedSize = true;
}

} // namespace lambdaui::detail
