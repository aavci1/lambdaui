#include <Lambda/UI/Views/Toast.hpp>

#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/EventQueue.hpp>
#include <Lambda/UI/Window.hpp>
#include <Lambda/UI/Detail/Runtime.hpp>
#include <Lambda/UI/Overlay.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/UI/Views/HStack.hpp>
#include <Lambda/UI/Views/Icon.hpp>
#include <Lambda/UI/Views/Spacer.hpp>
#include <Lambda/UI/Views/Text.hpp>
#include <Lambda/UI/Views/VStack.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <unordered_map>

namespace lambdaui {

namespace {

struct ToastSlot {
  ToastPlacement placement = ToastPlacement::TopTrailing;
  std::size_t index = 0;
};

struct ToastRegistry {
  std::uint64_t nextToastId = 1;
  std::unordered_map<std::uint64_t, OverlayId> overlays;
  std::unordered_map<std::uint64_t, ToastSlot> slots;
  std::unordered_map<std::uint64_t, std::uint64_t> timerByToast;
  std::unordered_map<std::uint64_t, std::uint64_t> toastByTimer;
  EventSubscription timerSubscription;
};

float resolveToastWidth(Toast const& toast) noexcept {
  return std::max(0.f, std::max(toast.minWidth, toast.maxWidth));
}

std::size_t allocateToastSlotIndex(ToastRegistry const& registry, ToastPlacement placement) {
  std::size_t slotIndex = 0;
  while (true) {
    bool inUse = false;
    for (auto const& [id, slot] : registry.slots) {
      (void)id;
      if (slot.placement == placement && slot.index == slotIndex) {
        inUse = true;
        break;
      }
    }
    if (!inUse) {
      return slotIndex;
    }
    ++slotIndex;
  }
}

IconName iconForTone(ToastTone tone) {
  switch (tone) {
  case ToastTone::Success:
    return IconName::CheckCircle;
  case ToastTone::Warning:
    return IconName::Warning;
  case ToastTone::Danger:
    return IconName::Error;
  case ToastTone::Accent:
    return IconName::Bolt;
  case ToastTone::Neutral:
    return IconName::Notifications;
  }
  return IconName::Notifications;
}

Color colorForTone(ToastTone tone, Theme const& theme) {
  switch (tone) {
  case ToastTone::Success:
    return theme.successColor;
  case ToastTone::Warning:
    return theme.warningColor;
  case ToastTone::Danger:
    return theme.dangerColor;
  case ToastTone::Accent:
    return theme.accentColor;
  case ToastTone::Neutral:
    return theme.secondaryLabelColor;
  }
  return theme.secondaryLabelColor;
}

Color backgroundForTone(ToastTone tone, Theme const& theme) {
  switch (tone) {
  case ToastTone::Success:
    return theme.successBackgroundColor;
  case ToastTone::Warning:
    return theme.warningBackgroundColor;
  case ToastTone::Danger:
    return theme.dangerBackgroundColor;
  case ToastTone::Accent:
    return theme.selectedContentBackgroundColor;
  case ToastTone::Neutral:
    return theme.controlBackgroundColor;
  }
  return theme.controlBackgroundColor;
}

struct ToastCard {
  Toast toast;
  Reactive::SmallFn<void(std::uint64_t)> dismiss;

