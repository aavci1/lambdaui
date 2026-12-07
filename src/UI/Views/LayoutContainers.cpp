#include <Lambda/UI/Views/HStack.hpp>
#include <Lambda/UI/Views/VStack.hpp>
#include <Lambda/UI/Views/ZStack.hpp>

#include <Lambda/Detail/SmallVector.hpp>
#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Detail/MountPosition.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/Views/ControlFlowDetail.hpp>
#include <Lambda/UI/Views/Text.hpp>

#include "Layout/Algorithms/StackLayout.hpp"
#include "Layout/LayoutHelpers.hpp"
#include "UI/ViewLayout/ContainerScope.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace lambdaui {

namespace {

template <typename T>
using StackBuf = detail::SmallVector<T, 16>;

bool positiveFinite(float value) noexcept {
  return std::isfinite(value) && value > 0.f;
}

float finiteOrZero(float value) noexcept {
  return std::isfinite(value) ? std::max(0.f, value) : 0.f;
}

float finiteSpan(float value) noexcept {
  return positiveFinite(value) ? value : 0.f;
}

bool sameLayoutScalar(float a, float b) noexcept {
  if (a == b) {
    return true;
  }
  if (!std::isfinite(a) || !std::isfinite(b)) {
    return false;
  }
  return std::fabs(a - b) <= 0.01f;
}

bool sameLayoutConstraints(LayoutConstraints const& a, LayoutConstraints const& b) noexcept {
  return sameLayoutScalar(a.maxWidth, b.maxWidth) &&
         sameLayoutScalar(a.maxHeight, b.maxHeight) &&
         sameLayoutScalar(a.minWidth, b.minWidth) &&
         sameLayoutScalar(a.minHeight, b.minHeight);
}

bool axisStretches(std::optional<Alignment> const& alignment) noexcept {
  return alignment.has_value() && *alignment == Alignment::Stretch;
}

bool finiteWidthIsAssigned(LayoutHints const& hints) noexcept {
  return !hints.zStackHorizontalAlign.has_value() || axisStretches(hints.zStackHorizontalAlign);
}

bool fixedFiniteWidth(LayoutConstraints const& constraints) noexcept {
  return positiveFinite(constraints.maxWidth) && constraints.minWidth >= constraints.maxWidth - 1e-4f;
}

bool fixedFiniteHeight(LayoutConstraints const& constraints) noexcept {
  return positiveFinite(constraints.maxHeight) && constraints.minHeight >= constraints.maxHeight - 1e-4f;
}

bool finiteHeightIsConstrained(LayoutConstraints const& constraints, LayoutHints const& hints) noexcept {
  return axisStretches(hints.zStackVerticalAlign) ||
         (!hints.zStackVerticalAlign.has_value() && fixedFiniteHeight(constraints));
}

bool mainAxisExtentIsDefinite(layout::StackAxis axis,
                              LayoutConstraints const& constraints,
                              LayoutHints const& hints,
                              bool hasAssignedWidth,
                              bool hasAssignedHeight) noexcept {
  bool const frameAssigned = axis == layout::StackAxis::Horizontal
                                 ? hasAssignedWidth
                                 : hasAssignedHeight;
  bool const tightFinite = axis == layout::StackAxis::Horizontal
                               ? fixedFiniteWidth(constraints)
                               : fixedFiniteHeight(constraints);
  bool const zStackStretch = axis == layout::StackAxis::Horizontal
                                 ? axisStretches(hints.zStackHorizontalAlign)
                                 : axisStretches(hints.zStackVerticalAlign);
  return frameAssigned || tightFinite || zStackStretch;
}

LayoutConstraints stackChildConstraints(LayoutConstraints constraints) noexcept {
  constraints.minWidth = 0.f;
  constraints.minHeight = 0.f;
  return constraints;
}

LayoutConstraints fixedConstraints(Size size) noexcept {
  return LayoutConstraints{
      .maxWidth = std::max(0.f, size.width),
      .maxHeight = std::max(0.f, size.height),
      .minWidth = std::max(0.f, size.width),
      .minHeight = std::max(0.f, size.height),
  };
}

Size measureChild(Element const& child, MeasureContext& ctx, LayoutConstraints constraints,
                  LayoutHints hints, TextSystem& textSystem,
                  bool hasAssignedWidth = false, bool hasAssignedHeight = false) {
  ctx.pushConstraints(constraints, hints, hasAssignedWidth, hasAssignedHeight);
  Size const size = child.measure(ctx, constraints, hints, textSystem);
  ctx.popConstraints();
  return size;
}

void relayoutToFixedSizeIfNeeded(scenegraph::SceneNode& node, Size const& size) {
  LayoutConstraints const constraints = fixedConstraints(size);
  Size const currentSize = node.size();
  if (sameLayoutScalar(currentSize.width, size.width) &&
      sameLayoutScalar(currentSize.height, size.height) &&
      !node.isSubtreeLayoutDirty()) {
    node.setLayoutConstraints(constraints);
    return;
  }
  (void)node.relayout(constraints, true);
  node.setLayoutConstraints(constraints);
}

struct MountedLayoutChild {
  scenegraph::SceneNode* node = nullptr;
  Point layoutOrigin{};
  float flexGrow = 0.f;
  float flexShrink = 0.f;
  std::optional<float> flexBasis;
  float minMainSize = 0.f;
  bool mountsWhenCollapsed = false;
  bool fillsStack = false;
  bool hasIntrinsicCache = false;
  std::uint32_t cachedLayoutRevision = 0;
  LayoutConstraints cachedIntrinsicConstraints{};
  Size cachedIntrinsicSize{};
};

Size measureMountedChildIntrinsic(MountedLayoutChild& child, LayoutConstraints const& constraints) {
  if (!child.node) {
    return Size{};
  }
  std::uint32_t const revision = child.node->layoutRevision();
  if (child.hasIntrinsicCache && child.cachedLayoutRevision == revision &&
      sameLayoutConstraints(child.cachedIntrinsicConstraints, constraints)) {
    return child.cachedIntrinsicSize;
  }
  (void)child.node->relayout(constraints, false);
  Size const measured = child.node->size();
  child.hasIntrinsicCache = true;
  child.cachedLayoutRevision = child.node->layoutRevision();
  child.cachedIntrinsicConstraints = constraints;
  child.cachedIntrinsicSize = measured;
  return measured;
}

void setMountedLayoutPosition(MountedLayoutChild& child, Point origin) {
  if (!child.node) {
    return;
  }
  Point const current = child.node->position();
  Vec2 const localOffset{current.x - child.layoutOrigin.x, current.y - child.layoutOrigin.y};
  child.node->setPosition(Point{origin.x + localOffset.x, origin.y + localOffset.y});
  child.layoutOrigin = origin;
}

bool isCollapsedChild(Size size, float flexGrow, std::optional<float> const& flexBasis,
                      float minMainSize) noexcept {
  return size.width <= layout::kFlexEpsilon &&
         size.height <= layout::kFlexEpsilon &&
         flexGrow <= layout::kFlexEpsilon &&
         !flexBasis.has_value() &&
         minMainSize <= layout::kFlexEpsilon;
}

bool collapsedStackChild(Element const& child, Size size) {
  return isCollapsedChild(size, child.flexGrow(), child.flexBasis(), child.minMainSize());
}

bool collapsedMountedChild(MountedLayoutChild const& child, Size size) noexcept {
  return isCollapsedChild(size, child.flexGrow, child.flexBasis, child.minMainSize);
}

StackBuf<std::size_t> activeStackIndices(std::vector<Element> const& children,
                                         std::span<Size const> sizes) {
  StackBuf<std::size_t> indices;
  indices.reserve(children.size());
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (!collapsedStackChild(children[i], sizes[i])) {
      indices.push_back(i);
    }
  }
  return indices;
}

