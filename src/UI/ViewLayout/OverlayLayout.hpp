#pragma once

#include <Lambda/Core/Geometry.hpp>
#include <Lambda/Core/Identity.hpp>
#include <Lambda/Graphics/Path.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/UI/Overlay.hpp>
#include <Lambda/UI/Views/PopoverCalloutPath.hpp>
#include <Lambda/UI/Views/PopoverCalloutShape.hpp>

#include <optional>

namespace lambdaui::layout {

struct PopoverCalloutLayout {
  Size totalSize{};
  Size contentSize{};
  Rect cardRect{};
  Point contentOrigin{};
  LayoutConstraints contentConstraints{};
  Path chromePath{};
};

LayoutConstraints innerConstraintsForPopoverContent(PopoverCalloutShape const& value,
                                                    LayoutConstraints constraints);

PopoverCalloutLayout layoutPopoverCallout(PopoverCalloutShape const& value, Size contentSize,
                                          LayoutConstraints const& constraints);

Rect adjustAnchorRect(Rect anchor, std::optional<float> anchorMaxHeight, EdgeInsets outsets);

std::optional<Rect> findTrackedAnchorRect(scenegraph::SceneGraph const& graph,
                                          std::optional<ComponentKey> const& componentKey,
                                          std::optional<ComponentKey> const& leafKey);

PopoverPlacement resolveAutoFlipPlacement(PopoverPlacement preferred,
                                          std::optional<Rect> const& anchor,
                                          std::optional<Size> const& desiredSize,
                                          float gap,
                                          Size windowSize);

Vec2 placementGapOffset(PopoverPlacement placement, float gap);

Rect resolveOverlayFrame(Size windowSize, OverlayConfig const& config, Rect contentBounds);

} // namespace lambdaui::layout
