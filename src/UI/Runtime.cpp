#include <Lambda/UI/Detail/Runtime.hpp>

#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneInteraction.hpp>
#include <Lambda/SceneGraph/SceneTraversal.hpp>
#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/Detail/RootHolder.hpp>
#include <Lambda/UI/EventQueue.hpp>
#include <Lambda/UI/InteractionData.hpp>
#include <Lambda/UI/KeyCodes.hpp>
#include <Lambda/UI/MountRoot.hpp>
#include <Lambda/UI/Overlay.hpp>
#include <Lambda/UI/Window.hpp>

#include "Detail/ResizeTrace.hpp"
#include "UI/SceneInputController.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

namespace lambdaui {

namespace {

using detail::FocusTarget;
using detail::InputHitTarget;
using detail::InputTargetId;
using detail::InteractionFilter;
using detail::LiveInputTarget;
using detail::SceneInputController;
using detail::SceneInputHost;

struct RuntimeFocusRequestEvent {
  unsigned int handle = 0;
  ComponentKey key;
};

Rect windowRectForNode(scenegraph::SceneNode const& node, Point rootOrigin = {}) {
  Point origin = rootOrigin;
  for (scenegraph::SceneNode const* current = &node; current; current = current->parent()) {
    origin.x += current->position().x;
    origin.y += current->position().y;
  }
  Size const size = node.size();
  return Rect{origin.x, origin.y, std::max(0.f, size.width), std::max(0.f, size.height)};
}

std::optional<InputHitTarget> hitOverlay(OverlayEntry const& entry, Point windowPoint,
                                         InteractionFilter const& acceptTarget) {
  Point const local{windowPoint.x - entry.resolvedFrame.x, windowPoint.y - entry.resolvedFrame.y};
  if (auto hit = scenegraph::hitTestInteraction(entry.sceneGraph, local, acceptTarget)) {
    return InputHitTarget{
        .node = hit->node,
        .interaction = hit->interaction ? &interactionData(*hit->interaction) : nullptr,
        .localPoint = hit->localPoint,
        .overlay = entry.id,
    };
  }
  scenegraph::SceneNode const& root = entry.sceneGraph.root();
  scenegraph::Interaction const* rootInteraction = root.interaction();
  if (rootInteraction && acceptTarget(*rootInteraction)) {
    Size const rootSize = root.size();
    if (windowPoint.x >= 0.f && windowPoint.y >= 0.f &&
        windowPoint.x <= rootSize.width && windowPoint.y <= rootSize.height) {
      return InputHitTarget{
          .node = &root,
          .interaction = &interactionData(*rootInteraction),
          .localPoint = windowPoint,
          .overlay = entry.id,
      };
    }
  }
  return std::nullopt;
}

class WindowInputHost final : public SceneInputHost {
public:
  explicit WindowInputHost(Window& window) noexcept : window_(window) {}

  std::optional<InputHitTarget> hitTest(Point point, InteractionFilter const& accept) override {
    auto const& overlays = window_.overlayManager().entries();
    for (auto it = overlays.rbegin(); it != overlays.rend(); ++it) {
      if (*it) {
        if (auto hit = hitOverlay(**it, point, accept)) {
          return hit;
        }
      }
    }
    if (window_.hasSceneGraph()) {
      if (auto hit = scenegraph::hitTestInteraction(window_.sceneGraph(), point, accept)) {
        return InputHitTarget{
            .node = hit->node,
            .interaction = hit->interaction ? &interactionData(*hit->interaction) : nullptr,
            .localPoint = hit->localPoint,
        };
      }
    }
    return std::nullopt;
  }