StackBuf<std::size_t> activeMountedIndices(std::vector<MountedLayoutChild> const& children,
                                           std::span<Size const> sizes) {
  StackBuf<std::size_t> indices;
  indices.reserve(children.size());
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (!collapsedMountedChild(children[i], sizes[i])) {
      indices.push_back(i);
    }
  }
  return indices;
}

StackBuf<Size> sizesForIndices(std::span<Size const> sizes,
                               std::span<std::size_t const> indices) {
  StackBuf<Size> active;
  active.reserve(indices.size());
  for (std::size_t const index : indices) {
    active.push_back(sizes[index]);
  }
  return active;
}

StackBuf<layout::StackMainAxisChild> stackChildrenForAxis(std::vector<Element> const& children,
                                                          std::span<Size const> sizes,
                                                          std::span<std::size_t const> indices,
                                                          layout::StackAxis axis) {
  StackBuf<layout::StackMainAxisChild> stackChildren;
  stackChildren.reserve(indices.size());
  for (std::size_t const i : indices) {
    float const naturalMainSize = axis == layout::StackAxis::Vertical ? sizes[i].height : sizes[i].width;
    stackChildren.push_back(layout::StackMainAxisChild{
        .naturalMainSize = naturalMainSize,
        .flexBasis = children[i].flexBasis(),
        .minMainSize = children[i].minMainSize(),
        .flexGrow = children[i].flexGrow(),
        .flexShrink = children[i].flexShrink(),
    });
  }
  return stackChildren;
}

StackBuf<layout::StackMainAxisChild>
stackMountedChildrenForAxis(std::vector<MountedLayoutChild> const& children,
                            std::span<Size const> sizes,
                            std::span<std::size_t const> indices,
                            layout::StackAxis axis) {
  StackBuf<layout::StackMainAxisChild> stackChildren;
  stackChildren.reserve(indices.size());
  for (std::size_t const i : indices) {
    float const naturalMainSize = axis == layout::StackAxis::Vertical ? sizes[i].height : sizes[i].width;
    stackChildren.push_back(layout::StackMainAxisChild{
        .naturalMainSize = naturalMainSize,
        .flexBasis = children[i].flexBasis,
        .minMainSize = children[i].minMainSize,
        .flexGrow = children[i].flexGrow,
        .flexShrink = children[i].flexShrink,
    });
  }
  return stackChildren;
}

struct StackGeometry {
  layout::StackLayoutResult stackLayout;
  /// Index into `stackLayout.slots`, or -1 if collapsed. Empty when all children are active (1:1 mapping).
  StackBuf<std::int32_t> slotIndexByChild;

  layout::StackSlot const* slotForChild(std::size_t childIndex) const noexcept {
    if (slotIndexByChild.empty()) {
      return childIndex < stackLayout.slots.size() ? &stackLayout.slots[childIndex] : nullptr;
    }
    std::int32_t const idx = slotIndexByChild[childIndex];
    return idx >= 0 ? &stackLayout.slots[static_cast<std::size_t>(idx)] : nullptr;
  }
};

StackGeometry completeStackGeometry(std::size_t childCount,
                                    std::span<std::size_t const> activeIndices,
                                    std::span<Size const> activeSizes,
                                    layout::StackMainAxisLayout const& mainLayout,
                                    layout::StackAxis axis,
                                    Alignment alignment,
                                    float assignedCrossSize,
                                    bool crossSizeConstrained) {
  layout::StackLayoutResult stackLayout =
      layout::layoutStack(axis, alignment, activeSizes,
                          std::span<float const>{mainLayout.mainSizes.data(), mainLayout.mainSizes.size()},
                          mainLayout.itemSpacing, mainLayout.containerMainSize,
                          mainLayout.startOffset, assignedCrossSize, crossSizeConstrained);
  StackBuf<std::int32_t> slotIndexByChild;
  if (activeIndices.size() != childCount) {
    slotIndexByChild.reserve(childCount);
    for (std::size_t i = 0; i < childCount; ++i) {
      slotIndexByChild.push_back(-1);
    }
    for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
      slotIndexByChild[activeIndices[layoutIndex]] = static_cast<std::int32_t>(layoutIndex);
    }
  }
  return StackGeometry{
      .stackLayout = std::move(stackLayout),
      .slotIndexByChild = std::move(slotIndexByChild),
  };
}

float stackMainSize(layout::StackAxis axis, Size size) noexcept {
  return axis == layout::StackAxis::Vertical ? size.height : size.width;
}

Point stackActiveOrigin(layout::StackAxis axis, Point slotOrigin, Point collapsedOrigin) noexcept {
  if (axis == layout::StackAxis::Vertical) {
    return Point{slotOrigin.x, std::max(slotOrigin.y, collapsedOrigin.y)};
  }
  return Point{std::max(slotOrigin.x, collapsedOrigin.x), slotOrigin.y};
}

