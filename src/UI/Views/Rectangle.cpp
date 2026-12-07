#include <Lambda/UI/Views/Rectangle.hpp>

#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>

#include <algorithm>
#include <cmath>

namespace lambdaui {

namespace {

float finiteOrZero(float value) noexcept {
  return std::isfinite(value) ? std::max(0.f, value) : 0.f;
}

Size assignedSize(LayoutConstraints const& constraints) noexcept {
  return Size{
      std::isfinite(constraints.maxWidth)
          ? std::max(constraints.minWidth, constraints.maxWidth)
          : std::max(0.f, constraints.minWidth),
      std::isfinite(constraints.maxHeight)
          ? std::max(constraints.minHeight, constraints.maxHeight)
          : std::max(0.f, constraints.minHeight),
  };
}

} // namespace

Size Rectangle::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                        LayoutHints const&, TextSystem&) const {
  ctx.advanceChildSlot();
  float const width = std::isfinite(constraints.maxWidth) ? std::max(0.f, constraints.maxWidth) : 0.f;
  float const height = std::isfinite(constraints.maxHeight) ? std::max(0.f, constraints.maxHeight) : 0.f;
  return Size{width, height};
}

std::unique_ptr<scenegraph::SceneNode> Rectangle::mount(MountContext& ctx) const {
  Size const size = assignedSize(ctx.constraints());
  auto node = std::make_unique<scenegraph::RectNode>(
      Rect{0.f, 0.f, finiteOrZero(size.width), finiteOrZero(size.height)});
  auto* rawNode = node.get();
  rawNode->setLayoutConstraints(ctx.constraints());
  rawNode->setRelayout([rawNode](LayoutConstraints const& constraints) {
    Size const nextSize = assignedSize(constraints);
    rawNode->setSize(Size{finiteOrZero(nextSize.width), finiteOrZero(nextSize.height)});
  });
  return node;
}

} // namespace lambdaui