  std::optional<LiveInputTarget> resolveLiveTarget(InputTargetId const& target) override {
    auto resolveInGraph = [&](scenegraph::SceneGraph const& graph) -> std::optional<LiveInputTarget> {
      if (!target.stableTargetKey.empty()) {
        auto const [node, interaction] =
            scenegraph::findInteractionByKey(graph, target.stableTargetKey);
        if (!node || !interaction) {
          return std::nullopt;
        }
        return LiveInputTarget{
            .node = node,
            .interaction = &interactionData(*interaction),
            .overlay = target.overlay,
        };
      }
      if (!target.node) {
        return std::nullopt;
      }
      if (!scenegraph::localPointForNode(graph.root(), Point{}, target.node)) {
        return std::nullopt;
      }
      return LiveInputTarget{
          .node = target.node,
          .interaction = interactionData(*target.node),
          .overlay = target.overlay,
      };
    };

    if (target.inOverlay()) {
      OverlayEntry const* entry = window_.overlayManager().find(target.overlay);
      return entry ? resolveInGraph(entry->sceneGraph) : std::nullopt;
    }
    return window_.hasSceneGraph() ? resolveInGraph(window_.sceneGraph()) : std::nullopt;
  }

  std::optional<Point> localPointForTarget(InputTargetId const& target, Point windowPoint) override {
    std::optional<LiveInputTarget> live = resolveLiveTarget(target);
    if (!live || !live->node) {
      return std::nullopt;
    }
    if (target.inOverlay()) {
      OverlayEntry const* entry = window_.overlayManager().find(target.overlay);
      if (!entry) {
        return std::nullopt;
      }
      Point const rootPoint{windowPoint.x - entry->resolvedFrame.x,
                            windowPoint.y - entry->resolvedFrame.y};
      return scenegraph::localPointForNode(entry->sceneGraph.root(), rootPoint, live->node);
    }
    if (!window_.hasSceneGraph()) {
      return std::nullopt;
    }
    return scenegraph::localPointForNode(window_.sceneGraph().root(), windowPoint, live->node);
  }

  std::optional<Rect> windowRectForTarget(InputTargetId const& target) {
    std::optional<LiveInputTarget> live = resolveLiveTarget(target);
    if (!live || !live->node) {
      return std::nullopt;
    }
    if (target.inOverlay()) {
      OverlayEntry const* entry = window_.overlayManager().find(target.overlay);
      if (!entry) {
        return std::nullopt;
      }
      return windowRectForNode(*live->node, Point{entry->resolvedFrame.x, entry->resolvedFrame.y});
    }
    if (!window_.hasSceneGraph()) {
      return std::nullopt;
    }
    return windowRectForNode(*live->node);
  }

  bool targetIsLive(InputTargetId const& target) {
    return static_cast<bool>(resolveLiveTarget(target));
  }

  void setCursor(Cursor cursor) override { window_.setCursor(cursor); }

  bool beginWindowChromeAction(WindowResizeEdge edge, bool dragRegion,
                               InputEvent const& event) override {
    return beginChrome_ && beginChrome_(edge, dragRegion, event);
  }

  Reactive::SmallFn<bool(WindowResizeEdge, bool, InputEvent const&)> beginChrome_;

private:
  Window& window_;
};

void appendFocusableTargets(scenegraph::SceneGraph const& graph, OverlayId overlay,
                            std::vector<InputHitTarget>& out) {
  for (scenegraph::FocusableInteractionTarget const& target :
       scenegraph::collectFocusableTargets(graph)) {
    out.push_back(InputHitTarget{
        .node = target.node,
        .interaction = target.interaction ? &interactionData(*target.interaction) : nullptr,
        .localPoint = {},
        .overlay = overlay,
    });
  }
}

std::vector<InputHitTarget> focusableTargets(Window& window) {
  std::vector<InputHitTarget> targets;
  auto const& overlays = window.overlayManager().entries();
  for (auto it = overlays.rbegin(); it != overlays.rend(); ++it) {
    if (*it) {
      appendFocusableTargets((*it)->sceneGraph, (*it)->id, targets);
      if ((*it)->config.modal && !targets.empty()) {
        return targets;
      }
    }
  }
  if (window.hasSceneGraph()) {
    appendFocusableTargets(window.sceneGraph(), kInvalidOverlayId, targets);
  }
  return targets;
}

bool invalidateRenderCaches(Window& window) {
  bool invalidated = false;
  if (window.hasSceneGraph()) {
    window.sceneGraph().invalidateRenderCaches();
    invalidated = true;
  }
  for (std::unique_ptr<OverlayEntry> const& entry : window.overlayManager().entries()) {
    if (entry) {
      entry->sceneGraph.invalidateRenderCaches();
      invalidated = true;
    }
  }
  return invalidated;
}

void cycleKeyboardFocus(SceneInputController& input, Window& window, bool reverse) {
  std::vector<InputHitTarget> targets = focusableTargets(window);
  if (targets.empty()) {
    input.setFocus(std::nullopt, true, FocusInputKind::Keyboard);
    return;
  }

  std::size_t nextIndex = reverse ? targets.size() - 1 : 0;
  if (input.focusTarget) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      if (SceneInputController::sameTarget(input.focusTarget->id, targets[i])) {
        nextIndex = reverse ? (i == 0 ? targets.size() - 1 : i - 1)
                            : (i + 1) % targets.size();
        break;
      }
    }
  }