Point advanceStackOrigin(layout::StackAxis axis, Point origin, Size size, float spacing) noexcept {
  if (axis == layout::StackAxis::Vertical) {
    return Point{origin.x, origin.y + size.height + spacing};
  }
  return Point{origin.x + size.width + spacing, origin.y};
}

void applyMountedStackGeometry(scenegraph::SceneNode& group,
                               std::vector<MountedLayoutChild>& mountedChildren,
                               std::span<Size const> sizes,
                               StackGeometry const& geometry,
                               scenegraph::LayoutFlow flow,
                               layout::StackAxis axis,
                               float spacing) {
  Point nextCollapsedOrigin{};
  for (std::size_t childIndex = 0; childIndex < mountedChildren.size(); ++childIndex) {
    MountedLayoutChild& child = mountedChildren[childIndex];
    layout::StackSlot const* slot = geometry.slotForChild(childIndex);
    bool const active = slot != nullptr;
    if (active && child.node) {
      Point const layoutOrigin = stackActiveOrigin(axis, slot->origin, nextCollapsedOrigin);
      relayoutToFixedSizeIfNeeded(*child.node, slot->assignedSize);
      setMountedLayoutPosition(child, layoutOrigin);
      nextCollapsedOrigin = advanceStackOrigin(axis, layoutOrigin, slot->assignedSize, spacing);
    } else if (!collapsedMountedChild(child, sizes[childIndex]) || child.mountsWhenCollapsed) {
      setMountedLayoutPosition(child, nextCollapsedOrigin);
      Size const mountedSize = child.node ? child.node->size() : Size{};
      if (stackMainSize(axis, mountedSize) > layout::kFlexEpsilon) {
        nextCollapsedOrigin = advanceStackOrigin(axis, nextCollapsedOrigin, mountedSize, spacing);
      }
    }
  }

  Size const mountedExtents = detail::controlStackExtents(group, flow);
  group.setSize(Size{
      finiteOrZero(std::max(geometry.stackLayout.containerSize.width, mountedExtents.width)),
      finiteOrZero(std::max(geometry.stackLayout.containerSize.height, mountedExtents.height)),
  });
}

void mountStackChildren(scenegraph::SceneNode& group,
                        std::vector<Element> const& children,
                        std::span<Size const> sizes,
                        StackGeometry const& geometry,
                        MountContext& ctx,
                        LayoutConstraints const& childConstraints,
                        LayoutHints const& childHints,
                        bool childAssignedWidth,
                        bool childAssignedHeight,
                        scenegraph::LayoutFlow flow,
                        layout::StackAxis axis,
                        float spacing,
                        std::vector<MountedLayoutChild>& mountedChildren) {
  group.setLayoutFlow(flow);
  group.setLayoutSpacing(spacing);
  mountedChildren.reserve(children.size());

  Point nextCollapsedOrigin{};
  for (std::size_t childIndex = 0; childIndex < children.size(); ++childIndex) {
    Element const& child = children[childIndex];
    layout::StackSlot const* slot = geometry.slotForChild(childIndex);
    bool const active = slot != nullptr;
    if (!active && collapsedStackChild(child, sizes[childIndex]) && !child.mountsWhenCollapsed()) {
      continue;
    }

    ctx.measureContext().setChildIndex(childIndex);
    MountContext childCtx = ctx.childWithSharedScope(
        childConstraints, childHints, childAssignedWidth, childAssignedHeight);
    auto node = child.mount(childCtx);
    Size mountedSize = active ? slot->assignedSize : Size{};
    Point const layoutOrigin =
        active ? stackActiveOrigin(axis, slot->origin, nextCollapsedOrigin) : nextCollapsedOrigin;
    if (node) {
      Size const intrinsicSize = node->size();
      if (active) {
        relayoutToFixedSizeIfNeeded(*node, slot->assignedSize);
      }
      detail::setLayoutPosition(*node, layoutOrigin);
      mountedSize = node->size();
      mountedChildren.push_back(MountedLayoutChild{
          .node = node.get(),
          .layoutOrigin = layoutOrigin,
          .flexGrow = child.flexGrow(),
          .flexShrink = child.flexShrink(),
          .flexBasis = child.flexBasis(),
          .minMainSize = child.minMainSize(),
          .mountsWhenCollapsed = child.mountsWhenCollapsed(),
          .fillsStack = child.is<Text>() || child.flexGrow() > 0.f,
          .hasIntrinsicCache = true,
          .cachedLayoutRevision = node->layoutRevision(),
          .cachedIntrinsicConstraints = childConstraints,
          .cachedIntrinsicSize = intrinsicSize,
      });
      group.appendChild(std::move(node));
    }
    if (active) {
      nextCollapsedOrigin = advanceStackOrigin(axis, layoutOrigin, slot->assignedSize, spacing);
    } else if (stackMainSize(axis, mountedSize) > layout::kFlexEpsilon) {
      nextCollapsedOrigin = advanceStackOrigin(axis, nextCollapsedOrigin, mountedSize, spacing);
    }
  }

  Size const mountedExtents = detail::controlStackExtents(group, flow);
  Size const initialGroupSize = group.size();
  group.setSize(Size{
      finiteOrZero(std::max(initialGroupSize.width, mountedExtents.width)),
      finiteOrZero(std::max(initialGroupSize.height, mountedExtents.height)),
  });
}

