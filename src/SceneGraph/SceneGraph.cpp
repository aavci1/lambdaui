#include <Lambda/SceneGraph/SceneGraph.hpp>

#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/SceneGraph/RasterCacheNode.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>

#include "SceneGraph/SceneNodeInternal.hpp"

#include <stdexcept>
#include <utility>

namespace lambdaui::scenegraph {

namespace {

void invalidateNodeRenderCaches(SceneNode& node) {
    detail::SceneNodeAccess::preparedRenderOps(node).reset();
    detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
    detail::SceneNodeAccess::resetPrepareAdaptiveState(node);
    if (node.kind() == SceneNodeKind::RasterCache) {
        static_cast<RasterCacheNode&>(node).invalidateCache();
    } else if (node.kind() == SceneNodeKind::Rect) {
        static_cast<RectNode&>(node).invalidateOpacityLayerCache();
        detail::SceneNodeAccess::markDirty(node);
    } else if (node.kind() == SceneNodeKind::Group) {
        detail::SceneNodeAccess::markSubtreeDirty(node);
    } else {
        detail::SceneNodeAccess::markDirty(node);
    }
    for (std::unique_ptr<SceneNode> const& child : node.children()) {
        invalidateNodeRenderCaches(*child);
    }
}

} // namespace

SceneGraph::SceneGraph() : root_(std::make_unique<SceneNode>()) {}

SceneGraph::~SceneGraph() = default;

SceneGraph::SceneGraph(std::unique_ptr<SceneNode> root) {
    setRoot(std::move(root));
}

SceneNode& SceneGraph::root() noexcept {
    return *root_;
}

SceneNode const& SceneGraph::root() const noexcept {
    return *root_;
}

void SceneGraph::setRoot(std::unique_ptr<SceneNode> root) {
    if (!root) {
        throw std::invalid_argument("SceneGraph root must not be null");
    }
    root_ = std::move(root);
}

std::unique_ptr<SceneNode> SceneGraph::releaseRoot() {
    std::unique_ptr<SceneNode> released = std::move(root_);
    root_ = std::make_unique<SceneNode>();
    return released;
}

void SceneGraph::invalidateRenderCaches() {
    if (root_) {
        invalidateNodeRenderCaches(*root_);
    }
}

} // namespace lambdaui::scenegraph
