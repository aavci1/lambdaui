#include <Lambda/SceneGraph/SceneNode.hpp>

#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/SceneGraph/Interaction.hpp>

#include "SceneGraph/SceneNodeInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace lambdaui::scenegraph {

namespace {

thread_local int gTransientRelayoutDepth = 0;
thread_local int gRelayoutDepth = 0;

struct TransientRelayoutScope {
    explicit TransientRelayoutScope(bool enabled) noexcept : enabled_(enabled) {
        if (enabled_) {
            ++gTransientRelayoutDepth;
        }
    }

    ~TransientRelayoutScope() {
        if (enabled_) {
            --gTransientRelayoutDepth;
        }
    }

    bool enabled_ = false;
};

struct RelayoutDepthScope {
    RelayoutDepthScope() noexcept {
        ++gRelayoutDepth;
    }

    ~RelayoutDepthScope() {
        --gRelayoutDepth;
    }
};

} // namespace

namespace detail {

bool isTransientRelayout() noexcept {
    return gTransientRelayoutDepth > 0;
}

#if defined(LAMBDAUI_TESTING)
int relayoutDepthForTesting() noexcept {
    return gRelayoutDepth;
}
#endif

} // namespace detail

std::string_view sceneNodeKindName(SceneNodeKind kind) noexcept {
    switch (kind) {
    case SceneNodeKind::Group:
        return "Group";
  case SceneNodeKind::RasterCache:
    return "RasterCache";
  case SceneNodeKind::Rect:
    return "Rect";
  case SceneNodeKind::Text:
    return "Text";
  case SceneNodeKind::Image:
    return "Image";
    case SceneNodeKind::Path:
    return "Path";
  case SceneNodeKind::Render:
    return "Render";
  }
    return "Unknown";
}

SceneNode::SceneNode(Rect bounds) : SceneNode(SceneNodeKind::Group, bounds) {}

SceneNode::SceneNode(SceneNodeKind kind, Rect bounds) : kind_(kind), bounds_(bounds) {}

SceneNode::~SceneNode() = default;

SceneNodeKind SceneNode::kind() const noexcept {
    return kind_;
}

Rect SceneNode::bounds() const noexcept {
    return bounds_;
}

Point SceneNode::position() const noexcept {
    return Point {bounds_.x, bounds_.y};
}

Size SceneNode::size() const noexcept {
    return Size {bounds_.width, bounds_.height};
}

Mat3 const &SceneNode::transform() const noexcept {
    static Mat3 const kIdentity = Mat3::identity();
    return transform_ ? *transform_ : kIdentity;
}

bool SceneNode::isDirty() const noexcept {
    return (dirtyFlags_ & kOwnPaintingDirty) != 0;
}

bool SceneNode::isSubtreeDirty() const noexcept {
    return (dirtyFlags_ & kSubtreeDirty) != 0;
}

bool SceneNode::isSubtreeLayoutDirty() const noexcept {
    return (dirtyFlags_ & kSubtreeLayoutDirty) != 0;
}

std::uint32_t SceneNode::layoutRevision() const noexcept {
    return layoutRevision_;
}

LayoutFlow SceneNode::layoutFlow() const noexcept {
    return layoutFlow_;
}

float SceneNode::layoutSpacing() const noexcept {
    return layoutSpacing_;
}

void SceneNode::setBounds(Rect bounds) {
    if (bounds_ == bounds) {
        return;
    }
    bool const positionChanged = bounds.x != bounds_.x ||
                                 bounds.y != bounds_.y;
    bool const sizeChanged = bounds.width != bounds_.width ||
                             bounds.height != bounds_.height;
    bounds_ = bounds;
    if (sizeChanged) {
        markDirty();
        if (gRelayoutDepth == 0) {
            markSubtreeLayoutDirty();
        }
    } else if (positionChanged) {
        markSubtreeDirty();
    }
}

void SceneNode::setPosition(Point position) {
    if (bounds_.x == position.x && bounds_.y == position.y) {
        return;
    }
    bounds_.x = position.x;
    bounds_.y = position.y;
    markSubtreeDirty();
}