void layoutMountedVStack(scenegraph::SceneNode& group,
                         std::vector<MountedLayoutChild>& mountedChildren,
                         float spacing,
                         Alignment alignment,
                         JustifyContent justifyContent,
                         LayoutHints const& hints,
                         LayoutConstraints const& constraints,
                         bool hasAssignedWidth,
                         bool hasAssignedHeight) {
  float const nextAssignedWidth = finiteSpan(constraints.maxWidth);
  bool const widthAssigned = nextAssignedWidth > 0.f && finiteWidthIsAssigned(hints);
  float const nextAssignedHeight = finiteSpan(constraints.maxHeight);
  bool const heightConstrained = nextAssignedHeight > 0.f &&
                                 mainAxisExtentIsDefinite(layout::StackAxis::Vertical,
                                                          constraints, hints,
                                                          hasAssignedWidth, hasAssignedHeight);

  LayoutConstraints childConstraints = stackChildConstraints(constraints);
  childConstraints.maxWidth = nextAssignedWidth > 0.f ? nextAssignedWidth
                                                      : std::numeric_limits<float>::infinity();
  childConstraints.maxHeight = std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childConstraints);

  StackBuf<Size> sizes;
  sizes.reserve(mountedChildren.size());
  for (MountedLayoutChild& child : mountedChildren) {
    sizes.push_back(measureMountedChildIntrinsic(child, childConstraints));
  }

  StackBuf<std::size_t> const activeIndices = activeMountedIndices(mountedChildren, sizes);
  StackBuf<Size> activeSizesBuf;
  std::span<Size const> activeSizes;
  if (activeIndices.size() == sizes.size()) {
    activeSizes = {sizes.data(), sizes.size()};
  } else {
    activeSizesBuf = sizesForIndices(sizes, activeIndices);
    activeSizes = {activeSizesBuf.data(), activeSizesBuf.size()};
  }
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackMountedChildrenForAxis(mountedChildren, sizes, activeIndices, layout::StackAxis::Vertical);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, nextAssignedHeight,
                                  heightConstrained, justifyContent);
  StackGeometry const geometry =
      completeStackGeometry(mountedChildren.size(), activeIndices, activeSizes, mainLayout,
                            layout::StackAxis::Vertical, alignment,
                            nextAssignedWidth, widthAssigned);
  applyMountedStackGeometry(group, mountedChildren, sizes, geometry,
                            scenegraph::LayoutFlow::VerticalStack,
                            layout::StackAxis::Vertical, spacing);
  Size const clamped = group.size();
  group.setSize(Size{
      std::max(clamped.width, finiteOrZero(constraints.minWidth)),
      std::max(clamped.height, finiteOrZero(constraints.minHeight)),
  });
}

void layoutMountedHStack(scenegraph::SceneNode& group,
                         std::vector<MountedLayoutChild>& mountedChildren,
                         float spacing,
                         Alignment alignment,
                         JustifyContent justifyContent,
                         LayoutHints const& hints,
                         LayoutConstraints const& constraints,
                         bool hasAssignedWidth,
                         bool hasAssignedHeight) {
  float const nextAssignedWidth = finiteSpan(constraints.maxWidth);
  bool const widthConstrained = nextAssignedWidth > 0.f &&
                                mainAxisExtentIsDefinite(layout::StackAxis::Horizontal,
                                                         constraints, hints,
                                                         hasAssignedWidth, hasAssignedHeight);
  float const nextAssignedHeight = finiteSpan(constraints.maxHeight);
  bool const heightConstrained = nextAssignedHeight > 0.f &&
                                 finiteHeightIsConstrained(constraints, hints);
  bool const stretchCrossAxis = alignment == Alignment::Stretch && heightConstrained;

  LayoutConstraints initialConstraints = stackChildConstraints(constraints);
  initialConstraints.maxWidth = std::numeric_limits<float>::infinity();
  initialConstraints.maxHeight = stretchCrossAxis ? nextAssignedHeight
                                                  : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(initialConstraints);

  StackBuf<Size> initialSizes;
  initialSizes.reserve(mountedChildren.size());
  for (MountedLayoutChild& child : mountedChildren) {
    initialSizes.push_back(measureMountedChildIntrinsic(child, initialConstraints));
  }
  StackBuf<std::size_t> const activeIndices = activeMountedIndices(mountedChildren, initialSizes);
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackMountedChildrenForAxis(mountedChildren, initialSizes, activeIndices,
                                  layout::StackAxis::Horizontal);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, nextAssignedWidth,
                                  widthConstrained, justifyContent);

  StackBuf<Size> rowSizes;
  rowSizes.reserve(activeIndices.size());
  float rowInnerHeight = 0.f;
  for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
    std::size_t const childIndex = activeIndices[layoutIndex];
    float const assignedChildWidth = layoutIndex < mainLayout.mainSizes.size()
                                         ? mainLayout.mainSizes[layoutIndex]
                                         : std::numeric_limits<float>::infinity();
    if (sameLayoutScalar(assignedChildWidth, initialSizes[childIndex].width)) {
      rowSizes.push_back(initialSizes[childIndex]);
      rowInnerHeight = std::max(rowInnerHeight, initialSizes[childIndex].height);
      continue;
    }
    LayoutConstraints childMeasure = stackChildConstraints(constraints);
    childMeasure.maxWidth = assignedChildWidth;
    if (std::isfinite(assignedChildWidth)) {
      childMeasure.minWidth = std::max(0.f, assignedChildWidth);
    }
    childMeasure.maxHeight = stretchCrossAxis ? nextAssignedHeight
                                              : std::numeric_limits<float>::infinity();
    if (stretchCrossAxis && positiveFinite(nextAssignedHeight)) {
      childMeasure.minHeight = nextAssignedHeight;
    }
    layout::clampLayoutMinToMax(childMeasure);
    MountedLayoutChild const& child = mountedChildren[childIndex];
    if (child.node) {
      (void)child.node->relayout(childMeasure);
      rowSizes.push_back(child.node->size());
    } else {
      rowSizes.push_back(Size{});
    }
    rowInnerHeight = std::max(rowInnerHeight, rowSizes.back().height);
  }

  float const rowCrossSize = heightConstrained ? nextAssignedHeight : rowInnerHeight;
  StackGeometry const geometry =
      completeStackGeometry(mountedChildren.size(), activeIndices, rowSizes, mainLayout,
                            layout::StackAxis::Horizontal, alignment,
                            rowCrossSize, heightConstrained);
  applyMountedStackGeometry(group, mountedChildren, initialSizes, geometry,
                            scenegraph::LayoutFlow::HorizontalStack,
                            layout::StackAxis::Horizontal, spacing);
  Size const clamped = group.size();
  group.setSize(Size{
      std::max(clamped.width, finiteOrZero(constraints.minWidth)),
      std::max(clamped.height, finiteOrZero(constraints.minHeight)),
  });
}