  input.setFocus(targets[nextIndex], true, FocusInputKind::Keyboard);
}

void cycleKeyboardFocusFromKey(SceneInputController& input, Window& window,
                               ComponentKey const& fromKey, bool reverse) {
  std::vector<InputHitTarget> targets = focusableTargets(window);
  if (targets.empty()) {
    input.setFocus(std::nullopt, true, FocusInputKind::Keyboard);
    return;
  }

  if (!fromKey.empty()) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      if (targets[i].interaction && targets[i].interaction->stableTargetKey_ == fromKey) {
        std::size_t const nextIndex =
            reverse ? (i == 0 ? targets.size() - 1 : i - 1) : (i + 1) % targets.size();
        input.setFocus(targets[nextIndex], true, FocusInputKind::Keyboard);
        return;
      }
    }
  }

  cycleKeyboardFocus(input, window, reverse);
}

void focusSingleTargetOnWindowFocus(SceneInputController& input, Window& window) {
  if (input.focusTarget) {
    return;
  }
  std::vector<InputHitTarget> targets = focusableTargets(window);
  if (targets.size() == 1) {
    input.setFocus(targets.front(), true, FocusInputKind::Keyboard);
  }
}

std::optional<InputHitTarget> focusableTargetForExactKey(Window& window, ComponentKey const& key) {
  if (key.empty()) {
    return std::nullopt;
  }
  for (InputHitTarget const& target : focusableTargets(window)) {
    if (target.interaction && target.interaction->stableTargetKey_ == key) {
      return target;
    }
  }
  return std::nullopt;
}

} // namespace

struct Runtime::Impl {
  Window& window;
  std::unique_ptr<MountRoot> root;
  CommandRegistry commands;
  SceneInputController input;
  EventSubscription inputSubscription;
  EventSubscription windowSubscription;
  EventSubscription focusRequestSubscription;

  explicit Impl(Window& w) : window(w) {}
};

thread_local Runtime* Runtime::current_ = nullptr;

Runtime::Runtime(Window& window) : d(std::make_unique<Impl>(window)) {
  if (Application::hasInstance()) {
    unsigned int const handle = window.handle();
    d->inputSubscription = Application::instance().eventQueue().on<InputEvent>(
        [this, handle](InputEvent const& event) {
          if (event.handle == handle) {
            handleInput(event);
          }
        });
    d->windowSubscription = Application::instance().eventQueue().on<WindowEvent>(
        [this, handle](WindowEvent const& event) {
          if (event.handle == handle) {
            handleWindowEvent(event);
          }
        });
    d->focusRequestSubscription = Application::instance().eventQueue().on<RuntimeFocusRequestEvent>(
        [this, handle](RuntimeFocusRequestEvent const& event) {
          if (event.handle == handle) {
            requestFocus(event.key);
          }
        });
  }
}

Runtime::~Runtime() = default;

void Runtime::setRoot(std::unique_ptr<RootHolder> holder) {
  WindowInputHost host{d->window};
  d->input.clearInputTargetsForRebuild(host);
  d->commands.beginRebuild();
  d->root = std::make_unique<MountRoot>(
      std::move(holder), Application::instance().textSystem(), d->window.environmentBinding(),
      d->window.getSize(), [handle = d->window.handle()] { Window::postRedraw(handle); });
  Runtime* previous = current_;
  current_ = this;
  d->root->mount(d->window.sceneGraph());
  current_ = previous;
  focusSingleTargetOnWindowFocus(d->input, d->window);
  d->window.requestRedraw();
}

