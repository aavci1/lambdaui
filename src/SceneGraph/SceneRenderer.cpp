#include <Lambda/SceneGraph/SceneRenderer.hpp>

#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/SceneGraph/PathNode.hpp>
#include <Lambda/SceneGraph/RasterCacheNode.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/RenderNode.hpp>
#include <Lambda/SceneGraph/Renderer.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>

#include <Lambda/SceneGraph/SceneBounds.hpp>
#include "SceneGraph/SceneNodeInternal.hpp"
#include "Detail/ResizeTrace.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>

#include <Lambda/Debug/PerfCounters.hpp>

namespace lambdaui::scenegraph {

bool PreparedRenderOps::replay(Renderer& renderer) const {
    Canvas* canvas = renderer.canvas();
    return canvas && replay(*canvas);
}

namespace {

constexpr bool kEnablePreparedRenderCache = true;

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
    if (node.kind() == SceneNodeKind::Group || !node.canPrepareRenderOps() || !node.children().empty()) {
        return false;
    }
    return node.kind() != SceneNodeKind::Rect ||
           !static_cast<RectNode const&>(node).clipsContents();
}

bool canReplayPreparedGroup(SceneNode const& node) {
    Rect const bounds = detail::subtreeLocalVisualBounds(node);
    return node.kind() == SceneNodeKind::Group &&
           node.layoutFlow() == LayoutFlow::None &&
           !node.children().empty() &&
           bounds.width > 0.f &&
           bounds.height > 0.f &&
           isIdentityTransform(node.transform()) &&
           !detail::subtreeHasRasterCache(node);
}

void clearSubtreeDirtyRecursive(SceneNode const& node) noexcept {
    detail::SceneNodeAccess::clearDirty(node);
    detail::SceneNodeAccess::clearSubtreeDirty(node);
    for (std::unique_ptr<SceneNode> const& child : node.children()) {
        clearSubtreeDirtyRecursive(*child);
    }
}

enum class RenderTraversalMode : std::uint8_t {
    Normal,
    PreparedCacheBypass,
};

float rasterCacheDpiScale(Canvas* canvas) noexcept {
    return canvas ? canvas->dpiScale() : 1.f;
}

std::uint64_t preparedGroupRenderOpsKey(float dpiScale) noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    auto const* bytes = reinterpret_cast<std::uint8_t const*>(&dpiScale);
    for (std::size_t i = 0; i < sizeof(dpiScale); ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

class CanvasRenderer final : public Renderer {
  public:
    explicit CanvasRenderer(Canvas &canvas) : canvas_(canvas) {}

    void save() override { canvas_.save(); }
    void restore() override { canvas_.restore(); }
    void translate(Point offset) override { canvas_.translate(offset); }
    void transform(Mat3 const &matrix) override { canvas_.transform(matrix); }
    void clipRect(Rect rect, CornerRadius const &cornerRadius, bool antiAlias) override {
        canvas_.clipRect(rect, cornerRadius, antiAlias);
    }
    bool quickReject(Rect rect) const override { return canvas_.quickReject(rect); }
    void setOpacity(float opacity) override { canvas_.setOpacity(opacity); }
    void setBlendMode(BlendMode mode) override { canvas_.setBlendMode(mode); }
    void drawRect(Rect const &rect, CornerRadius const &cornerRadius, FillStyle const &fill, StrokeStyle const &stroke, ShadowStyle const &shadow) override {
        canvas_.drawRect(rect, cornerRadius, fill, stroke, shadow);
    }
    void drawPath(Path const &path, FillStyle const &fill, StrokeStyle const &stroke, ShadowStyle const &shadow) override {
        canvas_.drawPath(path, fill, stroke, shadow);
    }
    void drawTextLayout(TextLayout const &layout) override { canvas_.drawTextLayout(layout, Point {}); }
    void drawImage(Image const &image, Rect const &bounds, ImageFillMode fillMode) override {
        canvas_.drawImage(image, bounds, fillMode, CornerRadius {}, 1.f);
    }
    std::unique_ptr<PreparedRenderOps> prepare(SceneNode const &node) override;
    Canvas *canvas() noexcept override { return &canvas_; }

  private:
    Canvas &canvas_;
};

template<typename RenderBody>
std::unique_ptr<PreparedRenderOps> captureCanvasPreparedOps(Canvas* canvas,
                                                            RenderBody&& renderBody) {
    if (!canvas) {
        return nullptr;
    }
    std::unique_ptr<RecordedOps> recorded = canvas->beginRecordedOpsCapture();
    if (!recorded) {
        return nullptr;
    }
    try {
        renderBody();
    } catch (...) {
        canvas->endRecordedOpsCapture();
        throw;
    }
    canvas->endRecordedOpsCapture();
    return canvas->finalizeRecordedOps(std::move(recorded));
}

std::unique_ptr<PreparedRenderOps> CanvasRenderer::prepare(SceneNode const &node) {
    return captureCanvasPreparedOps(&canvas_, [&] { node.render(*this); });
}

} // namespace

struct SceneRenderer::Impl {
    explicit Impl(Canvas &canvas) : renderer(nullptr), ownedRenderer(std::make_unique<CanvasRenderer>(canvas)) {
        renderer = ownedRenderer.get();
    }

