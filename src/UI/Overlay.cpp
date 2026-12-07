#include <Lambda/UI/Overlay.hpp>

#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/Window.hpp>
#include <Lambda/UI/Detail/Runtime.hpp>
#include <Lambda/UI/Element.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/InteractionData.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/SceneInteraction.hpp>

#include "UI/ViewLayout/OverlayLayout.hpp"

#include <algorithm>
#include <cassert>
#include <tuple>
#include <utility>

namespace lambdaui {

namespace {

LayoutConstraints overlayConstraints(Size windowSize, OverlayConfig const& config) {
  LayoutConstraints constraints{};
  constraints.minWidth = 0.f;
  constraints.minHeight = 0.f;
  constraints.maxWidth = windowSize.width;
  constraints.maxHeight = windowSize.height;
  if (config.maxSize) {
    if (config.maxSize->width > 0.f) {
      constraints.maxWidth = std::min(constraints.maxWidth, config.maxSize->width);
    }
    if (config.maxSize->height > 0.f) {
      constraints.maxHeight = std::min(constraints.maxHeight, config.maxSize->height);
    }
  }
  return constraints;
}

Rect contentBoundsFor(scenegraph::SceneNode const* contentNode) {
  if (!contentNode) {
    return Rect{0.f, 0.f, 1.f, 1.f};
  }
  Rect bounds = contentNode->bounds();
  if (bounds.width <= 0.f || bounds.height <= 0.f) {
    Size const size = contentNode->size();
    bounds = Rect{0.f, 0.f, std::max(1.f, size.width), std::max(1.f, size.height)};
  }
  if (bounds.width <= 0.f) {
    bounds.width = 1.f;
  }
  if (bounds.height <= 0.f) {
    bounds.height = 1.f;
  }
  return bounds;
}

std::optional<Rect> trackedAnchorRect(Window& window, OverlayConfig const& config) {
  if (!window.hasSceneGraph()) {
    return std::nullopt;
  }
  return layout::findTrackedAnchorRect(window.sceneGraph(), config.anchorTrackComponentKey,
                                       config.anchorTrackLeafKey);
}

void updateTrackedAnchor(OverlayEntry& entry, Window& window) {
  if (std::optional<Rect> tracked = trackedAnchorRect(window, entry.config)) {
    entry.config.anchor = *tracked;
  }
}

bool updateAutoFlipPlacement(OverlayEntry& entry, Size windowSize, Rect contentBounds) {
  OverlayConfig::Placement resolved = entry.config.placement;
  if (entry.config.autoFlipPreferredPlacement && entry.config.anchor) {
    Rect const anchor = layout::adjustAnchorRect(
        *entry.config.anchor, entry.config.anchorMaxHeight, entry.config.anchorOutsets);
    resolved = layout::resolveAutoFlipPlacement(
        *entry.config.autoFlipPreferredPlacement, anchor,
        Size{contentBounds.width, contentBounds.height}, entry.config.autoFlipGap, windowSize);
  }
  if (resolved == entry.config.placement) {
    entry.resolvedPlacement = std::optional<OverlayConfig::Placement>{entry.config.placement};
    return false;
  }
  entry.config.placement = resolved;
  entry.config.offset = layout::placementGapOffset(resolved, entry.config.autoFlipGap);
  entry.resolvedPlacement = std::optional<OverlayConfig::Placement>{resolved};
  return true;
}

std::unique_ptr<InteractionData> makeBackdropInteraction(Window& window,
                                                                     OverlayEntry& entry,
                                                                     bool dismissOnTap,
                                                                     bool captureScroll) {
  auto interaction = std::make_unique<InteractionData>();
  interaction->cursor = Cursor::Arrow;
  if (captureScroll) {
    interaction->onScroll = [](Vec2) {};
  }
  if (dismissOnTap) {
    OverlayId const id = entry.id;
    interaction->onTap = [&window, id](MouseButton button) {
      if (button == MouseButton::Left) {
        window.removeOverlay(id);
      }
    };
  } else {
    interaction->onTap = [](MouseButton) {};
  }
  return interaction;
}

void insertBackdrop(scenegraph::SceneNode& root, OverlayEntry& entry, Size windowSize,
                    Window& window, bool dismissOnTap, bool captureScroll) {
  float const ox = -entry.resolvedFrame.x;
  float const oy = -entry.resolvedFrame.y;
  Rect const bounds{ox, oy, windowSize.width, windowSize.height};
  std::unique_ptr<scenegraph::SceneNode> backdrop;
  if (entry.config.backdropColor.a > 0.001f) {
    backdrop = std::make_unique<scenegraph::RectNode>(
        bounds, FillStyle::solid(entry.config.backdropColor));
  } else {
    backdrop = std::make_unique<scenegraph::SceneNode>(bounds);
  }
  backdrop->setInteraction(makeBackdropInteraction(window, entry, dismissOnTap, captureScroll));
  root.appendChild(std::move(backdrop));
}

std::unique_ptr<scenegraph::SceneNode> takeMountedContentNode(OverlayEntry& entry) {
  if (!entry.content) {
    return nullptr;
  }
  std::vector<std::unique_ptr<scenegraph::SceneNode>> children =
      entry.sceneGraph.root().releaseChildren();
  if (children.empty()) {
    return nullptr;
  }
  std::unique_ptr<scenegraph::SceneNode> contentNode = std::move(children.back());
  children.pop_back();
  return contentNode;
}

void rebuildOverlayRoot(OverlayEntry& entry, Size windowSize, Window& window,
                        std::unique_ptr<scenegraph::SceneNode> contentNode) {
  updateTrackedAnchor(entry, window);
  Rect const contentBounds = contentBoundsFor(contentNode.get());
  entry.resolvedFrame = layout::resolveOverlayFrame(windowSize, entry.config, contentBounds);

  auto root = std::make_unique<scenegraph::SceneNode>(
      Rect{0.f, 0.f, std::max(windowSize.width, entry.resolvedFrame.width),
           std::max(windowSize.height, entry.resolvedFrame.height)});
  bool capturesBackdrop = false;
  bool dismissBackdropTap = false;
  bool captureBackdropScroll = false;
  if (entry.config.modal) {
    insertBackdrop(*root, entry, windowSize, window, false, true);
    capturesBackdrop = true;
    captureBackdropScroll = true;
  } else if (entry.config.backdropColor.a > 0.001f || entry.config.dismissOnOutsideTap) {
    bool const visibleBackdrop = entry.config.backdropColor.a > 0.001f;
    insertBackdrop(*root, entry, windowSize, window, entry.config.dismissOnOutsideTap,
                   visibleBackdrop);
    capturesBackdrop = true;
    dismissBackdropTap = entry.config.dismissOnOutsideTap;
    captureBackdropScroll = visibleBackdrop;
  }
  if (capturesBackdrop) {
    root->setInteraction(makeBackdropInteraction(window, entry, dismissBackdropTap,
                                                 captureBackdropScroll));
  }
  if (contentNode) {
    root->appendChild(std::move(contentNode));
  }
  entry.sceneGraph.setRoot(std::move(root));
}

void mountOverlay(OverlayEntry& entry, Size windowSize, Runtime& runtime,
                  LayoutConstraints const& constraints) {
  entry.scope.dispose();
  entry.scope = Reactive::Scope{};
  entry.sceneGraph.releaseRoot();

  Runtime::ScopedCurrent const currentRuntime{runtime};
  std::unique_ptr<scenegraph::SceneNode> contentNode;
  if (entry.content) {
    entry.resolvedPlacement = std::optional<OverlayConfig::Placement>{entry.config.placement};
    EnvironmentBinding const overlayEnvironment =
        runtime.window().environmentBinding().withSignal<ResolvedOverlayPlacementKey>(
            entry.resolvedPlacement);
    MeasureContext measureContext{Application::instance().textSystem(), overlayEnvironment};
    MountContext context{entry.scope, Application::instance().textSystem(),
                         measureContext, constraints, LayoutHints{}, [handle = runtime.window().handle()] {
                           Window::postRedraw(handle);
                         }, overlayEnvironment};

    contentNode = Reactive::withOwner(entry.scope, [&] {
      detail::HookLayoutScope const hookScope{constraints};
      detail::HookInteractionSignalScope const interactionScope{entry.scope};
      return entry.content->mount(context);
    });
  }
  updateTrackedAnchor(entry, runtime.window());
  if (contentNode && updateAutoFlipPlacement(entry, windowSize, contentBoundsFor(contentNode.get()))) {
    contentNode->invalidateSubtreeLayout();
    contentNode->relayout(constraints);
  }
  rebuildOverlayRoot(entry, windowSize, runtime.window(), std::move(contentNode));
}

void rebuildSingleEntry(OverlayEntry& entry, Size windowSize, Runtime& runtime) {
  LayoutConstraints const constraints = overlayConstraints(windowSize, entry.config);
  std::unique_ptr<scenegraph::SceneNode> contentNode = takeMountedContentNode(entry);
  if (contentNode) {
    if (!contentNode->relayout(constraints)) {
      contentNode->setSize(Size{constraints.maxWidth, constraints.maxHeight});
    }
    updateTrackedAnchor(entry, runtime.window());
    if (updateAutoFlipPlacement(entry, windowSize, contentBoundsFor(contentNode.get()))) {
      contentNode->invalidateSubtreeLayout();
      if (!contentNode->relayout(constraints)) {
        contentNode->setSize(Size{constraints.maxWidth, constraints.maxHeight});
      }
    }
    rebuildOverlayRoot(entry, windowSize, runtime.window(), std::move(contentNode));
  } else {
    mountOverlay(entry, windowSize, runtime, constraints);
  }
  entry.lastRebuildWindowSize = windowSize;
}

bool sameRectApprox(std::optional<Rect> const& a, std::optional<Rect> const& b) noexcept {
  if (a.has_value() != b.has_value()) {
    return false;
  }
  if (!a.has_value()) {
    return true;
  }
  constexpr float eps = 0.01f;
  return std::fabs(a->x - b->x) <= eps &&
         std::fabs(a->y - b->y) <= eps &&
         std::fabs(a->width - b->width) <= eps &&
         std::fabs(a->height - b->height) <= eps;
}

bool sameSizeApprox(Size a, Size b) noexcept {
  constexpr float eps = 0.01f;
  return std::fabs(a.width - b.width) <= eps && std::fabs(a.height - b.height) <= eps;
}

} // namespace

std::tuple<Reactive::SmallFn<void(Element, OverlayConfig)>, Reactive::SmallFn<void()>, Reactive::Signal<bool>> useOverlay() {
  Runtime* runtime = Runtime::current();
  assert(runtime && "useOverlay must be called while mounting a Lambda view");

  auto id = std::make_shared<OverlayId>(kInvalidOverlayId);
  Reactive::Signal<bool> presented{false};
  Window* window = &runtime->window();

  Reactive::onCleanup([id, presented, window] {
    if (id->isValid()) {
      OverlayId const removeId = *id;
      *id = kInvalidOverlayId;
      if (!presented.disposed()) {
        presented.set(false);
      }
      window->removeOverlay(removeId);
    }
  });

  auto hide = [id, presented, window] {
    if (!id->isValid()) {
      return;
    }
    OverlayId const removeId = *id;
    *id = kInvalidOverlayId;
    if (!presented.disposed()) {
      presented.set(false);
    }
    window->removeOverlay(removeId);
  };

  auto show = [id, presented, window](Element element, OverlayConfig config) {
    if (id->isValid()) {
      OverlayId const removeId = *id;
      *id = kInvalidOverlayId;
      window->removeOverlay(removeId);
    }
    auto userDismiss = std::move(config.onDismiss);
    config.onDismiss = [id, presented, userDismiss = std::move(userDismiss)] {
      *id = kInvalidOverlayId;
      if (!presented.disposed()) {
        presented.set(false);
      }
      if (userDismiss) {
        userDismiss();
      }
    };
    *id = window->pushOverlay(std::move(element), std::move(config));
    if (!presented.disposed()) {
      presented.set(id->isValid());
    }
  };

  return {
      std::move(show),
      std::move(hide),
      presented,
  };
}

void OverlayManager::rebuild(Size windowSize, Runtime& runtime) {
  for (auto& entryPtr : overlays_) {
    rebuildSingleEntry(*entryPtr, windowSize, runtime);
  }
}

void OverlayManager::syncTrackedAnchors(Size windowSize, Runtime& runtime) {
  for (auto& entryPtr : overlays_) {
    OverlayEntry& entry = *entryPtr;
    bool const tracksAnchor = entry.config.anchorTrackComponentKey.has_value() ||
                              entry.config.anchorTrackLeafKey.has_value();
    if (!tracksAnchor) {
      continue;
    }
    if (entry.sceneGraph.root().children().empty() ||
        !sameSizeApprox(entry.lastRebuildWindowSize, windowSize)) {
      rebuildSingleEntry(entry, windowSize, runtime);
      continue;
    }
    std::optional<Rect> const tracked = trackedAnchorRect(runtime.window(), entry.config);
    if (tracked && !sameRectApprox(tracked, entry.config.anchor)) {
      rebuildSingleEntry(entry, windowSize, runtime);
    }
  }
}

void OverlayManager::remountEntry(OverlayId id, Runtime& runtime) {
  OverlayEntry* entry = find(id);
  if (!entry) {
    return;
  }
  mountOverlay(*entry, runtime.window().getSize(), runtime,
               overlayConstraints(runtime.window().getSize(), entry->config));
  runtime.window().requestRedraw();
}

OverlayId OverlayManager::push(Element content, OverlayConfig config, Runtime* runtime) {
  auto entry = std::make_unique<OverlayEntry>();
  entry->id = OverlayId{nextId_++};
  entry->content.emplace(std::move(content));
  entry->config = std::move(config);
  entry->resolvedPlacement = std::optional<OverlayConfig::Placement>{entry->config.placement};
  OverlayId id = entry->id;
  overlays_.push_back(std::move(entry));
  if (runtime) {
    rebuildSingleEntry(*overlays_.back(), runtime->window().getSize(), *runtime);
    runtime->window().requestRedraw();
  } else if (Application::hasInstance()) {
    Application::instance().requestRedraw();
  }
  return id;
}

bool OverlayManager::hasTrackedAnchors() const noexcept {
  return std::any_of(overlays_.begin(), overlays_.end(), [](std::unique_ptr<OverlayEntry> const& entry) {
    return entry && (entry->config.anchorTrackComponentKey.has_value() ||
                     entry->config.anchorTrackLeafKey.has_value());
  });
}

void OverlayManager::remove(OverlayId id, Runtime* runtime) {
  Reactive::SmallFn<void()> onDismiss;
  std::erase_if(overlays_, [&](std::unique_ptr<OverlayEntry> const& entry) {
    if (entry && entry->id == id) {
      onDismiss = entry->config.onDismiss;
      return true;
    }
    return false;
  });
  if (runtime) {
    runtime->window().requestRedraw();
  } else if (Application::hasInstance()) {
    Application::instance().requestRedraw();
  }
  if (onDismiss) {
    onDismiss();
  }
}

void OverlayManager::clear(Runtime* runtime, bool invokeDismissCallbacks) {
  auto previous = std::move(overlays_);
  overlays_.clear();
  if (invokeDismissCallbacks) {
    for (auto const& entry : previous) {
      if (entry && entry->config.onDismiss) {
        auto onDismiss = entry->config.onDismiss;
        onDismiss();
      }
    }
  }
  previous.clear();
  if (!runtime && !invokeDismissCallbacks) {
    return;
  }
  if (runtime) {
    runtime->window().requestRedraw();
  } else if (Application::hasInstance()) {
    Application::instance().requestRedraw();
  }
}

OverlayEntry const* OverlayManager::top() const {
  return overlays_.empty() ? nullptr : overlays_.back().get();
}

OverlayEntry* OverlayManager::find(OverlayId id) {
  for (auto& entry : overlays_) {
    if (entry && entry->id == id) {
      return entry.get();
    }
  }
  return nullptr;
}

OverlayEntry const* OverlayManager::find(OverlayId id) const {
  for (auto const& entry : overlays_) {
    if (entry && entry->id == id) {
      return entry.get();
    }
  }
  return nullptr;
}

} // namespace lambdaui