void SceneNode::setSize(Size size) {
    if (bounds_.width == size.width && bounds_.height == size.height) {
        return;
    }
    bounds_.width = size.width;
    bounds_.height = size.height;
    markDirty();
    if (gRelayoutDepth == 0) {
        markSubtreeLayoutDirty();
    }
}

void SceneNode::setTransform(Mat3 const &transformValue) {
    static Mat3 const kIdentity = Mat3::identity();
    Mat3 const &current = transform_ ? *transform_ : kIdentity;
    if (std::equal(std::begin(current.m), std::end(current.m),
                   std::begin(transformValue.m))) {
        return;
    }
    if (std::equal(std::begin(kIdentity.m), std::end(kIdentity.m),
                   std::begin(transformValue.m))) {
        transform_.reset();
    } else if (transform_) {
        *transform_ = transformValue;
    } else {
        transform_ = std::make_unique<Mat3>(transformValue);
    }
    markSubtreeDirty();
}

void SceneNode::setLayoutFlow(LayoutFlow flow) noexcept {
    layoutFlow_ = flow;
}

void SceneNode::setLayoutSpacing(float spacing) noexcept {
    layoutSpacing_ = std::max(0.f, spacing);
}

void SceneNode::setLayoutConstraints(LayoutConstraints constraints) noexcept {
    layoutConstraints_ = constraints;
    hasLayoutConstraints_ = true;
    dirtyFlags_ = static_cast<std::uint8_t>(dirtyFlags_ & ~kTransientLayoutDirty);
}

bool SceneNode::hasLayoutConstraints() const noexcept {
    return hasLayoutConstraints_ && (dirtyFlags_ & kTransientLayoutDirty) == 0;
}

LayoutConstraints SceneNode::layoutConstraints() const noexcept {
    return layoutConstraints_;
}

void SceneNode::setRelayout(RelayoutFn relayout) {
    bool const hadRelayout = static_cast<bool>(relayout_);
    if (!relayout) {
        relayout_.reset();
        return;
    }
    relayout_ = std::make_unique<RelayoutFn>(std::move(relayout));
    if (hadRelayout) {
        markSubtreeLayoutDirty();
    }
}

bool SceneNode::relayoutStoredConstraints() {
    if (!hasLayoutConstraints()) {
        return false;
    }
    return relayout(layoutConstraints_);
}

void SceneNode::invalidateSubtreeLayout() noexcept {
    markSubtreeLayoutDirty();
    markSubtreeDirty();
}

bool SceneNode::relayout(LayoutConstraints const& constraints, bool storeConstraints) {
    if (!relayout_) {
        return false;
    }
    bool const effectiveStoreConstraints = storeConstraints && gTransientRelayoutDepth == 0;
    if (effectiveStoreConstraints && hasLayoutConstraints_ &&
        sameLayoutConstraints(layoutConstraints_, constraints) &&
        (dirtyFlags_ & (kSubtreeLayoutDirty | kTransientLayoutDirty)) == 0) {
        return true;
    }
    if (effectiveStoreConstraints) {
        setLayoutConstraints(constraints);
    }
    {
        RelayoutDepthScope const depthScope;
        TransientRelayoutScope const transientScope{!storeConstraints};
        (*relayout_)(constraints);
    }
    if (effectiveStoreConstraints) {
        dirtyFlags_ = static_cast<std::uint8_t>(
            dirtyFlags_ & ~(kSubtreeLayoutDirty | kTransientLayoutDirty));
    } else {
        // Transient relayout ran with probe constraints without updating stored layoutConstraints_;
        // clear kSubtreeLayoutDirty (geometry is fresh for the probe) and set kTransientLayoutDirty
        // so a subsequent final relayout to the previous stored constraints will not falsely skip.
        dirtyFlags_ = static_cast<std::uint8_t>(
            (dirtyFlags_ & ~kSubtreeLayoutDirty) | kTransientLayoutDirty);
    }
    return true;
}

SceneNode *SceneNode::parent() const noexcept {
    return parent_;
}

std::span<std::unique_ptr<SceneNode> const> SceneNode::children() const noexcept {
    return children_;
}

std::span<std::unique_ptr<SceneNode>> SceneNode::children() noexcept {
    return children_;
}

