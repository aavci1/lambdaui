#include <Lambda/UI/Views/Tooltip.hpp>

#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/EventQueue.hpp>
#include <Lambda/UI/Events.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/Views/Popover.hpp>
#include <Lambda/UI/Views/Text.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

namespace lambdaui {

namespace {

constexpr int kDefaultDelayMs = 600;

void cancelTooltipTimer(std::shared_ptr<std::uint64_t> const& timerId) {
  if (!timerId || *timerId == 0) {
    return;
  }
  std::uint64_t const id = *timerId;
  *timerId = 0;
  if (Application::hasInstance()) {
    Application::instance().cancelTimer(id);
  }
}

Popover tooltipPopover(TooltipConfig const& config) {
  return Popover{
      .content = Element{Text{
          .text = config.text,
          .font = Font::footnote(),
          .color = Color::primary(),
          .wrapping = TextWrapping::Wrap,
      }},
      .placement = config.placement,
      .gap = 6.f,
      .arrow = false,
      .backgroundColor = Color::elevatedBackground(),
      .borderColor = Color::separator(),
      .borderWidth = 1.f,
      .cornerRadius = 8.f,
      .contentPadding = 8.f,
      .maxSize = Size{240.f, 0.f},
      .backdropColor = Colors::transparent,
      .dismissOnEscape = false,
      .dismissOnOutsideTap = false,
      .useTapAnchor = false,
      .useHoverLeafAnchor = true,
      .debugName = "tooltip",
  };
}

} // namespace

void useTooltip(TooltipConfig const& config, std::source_location location) {
  Reactive::Signal<bool> hovered = useHover();
  Reactive::Signal<bool> pressed = usePress();
  Reactive::Signal<bool> ready = useState(false, location);
  auto timerId = std::make_shared<std::uint64_t>(0);
  auto [showPopover, hidePopover, isPresented] = usePopover();
  (void)isPresented;

  auto timerSubscription = std::make_shared<EventSubscription>();
  if (Application::hasInstance()) {
    *timerSubscription = Application::instance().eventQueue().on<TimerEvent>(
        [timerId, ready](TimerEvent const& event) {
          if (event.timerId == 0 || event.timerId != *timerId) {
            return;
          }
          *timerId = 0;
          ready.set(true);
          Application::instance().cancelTimer(event.timerId);
          Application::instance().requestRedraw();
        });
  }
  Reactive::onCleanup([timerSubscription, timerId] {
    timerSubscription->reset();
    cancelTooltipTimer(timerId);
  });

  useEffect([config,
             hovered,
             pressed,
             ready,
             timerId,
             showPopover = std::move(showPopover),
             hidePopover = std::move(hidePopover)] mutable {
    if (config.text.empty() || pressed() || !hovered()) {
      cancelTooltipTimer(timerId);
      ready.set(false);
      hidePopover();
      return;
    }

    if (ready()) {
      showPopover(tooltipPopover(config));
      return;
    }

    if (*timerId == 0 && Application::hasInstance()) {
      int const delayMs = config.delayMs > 0 ? config.delayMs : kDefaultDelayMs;
      auto const interval = std::chrono::milliseconds{std::max(1, delayMs)};
      *timerId = Application::instance().scheduleRepeatingTimer(interval);
    }
  });
}

void useTooltip(std::string text, std::source_location location) {
  useTooltip(TooltipConfig {.text = std::move(text)}, location);
}

} // namespace lambdaui