void Runtime::beginShutdown() {
  beginShutdown(d->window.hasSceneGraph() ? &d->window.sceneGraph() : nullptr);
}

void Runtime::beginShutdown(scenegraph::SceneGraph* sceneGraph) {
  if (d->root && sceneGraph) {
    d->root->unmount(*sceneGraph);
  }
  d->root.reset();
}

bool Runtime::isCommandCurrentlyEnabled(std::string const& name) const {
  WindowInputHost host{d->window};
  ComponentKey const focusedKey =
      d->input.focusTarget && host.targetIsLive(d->input.focusTarget->id)
          ? d->input.focusTarget->id.stableTargetKey
          : ComponentKey{};
  return isCommandCurrentlyEnabledFrom(focusedKey, name);
}

bool Runtime::isCommandCurrentlyEnabledFrom(ComponentKey const& focusedKey,
                                            std::string const& name) const {
  if (Application::hasInstance()) {
    return d->commands.isHandlerEnabled(focusedKey, name, Application::instance().commandDescriptors());
  }
  return d->commands.isHandlerEnabled(focusedKey, name, d->window.commandDescriptors());
}

bool Runtime::dispatchCommand(std::string const& name) {
  WindowInputHost host{d->window};
  ComponentKey const focusedKey =
      d->input.focusTarget && host.targetIsLive(d->input.focusTarget->id)
          ? d->input.focusTarget->id.stableTargetKey
          : ComponentKey{};
  return dispatchCommandFrom(focusedKey, name);
}

bool Runtime::dispatchCommandFrom(ComponentKey const& focusedKey, std::string const& name) {
  if (Application::hasInstance()) {
    return d->commands.dispatchCommand(focusedKey, name, Application::instance().commandDescriptors());
  }
  return d->commands.dispatchCommand(focusedKey, name, d->window.commandDescriptors());
}

CommandRegistry& Runtime::commandRegistry() noexcept { return d->commands; }
CommandRegistry const& Runtime::commandRegistry() const noexcept { return d->commands; }
std::optional<Rect> Runtime::lastTapAnchor() const noexcept { return d->input.lastTapAnchor; }
std::uint32_t Runtime::lastTapSerial() const noexcept { return d->input.lastTapSerial; }
std::optional<Rect> Runtime::hoverAnchor() const noexcept { return d->input.hoverAnchor; }

std::optional<Rect> Runtime::focusAnchor() const noexcept {
  if (!d->input.focusTarget) {
    return std::nullopt;
  }
  WindowInputHost host{d->window};
  return host.windowRectForTarget(d->input.focusTarget->id);
}

std::optional<ComponentKey> Runtime::lastTapTargetKey() const noexcept {
  return d->input.lastTapTargetKey;
}

std::optional<ComponentKey> Runtime::hoverTargetKey() const noexcept {
  return d->input.hoverTargetKey;
}

std::optional<ComponentKey> Runtime::focusTargetKey() const noexcept {
  WindowInputHost host{d->window};
  if (!d->input.focusTarget || d->input.focusTarget->id.stableTargetKey.empty() ||
      !host.targetIsLive(d->input.focusTarget->id)) {
    return std::nullopt;
  }
  return d->input.focusTarget->id.stableTargetKey;
}

Window& Runtime::window() noexcept { return d->window; }
Window const& Runtime::window() const noexcept { return d->window; }
Runtime* Runtime::current() noexcept { return current_; }

bool Runtime::requestFocus(ComponentKey const& key) {
  if (key.empty()) {
    return false;
  }
  for (InputHitTarget const& target : focusableTargets(d->window)) {
    if (target.interaction && target.interaction->stableTargetKey_.hasPrefix(key)) {
      d->input.setFocus(target, true, FocusInputKind::Keyboard);
      return true;
    }
  }
  return false;
}