void layoutMountedZStack(scenegraph::SceneNode& group,
                         std::vector<MountedLayoutChild>& mountedChildren,
                         Alignment horizontalAlignment,
                         Alignment verticalAlignment,
                         LayoutConstraints const& constraints) {
  float const assignedWidth = finiteSpan(constraints.maxWidth);
  float const assignedHeight = finiteSpan(constraints.maxHeight);
  float width = assignedWidth;
  float height = assignedHeight;

  LayoutConstraints childMeasure = stackChildConstraints(constraints);
  childMeasure.maxWidth = assignedWidth > 0.f ? assignedWidth : std::numeric_limits<float>::infinity();
  childMeasure.maxHeight = assignedHeight > 0.f ? assignedHeight : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childMeasure);

  StackBuf<Size> sizes;
  sizes.reserve(mountedChildren.size());
  for (MountedLayoutChild& child : mountedChildren) {
    sizes.push_back(measureMountedChildIntrinsic(child, childMeasure));
    width = std::max(width, sizes.back().width);
    height = std::max(height, sizes.back().height);
  }
  if (assignedWidth > 0.f) {
    width = std::min(width, assignedWidth);
  }
  if (assignedHeight > 0.f) {
    height = std::min(height, assignedHeight);
  }

  for (std::size_t i = 0; i < mountedChildren.size(); ++i) {
    MountedLayoutChild& child = mountedChildren[i];
    Size childFrame = i < sizes.size() ? sizes[i] : Size{};
    if (horizontalAlignment == Alignment::Stretch || child.fillsStack) {
      childFrame.width = width;
    }
    if (verticalAlignment == Alignment::Stretch || child.fillsStack) {
      childFrame.height = height;
    }
    if (child.node) {
      relayoutToFixedSizeIfNeeded(*child.node, childFrame);
      setMountedLayoutPosition(child, Point{
          layout::hAlignOffset(childFrame.width, width, horizontalAlignment),
          layout::vAlignOffset(childFrame.height, height, verticalAlignment),
      });
    }
  }
  group.setSize(Size{
      std::max(finiteOrZero(width), finiteOrZero(constraints.minWidth)),
      std::max(finiteOrZero(height), finiteOrZero(constraints.minHeight)),
  });
}

} // namespace

Size VStack::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                     LayoutHints const& hints, TextSystem& textSystem) const {
  ContainerMeasureScope scope(ctx);

  float const assignedWidth = finiteSpan(constraints.maxWidth);
  bool const widthAssigned = assignedWidth > 0.f && finiteWidthIsAssigned(hints);
  float const assignedHeight = finiteSpan(constraints.maxHeight);
  bool const heightConstrained = assignedHeight > 0.f &&
                                 mainAxisExtentIsDefinite(layout::StackAxis::Vertical,
                                                          constraints, hints,
                                                          ctx.hasAssignedWidth(),
                                                          ctx.hasAssignedHeight());

  LayoutConstraints childConstraints = stackChildConstraints(constraints);
  childConstraints.maxWidth = assignedWidth > 0.f
                                  ? assignedWidth
                                  : std::numeric_limits<float>::infinity();
  childConstraints.maxHeight = std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childConstraints);

  LayoutHints childHints{};
  childHints.vStackCrossAlign = alignment;
  StackBuf<Size> sizes;
  sizes.reserve(children.size());
  for (Element const& child : children) {
    sizes.push_back(measureChild(child, ctx, childConstraints, childHints, textSystem,
                                 widthAssigned, false));
  }
  StackBuf<std::size_t> const activeIndices = activeStackIndices(children, sizes);
  StackBuf<Size> activeSizesBuf;
  std::span<Size const> activeSizes;
  if (activeIndices.size() == sizes.size()) {
    activeSizes = {sizes.data(), sizes.size()};
  } else {
    activeSizesBuf = sizesForIndices(sizes, activeIndices);
    activeSizes = {activeSizesBuf.data(), activeSizesBuf.size()};
  }
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackChildrenForAxis(children, sizes, activeIndices, layout::StackAxis::Vertical);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, assignedHeight, heightConstrained,
                                  justifyContent);
  layout::StackLayoutResult layoutResult =
      layout::layoutStack(layout::StackAxis::Vertical, alignment, activeSizes,
                          std::span<float const>{mainLayout.mainSizes.data(), mainLayout.mainSizes.size()},
                          mainLayout.itemSpacing, mainLayout.containerMainSize,
                          mainLayout.startOffset, assignedWidth, widthAssigned);
  layoutResult.containerSize.width = std::max(layoutResult.containerSize.width, constraints.minWidth);
  layoutResult.containerSize.height = std::max(layoutResult.containerSize.height, constraints.minHeight);
  if (std::isfinite(constraints.maxWidth)) {
    layoutResult.containerSize.width = std::min(layoutResult.containerSize.width, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight) && heightConstrained) {
    layoutResult.containerSize.height = std::min(layoutResult.containerSize.height, constraints.maxHeight);
  }
  return layoutResult.containerSize;
}

