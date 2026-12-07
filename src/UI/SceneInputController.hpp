#pragma once

#include <Lambda/Core/Geometry.hpp>
#include <Lambda/Core/Identity.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/Reactive/SmallFn.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneInteraction.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Cursor.hpp>
#include <Lambda/UI/Events.hpp>
#include <Lambda/UI/Input.hpp>
#include <Lambda/UI/InteractionData.hpp>
#include <Lambda/UI/Overlay.hpp>
#include <Lambda/UI/WindowChrome.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lambdaui::detail {

using InteractionFilter = Reactive::SmallFn<bool(scenegraph::Interaction const&)>;

struct InputTargetId {
  scenegraph::SceneNode const* node = nullptr;
  InteractionData const* interaction = nullptr;
  ComponentKey stableTargetKey{};
  OverlayId overlay{};

  bool inOverlay() const noexcept { return overlay.isValid(); }
};

struct InputHitTarget {
  scenegraph::SceneNode const* node = nullptr;
  InteractionData const* interaction = nullptr;
  Point localPoint{};
  OverlayId overlay{};
};

struct LiveInputTarget {
  scenegraph::SceneNode const* node = nullptr;
  InteractionData const* interaction = nullptr;
  OverlayId overlay{};
};

struct HoverChainEntry {
  InputTargetId id;
  Reactive::SmallFn<void()> onPointerExit;
  std::vector<Reactive::Signal<bool>> hoverSignals;
};

struct PressTarget {
  InputTargetId id;
  Cursor cursor = Cursor::Inherit;
  Reactive::SmallFn<void(Point, MouseButton)> onPointerUp;
  Reactive::SmallFn<void(Point)> onPointerMove;
  Reactive::SmallFn<void(MouseButton)> onTap;
  Reactive::SmallFn<void(MouseButton, Modifiers)> onTapWithModifiers;
  std::vector<Reactive::Signal<bool>> pressSignals;
};

struct FocusTarget {
  InputTargetId id;
  Reactive::SmallFn<void()> onFocus;
  Reactive::SmallFn<void()> onBlur;
  Reactive::SmallFn<void(KeyCode, Modifiers)> onKeyDown;
  Reactive::SmallFn<void(KeyCode, Modifiers)> onKeyUp;
  Reactive::SmallFn<void(std::string const&)> onTextInput;
  std::vector<Reactive::Signal<bool>> focusSignals;
  std::vector<Reactive::Signal<bool>> keyboardFocusSignals;
};

struct SceneInputHost {
  virtual ~SceneInputHost() = default;

  virtual std::optional<InputHitTarget> hitTest(Point point, InteractionFilter const& accept) = 0;
  virtual std::optional<LiveInputTarget> resolveLiveTarget(InputTargetId const& target) = 0;
  virtual std::optional<Point> localPointForTarget(InputTargetId const& target, Point point) = 0;

  virtual void setCursor(Cursor) {}
  virtual bool beginWindowChromeAction(WindowResizeEdge, bool /*dragRegion*/, InputEvent const&) {
    return false;
  }
};

class SingleGraphInputHost final : public SceneInputHost {
public:
  explicit SingleGraphInputHost(scenegraph::SceneGraph const& graph) noexcept : graph_(graph) {}

  std::optional<InputHitTarget> hitTest(Point point, InteractionFilter const& accept) override;
  std::optional<LiveInputTarget> resolveLiveTarget(InputTargetId const& target) override;
  std::optional<Point> localPointForTarget(InputTargetId const& target, Point point) override;

private:
  scenegraph::SceneGraph const& graph_;
};

class SceneInputController {
public:
  std::vector<HoverChainEntry> hoverChain;
  std::optional<PressTarget> pressTarget;
  std::optional<FocusTarget> focusTarget;
  std::optional<Rect> lastTapAnchor;
  std::uint32_t lastTapSerial = 0;
  std::optional<Rect> hoverAnchor;
  std::optional<ComponentKey> lastTapTargetKey;
  std::optional<ComponentKey> hoverTargetKey;
  Point pressPoint{};
  bool pressCancelled = false;
  Cursor currentCursor = Cursor::Arrow;
  FocusInputKind focusKind = FocusInputKind::Pointer;
  std::vector<InputTargetId> hoverScratch;

  void pointerEnter(SceneInputHost& host, Point point);
  void pointerLeave(SceneInputHost& host);
  void pointerDown(SceneInputHost& host, Point point, MouseButton button,
                   std::uint32_t platformSerial = 0, InputEvent const* rawEvent = nullptr);
  void pointerMove(SceneInputHost& host, Point point);
  void pointerUp(SceneInputHost& host, Point point, MouseButton button, Modifiers modifiers);
  void scroll(SceneInputHost& host, Point point, Vec2 delta);

  void keyDown(KeyCode key, Modifiers modifiers);
  void keyUp(KeyCode key, Modifiers modifiers);
  void textInput(std::string const& text);

  void setFocus(std::optional<InputHitTarget> hit, bool notify = true,
                FocusInputKind kind = FocusInputKind::Pointer);
  void clearPointerTransientTargets(SceneInputHost& host, bool notifyHoverExit,
                                    bool clearTapState);
  void resetTransientTargets(SceneInputHost& host);
  void clearInputTargetsForRebuild(SceneInputHost& host);

  static InputTargetId identityFor(scenegraph::SceneNode const* node,
                                   InteractionData const* interaction,
                                   OverlayId overlay = {});
  static InputTargetId identityFor(InputHitTarget const& hit);
  static bool sameTarget(InputTargetId const& lhs, InputTargetId const& rhs);
  static bool sameTarget(InputTargetId const& lhs, InputHitTarget const& rhs);
  static FocusTarget makeFocusTarget(InputHitTarget const& hit);
  static void setFocusActive(FocusTarget const& target, bool active,
                             FocusInputKind kind = FocusInputKind::Pointer);

private:
  struct PointerHitSnapshot {
    std::optional<InputHitTarget> hit;
    Cursor cursor = Cursor::Arrow;
  };

  PointerHitSnapshot pointerHitSnapshot(SceneInputHost& host, Point point);
  void applyCursor(SceneInputHost& host, Cursor cursor);
  void updateCursorForHit(SceneInputHost& host, PointerHitSnapshot const& hit);
  void updateHoverForHit(Point point, PointerHitSnapshot const& hit);
};

} // namespace lambdaui::detail