Interaction *SceneNode::interaction() noexcept {
    return interaction_.get();
}

Interaction const *SceneNode::interaction() const noexcept {
    return interaction_.get();
}

void SceneNode::setInteraction(std::unique_ptr<Interaction> interactionValue) {
    interaction_ = std::move(interactionValue);
}

void SceneNode::appendChild(std::unique_ptr<SceneNode> child) {
    if (!child) {
        throw std::invalid_argument("SceneNode child must not be null");
    }
    if (child->parent_) {
        throw std::invalid_argument("SceneNode child already has a parent");
    }
    child->parent_ = this;
    children_.push_back(std::move(child));
    invalidateStructuralCaches();
    markSubtreeDirty();
}

void SceneNode::insertChild(std::size_t index, std::unique_ptr<SceneNode> child) {
    if (index > children_.size()) {
        throw std::out_of_range("SceneNode::insertChild index out of range");
    }
    if (!child) {
        throw std::invalid_argument("SceneNode child must not be null");
    }
    if (child->parent_) {
        throw std::invalid_argument("SceneNode child already has a parent");
    }
    child->parent_ = this;
    children_.insert(children_.begin() + static_cast<std::ptrdiff_t>(index),
                           std::move(child));
    invalidateStructuralCaches();
    markSubtreeDirty();
}

std::unique_ptr<SceneNode> SceneNode::removeChild(SceneNode &child) {
    auto it = std::find_if(children_.begin(), children_.end(),
                           [&](std::unique_ptr<SceneNode> const &current) {
                               return current.get() == &child;
                           });
    if (it == children_.end()) {
        return nullptr;
    }

    std::unique_ptr<SceneNode> removed = std::move(*it);
    children_.erase(it);
    removed->parent_ = nullptr;
    invalidateStructuralCaches();
    markSubtreeDirty();
    return removed;
}

std::vector<std::unique_ptr<SceneNode>> SceneNode::releaseChildren() {
    std::vector<std::unique_ptr<SceneNode>> released = std::move(children_);
    for (std::unique_ptr<SceneNode> &child : released) {
        child->parent_ = nullptr;
    }
    children_.clear();
    invalidateStructuralCaches();
    markSubtreeDirty();
    return released;
}

void SceneNode::replaceChildren(std::vector<std::unique_ptr<SceneNode>> children) {
    for (std::unique_ptr<SceneNode> const &child : children) {
        if (!child) {
            throw std::invalid_argument("SceneNode child must not be null");
        }
        if (child->parent_) {
            throw std::invalid_argument("SceneNode child already has a parent");
        }
    }

    for (std::unique_ptr<SceneNode> &child : children_) {
        child->parent_ = nullptr;
    }
    children_.clear();
    children_.reserve(children.size());
    for (std::unique_ptr<SceneNode> &child : children) {
        child->parent_ = this;
        children_.push_back(std::move(child));
    }
    invalidateStructuralCaches();
    markSubtreeDirty();
}

Rect SceneNode::localBounds() const noexcept {
    return Rect::sharp(0.f, 0.f, bounds_.width, bounds_.height);
}

void SceneNode::render(Canvas &) const {}

bool SceneNode::canPrepareRenderOps() const noexcept {
    return true;
}

std::uint64_t SceneNode::preparedRenderOpsKey(float) const noexcept {
    return 0;
}

void SceneNode::markDirty() noexcept {
    dirtyFlags_ = static_cast<std::uint8_t>(dirtyFlags_ | kOwnPaintingDirty);
    markSubtreeDirty();
}

void SceneNode::markSubtreeDirty() noexcept {
    for (SceneNode *node = this; node; node = node->parent_) {
        bool const hadCachedSubtreeBounds = node->cachedSubtreeVisualBounds_.has_value();
        node->cachedSubtreeVisualBounds_.reset();
        if ((node->dirtyFlags_ & kSubtreeDirty) != 0) {
            if (node != this && !hadCachedSubtreeBounds) {
                break;
            }
        } else {
            node->dirtyFlags_ = static_cast<std::uint8_t>(node->dirtyFlags_ | kSubtreeDirty);
        }
    }
}