std::unique_ptr<scenegraph::SceneNode> VStack::mount(MountContext& ctx) const {
  ContainerMeasureScope scope(ctx.measureContext());
  float const assignedWidth = finiteSpan(ctx.constraints().maxWidth);
  bool const widthAssigned = assignedWidth > 0.f && finiteWidthIsAssigned(ctx.hints());
  float const assignedHeight = finiteSpan(ctx.constraints().maxHeight);
  bool const heightConstrained = assignedHeight > 0.f &&
                                 mainAxisExtentIsDefinite(layout::StackAxis::Vertical,
                                                          ctx.constraints(), ctx.hints(),
                                                          ctx.hasAssignedWidth(),
                                                          ctx.hasAssignedHeight());

  LayoutConstraints childConstraints = stackChildConstraints(ctx.constraints());
  childConstraints.maxWidth = assignedWidth > 0.f ? assignedWidth
                                                  : std::numeric_limits<float>::infinity();
  childConstraints.maxHeight = std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childConstraints);

  LayoutHints childHints{};
  childHints.vStackCrossAlign = alignment;
  StackBuf<Size> sizes;
  sizes.reserve(children.size());
  for (Element const& child : children) {
    sizes.push_back(measureChild(child, ctx.measureContext(), childConstraints, childHints,
                                 ctx.textSystem(), widthAssigned, false));
  }
  StackBuf<std::size_t> const activeIndices = activeStackIndices(children, sizes);
  StackBuf<Size> activeSizesBuf;
  std::span<Size const> activeSizes;
  if (activeIndices.size() == sizes.size()) {
    activeSizes = {sizes.data(), sizes.size()};
  } else {
    activeSizesBuf = sizesForIndices(sizes, activeIndices);
    activeSizes = {activeSizesBuf.data(), activeSizesBuf.size()};
  }
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackChildrenForAxis(children, sizes, activeIndices, layout::StackAxis::Vertical);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, assignedHeight,
                                  heightConstrained, justifyContent);
  StackGeometry const geometry =
      completeStackGeometry(children.size(), activeIndices, activeSizes, mainLayout,
                            layout::StackAxis::Vertical, alignment, assignedWidth, widthAssigned);

  auto group = std::make_unique<scenegraph::SceneNode>(
      Rect{0.f, 0.f,
           std::max(finiteOrZero(geometry.stackLayout.containerSize.width),
                    finiteOrZero(ctx.constraints().minWidth)),
           std::max(finiteOrZero(geometry.stackLayout.containerSize.height),
                    finiteOrZero(ctx.constraints().minHeight))});
  auto mountedChildren = std::make_shared<std::vector<MountedLayoutChild>>();
  mountStackChildren(*group, children, sizes, geometry, ctx, childConstraints, childHints,
                     widthAssigned, false, scenegraph::LayoutFlow::VerticalStack,
                     layout::StackAxis::Vertical, spacing, *mountedChildren);

  auto* rawGroup = group.get();
  rawGroup->setLayoutConstraints(ctx.constraints());
  rawGroup->setRelayout([rawGroup, mountedChildren, spacing = spacing, alignment = alignment,
                         justifyContent = justifyContent, relayoutHints = ctx.hints(),
                         relayoutAssignedWidth = ctx.hasAssignedWidth(),
                         relayoutAssignedHeight = ctx.hasAssignedHeight()](
                            LayoutConstraints const& constraints) {
    layoutMountedVStack(*rawGroup, *mountedChildren, spacing, alignment, justifyContent,
                        relayoutHints, constraints, relayoutAssignedWidth, relayoutAssignedHeight);
  });
  return group;
}

Size HStack::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                     LayoutHints const& hints, TextSystem& textSystem) const {
  ContainerMeasureScope scope(ctx);
  if (children.empty()) {
    return {0.f, 0.f};
  }

  float const assignedWidth = finiteSpan(constraints.maxWidth);
  bool const widthConstrained = assignedWidth > 0.f &&
                                mainAxisExtentIsDefinite(layout::StackAxis::Horizontal,
                                                         constraints, hints,
                                                         ctx.hasAssignedWidth(),
                                                         ctx.hasAssignedHeight());
  float const assignedHeight = finiteSpan(constraints.maxHeight);
  bool const heightConstrained = assignedHeight > 0.f && finiteHeightIsConstrained(constraints, hints);
  bool const stretchCrossAxis = alignment == Alignment::Stretch && heightConstrained;

  LayoutConstraints childConstraints = stackChildConstraints(constraints);
  childConstraints.maxWidth = std::numeric_limits<float>::infinity();
  childConstraints.maxHeight = stretchCrossAxis ? assignedHeight
                                                : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childConstraints);

  StackBuf<Size> initialSizes;
  initialSizes.reserve(children.size());
  for (Element const& child : children) {
    initialSizes.push_back(measureChild(child, ctx, childConstraints, LayoutHints{}, textSystem,
                                        false, stretchCrossAxis));
  }

  StackBuf<std::size_t> const activeIndices = activeStackIndices(children, initialSizes);
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackChildrenForAxis(children, initialSizes, activeIndices, layout::StackAxis::Horizontal);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, assignedWidth, widthConstrained,
                                  justifyContent);

  LayoutHints rowHints{};
  rowHints.hStackCrossAlign = alignment;
  StackBuf<Size> rowSizes;
  rowSizes.reserve(activeIndices.size());
  float rowInnerHeight = 0.f;

  bool needsSecondPass = false;
  for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
    std::size_t const childIndex = activeIndices[layoutIndex];
    float const assignedChildWidth = layoutIndex < mainLayout.mainSizes.size()
                                         ? mainLayout.mainSizes[layoutIndex]
                                         : initialSizes[childIndex].width;
    if (std::fabs(assignedChildWidth - initialSizes[childIndex].width) > layout::kFlexEpsilon) {
      needsSecondPass = true;
      break;
    }
  }

  if (!needsSecondPass) {
    for (std::size_t const childIndex : activeIndices) {
      rowSizes.push_back(initialSizes[childIndex]);
      rowInnerHeight = std::max(rowInnerHeight, initialSizes[childIndex].height);
    }
  } else {
    ctx.rewindChildKeyIndex();
    for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
      std::size_t const childIndex = activeIndices[layoutIndex];
      float const assignedChildWidth = layoutIndex < mainLayout.mainSizes.size()
                                           ? mainLayout.mainSizes[layoutIndex]
                                           : initialSizes[childIndex].width;
      if (std::fabs(assignedChildWidth - initialSizes[childIndex].width) <= layout::kFlexEpsilon) {
        rowSizes.push_back(initialSizes[childIndex]);
        rowInnerHeight = std::max(rowInnerHeight, initialSizes[childIndex].height);
        continue;
      }
      LayoutConstraints childMeasure = stackChildConstraints(constraints);
      childMeasure.maxWidth = assignedChildWidth;
      childMeasure.maxHeight = stretchCrossAxis ? assignedHeight
                                                : std::numeric_limits<float>::infinity();
      layout::clampLayoutMinToMax(childMeasure);
      ctx.setChildIndex(childIndex);
      Size const size = measureChild(children[childIndex], ctx, childMeasure, rowHints, textSystem,
                                     true, stretchCrossAxis);
      rowSizes.push_back(size);
      rowInnerHeight = std::max(rowInnerHeight, size.height);
    }
  }

  float const rowCrossSize = heightConstrained ? assignedHeight : rowInnerHeight;
  layout::StackLayoutResult layoutResult =
      layout::layoutStack(layout::StackAxis::Horizontal, alignment, rowSizes,
                          std::span<float const>{mainLayout.mainSizes.data(), mainLayout.mainSizes.size()},
                          mainLayout.itemSpacing, mainLayout.containerMainSize,
                          mainLayout.startOffset, rowCrossSize, heightConstrained);
  layoutResult.containerSize.width = std::max(layoutResult.containerSize.width, constraints.minWidth);
  layoutResult.containerSize.height = std::max(layoutResult.containerSize.height, constraints.minHeight);
  if (std::isfinite(constraints.maxWidth) && widthConstrained) {
    layoutResult.containerSize.width = std::min(layoutResult.containerSize.width, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight) && heightConstrained) {
    layoutResult.containerSize.height = std::min(layoutResult.containerSize.height, constraints.maxHeight);
  }
  return layoutResult.containerSize;
}

