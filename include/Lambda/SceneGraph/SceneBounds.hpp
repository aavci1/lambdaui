#pragma once

#include <Lambda/SceneGraph/SceneNode.hpp>

#include <algorithm>
#include <cstdint>

namespace lambdaui::scenegraph::detail {

inline bool rectEmpty(Rect const& rect) noexcept {
  return rect.width <= 0.f || rect.height <= 0.f;
}

inline Rect unionRect(Rect lhs, Rect rhs) noexcept {
  if (rectEmpty(lhs)) {
    return rhs;
  }
  if (rectEmpty(rhs)) {
    return lhs;
  }
  float const x0 = std::min(lhs.x, rhs.x);
  float const y0 = std::min(lhs.y, rhs.y);
  float const x1 = std::max(lhs.x + lhs.width, rhs.x + rhs.width);
  float const y1 = std::max(lhs.y + lhs.height, rhs.y + rhs.height);
  return Rect{x0, y0, x1 - x0, y1 - y0};
}

inline Rect transformBounds(Mat3 const& transform, Rect const& rect) noexcept {
  Point const p0 = transform.apply(Point{rect.x, rect.y});
  Point const p1 = transform.apply(Point{rect.x + rect.width, rect.y});
  Point const p2 = transform.apply(Point{rect.x, rect.y + rect.height});
  Point const p3 = transform.apply(Point{rect.x + rect.width, rect.y + rect.height});
  float const minX = std::min(std::min(p0.x, p1.x), std::min(p2.x, p3.x));
  float const minY = std::min(std::min(p0.y, p1.y), std::min(p2.y, p3.y));
  float const maxX = std::max(std::max(p0.x, p1.x), std::max(p2.x, p3.x));
  float const maxY = std::max(std::max(p0.y, p1.y), std::max(p2.y, p3.y));
  return Rect{minX, minY, maxX - minX, maxY - minY};
}

inline Rect intersectRect(Rect lhs, Rect rhs) noexcept {
  float const x0 = std::max(lhs.x, rhs.x);
  float const y0 = std::max(lhs.y, rhs.y);
  float const x1 = std::min(lhs.x + lhs.width, rhs.x + rhs.width);
  float const y1 = std::min(lhs.y + lhs.height, rhs.y + rhs.height);
  if (x1 <= x0 || y1 <= y0) {
    return Rect{};
  }
  return Rect{x0, y0, x1 - x0, y1 - y0};
}

inline Rect subtreeLocalVisualBounds(SceneNode const& node) noexcept {
  if (node.cachedSubtreeVisualBounds_) {
    return *node.cachedSubtreeVisualBounds_;
  }

  Rect bounds = node.localBounds();
  bool const clips = node.clipsChildVisualBounds();
  Rect const clipBox = clips ? Rect::sharp(0.f, 0.f, node.size().width, node.size().height) : Rect{};
  for (std::unique_ptr<SceneNode> const& child : node.children()) {
    Rect const childVisual = subtreeLocalVisualBounds(*child);
    if (rectEmpty(childVisual)) {
      continue;
    }
    Point const pos = child->position();
    Rect childBounds{};
    if (!child->hasTransform()) {
      childBounds = Rect{childVisual.x + pos.x,
                         childVisual.y + pos.y,
                         childVisual.width,
                         childVisual.height};
    } else {
      Mat3 const& xform = child->transform();
      if (xform.isTranslationOnly()) {
        childBounds = Rect{childVisual.x + pos.x + xform.m[6],
                           childVisual.y + pos.y + xform.m[7],
                           childVisual.width,
                           childVisual.height};
      } else {
        childBounds = transformBounds(Mat3::translate(pos) * xform, childVisual);
      }
    }
    if (clips) {
      childBounds = intersectRect(childBounds, clipBox);
      if (rectEmpty(childBounds)) {
        continue;
      }
    }
    bounds = unionRect(bounds, childBounds);
  }
  node.cachedSubtreeVisualBounds_ = bounds;
  return bounds;
}

inline Rect sceneNodeRootRect(SceneNode const& node, Point rootOrigin = {}) noexcept {
  Size const size = node.size();
  Rect rect{0.f, 0.f, std::max(0.f, size.width), std::max(0.f, size.height)};
  for (SceneNode const* current = &node; current; current = current->parent()) {
    Point const pos = current->position();
    if (!current->hasTransform()) {
      rect.x += pos.x;
      rect.y += pos.y;
    } else {
      Mat3 const& xform = current->transform();
      if (xform.isTranslationOnly()) {
        rect.x += pos.x + xform.m[6];
        rect.y += pos.y + xform.m[7];
      } else {
        rect = transformBounds(Mat3::translate(pos) * xform, rect);
      }
    }
  }
  rect.x += rootOrigin.x;
  rect.y += rootOrigin.y;
  return rect;
}

} // namespace lambdaui::scenegraph::detail