void SceneNode::markSubtreeLayoutDirty() noexcept {
    for (SceneNode *node = this; node; node = node->parent_) {
        ++node->layoutRevision_;
        node->dirtyFlags_ = static_cast<std::uint8_t>(node->dirtyFlags_ | kSubtreeLayoutDirty);
    }
}

void SceneNode::invalidateStructuralCaches() noexcept {
    for (SceneNode *node = this; node; node = node->parent_) {
        ++node->layoutRevision_;
        node->dirtyFlags_ = static_cast<std::uint8_t>(
            node->dirtyFlags_ | kStructuralDirty | kSubtreeLayoutDirty);
    }
}

void detail::SceneNodeAccess::markDirty(SceneNode &node) noexcept {
    node.markDirty();
}

void detail::SceneNodeAccess::markSubtreeDirty(SceneNode &node) noexcept {
    node.markSubtreeDirty();
}

void detail::SceneNodeAccess::clearDirty(SceneNode const &node) noexcept {
    node.dirtyFlags_ = static_cast<std::uint8_t>(node.dirtyFlags_ & ~SceneNode::kOwnPaintingDirty);
}

bool detail::SceneNodeAccess::ownPaintingDirty(SceneNode const &node) noexcept {
    return (node.dirtyFlags_ & SceneNode::kOwnPaintingDirty) != 0;
}

bool detail::SceneNodeAccess::subtreeDirty(SceneNode const &node) noexcept {
    return (node.dirtyFlags_ & SceneNode::kSubtreeDirty) != 0;
}

bool detail::SceneNodeAccess::structuralDirty(SceneNode const &node) noexcept {
    return (node.dirtyFlags_ & SceneNode::kStructuralDirty) != 0;
}

void detail::SceneNodeAccess::clearSubtreeDirty(SceneNode const &node) noexcept {
    node.dirtyFlags_ = static_cast<std::uint8_t>(
        node.dirtyFlags_ & ~(SceneNode::kSubtreeDirty | SceneNode::kStructuralDirty));
}

std::uint64_t detail::SceneNodeAccess::preparedRenderOpsKey(SceneNode const &node) noexcept {
    return node.preparedRenderOpsKey_;
}

void detail::SceneNodeAccess::setPreparedRenderOpsKey(SceneNode const &node, std::uint64_t key) noexcept {
    node.preparedRenderOpsKey_ = key;
}

std::unique_ptr<PreparedRenderOps>& detail::SceneNodeAccess::preparedRenderOps(
    SceneNode const &node) noexcept {
    return node.preparedRenderOps_;
}

bool detail::SceneNodeAccess::noteDirtyPaintAndShouldBypassPrepare(
    SceneNode const &node, std::uint16_t passId) noexcept {
    constexpr std::uint8_t kDirectRenderStreakThreshold = 3;
    std::uint16_t const delta = static_cast<std::uint16_t>(passId - node.lastDirtyPaintPass_);
    if (node.consecutiveDirtyPaints_ > 0 && delta <= 2u) {
        if (node.consecutiveDirtyPaints_ < kDirectRenderStreakThreshold) {
            ++node.consecutiveDirtyPaints_;
        }
    } else {
        node.consecutiveDirtyPaints_ = 1;
    }
    node.lastDirtyPaintPass_ = passId;
    bool const bypass = node.consecutiveDirtyPaints_ >= kDirectRenderStreakThreshold;
    node.prepareBypassed_ = bypass ? 1u : 0u;
    return bypass;
}

bool detail::SceneNodeAccess::consumeReprepareAfterCooldown(
    SceneNode const &node, std::uint16_t passId) noexcept {
    if (!node.prepareBypassed_) {
        return false;
    }
    std::uint16_t const delta = static_cast<std::uint16_t>(passId - node.lastDirtyPaintPass_);
    if (delta < 2u) {
        return false;
    }
    node.prepareBypassed_ = 0;
    node.consecutiveDirtyPaints_ = 0;
    return true;
}

void detail::SceneNodeAccess::resetPrepareAdaptiveState(SceneNode const &node) noexcept {
    node.lastDirtyPaintPass_ = 0;
    node.consecutiveDirtyPaints_ = 0;
    node.prepareBypassed_ = 0;
}

} // namespace lambdaui::scenegraph