std::unique_ptr<scenegraph::SceneNode> HStack::mount(MountContext& ctx) const {
  ContainerMeasureScope scope(ctx.measureContext());
  if (children.empty()) {
    return std::make_unique<scenegraph::SceneNode>();
  }

  float const assignedWidth = finiteSpan(ctx.constraints().maxWidth);
  bool const widthConstrained = assignedWidth > 0.f &&
                                mainAxisExtentIsDefinite(layout::StackAxis::Horizontal,
                                                         ctx.constraints(), ctx.hints(),
                                                         ctx.hasAssignedWidth(),
                                                         ctx.hasAssignedHeight());
  float const assignedHeight = finiteSpan(ctx.constraints().maxHeight);
  bool const heightConstrained = assignedHeight > 0.f &&
                                 finiteHeightIsConstrained(ctx.constraints(), ctx.hints());
  bool const stretchCrossAxis = alignment == Alignment::Stretch && heightConstrained;

  LayoutConstraints initialConstraints = stackChildConstraints(ctx.constraints());
  initialConstraints.maxWidth = std::numeric_limits<float>::infinity();
  initialConstraints.maxHeight = stretchCrossAxis ? assignedHeight
                                                  : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(initialConstraints);

  StackBuf<Size> initialSizes;
  initialSizes.reserve(children.size());
  for (Element const& child : children) {
    initialSizes.push_back(measureChild(child, ctx.measureContext(), initialConstraints,
                                        LayoutHints{}, ctx.textSystem(), false, stretchCrossAxis));
  }
  StackBuf<std::size_t> const activeIndices = activeStackIndices(children, initialSizes);
  StackBuf<layout::StackMainAxisChild> stackChildren =
      stackChildrenForAxis(children, initialSizes, activeIndices, layout::StackAxis::Horizontal);
  layout::StackMainAxisLayout const mainLayout =
      layout::layoutStackMainAxis(stackChildren, spacing, assignedWidth,
                                  widthConstrained, justifyContent);

  LayoutHints rowHints{};
  rowHints.hStackCrossAlign = alignment;
  StackBuf<Size> rowSizes;
  rowSizes.reserve(activeIndices.size());
  float rowInnerHeight = 0.f;
  bool needsSecondMeasure = false;
  for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
    std::size_t const childIndex = activeIndices[layoutIndex];
    float const assignedChildWidth = layoutIndex < mainLayout.mainSizes.size()
                                         ? mainLayout.mainSizes[layoutIndex]
                                         : initialSizes[childIndex].width;
    if (!sameLayoutScalar(assignedChildWidth, initialSizes[childIndex].width)) {
      needsSecondMeasure = true;
      break;
    }
  }
  if (!needsSecondMeasure) {
    for (std::size_t const childIndex : activeIndices) {
      rowSizes.push_back(initialSizes[childIndex]);
      rowInnerHeight = std::max(rowInnerHeight, initialSizes[childIndex].height);
    }
  } else {
    ctx.measureContext().rewindChildKeyIndex();
    for (std::size_t layoutIndex = 0; layoutIndex < activeIndices.size(); ++layoutIndex) {
      std::size_t const childIndex = activeIndices[layoutIndex];
      float const assignedChildWidth = layoutIndex < mainLayout.mainSizes.size()
                                           ? mainLayout.mainSizes[layoutIndex]
                                           : std::numeric_limits<float>::infinity();
      if (sameLayoutScalar(assignedChildWidth, initialSizes[childIndex].width)) {
        rowSizes.push_back(initialSizes[childIndex]);
        rowInnerHeight = std::max(rowInnerHeight, initialSizes[childIndex].height);
        continue;
      }
      LayoutConstraints childMeasure = stackChildConstraints(ctx.constraints());
      childMeasure.maxWidth = assignedChildWidth;
      childMeasure.maxHeight = stretchCrossAxis ? assignedHeight
                                                : std::numeric_limits<float>::infinity();
      layout::clampLayoutMinToMax(childMeasure);
      ctx.measureContext().setChildIndex(childIndex);
      Size const size = measureChild(children[childIndex], ctx.measureContext(), childMeasure,
                                     rowHints, ctx.textSystem(), true, stretchCrossAxis);
      rowSizes.push_back(size);
      rowInnerHeight = std::max(rowInnerHeight, size.height);
    }
  }

  float const rowCrossSize = heightConstrained ? assignedHeight : rowInnerHeight;
  StackGeometry const geometry =
      completeStackGeometry(children.size(), activeIndices, rowSizes, mainLayout,
                            layout::StackAxis::Horizontal, alignment,
                            rowCrossSize, heightConstrained);

  auto group = std::make_unique<scenegraph::SceneNode>(
      Rect{0.f, 0.f,
           std::max(finiteOrZero(geometry.stackLayout.containerSize.width),
                    finiteOrZero(ctx.constraints().minWidth)),
           std::max(finiteOrZero(geometry.stackLayout.containerSize.height),
                    finiteOrZero(ctx.constraints().minHeight))});
  auto mountedChildren = std::make_shared<std::vector<MountedLayoutChild>>();
  mountStackChildren(*group, children, initialSizes, geometry, ctx, initialConstraints, rowHints,
                     false, stretchCrossAxis, scenegraph::LayoutFlow::HorizontalStack,
                     layout::StackAxis::Horizontal, spacing, *mountedChildren);

  auto* rawGroup = group.get();
  rawGroup->setLayoutConstraints(ctx.constraints());
  rawGroup->setRelayout([rawGroup, mountedChildren, spacing = spacing, alignment = alignment,
                         justifyContent = justifyContent, relayoutHints = ctx.hints(),
                         relayoutAssignedWidth = ctx.hasAssignedWidth(),
                         relayoutAssignedHeight = ctx.hasAssignedHeight()](
                            LayoutConstraints const& constraints) {
    layoutMountedHStack(*rawGroup, *mountedChildren, spacing, alignment, justifyContent,
                        relayoutHints, constraints, relayoutAssignedWidth, relayoutAssignedHeight);
  });
  return group;
}