    explicit Impl(Renderer &rendererValue) : renderer(&rendererValue) {}

    void render(SceneGraph const &graph) {
        render(graph.root());
    }

    void render(SceneNode const &node) {
        debug::perf::recordSceneRenderPass();
        bool const traceResize = ::lambdaui::detail::resizeTraceEnabled();
        auto const renderStart = traceResize ? std::chrono::steady_clock::now()
                                             : std::chrono::steady_clock::time_point{};
        std::int64_t prepareElapsed = 0;
        if (kEnablePreparedRenderCache) {
            auto const prepareStart = traceResize ? std::chrono::steady_clock::now()
                                                  : std::chrono::steady_clock::time_point{};
            prepareNodeCache(node);
            if (traceResize) {
                prepareElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - prepareStart).count();
            }
        }
        auto const traversalStart = traceResize ? std::chrono::steady_clock::now()
                                                : std::chrono::steady_clock::time_point{};
        renderNode(node, 1.f, Point {});
        if (traceResize) {
            auto const traversalElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - traversalStart).count();
            auto const elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - renderStart).count();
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

    float preparedOpsDpiScale() const noexcept {
        return rasterCacheDpiScale(renderer ? renderer->canvas() : nullptr);
    }

    std::uint64_t preparedNodeKey(SceneNode const& node) const noexcept {
        if (node.kind() == SceneNodeKind::Group) {
            return preparedGroupRenderOpsKey(preparedOpsDpiScale());
        }
        return node.preparedRenderOpsKey(preparedOpsDpiScale());
    }

    bool preparedNodeKeyChanged(SceneNode const& node) const noexcept {
        if (!detail::SceneNodeAccess::preparedRenderOps(node)) {
            return false;
        }
        std::uint64_t const key = preparedNodeKey(node);
        return key != 0 && detail::SceneNodeAccess::preparedRenderOpsKey(node) != key;
    }

    bool refreshPreparedLeafForCurrentKey(SceneNode const& node) {
        if (!node.canPrepareRenderOps() || !detail::SceneNodeAccess::preparedRenderOps(node)) {
            return false;
        }
        std::uint64_t const key = preparedNodeKey(node);
        if (key == 0 || detail::SceneNodeAccess::preparedRenderOpsKey(node) == key) {
            return false;
        }
        debug::perf::recordPreparedPrepareCall();
        std::unique_ptr<PreparedRenderOps>& prepared =
            detail::SceneNodeAccess::preparedRenderOps(node);
        prepared = renderer->prepare(node);
        detail::SceneNodeAccess::setPreparedRenderOpsKey(node, prepared ? key : 0);
        return true;
    }

    template<typename DrawBody>
    std::shared_ptr<Image> rasterizeSceneLayer(Canvas& canvas,
                                               Size logicalSize,
                                               float dpiScale,
                                               DrawBody&& drawBody) {
        return rasterizeToImage(canvas, logicalSize, [this, draw = std::forward<DrawBody>(drawBody)](
                                                         Canvas& targetCanvas, Rect layerBounds) mutable {
            CanvasRenderer targetRenderer(targetCanvas);
            struct RendererRestore {
                Renderer*& renderer;
                Renderer* saved;
                ~RendererRestore() { renderer = saved; }
            };
            RendererRestore restore {renderer, renderer};
            renderer = &targetRenderer;
            draw(layerBounds);
        }, dpiScale);
    }

