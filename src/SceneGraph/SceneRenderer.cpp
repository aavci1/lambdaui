#include <Lambda/SceneGraph/SceneRenderer.hpp>

#include <Lambda/Debug/PerfCounters.hpp>
#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/SceneGraph/PathNode.hpp>
#include <Lambda/SceneGraph/RasterCacheNode.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/RenderNode.hpp>
#include <Lambda/SceneGraph/SceneBounds.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>

#include "Detail/ResizeTrace.hpp"
#include "SceneGraph/SceneNodeInternal.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>

namespace lambdaui::scenegraph {

namespace {

bool isZeroOffset(Point offset) noexcept {
    return offset.x == 0.f && offset.y == 0.f;
}

bool isIdentityTransform(Mat3 const& matrix, float eps = 1e-6f) noexcept {
    return std::abs(matrix.m[0] - 1.f) <= eps &&
           std::abs(matrix.m[1]) <= eps &&
           std::abs(matrix.m[2]) <= eps &&
           std::abs(matrix.m[3]) <= eps &&
           std::abs(matrix.m[4] - 1.f) <= eps &&
           std::abs(matrix.m[5]) <= eps &&
           std::abs(matrix.m[6]) <= eps &&
           std::abs(matrix.m[7]) <= eps &&
           std::abs(matrix.m[8] - 1.f) <= eps;
}

Rect offsetRect(Rect rect, Point offset) noexcept {
    rect.x += offset.x;
    rect.y += offset.y;
    return rect;
}

bool canReplayPreparedLeaf(SceneNode const& node) {
    if (node.kind() == SceneNodeKind::Group || !node.canPrepareRenderOps() ||
        !node.children().empty()) {
        return false;
    }
    return node.kind() != SceneNodeKind::Rect ||
           !static_cast<RectNode const&>(node).clipsContents();
}

void invalidateSubtreeCachesAndClearDirty(SceneNode const& node) noexcept {
    if (node.kind() == SceneNodeKind::RasterCache) {
        const_cast<RasterCacheNode&>(static_cast<RasterCacheNode const&>(node)).invalidateCache();
    } else if (node.kind() == SceneNodeKind::Rect) {
        static_cast<RectNode const&>(node).invalidateOpacityLayerCache();
    }
    if (node.kind() != SceneNodeKind::Group) {
        detail::SceneNodeAccess::preparedRenderOps(node).reset();
        detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
        detail::SceneNodeAccess::resetPrepareAdaptiveState(node);
    }
    detail::SceneNodeAccess::clearDirty(node);
    detail::SceneNodeAccess::clearSubtreeDirty(node);
    for (std::unique_ptr<SceneNode> const& child : node.children()) {
        invalidateSubtreeCachesAndClearDirty(*child);
    }
}

enum class RenderTraversalMode : std::uint8_t {
    Normal,
    PreparedCacheBypass,
};

template <typename RenderBody>
std::unique_ptr<PreparedRenderOps> captureCanvasPreparedOps(Canvas& canvas,
                                                            RenderBody&& renderBody) {
    std::unique_ptr<RecordedOps> recorded = canvas.beginRecordedOpsCapture();
    if (!recorded) {
        return nullptr;
    }
    try {
        renderBody();
    } catch (...) {
        canvas.endRecordedOpsCapture();
        throw;
    }
    canvas.endRecordedOpsCapture();
    return canvas.finalizeRecordedOps(std::move(recorded));
}

bool refreshPreparedLeafForCurrentKey(Canvas& canvas, SceneNode const& node, std::uint16_t passId) {
    if (!node.canPrepareRenderOps()) {
        return false;
    }
    std::unique_ptr<PreparedRenderOps>& prepared =
        detail::SceneNodeAccess::preparedRenderOps(node);
    if (!prepared) {
        if (!detail::SceneNodeAccess::consumeReprepareAfterCooldown(node, passId)) {
            return false;
        }
        std::uint64_t const key = node.preparedRenderOpsKey(canvas.dpiScale());
        debug::perf::recordPreparedPrepareCall();
        prepared = captureCanvasPreparedOps(canvas, [&] { node.render(canvas); });
        detail::SceneNodeAccess::setPreparedRenderOpsKey(node, prepared ? key : 0);
        return prepared != nullptr;
    }
    std::uint64_t const key = node.preparedRenderOpsKey(canvas.dpiScale());
    if (key == 0 || detail::SceneNodeAccess::preparedRenderOpsKey(node) == key) {
        return false;
    }
    debug::perf::recordPreparedPrepareCall();
    prepared = captureCanvasPreparedOps(canvas, [&] { node.render(canvas); });
    detail::SceneNodeAccess::setPreparedRenderOpsKey(node, prepared ? key : 0);
    return true;
}

void prepareNodeCache(Canvas& canvas, SceneNode const& node, std::uint16_t passId) {
    if (!detail::SceneNodeAccess::subtreeDirty(node)) {
        return;
    }
    if (node.kind() == SceneNodeKind::RasterCache) {
        bool contentChanged =
            detail::SceneNodeAccess::ownPaintingDirty(node) ||
            detail::SceneNodeAccess::structuralDirty(node);
        if (!contentChanged) {
            for (std::unique_ptr<SceneNode> const& child : node.children()) {
                if (detail::SceneNodeAccess::subtreeDirty(*child)) {
                    contentChanged = true;
                    break;
                }
            }
        }
        if (contentChanged) {
            invalidateSubtreeCachesAndClearDirty(node);
        } else {
            detail::SceneNodeAccess::clearSubtreeDirty(node);
        }
        return;
    }
    if (node.kind() == SceneNodeKind::Rect) {
        bool contentChanged =
            detail::SceneNodeAccess::ownPaintingDirty(node) ||
            detail::SceneNodeAccess::structuralDirty(node);
        if (!contentChanged) {
            for (std::unique_ptr<SceneNode> const& child : node.children()) {
                if (detail::SceneNodeAccess::subtreeDirty(*child)) {
                    contentChanged = true;
                    break;
                }
            }
        }
        if (contentChanged) {
            static_cast<RectNode const&>(node).invalidateOpacityLayerCache();
        }
    }
    if (node.kind() != SceneNodeKind::Group && node.canPrepareRenderOps()) {
        std::unique_ptr<PreparedRenderOps>& prepared =
            detail::SceneNodeAccess::preparedRenderOps(node);
        bool const ownDirty = detail::SceneNodeAccess::ownPaintingDirty(node);
        std::uint64_t const key = node.preparedRenderOpsKey(canvas.dpiScale());
        bool const keyChanged =
            prepared && detail::SceneNodeAccess::preparedRenderOpsKey(node) != key;
        if (ownDirty || keyChanged) {
            if (ownDirty && detail::SceneNodeAccess::noteDirtyPaintAndShouldBypassPrepare(node, passId)) {
                prepared.reset();
                detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
                detail::SceneNodeAccess::clearDirty(node);
            } else {
                debug::perf::recordPreparedPrepareCall();
                prepared = captureCanvasPreparedOps(canvas, [&] { node.render(canvas); });
                detail::SceneNodeAccess::setPreparedRenderOpsKey(node, prepared ? key : 0);
                detail::SceneNodeAccess::clearDirty(node);
            }
        }
    } else {
        if (node.kind() != SceneNodeKind::Group) {
            detail::SceneNodeAccess::preparedRenderOps(node).reset();
            detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
            detail::SceneNodeAccess::resetPrepareAdaptiveState(node);
        }
        if (detail::SceneNodeAccess::ownPaintingDirty(node)) {
            detail::SceneNodeAccess::clearDirty(node);
        }
    }

    for (std::unique_ptr<SceneNode> const& child : node.children()) {
        prepareNodeCache(canvas, *child, passId);
    }

    detail::SceneNodeAccess::clearSubtreeDirty(node);
}

bool replayPreparedWithState(Canvas& canvas,
                             std::unique_ptr<PreparedRenderOps>& prepared,
                             SceneNode const& node,
                             Point translation,
                             Mat3 const* transform,
                             float opacity,
                             bool collectCounters) {
    if (!prepared) {
        return false;
    }
    bool const hasNonIdentityTransform = transform && !isIdentityTransform(*transform);
    bool const translationOnlyTransform =
        hasNonIdentityTransform && transform->isTranslationOnly();
    if (collectCounters) {
        debug::perf::recordPreparedReplayCall();
    }
    bool replayed = false;
    if (!hasNonIdentityTransform) {
        replayed = prepared->replayTranslated(canvas, translation, opacity);
    } else if (translationOnlyTransform) {
        Point const combinedTranslation{
            translation.x + transform->m[6],
            translation.y + transform->m[7],
        };
        replayed = prepared->replayTranslated(canvas, combinedTranslation, opacity);
    } else {
        canvas.save();
        if (!isZeroOffset(translation)) {
            canvas.translate(translation);
        }
        canvas.transform(*transform);
        if (opacity != 1.f) {
            canvas.setOpacity(opacity);
        }
        replayed = prepared->replay(canvas);
        canvas.restore();
    }
    if (collectCounters) {
        debug::perf::recordPreparedReplayResult(replayed);
    }
    if (!replayed && !prepared->reusableAfterReplayFailure()) {
        prepared.reset();
        detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
        detail::SceneNodeAccess::markDirty(const_cast<SceneNode&>(node));
    }
    return replayed;
}

template <typename GetCachedFn, typename StoreCachedFn, typename DrawBodyFn>
bool renderOffscreenLayer(Canvas& canvas,
                          SceneNode const& node,
                          Rect localLayerRect,
                          float nodeOpacity,
                          Point accumulatedTranslation,
                          GetCachedFn&& getCached,
                          StoreCachedFn&& storeCached,
                          DrawBodyFn&& drawBody) {
    Size const logicalSize{localLayerRect.width, localLayerRect.height};
    if (logicalSize.width <= 0.f || logicalSize.height <= 0.f) {
        return true;
    }
    Rect const worldBounds = node.hasTransform()
        ? detail::transformBounds(
              Mat3::translate(accumulatedTranslation) * node.transform(), localLayerRect)
        : offsetRect(localLayerRect, accumulatedTranslation);
    if (canvas.quickReject(worldBounds)) {
        debug::perf::recordSceneQuickReject();
        return true;
    }
    float const dpiScale = canvas.dpiScale();
    std::shared_ptr<Image> cached = getCached(logicalSize, dpiScale);
    if (!cached) {
        cached = rasterizeToImage(
            canvas,
            logicalSize,
            [draw = std::forward<DrawBodyFn>(drawBody)](Canvas& targetCanvas, Rect layerBounds) mutable {
                draw(targetCanvas, layerBounds);
            },
            dpiScale);
        if (!cached) {
            return false;
        }
        storeCached(cached, logicalSize, dpiScale);
    }

    canvas.save();
    if (!isZeroOffset(accumulatedTranslation)) {
        canvas.translate(accumulatedTranslation);
    }
    if (node.hasTransform() && !isIdentityTransform(node.transform())) {
        canvas.transform(node.transform());
    }
    canvas.setOpacity(nodeOpacity);
    canvas.drawImage(*cached, localLayerRect, ImageFillMode::Stretch, CornerRadius{}, 1.f);
    canvas.restore();
    return true;
}

void renderNode(Canvas& canvas,
                SceneNode const& node,
                float inheritedOpacity,
                Point inheritedTranslation,
                std::uint16_t passId,
                bool collectCounters = true,
                RenderTraversalMode mode = RenderTraversalMode::Normal) {
    bool const hasTransform = node.hasTransform();
    bool const identityTransform = !hasTransform || isIdentityTransform(node.transform());
    bool const translationOnly = !hasTransform || node.transform().isTranslationOnly();
    bool const usePreparedCache = mode == RenderTraversalMode::Normal && translationOnly;
    if (collectCounters) {
        debug::perf::recordSceneNodeVisit();
    }
    float nodeOpacity = inheritedOpacity;
    if (node.kind() == SceneNodeKind::Rect) {
        nodeOpacity *= static_cast<RectNode const&>(node).opacity();
    }
    if (nodeOpacity <= 0.f) {
        return;
    }

    Rect const bounds = node.bounds();
    Point const nodePosition{bounds.x, bounds.y};
    Point const accumulatedTranslation = inheritedTranslation + nodePosition;
    Rect const localBounds = node.localBounds();
    bool const clipsContents =
        node.kind() == SceneNodeKind::Rect &&
        static_cast<RectNode const&>(node).clipsContents();

    if (node.kind() == SceneNodeKind::RasterCache) {
        auto const& rasterNode = static_cast<RasterCacheNode const&>(node);
        Rect const layerRect = Rect::sharp(0.f, 0.f, rasterNode.size().width, rasterNode.size().height);
        if (renderOffscreenLayer(
                canvas,
                rasterNode,
                layerRect,
                nodeOpacity,
                accumulatedTranslation,
                [&](Size sz, float dpi) -> std::shared_ptr<Image> {
                    return rasterNode.hasValidCache(sz, dpi) ? rasterNode.cachedImage() : nullptr;
                },
                [&](std::shared_ptr<Image> img, Size sz, float dpi) {
                    rasterNode.setCachedImage(std::move(img), sz, dpi);
                    rasterNode.noteRasterized();
                },
                [&](Canvas& targetCanvas, Rect) {
                    for (std::unique_ptr<SceneNode> const& child : rasterNode.children()) {
                        renderNode(targetCanvas, *child, 1.f, Point{}, passId, false,
                                   RenderTraversalMode::PreparedCacheBypass);
                    }
                })) {
            detail::SceneNodeAccess::clearDirty(rasterNode);
            detail::SceneNodeAccess::clearSubtreeDirty(rasterNode);
            return;
        }
    }

    if (node.kind() == SceneNodeKind::Rect) {
        RectNode const& rectNode = static_cast<RectNode const&>(node);
        if (rectNode.flattenOpacity() && rectNode.opacity() < 1.f && !rectNode.children().empty()) {
            if (nodeOpacity <= 0.f) {
                return;
            }
            Rect const visualBounds = detail::subtreeLocalVisualBounds(rectNode);
            if (renderOffscreenLayer(
                    canvas,
                    rectNode,
                    visualBounds,
                    nodeOpacity,
                    accumulatedTranslation,
                    [&](Size sz, float dpi) -> std::shared_ptr<Image> {
                        return rectNode.hasValidOpacityLayerCache(sz, dpi)
                                   ? rectNode.opacityLayerImage()
                                   : nullptr;
                    },
                    [&](std::shared_ptr<Image> img, Size sz, float dpi) {
                        rectNode.setOpacityLayerImage(std::move(img), sz, dpi);
                        rectNode.noteOpacityLayerRasterized();
                    },
                    [&](Canvas& targetCanvas, Rect) {
                        targetCanvas.save();
                        targetCanvas.translate(Point{-visualBounds.x, -visualBounds.y});
                        rectNode.render(targetCanvas);
                        if (rectNode.clipsContents()) {
                            targetCanvas.save();
                            targetCanvas.clipRect(
                                Rect::sharp(0.f, 0.f, rectNode.size().width, rectNode.size().height),
                                rectNode.cornerRadius());
                        }
                        for (std::unique_ptr<SceneNode> const& child : rectNode.children()) {
                            renderNode(targetCanvas, *child, 1.f, Point{}, passId, false,
                                       RenderTraversalMode::PreparedCacheBypass);
                        }
                        if (rectNode.clipsContents()) {
                            targetCanvas.restore();
                        }
                        targetCanvas.restore();
                    })) {
                return;
            }
        }
    }

    if (node.kind() == SceneNodeKind::Group && !clipsContents && identityTransform) {
        Rect const visualBounds = detail::subtreeLocalVisualBounds(node);
        if (visualBounds.width > 0.f && visualBounds.height > 0.f &&
            canvas.quickReject(offsetRect(visualBounds, accumulatedTranslation))) {
            if (collectCounters) {
                debug::perf::recordSceneQuickReject();
            }
            return;
        }
        for (std::unique_ptr<SceneNode> const& child : node.children()) {
            renderNode(canvas, *child, nodeOpacity, accumulatedTranslation, passId, collectCounters, mode);
        }
        return;
    }

    if (node.kind() != SceneNodeKind::Group && usePreparedCache && canReplayPreparedLeaf(node)) {
        if (localBounds.width > 0.f && localBounds.height > 0.f) {
            Rect const translatedBounds = hasTransform
                ? detail::transformBounds(
                      Mat3::translate(accumulatedTranslation) * node.transform(), localBounds)
                : offsetRect(localBounds, accumulatedTranslation);
            if (canvas.quickReject(translatedBounds)) {
                if (collectCounters) {
                    debug::perf::recordSceneQuickReject();
                }
                return;
            }
        }

        std::unique_ptr<PreparedRenderOps>& prepared =
            detail::SceneNodeAccess::preparedRenderOps(node);
        refreshPreparedLeafForCurrentKey(canvas, node, passId);
        if (replayPreparedWithState(canvas, prepared, node, accumulatedTranslation,
                                    hasTransform ? &node.transform() : nullptr,
                                    nodeOpacity, collectCounters)) {
            return;
        }
    }

    canvas.save();
    if (!isZeroOffset(accumulatedTranslation)) {
        canvas.translate(accumulatedTranslation);
    }
    if (!identityTransform) {
        canvas.transform(node.transform());
    }
    canvas.setOpacity(nodeOpacity);

    Rect const rejectLocalBounds =
        (node.kind() == SceneNodeKind::Group || (!node.children().empty() && !clipsContents))
            ? detail::subtreeLocalVisualBounds(node)
            : localBounds;
    if (rejectLocalBounds.width > 0.f && rejectLocalBounds.height > 0.f &&
        canvas.quickReject(rejectLocalBounds)) {
        if (collectCounters) {
            debug::perf::recordSceneQuickReject();
        }
        canvas.restore();
        return;
    }

    if (node.kind() != SceneNodeKind::Group) {
        if (!usePreparedCache || !node.canPrepareRenderOps()) {
            node.render(canvas);
        } else {
            std::unique_ptr<PreparedRenderOps>& prepared =
                detail::SceneNodeAccess::preparedRenderOps(node);
            refreshPreparedLeafForCurrentKey(canvas, node, passId);
            if (!prepared ||
                !replayPreparedWithState(canvas, prepared, node, Point{}, nullptr, 1.f,
                                         collectCounters)) {
                node.render(canvas);
            }
        }
    }

    if (clipsContents) {
        RectNode const& rectNode = static_cast<RectNode const&>(node);
        canvas.clipRect(Rect::sharp(0.f, 0.f, node.size().width, node.size().height),
                        rectNode.cornerRadius());
    }

    RenderTraversalMode const childMode =
        mode == RenderTraversalMode::PreparedCacheBypass ||
                node.kind() == SceneNodeKind::RasterCache ||
                !translationOnly
            ? RenderTraversalMode::PreparedCacheBypass
            : mode;
    for (std::unique_ptr<SceneNode> const& child : node.children()) {
        renderNode(canvas, *child, nodeOpacity, Point{}, passId, collectCounters, childMode);
    }

    canvas.restore();
}

} // namespace

void render(Canvas& canvas, SceneNode const& node) {
    debug::perf::ScopedTimer perfTimer(debug::perf::TimedMetric::SceneRender);
    debug::perf::recordSceneRenderPass();
    bool const traceResize = ::lambdaui::detail::resizeTraceEnabled();
    auto const renderStart = traceResize ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
    auto const prepareStart = traceResize ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    static std::uint32_t nextPassCounter = 1;
    std::uint16_t const passId = static_cast<std::uint16_t>(nextPassCounter++);
    prepareNodeCache(canvas, node, passId);
    std::int64_t const prepareElapsed = traceResize
        ? std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - prepareStart)
              .count()
        : 0;
    auto const traversalStart = traceResize ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
    renderNode(canvas, node, 1.f, Point{}, passId);
    if (traceResize) {
        auto const traversalElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - traversalStart)
            .count();
        auto const elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - renderStart)
            .count();
        std::string_view const rootKind = sceneNodeKindName(node.kind());
        LAMBDA_RESIZE_TRACE("scene-render",
                            "root=%.*s dirty=%d prepare=%.3fms traversal=%.3fms elapsed=%.3fms\n",
                            static_cast<int>(rootKind.size()),
                            rootKind.data(),
                            detail::SceneNodeAccess::subtreeDirty(node) ? 1 : 0,
                            static_cast<double>(prepareElapsed) / 1000.0,
                            static_cast<double>(traversalElapsed) / 1000.0,
                            static_cast<double>(elapsed) / 1000.0);
    }
}

void render(Canvas& canvas, SceneGraph const& graph) {
    render(canvas, graph.root());
}

} // namespace lambdaui::scenegraph
