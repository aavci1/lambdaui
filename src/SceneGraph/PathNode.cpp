#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/SceneGraph/PathNode.hpp>

#include <algorithm>
#include <utility>

namespace lambdaui::scenegraph {

PathNode::PathNode(Rect bounds, Path path, FillStyle fill, StrokeStyle stroke, ShadowStyle shadow)
    : SceneNode(SceneNodeKind::Path, bounds)
    , path_(std::move(path))
    , fill_(std::move(fill))
    , stroke_(std::move(stroke))
    , shadow_(std::move(shadow)) {}

PathNode::~PathNode() = default;

Path const& PathNode::path() const noexcept {
    return path_;
}

FillStyle const& PathNode::fill() const noexcept {
    return fill_;
}

StrokeStyle const& PathNode::stroke() const noexcept {
    return stroke_;
}

ShadowStyle const& PathNode::shadow() const noexcept {
    return shadow_;
}

void PathNode::setPath(Path pathValue) {
    if (path_.contentHash() == pathValue.contentHash()) {
        return;
    }
    path_ = std::move(pathValue);
    markDirty();
}

void PathNode::setFill(FillStyle fillValue) {
    if (fill_ == fillValue) {
        return;
    }
    fill_ = std::move(fillValue);
    markDirty();
}

void PathNode::setStroke(StrokeStyle strokeValue) {
    if (stroke_ == strokeValue) {
        return;
    }
    stroke_ = std::move(strokeValue);
    markDirty();
}

void PathNode::setShadow(ShadowStyle shadowValue) {
    if (shadow_ == shadowValue) {
        return;
    }
    shadow_ = std::move(shadowValue);
    markDirty();
}

Rect PathNode::localBounds() const noexcept {
    Rect bounds = path_.getBounds();
    if (bounds.width <= 0.f && bounds.height <= 0.f && path_.isEmpty()) {
        return bounds;
    }
    float const halfStroke = !stroke_.isNone() && stroke_.width > 0.f ? stroke_.width * 0.5f : 0.f;
    if (halfStroke > 0.f) {
        bounds.x -= halfStroke;
        bounds.y -= halfStroke;
        bounds.width += halfStroke * 2.f;
        bounds.height += halfStroke * 2.f;
    }
    if (!shadow_.isNone()) {
        float const blur = std::max(0.f, shadow_.radius);
        float const left = std::max(0.f, blur - shadow_.offset.x);
        float const right = std::max(0.f, blur + shadow_.offset.x);
        float const top = std::max(0.f, blur - shadow_.offset.y);
        float const bottom = std::max(0.f, blur + shadow_.offset.y);
        bounds.x -= left;
        bounds.y -= top;
        bounds.width += left + right;
        bounds.height += top + bottom;
    }
    return bounds;
}

void PathNode::render(Canvas& canvas) const {
    canvas.drawPath(path_, fill_, stroke_, shadow_);
}

} // namespace lambdaui::scenegraph
