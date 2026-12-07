#include "UI/SceneInputController.hpp"

#include <Lambda/SceneGraph/SceneTraversal.hpp>

#include <algorithm>
#include <utility>

namespace lambdaui::detail {

namespace {

std::uint64_t gInteractionPayloadMaterializationCountForTesting = 0;

void recordInteractionPayloadMaterialization() noexcept {
  ++gInteractionPayloadMaterializationCountForTesting;
}

bool acceptAnyInteraction(scenegraph::Interaction const&) {
  return true;
}

Rect windowRectForHit(InputHitTarget const& hit, Point windowPoint) {
  Size const size = hit.node ? hit.node->size() : Size{};
  return Rect{
      windowPoint.x - hit.localPoint.x,
      windowPoint.y - hit.localPoint.y,
      std::max(0.f, size.width),
      std::max(0.f, size.height),
  };
}

void writeSignal(Reactive::Signal<bool> const& signal, bool active) {
  if (!signal.disposed()) {
    signal.set(active);
  }
}

void writeSignals(std::vector<Reactive::Signal<bool>> const& signals, bool active) {
  for (auto const& signal : signals) {
    writeSignal(signal, active);
  }
}

void setHoverActive(HoverChainEntry const& target, bool active) {
  writeSignals(target.hoverSignals, active);
}

void setPressActive(PressTarget const& target, bool active) {
  writeSignals(target.pressSignals, active);
}

HoverChainEntry makeHoverChainEntry(InputTargetId const& id) {
  HoverChainEntry entry{};
  entry.id = id;
  if (id.interaction) {
    recordInteractionPayloadMaterialization();
    entry.onPointerExit = id.interaction->onPointerExit;
    entry.hoverSignals = id.interaction->hoverSignals;
  }
  return entry;
}

PressTarget makePressTarget(InputHitTarget const& hit) {
  PressTarget target{};
  target.id = SceneInputController::identityFor(hit);
  if (hit.interaction) {
    recordInteractionPayloadMaterialization();
    target.cursor = hit.interaction->cursor.evaluate();
    target.onPointerUp = hit.interaction->onPointerUp;
    target.onPointerMove = hit.interaction->onPointerMove;
    target.onTap = hit.interaction->onTap;
    target.onTapWithModifiers = hit.interaction->onTapWithModifiers;
    target.pressSignals = hit.interaction->pressSignals;
  }
  return target;
}

void hoverChainForHit(InputHitTarget const& hit, std::vector<InputTargetId>& chain) {
  chain.clear();
  for (scenegraph::SceneNode const* node = hit.node; node; node = node->parent()) {
    if (scenegraph::Interaction const* interaction = node->interaction()) {
      chain.push_back(SceneInputController::identityFor(node, &interactionData(*interaction), hit.overlay));
    }
  }
  std::reverse(chain.begin(), chain.end());
}

} // namespace

void resetInteractionPayloadMaterializationCountForTesting() noexcept {
  gInteractionPayloadMaterializationCountForTesting = 0;
}

std::uint64_t interactionPayloadMaterializationCountForTesting() noexcept {
  return gInteractionPayloadMaterializationCountForTesting;
}

std::optional<InputHitTarget> SingleGraphInputHost::hitTest(Point point,
                                                            InteractionFilter const& accept) {
  if (auto hit = scenegraph::hitTestInteraction(graph_, point, accept)) {
    return InputHitTarget{
        .node = hit->node,
        .interaction = hit->interaction ? &interactionData(*hit->interaction) : nullptr,
        .localPoint = hit->localPoint,
    };
  }
  return std::nullopt;
}

std::optional<LiveInputTarget> SingleGraphInputHost::resolveLiveTarget(InputTargetId const& target) {
  if (!target.stableTargetKey.empty()) {
    auto const [node, interaction] =
        scenegraph::findInteractionByKey(graph_, target.stableTargetKey);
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
  if (!scenegraph::localPointForNode(graph_.root(), Point{}, target.node)) {
    return std::nullopt;
  }
  return LiveInputTarget{
      .node = target.node,
      .interaction = interactionData(*target.node),
      .overlay = target.overlay,
  };
}

std::optional<Point> SingleGraphInputHost::localPointForTarget(InputTargetId const& target,
                                                               Point point) {
  std::optional<LiveInputTarget> live = resolveLiveTarget(target);
  if (!live || !live->node) {
    return std::nullopt;
  }
  return scenegraph::localPointForNode(graph_.root(), point, live->node);
}

InputTargetId SceneInputController::identityFor(scenegraph::SceneNode const* node,
                                                InteractionData const* interaction,
                                                OverlayId overlay) {
  return InputTargetId{
      .node = node,
      .interaction = interaction,
      .stableTargetKey = interaction ? interaction->stableTargetKey_ : ComponentKey{},
      .overlay = overlay,
  };
}

InputTargetId SceneInputController::identityFor(InputHitTarget const& hit) {
  return identityFor(hit.node, hit.interaction, hit.overlay);
}

bool SceneInputController::sameTarget(InputTargetId const& lhs, InputTargetId const& rhs) {
  if (lhs.overlay != rhs.overlay) {
    return false;
  }
  if (!lhs.stableTargetKey.empty() && !rhs.stableTargetKey.empty()) {
    return lhs.stableTargetKey == rhs.stableTargetKey;
  }
  return lhs.node == rhs.node && lhs.interaction == rhs.interaction;
}

bool SceneInputController::sameTarget(InputTargetId const& lhs, InputHitTarget const& rhs) {
  return sameTarget(lhs, identityFor(rhs));
}

FocusTarget SceneInputController::makeFocusTarget(InputHitTarget const& hit) {
  FocusTarget target{};
  target.id = identityFor(hit);
  if (hit.interaction) {
    recordInteractionPayloadMaterialization();
    target.onFocus = hit.interaction->onFocus;
    target.onBlur = hit.interaction->onBlur;
    target.onKeyDown = hit.interaction->onKeyDown;
    target.onKeyUp = hit.interaction->onKeyUp;
    target.onTextInput = hit.interaction->onTextInput;
    target.focusSignals = hit.interaction->focusSignals;
    target.keyboardFocusSignals = hit.interaction->keyboardFocusSignals;
  }
  return target;
}

void SceneInputController::setFocusActive(FocusTarget const& target, bool active,
                                          FocusInputKind kind) {
  writeSignals(target.focusSignals, active);
  writeSignals(target.keyboardFocusSignals, active && kind == FocusInputKind::Keyboard);
}

SceneInputController::PointerHitSnapshot SceneInputController::pointerHitSnapshot(
    SceneInputHost& host, Point point) {
  PointerHitSnapshot snapshot{};
  hoverScratch.clear();
  snapshot.hit = host.hitTest(point, acceptAnyInteraction);
  if (snapshot.hit) {
    hoverChainForHit(*snapshot.hit, hoverScratch);
    for (auto it = hoverScratch.rbegin(); it != hoverScratch.rend(); ++it) {
      if (it->interaction) {
        Cursor const cursor = it->interaction->cursor.evaluate();
        if (cursor != Cursor::Inherit) {
          snapshot.cursor = cursor;
          break;
        }
      }
    }
  }
  return snapshot;
}

void SceneInputController::applyCursor(SceneInputHost& host, Cursor cursor) {
  if (cursor == Cursor::Inherit) {
    cursor = Cursor::Arrow;
  }
  if (currentCursor == cursor) {
    return;
  }
  currentCursor = cursor;
  host.setCursor(cursor);
}

void SceneInputController::updateCursorForHit(SceneInputHost& host,
                                              PointerHitSnapshot const& hit) {
  if (pressTarget && pressTarget->cursor != Cursor::Inherit) {
    applyCursor(host, pressTarget->cursor);
    return;
  }
  applyCursor(host, hit.cursor);
}

void SceneInputController::updateHoverForHit(Point point, PointerHitSnapshot const& hit) {
  std::vector<InputTargetId> const& nextIdentities = hoverScratch;
  hoverAnchor = hit.hit ? std::optional<Rect>{windowRectForHit(*hit.hit, point)} : std::nullopt;
  if (hit.hit && hit.hit->interaction && !hit.hit->interaction->stableTargetKey_.empty()) {
    hoverTargetKey = hit.hit->interaction->stableTargetKey_;
  } else {
    hoverTargetKey.reset();
  }
  if (hoverChain.size() == nextIdentities.size()) {
    bool same = true;
    for (std::size_t i = 0; i < nextIdentities.size(); ++i) {
      same = same && sameTarget(hoverChain[i].id, nextIdentities[i]);
    }
    if (same) {
      return;
    }
  }

  std::size_t common = 0;
  while (common < hoverChain.size() && common < nextIdentities.size() &&
         sameTarget(hoverChain[common].id, nextIdentities[common])) {
    ++common;
  }

  // Materialize exiting callbacks and entering entries/callbacks BEFORE invoking any user callbacks,
  // because callbacks may mutate the scene graph or re-enter hover handling.
  std::vector<HoverChainEntry> exiting;
  exiting.reserve(hoverChain.size() - common);
  for (std::size_t i = hoverChain.size(); i > common; --i) {
    exiting.push_back(std::move(hoverChain[i - 1]));
  }

  std::vector<HoverChainEntry> nextChain;
  nextChain.reserve(nextIdentities.size());
  for (std::size_t i = 0; i < common; ++i) {
    nextChain.push_back(std::move(hoverChain[i]));
  }
  std::vector<Reactive::SmallFn<void()>> enterCallbacks;
  enterCallbacks.reserve(nextIdentities.size() - common);
  for (std::size_t i = common; i < nextIdentities.size(); ++i) {
    HoverChainEntry entry = makeHoverChainEntry(nextIdentities[i]);
    Reactive::SmallFn<void()> enter = nextIdentities[i].interaction
        ? nextIdentities[i].interaction->onPointerEnter
        : Reactive::SmallFn<void()>{};
    enterCallbacks.push_back(std::move(enter));
    nextChain.push_back(std::move(entry));
  }

  hoverChain = std::move(nextChain);

  for (HoverChainEntry const& entry : exiting) {
    setHoverActive(entry, false);
    if (entry.onPointerExit) {
      auto exit = entry.onPointerExit;
      exit();
    }
  }
  for (std::size_t i = 0; i < enterCallbacks.size(); ++i) {
    if (common + i < hoverChain.size()) {
      setHoverActive(hoverChain[common + i], true);
    }
    if (enterCallbacks[i]) {
      enterCallbacks[i]();
    }
  }
}

void SceneInputController::setFocus(std::optional<InputHitTarget> hit, bool notify,
                                    FocusInputKind kind) {
  if (focusTarget && hit && sameTarget(focusTarget->id, *hit)) {
    focusKind = kind;
    setFocusActive(*focusTarget, true, kind);
    return;
  }

  Reactive::SmallFn<void()> blur;
  if (notify && focusTarget) {
    blur = focusTarget->onBlur;
  }
  if (focusTarget) {
    setFocusActive(*focusTarget, false);
  }
  focusTarget = hit ? std::optional<FocusTarget>{makeFocusTarget(*hit)} : std::nullopt;
  focusKind = kind;
  Reactive::SmallFn<void()> focus;
  if (notify && focusTarget) {
    focus = focusTarget->onFocus;
  }
  if (focusTarget) {
    setFocusActive(*focusTarget, true, kind);
  }
  if (blur) {
    blur();
  }
  if (focus) {
    focus();
  }
}

void SceneInputController::clearPointerTransientTargets(SceneInputHost& host,
                                                        bool notifyHoverExit,
                                                        bool clearTapState) {
  auto previousHover = std::move(hoverChain);
  hoverChain.clear();
  auto previousPress = std::move(pressTarget);
  pressTarget.reset();
  hoverAnchor.reset();
  hoverTargetKey.reset();
  if (clearTapState) {
    lastTapAnchor.reset();
    lastTapSerial = 0;
    lastTapTargetKey.reset();
  }
  pressCancelled = false;

  for (HoverChainEntry const& target : previousHover) {
    setHoverActive(target, false);
  }
  if (notifyHoverExit) {
    for (auto it = previousHover.rbegin(); it != previousHover.rend(); ++it) {
      if (it->onPointerExit) {
        auto exit = it->onPointerExit;
        exit();
      }
    }
  }
  if (previousPress) {
    setPressActive(*previousPress, false);
  }
  applyCursor(host, Cursor::Arrow);
}

void SceneInputController::resetTransientTargets(SceneInputHost& host) {
  clearPointerTransientTargets(host, false, true);
  setFocus(std::nullopt, false);
}

void SceneInputController::clearInputTargetsForRebuild(SceneInputHost& host) {
  clearPointerTransientTargets(host, true, true);
  setFocus(std::nullopt, true);
}

void SceneInputController::pointerEnter(SceneInputHost& host, Point point) {
  PointerHitSnapshot const hit = pointerHitSnapshot(host, point);
  updateHoverForHit(point, hit);
  updateCursorForHit(host, hit);
}

void SceneInputController::pointerLeave(SceneInputHost& host) {
  clearPointerTransientTargets(host, true, false);
}

void SceneInputController::pointerDown(SceneInputHost& host, Point point, MouseButton button,
                                       std::uint32_t platformSerial, InputEvent const* rawEvent) {
  if (pressTarget) {
    setPressActive(*pressTarget, false);
  }
  pressTarget.reset();
  pressCancelled = false;
  pressPoint = point;
  if (auto hit = host.hitTest(point, acceptAnyInteraction)) {
    lastTapAnchor = windowRectForHit(*hit, point);
    lastTapSerial = platformSerial;
    if (hit->interaction && !hit->interaction->stableTargetKey_.empty()) {
      lastTapTargetKey = hit->interaction->stableTargetKey_;
    } else {
      lastTapTargetKey.reset();
    }
    bool const focusable = hit->interaction && hit->interaction->focusable_.evaluate();
    WindowResizeEdge const windowResizeEdge = hit->interaction
        ? hit->interaction->windowResizeEdge
        : WindowResizeEdge::None;
    bool const windowDragRegion = hit->interaction && hit->interaction->windowDragRegion;
    auto onPointerDown = hit->interaction
        ? hit->interaction->onPointerDown
        : Reactive::SmallFn<void(Point, MouseButton)>{};
    PressTarget target = makePressTarget(*hit);
    if (focusable) {
      setFocus(hit, true, FocusInputKind::Pointer);
    } else {
      setFocus(std::nullopt);
    }
    pressTarget = std::move(target);
    setPressActive(*pressTarget, true);
    if (button == MouseButton::Left && rawEvent &&
        (windowResizeEdge != WindowResizeEdge::None || windowDragRegion)) {
      if (host.beginWindowChromeAction(windowResizeEdge, windowDragRegion, *rawEvent)) {
        setPressActive(*pressTarget, false);
        pressTarget.reset();
        pressCancelled = false;
        return;
      }
    }
    if (onPointerDown) {
      onPointerDown(hit->localPoint, button);
    }
  } else {
    lastTapAnchor.reset();
    lastTapSerial = 0;
    lastTapTargetKey.reset();
    setFocus(std::nullopt);
  }
  PointerHitSnapshot const postDownHit = pointerHitSnapshot(host, point);
  updateHoverForHit(point, postDownHit);
  updateCursorForHit(host, postDownHit);
}

void SceneInputController::pointerMove(SceneInputHost& host, Point point) {
  std::optional<PointerHitSnapshot> hit;
  auto currentHit = [&]() -> PointerHitSnapshot const& {
    if (!hit) {
      hit = pointerHitSnapshot(host, point);
    }
    return *hit;
  };
  bool hitMayBeStale = false;
  if (pressTarget) {
    float const dx = point.x - pressPoint.x;
    float const dy = point.y - pressPoint.y;
    constexpr float kTapSlop = 8.f;
    if (dx * dx + dy * dy > kTapSlop * kTapSlop) {
      pressCancelled = true;
    }
    if (pressTarget->onPointerMove) {
      if (std::optional<Point> local = host.localPointForTarget(pressTarget->id, point)) {
        auto onPointerMove = pressTarget->onPointerMove;
        onPointerMove(*local);
        hitMayBeStale = true;
      } else {
        PressTarget dropped = std::move(*pressTarget);
        pressTarget.reset();
        pressCancelled = false;
        setPressActive(dropped, false);
      }
    }
  } else {
    PointerHitSnapshot const& current = currentHit();
    if (current.hit && current.hit->interaction && current.hit->interaction->onPointerMove) {
      auto onPointerMove = current.hit->interaction->onPointerMove;
      Point const localPoint = current.hit->localPoint;
      onPointerMove(localPoint);
      hitMayBeStale = true;
    }
  }
  if (hitMayBeStale) {
    PointerHitSnapshot const refreshed = pointerHitSnapshot(host, point);
    updateHoverForHit(point, refreshed);
    updateCursorForHit(host, refreshed);
  } else {
    PointerHitSnapshot const& current = currentHit();
    updateHoverForHit(point, current);
    updateCursorForHit(host, current);
  }
}

void SceneInputController::pointerUp(SceneInputHost& host, Point point, MouseButton button,
                                     Modifiers modifiers) {
  if (pressTarget) {
    PressTarget released = *pressTarget;
    bool const cancelled = pressCancelled;
    pressTarget.reset();
    pressCancelled = false;
    setPressActive(released, false);
    if (std::optional<Point> local = host.localPointForTarget(released.id, point)) {
      if (released.onPointerUp) {
        auto onPointerUp = released.onPointerUp;
        onPointerUp(*local, button);
      }
      if (!cancelled && released.onTap) {
        auto onTap = released.onTap;
        onTap(button);
      }
      if (!cancelled && released.onTapWithModifiers) {
        auto onTapWithModifiers = released.onTapWithModifiers;
        onTapWithModifiers(button, modifiers);
      }
    }
  } else if (auto hit = host.hitTest(point, acceptAnyInteraction)) {
    if (hit->interaction && hit->interaction->onPointerUp) {
      auto onPointerUp = hit->interaction->onPointerUp;
      Point const localPoint = hit->localPoint;
      onPointerUp(localPoint, button);
    }
  }
  PointerHitSnapshot const postUpHit = pointerHitSnapshot(host, point);
  updateHoverForHit(point, postUpHit);
  updateCursorForHit(host, postUpHit);
}

void SceneInputController::scroll(SceneInputHost& host, Point point, Vec2 delta) {
  if (auto hit = host.hitTest(point, [](scenegraph::Interaction const& interaction) {
        return static_cast<bool>(interactionData(interaction).onScroll);
      })) {
    if (hit->interaction && hit->interaction->onScroll) {
      auto onScroll = hit->interaction->onScroll;
      onScroll(delta);
    }
  }
}

void SceneInputController::keyDown(KeyCode key, Modifiers modifiers) {
  if (focusTarget && focusTarget->onKeyDown) {
    auto onKeyDown = focusTarget->onKeyDown;
    onKeyDown(key, modifiers);
  }
}

void SceneInputController::keyUp(KeyCode key, Modifiers modifiers) {
  if (focusTarget && focusTarget->onKeyUp) {
    auto onKeyUp = focusTarget->onKeyUp;
    onKeyUp(key, modifiers);
  }
}

void SceneInputController::textInput(std::string const& text) {
  if (focusTarget && focusTarget->onTextInput) {
    auto onTextInput = focusTarget->onTextInput;
    onTextInput(text);
  }
}

} // namespace lambdaui::detail