  Element body() const {
    auto theme = useEnvironment<ThemeKey>();
    Color const toneColor = colorForTone(toast.tone, theme());
    Color const toneBackground = backgroundForTone(toast.tone, theme());
    std::uint64_t const toastId = toast.id;

    std::vector<Element> trailing;
    if (toast.action) {
      ToastAction action = *toast.action;
      trailing.push_back(Button {
          .label = action.label,
          .variant = action.variant,
          .onTap = [action = std::move(action), dismiss = dismiss, toastId] {
            if (action.action) {
              action.action();
            }
            if (action.dismissOnTap && dismiss) {
              dismiss(toastId);
            }
          },
      });
    }
    if (toast.showCloseButton) {
      trailing.push_back(Button {
          .label = "Dismiss",
          .variant = ButtonVariant::Ghost,
          .onTap = [dismiss = dismiss, toastId] {
            if (dismiss) {
              dismiss(toastId);
            }
          },
      });
    }

    std::vector<Element> rowChildren;
    rowChildren.reserve(3);
    rowChildren.push_back(
        Icon {
            .name = toast.icon.value_or(iconForTone(toast.tone)),
            .size = 20.f,
            .color = toneColor,
        }
            .padding(theme().space1)
            .fill(FillStyle::solid(toneBackground))
            .cornerRadius(CornerRadius {theme().radiusFull})
    );
    rowChildren.push_back(
        VStack {
            .spacing = theme().space1,
            .alignment = Alignment::Start,
            .children = children(
                Text {
                    .text = toast.title,
                    .font = Font::headline(),
                    .color = Color::primary(),
                    .horizontalAlignment = HorizontalAlignment::Leading,
                },
                Text {
                    .text = toast.message,
                    .font = Font::footnote(),
                    .color = Color::secondary(),
                    .horizontalAlignment = HorizontalAlignment::Leading,
                    .wrapping = TextWrapping::Wrap,
                }
            ),
        }
            .flex(1.f, 1.f, 0.f)
    );
    if (!trailing.empty()) {
      rowChildren.push_back(
          VStack {
              .spacing = theme().space1,
              .alignment = Alignment::End,
              .children = std::move(trailing),
          }
      );
    }

    return HStack {
        .spacing = theme().space3,
        .alignment = Alignment::Start,
        .children = std::move(rowChildren),
    }
        .padding(theme().space3)
        .fill(FillStyle::solid(Color::elevatedBackground()))
        .stroke(StrokeStyle::solid(Color::separator(), 1.f))
        .shadow(ShadowStyle {.radius = theme().shadowRadiusPopover,
                             .offset = {0.f, theme().shadowOffsetYPopover},
                             .color = theme().shadowColor})
        .cornerRadius(CornerRadius {theme().radiusLarge})
        .width(resolveToastWidth(toast));
  }
};

OverlayConfig overlayConfigForToast(Toast const& toast, Window& window, std::size_t stackIndex) {
  Size const size = window.getSize();
  float const margin = 24.f;
  float const stackGap = 92.f;
  float const width = resolveToastWidth(toast);
  bool const top = toast.placement == ToastPlacement::TopLeading ||
                   toast.placement == ToastPlacement::TopCenter ||
                   toast.placement == ToastPlacement::TopTrailing;

  OverlayConfig::CrossAlignment cross = OverlayConfig::CrossAlignment::Center;
  float anchorX = 0.f;
  float anchorWidth = size.width;
  if (toast.placement == ToastPlacement::TopLeading || toast.placement == ToastPlacement::BottomLeading) {
    cross = OverlayConfig::CrossAlignment::Start;
    anchorX = margin;
    anchorWidth = width;
  } else if (toast.placement == ToastPlacement::TopTrailing || toast.placement == ToastPlacement::BottomTrailing) {
    cross = OverlayConfig::CrossAlignment::End;
    anchorX = std::max(0.f, size.width - margin - width);
    anchorWidth = width;
  }

  float const stackOffset = static_cast<float>(stackIndex) * stackGap;
  return OverlayConfig {
      .anchor = Rect {anchorX, top ? margin : std::max(0.f, size.height - margin), anchorWidth, 1.f},
      .placement = top ? OverlayConfig::Placement::Below : OverlayConfig::Placement::Above,
      .crossAlignment = cross,
      .offset = Vec2 {0.f, top ? stackOffset : -stackOffset},
      .maxSize = Size {width, 0.f},
      .modal = false,
      .backdropColor = Colors::transparent,
      .dismissOnOutsideTap = false,
      .dismissOnEscape = false,
      .debugName = "toast",
  };
}

} // namespace

Element ToastOverlay::body() const {
  auto theme = useEnvironment<ThemeKey>();
  std::vector<Element> cards;
  cards.reserve(toasts.size());
  for (Toast const& toast : toasts) {
    cards.push_back(ToastCard {.toast = toast, .dismiss = onDismiss});
  }
  return VStack {
      .spacing = theme().space2,
      .alignment = Alignment::Stretch,
      .children = std::move(cards),
  };
}

std::tuple<Reactive::SmallFn<std::uint64_t(Toast)>, Reactive::SmallFn<void(std::uint64_t)>, Reactive::SmallFn<void()>, Reactive::Signal<bool>>
useToast() {
  Runtime* runtime = Runtime::current();
  Window* window = runtime ? &runtime->window() : nullptr;
  auto registry = std::make_shared<ToastRegistry>();
  Reactive::Signal<bool> hasVisibleToasts{false};

  auto cancelToastTimer = [registry](std::uint64_t toastId) {
    auto it = registry->timerByToast.find(toastId);
    if (it == registry->timerByToast.end()) {
      return;
    }
    std::uint64_t const timerId = it->second;
    registry->timerByToast.erase(it);
    registry->toastByTimer.erase(timerId);
    if (Application::hasInstance()) {
      Application::instance().cancelTimer(timerId);
    }
  };

  auto syncVisible = [registry, hasVisibleToasts] {
    if (!hasVisibleToasts.disposed()) {
      hasVisibleToasts.set(!registry->overlays.empty());
    }
  };

  auto dismiss = [registry, window, cancelToastTimer, syncVisible](std::uint64_t toastId) {
    cancelToastTimer(toastId);
    auto it = registry->overlays.find(toastId);
    if (it == registry->overlays.end() || !window) {
      return;
    }
    OverlayId overlay = it->second;
    registry->overlays.erase(it);
    registry->slots.erase(toastId);
    syncVisible();
    window->removeOverlay(overlay);
  };

  auto clear = [registry, window, syncVisible] {
    if (Application::hasInstance()) {
      for (auto const& [toastId, timerId] : registry->timerByToast) {
        (void)toastId;
        Application::instance().cancelTimer(timerId);
      }
    }
    registry->timerByToast.clear();
    registry->toastByTimer.clear();
    if (!window) {
      registry->overlays.clear();
      registry->slots.clear();
      syncVisible();
      return;
    }
    std::vector<OverlayId> overlays;
    overlays.reserve(registry->overlays.size());
    for (auto const& [toastId, overlay] : registry->overlays) {
      (void)toastId;
      overlays.push_back(overlay);
    }
    registry->overlays.clear();
    registry->slots.clear();
    syncVisible();
    for (OverlayId overlay : overlays) {
      window->removeOverlay(overlay);
    }
  };

  if (Application::hasInstance()) {
    registry->timerSubscription = Application::instance().eventQueue().on<TimerEvent>(
        [registry, dismiss](TimerEvent const& event) {
          auto it = registry->toastByTimer.find(event.timerId);
          if (it != registry->toastByTimer.end()) {
            std::uint64_t const toastId = it->second;
            dismiss(toastId);
          }
        });
  }

  Reactive::onCleanup([clear, registry] {
    registry->timerSubscription.reset();
    clear();
  });

  auto show = [registry, window, dismiss, cancelToastTimer, syncVisible](Toast toast) mutable -> std::uint64_t {
    if (!window) {
      return 0;
    }
    toast.id = registry->nextToastId++;
    std::size_t const stackIndex = allocateToastSlotIndex(*registry, toast.placement);
    OverlayConfig config = overlayConfigForToast(toast, *window, stackIndex);
    config.onDismiss = [registry, id = toast.id, onDismiss = toast.onDismiss,
                        cancelToastTimer, syncVisible] {
      cancelToastTimer(id);
      registry->overlays.erase(id);
      registry->slots.erase(id);
      syncVisible();
      if (onDismiss) {
        onDismiss();
      }
    };
    OverlayId overlay = window->pushOverlay(
        Element {ToastCard {.toast = toast, .dismiss = dismiss}},
        std::move(config)
    );
    registry->overlays[toast.id] = overlay;
    registry->slots[toast.id] = ToastSlot{.placement = toast.placement, .index = stackIndex};
    if (toast.autoDismissMs > 0 && Application::hasInstance()) {
      std::uint64_t const timerId = Application::instance().scheduleRepeatingTimer(
          std::chrono::milliseconds(toast.autoDismissMs), window->handle());
      if (timerId != 0) {
        registry->timerByToast[toast.id] = timerId;
        registry->toastByTimer[timerId] = toast.id;
      }
    }
    syncVisible();
    return toast.id;
  };

  return {std::move(show), std::move(dismiss), std::move(clear), hasVisibleToasts};
}

} // namespace lambdaui