Size ZStack::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                     LayoutHints const&, TextSystem& textSystem) const {
  ContainerMeasureScope scope(ctx);
  float const assignedWidth = finiteSpan(constraints.maxWidth);
  float const assignedHeight = finiteSpan(constraints.maxHeight);
  float width = assignedWidth;
  float height = assignedHeight;

  LayoutConstraints childConstraints = stackChildConstraints(constraints);
  childConstraints.maxWidth = assignedWidth > 0.f ? assignedWidth : std::numeric_limits<float>::infinity();
  childConstraints.maxHeight = assignedHeight > 0.f ? assignedHeight : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childConstraints);

  LayoutHints childHints{};
  childHints.zStackHorizontalAlign = horizontalAlignment;
  childHints.zStackVerticalAlign = verticalAlignment;
  for (Element const& child : children) {
    Size const childSize = measureChild(child, ctx, childConstraints, childHints, textSystem,
                                        assignedWidth > 0.f && horizontalAlignment == Alignment::Stretch,
                                        assignedHeight > 0.f && verticalAlignment == Alignment::Stretch);
    width = std::max(width, childSize.width);
    height = std::max(height, childSize.height);
  }
  width = std::max(width, constraints.minWidth);
  height = std::max(height, constraints.minHeight);
  if (std::isfinite(constraints.maxWidth)) {
    width = std::min(width, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight)) {
    height = std::min(height, constraints.maxHeight);
  }
  return Size{width, height};
}

std::unique_ptr<scenegraph::SceneNode> ZStack::mount(MountContext& ctx) const {
  ContainerMeasureScope scope(ctx.measureContext());
  float const assignedWidth = finiteSpan(ctx.constraints().maxWidth);
  float const assignedHeight = finiteSpan(ctx.constraints().maxHeight);
  float width = assignedWidth;
  float height = assignedHeight;

  LayoutConstraints childMeasure = stackChildConstraints(ctx.constraints());
  childMeasure.maxWidth = assignedWidth > 0.f ? assignedWidth : std::numeric_limits<float>::infinity();
  childMeasure.maxHeight = assignedHeight > 0.f ? assignedHeight : std::numeric_limits<float>::infinity();
  layout::clampLayoutMinToMax(childMeasure);

  LayoutHints childHints{};
  childHints.zStackHorizontalAlign = horizontalAlignment;
  childHints.zStackVerticalAlign = verticalAlignment;
  bool const stretchW = assignedWidth > 0.f && horizontalAlignment == Alignment::Stretch;
  bool const stretchH = assignedHeight > 0.f && verticalAlignment == Alignment::Stretch;

  StackBuf<Size> sizes;
  sizes.reserve(children.size());
  for (Element const& child : children) {
    Size const size = measureChild(child, ctx.measureContext(), childMeasure, childHints,
                                   ctx.textSystem(), stretchW, stretchH);
    sizes.push_back(size);
    width = std::max(width, size.width);
    height = std::max(height, size.height);
  }
  if (assignedWidth > 0.f) {
    width = std::min(width, assignedWidth);
  }
  if (assignedHeight > 0.f) {
    height = std::min(height, assignedHeight);
  }

  auto group = std::make_unique<scenegraph::SceneNode>(
      Rect{0.f, 0.f,
           std::max(finiteOrZero(width), finiteOrZero(ctx.constraints().minWidth)),
           std::max(finiteOrZero(height), finiteOrZero(ctx.constraints().minHeight))});
  auto mountedChildren = std::make_shared<std::vector<MountedLayoutChild>>();
  mountedChildren->reserve(children.size());

  for (std::size_t i = 0; i < children.size(); ++i) {
    Element const& child = children[i];
    Size childFrame = i < sizes.size() ? sizes[i] : Size{};
    bool const fillsStack = child.is<Text>() || child.flexGrow() > 0.f;
    if (horizontalAlignment == Alignment::Stretch || fillsStack) {
      childFrame.width = width;
    }
    if (verticalAlignment == Alignment::Stretch || fillsStack) {
      childFrame.height = height;
    }
    ctx.measureContext().setChildIndex(i);
    MountContext childCtx = ctx.childWithSharedScope(childMeasure, childHints, stretchW, stretchH);
    auto node = child.mount(childCtx);
    if (node) {
      Size const intrinsicSize = node->size();
      relayoutToFixedSizeIfNeeded(*node, childFrame);
      Point const origin{
          layout::hAlignOffset(childFrame.width, width, horizontalAlignment),
          layout::vAlignOffset(childFrame.height, height, verticalAlignment),
      };
      detail::setLayoutPosition(*node, origin);
      mountedChildren->push_back(MountedLayoutChild{
          .node = node.get(),
          .layoutOrigin = origin,
          .flexGrow = child.flexGrow(),
          .flexShrink = child.flexShrink(),
          .flexBasis = child.flexBasis(),
          .minMainSize = child.minMainSize(),
          .mountsWhenCollapsed = child.mountsWhenCollapsed(),
          .fillsStack = fillsStack,
          .hasIntrinsicCache = true,
          .cachedLayoutRevision = node->layoutRevision(),
          .cachedIntrinsicConstraints = childMeasure,
          .cachedIntrinsicSize = intrinsicSize,
      });
      group->appendChild(std::move(node));
    }
  }

  auto* rawGroup = group.get();
  rawGroup->setLayoutConstraints(ctx.constraints());
  rawGroup->setRelayout([rawGroup, mountedChildren, horizontalAlignment = horizontalAlignment,
                         verticalAlignment = verticalAlignment](
                            LayoutConstraints const& constraints) {
    layoutMountedZStack(*rawGroup, *mountedChildren, horizontalAlignment,
                        verticalAlignment, constraints);
  });
  return group;
}

} // namespace lambdaui