void Runtime::requestFocusAfterLayout(ComponentKey key) {
  if (key.empty()) {
    return;
  }
  if (Application::hasInstance()) {
    Application::instance().eventQueue().post(RuntimeFocusRequestEvent{
        .handle = d->window.handle(),
        .key = std::move(key),
    });
    return;
  }
  requestFocus(key);
}

void Runtime::handleInput(InputEvent const& event) {
  if (Application::hasInstance() &&
      Application::instance().isWindowInputBlockedByModal(d->window.handle())) {
    return;
  }

  Runtime* previousRuntime = current_;
  current_ = this;
  struct RestoreCurrentRuntime {
    Runtime*& slot;
    Runtime* previous;
    ~RestoreCurrentRuntime() { slot = previous; }
  } restoreCurrentRuntime{current_, previousRuntime};

  WindowInputHost host{d->window};
  host.beginChrome_ = [this](WindowResizeEdge edge, bool dragRegion, InputEvent const& ev) {
    if (edge != WindowResizeEdge::None) {
      d->window.beginWindowResize(edge, ev);
      return true;
    }
    if (dragRegion) {
      d->window.beginWindowDrag(ev);
      return true;
    }
    return false;
  };
  Point const point{event.position.x, event.position.y};

  bool const keyboardEvent = event.kind == InputEvent::Kind::KeyDown ||
                             event.kind == InputEvent::Kind::KeyUp ||
                             event.kind == InputEvent::Kind::TextInput;
  if (keyboardEvent && d->input.focusTarget && !host.targetIsLive(d->input.focusTarget->id)) {
    d->input.setFocus(std::nullopt, true, d->input.focusKind);
  }

  if (event.kind == InputEvent::Kind::KeyDown && event.key == keys::Escape) {
    OverlayEntry const* top = d->window.overlayManager().top();
    if (top && top->config.dismissOnEscape) {
      d->window.removeOverlay(top->id);
      return;
    }
  }

  if (event.kind == InputEvent::Kind::KeyDown && event.key == keys::Tab) {
    bool const reverse = any(event.modifiers & Modifiers::Shift);
    std::optional<OverlayId> overlayId;
    std::optional<ComponentKey> anchorKey;
    if (d->input.focusTarget && d->input.focusTarget->onKeyDown) {
      if (d->input.focusTarget->id.inOverlay()) {
        overlayId = d->input.focusTarget->id.overlay;
        if (OverlayEntry const* entry = d->window.overlayManager().find(*overlayId)) {
          anchorKey = entry->config.anchorTrackComponentKey;
        }
      } else if (OverlayEntry const* top = d->window.overlayManager().top();
                 top && top->config.anchorTrackComponentKey &&
                 *top->config.anchorTrackComponentKey == d->input.focusTarget->id.stableTargetKey) {
        overlayId = top->id;
        anchorKey = top->config.anchorTrackComponentKey;
      }
      if (overlayId) {
        auto onKeyDown = d->input.focusTarget->onKeyDown;
        onKeyDown(event.key, event.modifiers);
      }
    }
    if (overlayId && anchorKey && !d->window.overlayManager().find(*overlayId)) {
      cycleKeyboardFocusFromKey(d->input, d->window, *anchorKey, reverse);
    } else {
      cycleKeyboardFocus(d->input, d->window, reverse);
    }
    return;
  }

  bool const menuOwnsShortcut = event.kind == InputEvent::Kind::KeyDown &&
                                Application::hasInstance() &&
                                Application::instance().isCommandShortcutClaimed(event.key, event.modifiers);
  if (menuOwnsShortcut) {
    Application::instance().dispatchCommandForShortcut(event.key, event.modifiers);
    return;
  }
  if (event.kind == InputEvent::Kind::KeyDown) {
    auto const& descriptors = Application::hasInstance()
        ? Application::instance().commandDescriptors()
        : d->window.commandDescriptors();
    ComponentKey const focusedKey =
        d->input.focusTarget ? d->input.focusTarget->id.stableTargetKey : ComponentKey{};
    if (d->commands.dispatchShortcut(focusedKey, event.key, event.modifiers, descriptors)) {
      return;
    }
  }

  switch (event.kind) {
  case InputEvent::Kind::KeyDown:
    d->input.keyDown(event.key, event.modifiers);
    break;
  case InputEvent::Kind::KeyUp:
    d->input.keyUp(event.key, event.modifiers);
    break;
  case InputEvent::Kind::TextInput:
    d->input.textInput(event.text);
    break;
  case InputEvent::Kind::PointerEnter:
    d->input.pointerEnter(host, point);
    break;
  case InputEvent::Kind::PointerLeave:
    d->input.pointerLeave(host);
    break;
  case InputEvent::Kind::PointerDown:
    d->input.pointerDown(host, point, event.button, event.platformSerial, &event);
    break;
  case InputEvent::Kind::PointerMove:
    d->input.pointerMove(host, point);
    break;
  case InputEvent::Kind::PointerUp:
    d->input.pointerUp(host, point, event.button, event.modifiers);
    break;
  case InputEvent::Kind::Scroll: {
    Vec2 delta = event.scrollDelta;
    if (!event.preciseScrollDelta) {
      constexpr float kLineHeight = 40.f;
      delta.x *= kLineHeight;
      delta.y *= kLineHeight;
    }
    d->input.scroll(host, point, delta);
    break;
  }
  case InputEvent::Kind::TouchBegin:
  case InputEvent::Kind::TouchMove:
  case InputEvent::Kind::TouchEnd:
    break;
  }
}

