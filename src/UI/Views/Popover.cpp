#include <Lambda/UI/Views/Popover.hpp>

#include <Lambda/UI/Detail/Runtime.hpp>
#include <Lambda/UI/Views/PopoverCalloutShape.hpp>
#include <Lambda/UI/Window.hpp>

#include "UI/ViewLayout/OverlayLayout.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>

namespace lambdaui {

namespace {

bool nativePopoversEnabled() {
  char const* disabled = std::getenv("LAMBDA_DISABLE_NATIVE_POPOVERS");
  return !disabled || !*disabled || *disabled == '0';
}

std::optional<Rect> resolvePopoverAnchor(Popover const& popover, Runtime* runtime) {
  std::optional<Rect> anchor = popover.anchorRectOverride;
  if (!anchor && runtime && popover.useHoverLeafAnchor) {
    anchor = runtime->hoverAnchor();
  }
  if (!anchor && runtime && popover.useFocusAnchor) {
    anchor = runtime->focusAnchor();
  }
  if (!anchor && runtime && popover.useTapAnchor) {
    anchor = runtime->lastTapAnchor();
  }
  if (anchor) {
    return layout::adjustAnchorRect(*anchor, popover.anchorMaxHeight, popover.anchorOutsets);
  }
  return std::nullopt;
}

std::optional<Size> estimatedPopoverOuterSize(Popover const& popover, Theme const& theme) {
  if (!popover.maxSize) {
    return std::nullopt;
  }
  float const pad = resolveFloat(popover.contentPadding, theme.space3);
  float const arrowDepth = popover.arrow ? PopoverCalloutShape::kArrowH : 0.f;
  return Size{
      std::max(0.f, popover.maxSize->width + 2.f * pad + arrowDepth),
      std::max(0.f, popover.maxSize->height + 2.f * pad + arrowDepth),
  };
}

} // namespace

Element Popover::body() const {
  auto theme = useEnvironment<ThemeKey>();
  auto overlayPlacement = useEnvironment<ResolvedOverlayPlacementKey>();
  Theme const& t = theme();

  return PopoverCalloutShape{
      .placement = [overlayPlacement, fallback = resolvedPlacement] {
        return overlayPlacement().value_or(fallback);
      },
      .arrow = arrow,
      .padding = resolveFloat(contentPadding, t.space3),
      .cornerRadius = CornerRadius{resolveFloat(cornerRadius, t.radiusLarge)},
      .backgroundColor = resolveColor(backgroundColor, t.elevatedBackgroundColor, t),
      .borderColor = resolveColor(borderColor, t.separatorColor, t),
      .borderWidth = borderWidth,
      .maxSize = maxSize,
      .content = content,
  };
}

std::tuple<Reactive::SmallFn<void(Popover)>, Reactive::SmallFn<void()>, Reactive::Signal<bool>> usePopover() {
  Runtime* runtime = Runtime::current();
  Window* window = runtime ? &runtime->window() : nullptr;
  auto id = std::make_shared<PopoverSurfaceId>(kInvalidPopoverSurfaceId);
  auto overlayId = std::make_shared<OverlayId>(kInvalidOverlayId);
  Reactive::Signal<bool> presented{false};

  auto dismissActive = [id, overlayId, presented, window] {
    if (!window) {
      return;
    }
    if (id->isValid()) {
      PopoverSurfaceId const dismissId = *id;
      *id = kInvalidPopoverSurfaceId;
      window->dismissPopover(dismissId);
    }
    if (overlayId->isValid()) {
      OverlayId const removeId = *overlayId;
      *overlayId = kInvalidOverlayId;
      window->removeOverlay(removeId);
    }
    if (!presented.disposed()) {
      presented.set(false);
    }
  };

  Reactive::onCleanup(dismissActive);

  auto hide = dismissActive;

  auto show = [id, overlayId, presented, dismissActive, runtime, window](Popover popover) mutable {
    if (!runtime || !window) {
      return;
    }
    Theme const theme = window->theme();
    PopoverPlacement const preferred = popover.placement;
    std::optional<Rect> const anchor = resolvePopoverAnchor(popover, runtime);
    Size const windowSize = window->getSize();
    float const gap = resolveFloat(popover.gap, theme.space2);
    std::optional<Size> const estimatedOuterSize = estimatedPopoverOuterSize(popover, theme);
    PopoverPlacement const resolved =
        anchor ? resolvePopoverPlacement(preferred, anchor, estimatedOuterSize, gap, windowSize)
               : preferred;
    popover.resolvedPlacement = resolved;
    dismissActive();

    std::optional<ComponentKey> anchorTrackComponentKey;
    std::optional<ComponentKey> anchorTrackLeafKey;
    if (!popover.anchorRectOverride) {
      if (popover.useHoverLeafAnchor) {
        anchorTrackLeafKey = runtime->hoverTargetKey();
      } else if (popover.useFocusAnchor) {
        anchorTrackComponentKey = runtime->focusTargetKey();
      } else {
        anchorTrackComponentKey = runtime->lastTapTargetKey();
      }
    }

    auto userDismiss = std::move(popover.onDismiss);
    auto wrappedDismiss = [id, overlayId, presented, userDismiss = std::move(userDismiss)] {
      *id = kInvalidPopoverSurfaceId;
      *overlayId = kInvalidOverlayId;
      if (!presented.disposed()) {
        presented.set(false);
      }
      if (userDismiss) {
        userDismiss();
      }
    };
    popover.onDismiss = wrappedDismiss;

    if (nativePopoversEnabled()) {
      Popover platformPopover = popover;
      *id = window->showPopover(std::move(platformPopover), anchor.value_or(Rect{0.f, 0.f, 1.f, 1.f}),
                                runtime->lastTapSerial(), anchorTrackComponentKey, anchorTrackLeafKey);
      if (id->isValid()) {
        if (!presented.disposed()) {
          presented.set(true);
        }
        return;
      }
    }

    OverlayConfig config{
        .anchor = anchor,
        .anchorTrackLeafKey = anchorTrackLeafKey,
        .anchorTrackComponentKey = anchorTrackComponentKey,
        .placement = resolved,
        .autoFlipPreferredPlacement = preferred,
        .autoFlipGap = gap,
        .crossAlignment = popover.crossAlignment,
        .offset = layout::placementGapOffset(resolved, gap),
        .modal = false,
        .backdropColor = resolveColor(popover.backdropColor, theme.popoverScrimColor, theme),
        .dismissOnOutsideTap = popover.dismissOnOutsideTap,
        .dismissOnEscape = popover.dismissOnEscape,
        .onDismiss = std::move(wrappedDismiss),
        .debugName = popover.debugName,
    };
    *overlayId = window->pushOverlay(Element{std::move(popover)}, std::move(config));
    if (!presented.disposed()) {
      presented.set(overlayId->isValid());
    }
  };

  return {std::move(show), std::move(hide), presented};
}

PopoverPlacement resolvePopoverPlacement(PopoverPlacement preferred, std::optional<Rect> const& anchor,
                                         std::optional<Size> const& maxSize, float gapTotal,
                                         Size window) {
  return layout::resolveAutoFlipPlacement(preferred, anchor, maxSize, gapTotal, window);
}

PopoverPlacement resolveMeasuredPopoverPlacement(PopoverPlacement preferred,
                                                 std::optional<Rect> const& anchor,
                                                 Size popoverSize, float gap, Size window) {
  return layout::resolveAutoFlipPlacement(preferred, anchor, popoverSize, gap, window);
}

Vec2 popoverOverlayGapOffset(PopoverPlacement resolved, float gap) {
  return layout::placementGapOffset(resolved, gap);
}

} // namespace lambdaui
