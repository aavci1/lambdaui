#include "UI/TransientPopoverHost.hpp"

#include "UI/SceneInputController.hpp"

#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/SceneGraph/SceneRenderer.hpp>
#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/Detail/RootHolder.hpp>
#include <Lambda/UI/KeyCodes.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/Theme.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lambdaui {
namespace {

struct ElementRootHolder final : RootHolder {
  explicit ElementRootHolder(Element elementIn) : element(std::move(elementIn)) {}
  Element makeElement() override { return element; }
  Element element;
};

Element popoverRootElement(Popover const& popover, EnvironmentBinding const& environment,
                           bool nativeShell) {
  if (!nativeShell) {
    return Element{popover};
  }
  Theme const theme = environment.value<ThemeKey>();
  float const pad = resolveFloat(popover.contentPadding, theme.space3);
  Element content = popover.content;
  if (pad > 0.f) {
    content = std::move(content).padding(pad);
  }
  return content;
}

Size measurePopover(Element const& root, EnvironmentBinding const& environment, Size maxSize) {
  LayoutConstraints const constraints{
      .maxWidth = std::max(1.f, maxSize.width),
      .maxHeight = std::max(1.f, maxSize.height),
  };
  MeasureContext measureContext{Application::instance().textSystem(), environment};
  Size size = root.measure(measureContext, constraints, LayoutHints{},
                           Application::instance().textSystem());
  size.width = std::clamp(std::ceil(size.width), 1.f, std::max(1.f, maxSize.width));
  size.height = std::clamp(std::ceil(size.height), 1.f, std::max(1.f, maxSize.height));
  return size;
}

} // namespace

struct TransientPopoverHost::Impl {
  Popover popover;
  EnvironmentBinding environment;
  Size maxSize;
  Element rootElement;
  scenegraph::SceneGraph sceneGraph;
  std::unique_ptr<MountRoot> root;
  Reactive::SmallFn<void()> requestRedraw;
  Reactive::SmallFn<void()> requestDismiss;
  detail::SceneInputController input;
  bool dismissed = false;

  Impl(Config config, Element rootIn)
      : popover(std::move(config.popover))
      , environment(std::move(config.environment))
      , maxSize(config.maxSize)
      , rootElement(std::move(rootIn))
      , requestRedraw(std::move(config.requestRedraw))
      , requestDismiss(std::move(config.requestDismiss)) {}
};

TransientPopoverHost::TransientPopoverHost(Config config) {
  Element root = popoverRootElement(config.popover, config.environment, config.useNativeShell);
  measuredSize_ = measurePopover(root, config.environment, config.maxSize);
  d = std::make_unique<Impl>(std::move(config), std::move(root));
}

TransientPopoverHost::~TransientPopoverHost() {
  notifyDismissed();
}

void TransientPopoverHost::mount(Size size) {
  if (!d) {
    return;
  }
  d->root = std::make_unique<MountRoot>(
      std::make_unique<ElementRootHolder>(d->rootElement),
      Application::instance().textSystem(),
      d->environment,
      size,
      [this] {
        if (d && d->requestRedraw) {
          d->requestRedraw();
        }
      });
  d->root->mount(d->sceneGraph);
}

void TransientPopoverHost::resize(Size size) {
  if (!d) {
    return;
  }
  if (!d->root) {
    mount(size);
    return;
  }
  d->root->resize(size, d->sceneGraph);
}

void TransientPopoverHost::render(Canvas& canvas) {
  if (!d) {
    return;
  }
  canvas.clear(Colors::transparent);
  scenegraph::render(canvas, d->sceneGraph);
}

void TransientPopoverHost::pointerDown(Point point, MouseButton button, Modifiers modifiers) {
  (void)modifiers;
  if (!d) {
    return;
  }
  detail::SingleGraphInputHost host{d->sceneGraph};
  d->input.pointerDown(host, point, button);
}

void TransientPopoverHost::pointerMove(Point point) {
  if (!d) {
    return;
  }
  detail::SingleGraphInputHost host{d->sceneGraph};
  d->input.pointerMove(host, point);
}

void TransientPopoverHost::pointerUp(Point point, MouseButton button, Modifiers modifiers) {
  if (!d) {
    return;
  }
  detail::SingleGraphInputHost host{d->sceneGraph};
  d->input.pointerUp(host, point, button, modifiers);
}

void TransientPopoverHost::scroll(Point point, Vec2 delta) {
  if (!d) {
    return;
  }
  detail::SingleGraphInputHost host{d->sceneGraph};
  d->input.scroll(host, point, delta);
}

void TransientPopoverHost::keyDown(KeyCode key, Modifiers modifiers) {
  if (!d) {
    return;
  }
  if (key == keys::Escape && d->popover.dismissOnEscape) {
    if (auto dismiss = d->requestDismiss) {
      dismiss();
    }
    return;
  }
  if (d->input.focusTarget) {
    detail::SingleGraphInputHost host{d->sceneGraph};
    if (!host.resolveLiveTarget(d->input.focusTarget->id)) {
      d->input.setFocus(std::nullopt, true);
    }
  }
  d->input.keyDown(key, modifiers);
}

void TransientPopoverHost::keyUp(KeyCode key, Modifiers modifiers) {
  if (!d) {
    return;
  }
  if (d->input.focusTarget) {
    detail::SingleGraphInputHost host{d->sceneGraph};
    if (!host.resolveLiveTarget(d->input.focusTarget->id)) {
      d->input.setFocus(std::nullopt, true);
    }
  }
  d->input.keyUp(key, modifiers);
}

void TransientPopoverHost::textInput(std::string const& text) {
  if (!d) {
    return;
  }
  if (d->input.focusTarget) {
    detail::SingleGraphInputHost host{d->sceneGraph};
    if (!host.resolveLiveTarget(d->input.focusTarget->id)) {
      d->input.setFocus(std::nullopt, true);
    }
  }
  d->input.textInput(text);
}

void TransientPopoverHost::notifyDismissed() {
  if (!d || d->dismissed) {
    return;
  }
  d->dismissed = true;
  if (auto onDismiss = d->popover.onDismiss) {
    onDismiss();
  }
}

} // namespace lambdaui