void Runtime::handleWindowEvent(WindowEvent const& event) {
  d->window.refreshChromeMetrics();
  WindowInputHost host{d->window};
  switch (event.kind) {
  case WindowEvent::Kind::Resize:
    if (d->root && d->window.hasSceneGraph()) {
      bool const traceResize = detail::resizeTraceEnabled();
      auto const resizeStart = traceResize ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
      std::optional<FocusTarget> previousFocus = d->input.focusTarget;
      ComponentKey const previousFocusKey =
          previousFocus ? previousFocus->id.stableTargetKey : ComponentKey{};
      FocusInputKind const previousFocusKind = d->input.focusKind;
      d->input.clearPointerTransientTargets(host, false, true);
      d->input.focusTarget.reset();
      Runtime* previous = current_;
      current_ = this;
      d->root->resize(event.size, d->window.sceneGraph());
      current_ = previous;
      d->window.overlayManager().rebuild(event.size, *this);
      if (!previousFocusKey.empty()) {
        if (auto restored = focusableTargetForExactKey(d->window, previousFocusKey)) {
          d->input.focusTarget = SceneInputController::makeFocusTarget(*restored);
          d->input.focusKind = previousFocusKind;
          SceneInputController::setFocusActive(*d->input.focusTarget, true, previousFocusKind);
        } else if (previousFocus) {
          SceneInputController::setFocusActive(*previousFocus, false);
          if (auto blur = previousFocus->onBlur) {
            blur();
          }
        }
      } else if (previousFocus) {
        SceneInputController::setFocusActive(*previousFocus, false);
        if (auto blur = previousFocus->onBlur) {
          blur();
        }
      }
      d->window.requestRedraw();
      if (traceResize) {
        auto const elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - resizeStart)
            .count();
        LAMBDA_RESIZE_TRACE("runtime",
                            "resize window=%u size=%.0fx%.0f elapsed=%.3fms\n",
                            d->window.handle(),
                            event.size.width,
                            event.size.height,
                            static_cast<double>(elapsed) / 1000.0);
      }
    }
    break;
  case WindowEvent::Kind::FocusLost:
    d->input.resetTransientTargets(host);
    break;
  case WindowEvent::Kind::FocusGained:
    focusSingleTargetOnWindowFocus(d->input, d->window);
    break;
  case WindowEvent::Kind::DpiChanged:
    if (invalidateRenderCaches(d->window)) {
      d->window.requestRedraw();
    }
    break;
  case WindowEvent::Kind::CloseRequest:
    break;
  }
}

} // namespace lambdaui