    void prepareNodeCache(SceneNode const &node) {
        if (!kEnablePreparedRenderCache) {
            return;
        }
        if (!detail::SceneNodeAccess::subtreeDirty(node)) {
            if (node.kind() == SceneNodeKind::Group &&
                detail::SceneNodeAccess::preparedGroupCacheCooldown(node) > 0) {
                detail::SceneNodeAccess::decrementPreparedGroupCacheCooldown(node);
                if (!detail::SceneNodeAccess::preparedGroupCacheOnCooldown(node) &&
                    !detail::SceneNodeAccess::preparedRenderOps(node) &&
                    canReplayPreparedGroup(node)) {
                    debug::perf::recordPreparedPrepareCall();
                    detail::SceneNodeAccess::preparedRenderOps(node) = prepareSubtree(node);
                    detail::SceneNodeAccess::setPreparedRenderOpsKey(node, preparedNodeKey(node));
                }
            }
            return;
        }
        if (node.kind() == SceneNodeKind::RasterCache) {
            const_cast<RasterCacheNode&>(static_cast<RasterCacheNode const&>(node)).invalidateCache();
            detail::SceneNodeAccess::preparedRenderOps(node).reset();
            detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
            clearSubtreeDirtyRecursive(node);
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
        bool const hadPreparedGroup =
            node.kind() == SceneNodeKind::Group &&
            static_cast<bool>(detail::SceneNodeAccess::preparedRenderOps(node));
        if (node.kind() != SceneNodeKind::Group && node.canPrepareRenderOps()) {
            std::unique_ptr<PreparedRenderOps> &prepared =
                detail::SceneNodeAccess::preparedRenderOps(node);
            std::uint64_t const key = preparedNodeKey(node);
            bool const keyChanged = prepared &&
                                    detail::SceneNodeAccess::preparedRenderOpsKey(node) != key;
            if (detail::SceneNodeAccess::ownPaintingDirty(node) || !prepared || keyChanged) {
                debug::perf::recordPreparedPrepareCall();
                prepared = renderer->prepare(node);
                detail::SceneNodeAccess::setPreparedRenderOpsKey(node, prepared ? key : 0);
                detail::SceneNodeAccess::clearDirty(node);
            }
        } else if (node.kind() != SceneNodeKind::Group) {
            detail::SceneNodeAccess::preparedRenderOps(node).reset();
            detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
            if (detail::SceneNodeAccess::ownPaintingDirty(node)) {
                detail::SceneNodeAccess::clearDirty(node);
            }
        } else {
            std::unique_ptr<PreparedRenderOps> &prepared =
                detail::SceneNodeAccess::preparedRenderOps(node);
            if (prepared) {
                // A previously cached group that becomes dirty is probably on an animated path.
                // Drop the broad cache and let stable child groups continue replaying independently.
                prepared.reset();
                detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
                detail::SceneNodeAccess::startPreparedGroupCacheCooldown(node);
            }
            if (detail::SceneNodeAccess::ownPaintingDirty(node)) {
                detail::SceneNodeAccess::clearDirty(node);
            }
        }

        for (std::unique_ptr<SceneNode> const &child : node.children()) {
            prepareNodeCache(*child);
        }

        if (node.kind() == SceneNodeKind::Group && !hadPreparedGroup &&
            !detail::SceneNodeAccess::preparedGroupCacheOnCooldown(node) &&
            !detail::SceneNodeAccess::preparedRenderOps(node) &&
            canReplayPreparedGroup(node)) {
            debug::perf::recordPreparedPrepareCall();
            detail::SceneNodeAccess::preparedRenderOps(node) = prepareSubtree(node);
            detail::SceneNodeAccess::setPreparedRenderOpsKey(node, preparedNodeKey(node));
        }

        detail::SceneNodeAccess::clearSubtreeDirty(node);
    }

    bool renderRasterCacheNode(RasterCacheNode const& node, float nodeOpacity,
                               Point accumulatedTranslation) {
        Canvas *canvas = renderer->canvas();
        if (!canvas) {
            return false;
        }
        Size const logicalSize = node.size();
        if (logicalSize.width <= 0.f || logicalSize.height <= 0.f) {
            return true;
        }
        Rect const worldBounds = detail::transformBounds(
            Mat3::translate(accumulatedTranslation) * node.transform(),
            Rect::sharp(0.f, 0.f, logicalSize.width, logicalSize.height));
        if (renderer->quickReject(worldBounds)) {
            debug::perf::recordSceneQuickReject();
            return true;
        }
        float const dpiScale = rasterCacheDpiScale(canvas);
        std::shared_ptr<Image> cached =
            node.hasValidCache(logicalSize, dpiScale) ? node.cachedImage() : nullptr;
        if (!cached) {
            cached = rasterizeSceneLayer(*canvas, logicalSize, dpiScale, [this, &node](Rect) {
                for (std::unique_ptr<SceneNode> const &child : node.children()) {
                    renderNode(*child, 1.f, Point {}, false, RenderTraversalMode::PreparedCacheBypass);
                }
            });
            if (!cached) {
                return false;
            }
            node.setCachedImage(cached, logicalSize, dpiScale);
            node.noteRasterized();
        }

        renderer->save();
        if (!isZeroOffset(accumulatedTranslation)) {
            renderer->translate(accumulatedTranslation);
        }
        if (!isIdentityTransform(node.transform())) {
            renderer->transform(node.transform());
        }
        renderer->setOpacity(nodeOpacity);
        renderer->drawImage(*cached, Rect::sharp(0.f, 0.f, logicalSize.width, logicalSize.height),
                            ImageFillMode::Stretch);
        renderer->restore();
        detail::SceneNodeAccess::clearDirty(node);
        detail::SceneNodeAccess::clearSubtreeDirty(node);
        return true;
    }

    bool renderFlattenedOpacityNode(RectNode const& node,
                                    float nodeOpacity,
                                    Point accumulatedTranslation) {
        if (nodeOpacity <= 0.f) {
            return true;
        }
        Canvas *canvas = renderer->canvas();
        if (!canvas) {
            return false;
        }
        Rect const visualBounds = detail::subtreeLocalVisualBounds(node);
        if (visualBounds.width <= 0.f || visualBounds.height <= 0.f) {
            return true;
        }
        Rect const worldBounds = detail::transformBounds(
            Mat3::translate(accumulatedTranslation) * node.transform(), visualBounds);
        if (renderer->quickReject(worldBounds)) {
            debug::perf::recordSceneQuickReject();
            return true;
        }
        Size const logicalSize{visualBounds.width, visualBounds.height};
        float const dpiScale = rasterCacheDpiScale(canvas);
        std::shared_ptr<Image> cached =
            node.hasValidOpacityLayerCache(logicalSize, dpiScale) ? node.opacityLayerImage() : nullptr;
        if (!cached) {
            cached = rasterizeSceneLayer(*canvas, logicalSize, dpiScale, [this, &node, visualBounds](Rect) {
                renderer->save();
                renderer->translate(Point{-visualBounds.x, -visualBounds.y});
                node.render(*renderer);
                if (node.clipsContents()) {
                    renderer->save();
                    renderer->clipRect(Rect::sharp(0.f, 0.f, node.size().width, node.size().height),
                                       node.cornerRadius());
                }
                for (std::unique_ptr<SceneNode> const& child : node.children()) {
                    renderNode(*child, 1.f, Point {}, false, RenderTraversalMode::PreparedCacheBypass);
                }
                if (node.clipsContents()) {
                    renderer->restore();
                }
                renderer->restore();
            });
            if (!cached) {
                return false;
            }
            node.setOpacityLayerImage(cached, logicalSize, dpiScale);
            node.noteOpacityLayerRasterized();
        }

        renderer->save();
        if (!isZeroOffset(accumulatedTranslation)) {
            renderer->translate(accumulatedTranslation);
        }
        if (!isIdentityTransform(node.transform())) {
            renderer->transform(node.transform());
        }
        renderer->setOpacity(nodeOpacity);
        renderer->drawImage(*cached,
                            Rect::sharp(visualBounds.x, visualBounds.y,
                                        logicalSize.width, logicalSize.height),
                            ImageFillMode::Stretch);
        renderer->restore();
        return true;
    }

    bool replayPreparedWithState(std::unique_ptr<PreparedRenderOps>& prepared,
                                 SceneNode const& node,
                                 Point translation,
                                 Mat3 const* transform,
                                 float opacity,
                                 bool collectCounters) {
        if (!prepared) {
            return false;
        }
        bool const needsState = !isZeroOffset(translation) ||
                                (transform && !isIdentityTransform(*transform)) ||
                                opacity != 1.f;
        if (needsState) {
            renderer->save();
            if (!isZeroOffset(translation)) {
                renderer->translate(translation);
            }
            if (transform && !isIdentityTransform(*transform)) {
                renderer->transform(*transform);
            }
            if (opacity != 1.f) {
                renderer->setOpacity(opacity);
            }
        }
        if (collectCounters) {
            debug::perf::recordPreparedReplayCall();
        }
        bool const replayed = prepared->replay(*renderer);
        if (collectCounters) {
            debug::perf::recordPreparedReplayResult(replayed);
        }
        if (needsState) {
            renderer->restore();
        }
        if (!replayed && !prepared->reusableAfterReplayFailure()) {
            prepared.reset();
            detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
        }
        return replayed;
    }

    std::unique_ptr<PreparedRenderOps> prepareSubtree(SceneNode const &node) {
        Canvas *canvas = renderer->canvas();
        if (!canvas) {
            return nullptr;
        }
        return captureCanvasPreparedOps(canvas, [&] {
            for (std::unique_ptr<SceneNode> const &child : node.children()) {
                renderNode(*child, 1.f, Point {}, false, RenderTraversalMode::PreparedCacheBypass);
            }
        });
    }

    void renderNode(SceneNode const &node, float inheritedOpacity, Point inheritedTranslation,
                    bool collectCounters = true,
                    RenderTraversalMode mode = RenderTraversalMode::Normal) {
        bool const usePreparedCache =
            mode == RenderTraversalMode::Normal && node.transform().isTranslationOnly();
        if (collectCounters) {
            debug::perf::recordSceneNodeVisit(node.kind() == SceneNodeKind::Group);
        }
        float nodeOpacity = inheritedOpacity;
        if (node.kind() == SceneNodeKind::Rect) {
            nodeOpacity *= static_cast<RectNode const &>(node).opacity();
        }

        Rect const bounds = node.bounds();
        Point const nodePosition {bounds.x, bounds.y};
        Point const accumulatedTranslation = inheritedTranslation + nodePosition;
        Rect const localBounds = node.localBounds();
        bool const clipsContents =
            node.kind() == SceneNodeKind::Rect &&
            static_cast<RectNode const &>(node).clipsContents();

        if (node.kind() == SceneNodeKind::RasterCache &&
            renderRasterCacheNode(static_cast<RasterCacheNode const&>(node), nodeOpacity,
                                  accumulatedTranslation)) {
            return;
        }

        if (node.kind() == SceneNodeKind::Rect) {
            RectNode const& rectNode = static_cast<RectNode const&>(node);
            if (rectNode.flattenOpacity() && rectNode.opacity() < 1.f && !rectNode.children().empty() &&
                renderFlattenedOpacityNode(rectNode, nodeOpacity, accumulatedTranslation)) {
                return;
            }
        }

        if (node.kind() == SceneNodeKind::Group && usePreparedCache &&
            kEnablePreparedRenderCache && !detail::SceneNodeAccess::subtreeDirty(node) &&
            canReplayPreparedGroup(node)) {
            Rect const visualBounds = detail::subtreeLocalVisualBounds(node);
            if (visualBounds.width > 0.f && visualBounds.height > 0.f &&
                renderer->quickReject(offsetRect(visualBounds, accumulatedTranslation))) {
                if (collectCounters) {
                    debug::perf::recordSceneQuickReject();
                }
                return;
            }
            std::unique_ptr<PreparedRenderOps> &prepared =
                detail::SceneNodeAccess::preparedRenderOps(node);
            if (prepared) {
                if (preparedNodeKeyChanged(node)) {
                    prepared.reset();
                    detail::SceneNodeAccess::setPreparedRenderOpsKey(node, 0);
                    detail::SceneNodeAccess::markSubtreeDirty(const_cast<SceneNode&>(node));
                }
            }
            if (prepared) {
                if (replayPreparedWithState(prepared, node, accumulatedTranslation, nullptr,
                                            nodeOpacity, collectCounters)) {
                    return;
                }
            }
        }

        if (node.kind() == SceneNodeKind::Group &&
            !clipsContents &&
            isIdentityTransform(node.transform())) {
            Rect const visualBounds = detail::subtreeLocalVisualBounds(node);
            if (visualBounds.width > 0.f && visualBounds.height > 0.f &&
                renderer->quickReject(offsetRect(visualBounds, accumulatedTranslation))) {
                if (collectCounters) {
                    debug::perf::recordSceneQuickReject();
                }
                return;
            }
            for (std::unique_ptr<SceneNode> const &child : node.children()) {
                renderNode(*child, nodeOpacity, accumulatedTranslation, collectCounters, mode);
            }
            return;
        }

        if (node.kind() != SceneNodeKind::Group && usePreparedCache && kEnablePreparedRenderCache &&
            canReplayPreparedLeaf(node)) {
            if (localBounds.width > 0.f && localBounds.height > 0.f) {
                Rect const translatedBounds = detail::transformBounds(
                    Mat3::translate(accumulatedTranslation) * node.transform(), localBounds);
                if (renderer->quickReject(translatedBounds)) {
                    if (collectCounters) {
                        debug::perf::recordSceneQuickReject();
                    }
                    return;
                }
            }

            std::unique_ptr<PreparedRenderOps> &prepared =
                detail::SceneNodeAccess::preparedRenderOps(node);
            refreshPreparedLeafForCurrentKey(node);
            if (replayPreparedWithState(prepared, node, accumulatedTranslation, &node.transform(),
                                        nodeOpacity, collectCounters)) {
                return;
            }
        }

        renderer->save();
        if (!isZeroOffset(accumulatedTranslation)) {
            renderer->translate(accumulatedTranslation);
        }
        if (!isIdentityTransform(node.transform())) {
            renderer->transform(node.transform());
        }
        renderer->setOpacity(nodeOpacity);

        Rect const rejectLocalBounds =
            (node.kind() == SceneNodeKind::Group || (!node.children().empty() && !clipsContents))
                ? detail::subtreeLocalVisualBounds(node)
                : localBounds;
        if (rejectLocalBounds.width > 0.f && rejectLocalBounds.height > 0.f &&
            renderer->quickReject(rejectLocalBounds)) {
            if (collectCounters) {
                debug::perf::recordSceneQuickReject();
            }
            renderer->restore();
            return;
        }

        if (node.kind() != SceneNodeKind::Group) {
            if (!usePreparedCache || !kEnablePreparedRenderCache || !node.canPrepareRenderOps()) {
                if (collectCounters) {
                    debug::perf::recordLiveLeafRender();
                }
                node.render(*renderer);
            } else {
                std::unique_ptr<PreparedRenderOps> &prepared =
                    detail::SceneNodeAccess::preparedRenderOps(node);
                refreshPreparedLeafForCurrentKey(node);
                if (!prepared) {
                    if (collectCounters) {
                        debug::perf::recordLiveLeafRender();
                    }
                    node.render(*renderer);
                } else {
                    if (!replayPreparedWithState(prepared, node, Point {}, nullptr, 1.f,
                                                 collectCounters)) {
                        if (collectCounters) {
                            debug::perf::recordLiveLeafRender();
                        }
                        node.render(*renderer);
                    }
                }
            }
        }

        if (clipsContents) {
            RectNode const &rectNode = static_cast<RectNode const &>(node);
            renderer->clipRect(Rect::sharp(0.f, 0.f, node.size().width, node.size().height),
                               rectNode.cornerRadius());
        }

        RenderTraversalMode const childMode =
            mode == RenderTraversalMode::PreparedCacheBypass ||
                    node.kind() == SceneNodeKind::RasterCache ||
                    !node.transform().isTranslationOnly()
                ? RenderTraversalMode::PreparedCacheBypass
                : mode;
        for (std::unique_ptr<SceneNode> const &child : node.children()) {
            renderNode(*child, nodeOpacity, Point {}, collectCounters, childMode);
        }

        renderer->restore();
    }

    Renderer *renderer = nullptr;
    std::unique_ptr<Renderer> ownedRenderer;
};

SceneRenderer::SceneRenderer(Canvas &canvas) : impl_(std::make_unique<Impl>(canvas)) {}

SceneRenderer::SceneRenderer(Renderer &renderer) : impl_(std::make_unique<Impl>(renderer)) {}

SceneRenderer::~SceneRenderer() = default;

void SceneRenderer::render(SceneGraph const &graph) {
    debug::perf::ScopedTimer perfTimer(debug::perf::TimedMetric::SceneRender);
    impl_->render(graph);
}

void SceneRenderer::render(SceneNode const &node) {
    debug::perf::ScopedTimer perfTimer(debug::perf::TimedMetric::SceneRender);
    impl_->render(node);
}

} // namespace lambdaui::scenegraph
