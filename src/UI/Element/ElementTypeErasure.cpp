#include <Lambda/UI/Element.hpp>

#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/UI/InteractionData.hpp>
#include <Lambda/SceneGraph/RasterCacheNode.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/UI/Detail/LayoutDebugDump.hpp>
#include <Lambda/UI/Views/Spacer.hpp>

#include "UI/Element/ModifierLayoutHelpers.hpp"

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace lambdaui {

namespace {

float positive(float value) {
  return std::isfinite(value) ? std::max(0.f, value) : 0.f;
}

LayoutConstraints insetConstraints(LayoutConstraints constraints, EdgeInsets padding) {
  float const dx = std::max(0.f, padding.left) + std::max(0.f, padding.right);
  float const dy = std::max(0.f, padding.top) + std::max(0.f, padding.bottom);
  if (std::isfinite(constraints.maxWidth)) {
    constraints.maxWidth = std::max(0.f, constraints.maxWidth - dx);
  }
  if (std::isfinite(constraints.maxHeight)) {
    constraints.maxHeight = std::max(0.f, constraints.maxHeight - dy);
  }
  constraints.minWidth = std::max(0.f, constraints.minWidth - dx);
  constraints.minHeight = std::max(0.f, constraints.minHeight - dy);
  if (std::isfinite(constraints.maxWidth)) {
    constraints.minWidth = std::min(constraints.minWidth, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight)) {
    constraints.minHeight = std::min(constraints.minHeight, constraints.maxHeight);
  }
  return constraints;
}

LayoutConstraints modifierInnerConstraints(LayoutConstraints constraints, EdgeInsets padding,
                                           LayoutHints const& hints, float width, float height,
                                           bool hasWidth, bool hasHeight) {
  float const dx = std::max(0.f, padding.left) + std::max(0.f, padding.right);
  float const dy = std::max(0.f, padding.top) + std::max(0.f, padding.bottom);
  float const resolvedWidth = detail::resolvedModifierWidth(constraints, hints, width);
  float const resolvedHeight = detail::resolvedModifierHeight(constraints, hints, height);
  bool const hasResolvedWidth = detail::hasResolvedModifierWidth(constraints, hints, hasWidth);
  bool const hasResolvedHeight = detail::hasResolvedModifierHeight(constraints, hints, hasHeight);
  constraints = insetConstraints(constraints, padding);
  if (hasResolvedWidth) {
    float const innerWidth = std::max(0.f, resolvedWidth - dx);
    constraints.maxWidth = innerWidth;
    constraints.minWidth = innerWidth;
  }
  if (hasResolvedHeight) {
    float const innerHeight = std::max(0.f, resolvedHeight - dy);
    constraints.maxHeight = innerHeight;
    constraints.minHeight = innerHeight;
  }
  if (std::isfinite(constraints.maxWidth)) {
    constraints.minWidth = std::min(constraints.minWidth, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight)) {
    constraints.minHeight = std::min(constraints.minHeight, constraints.maxHeight);
  }
  return constraints;
}

Size resolveModifierOuterSize(Size size, LayoutConstraints const& constraints,
                              LayoutHints const& hints, float width, float height,
                              bool hasWidth, bool hasHeight) {
  float const resolvedWidth = detail::resolvedModifierWidth(constraints, hints, width);
  float const resolvedHeight = detail::resolvedModifierHeight(constraints, hints, height);
  bool const hasResolvedWidth = detail::hasResolvedModifierWidth(constraints, hints, hasWidth);
  bool const hasResolvedHeight = detail::hasResolvedModifierHeight(constraints, hints, hasHeight);
  if (hasResolvedWidth) {
    size.width = resolvedWidth;
  }
  if (hasResolvedHeight) {
    size.height = resolvedHeight;
  }
  return Size{positive(size.width), positive(size.height)};
}

LayoutConstraints fixedConstraints(Size size) {
  return LayoutConstraints{
      .maxWidth = std::max(0.f, size.width),
      .maxHeight = std::max(0.f, size.height),
      .minWidth = std::max(0.f, size.width),
      .minHeight = std::max(0.f, size.height),
  };
}

Theme const& activeTheme(EnvironmentBinding const& environment) {
  return environment.valueRef<ThemeKey>();
}

bool isIdentityMatrix(Mat3 const& m) noexcept {
  Mat3 const id = Mat3::identity();
  for (int i = 0; i < 9; ++i) {
    if (m.m[i] != id.m[i]) {
      return false;
    }
  }
  return true;
}

template <typename Gradient>
bool gradientHasSemanticColor(Gradient const& gradient) noexcept {
  for (std::uint8_t i = 0; i < gradient.stopCount; ++i) {
    if (gradient.stops[i].color.isSemantic()) {
      return true;
    }
  }
  return false;
}

bool fillHasSemanticColor(FillStyle const& style) noexcept {
  if (auto const* color = std::get_if<Color>(&style.data)) {
    return color->isSemantic();
  }
  if (auto const* gradient = std::get_if<LinearGradient>(&style.data)) {
    return gradientHasSemanticColor(*gradient);
  }
  if (auto const* radial = std::get_if<RadialGradient>(&style.data)) {
    return gradientHasSemanticColor(*radial);
  }
  if (auto const* conical = std::get_if<ConicalGradient>(&style.data)) {
    return gradientHasSemanticColor(*conical);
  }
  return false;
}

bool strokeHasSemanticColor(StrokeStyle const& style) noexcept {
  return style.type == StrokeStyle::Type::Solid && style.color.isSemantic();
}

bool shadowHasSemanticColor(ShadowStyle const& style) noexcept {
  return style.radius > 0.f && style.color.isSemantic();
}

template <typename Gradient>
Gradient resolveGradientStops(Gradient gradient, Theme const& theme) {
  for (std::uint8_t i = 0; i < gradient.stopCount; ++i) {
    gradient.stops[i].color = resolveColor(gradient.stops[i].color, theme);
  }
  return gradient;
}

FillStyle resolveFillStyle(FillStyle style, Theme const& theme) {
  if (auto* color = std::get_if<Color>(&style.data)) {
    *color = resolveColor(*color, theme);
    return style;
  }
  if (auto* gradient = std::get_if<LinearGradient>(&style.data)) {
    *gradient = resolveGradientStops(*gradient, theme);
    return style;
  }
  if (auto* radial = std::get_if<RadialGradient>(&style.data)) {
    *radial = resolveGradientStops(*radial, theme);
    return style;
  }
  if (auto* conical = std::get_if<ConicalGradient>(&style.data)) {
    *conical = resolveGradientStops(*conical, theme);
  }
  return style;
}

StrokeStyle resolveStrokeStyle(StrokeStyle style, Theme const& theme) {
  if (style.type == StrokeStyle::Type::Solid) {
    style.color = resolveColor(style.color, theme);
  }
  return style;
}

ShadowStyle resolveShadowStyle(ShadowStyle style, Theme const& theme) {
  style.color = resolveColor(style.color, theme);
  return style;
}

void relayoutStoredAncestors(scenegraph::SceneNode& node) {
  constexpr float epsilon = 0.01f;
  // Trees deeper than 64 stored scene-graph ancestors are not supported for reactive
  // relayout propagation. This bounds the synchronous relayout walk; current demos are
  // far shallower than this retained depth guard.
  scenegraph::SceneNode* current = &node;
  for (int depth = 0; depth < 64; ++depth) {
    scenegraph::SceneNode* parent = current->parent();
    if (!parent) {
      layoutDebugDumpAttached("runtime-relayout");
      return;
    }
    Size const oldSize = parent->size();
    if (!parent->relayoutStoredConstraints()) {
      layoutDebugDumpAttached("runtime-relayout");
      return;
    }
    Size const newSize = parent->size();
    if (std::abs(newSize.width - oldSize.width) <= epsilon &&
        std::abs(newSize.height - oldSize.height) <= epsilon) {
      layoutDebugDumpAttached("runtime-relayout");
      return;
    }
    current = parent;
  }
  assert(false && "reactive relayout ancestor walk exceeded the 64-level depth cap");
}

struct BindingClosureSizeProbeSetter {
  scenegraph::RectNode* node = nullptr;
  EnvironmentBinding environment;

  void operator()(Color) const {}
};

struct BindingClosureSizeProbe {
  Reactive::Bindable<Color> binding;
  BindingClosureSizeProbeSetter setter;
  Reactive::SmallFn<void()> requestRedraw;
  std::optional<Color> lastValue;
  bool compareEvaluatedValue = true;

  void operator()() {}
};

static_assert(sizeof(BindingClosureSizeProbe) <= Reactive::BindingFn::inlineCapacity,
              "Binding closure exceeded BindingFn inline budget; bump the SBO size");

template<typename T, typename Setter>
void installBinding(MountContext& ctx, Reactive::Bindable<T> binding, Setter setter,
                    bool compareEvaluatedValue = true) {
  if (!binding.isReactive()) {
    setter(binding.evaluate());
    return;
  }

  Reactive::SmallFn<void()> requestRedraw = ctx.redrawCallback();
  Reactive::withOwner(ctx.owner(), [&] {
    Reactive::Effect([binding = std::move(binding), setter = std::move(setter),
                      requestRedraw = std::move(requestRedraw),
                      lastValue = std::optional<T>{},
                      compareEvaluatedValue,
                      initialRun = true]() mutable {
      T value = binding.evaluate();
      bool const firstRun = initialRun;
      initialRun = false;
      if constexpr (std::equality_comparable<T>) {
        if (compareEvaluatedValue && lastValue && *lastValue == value) {
          return;
        }
        lastValue = value;
      }
      setter(std::move(value));
      if (!firstRun && requestRedraw) {
        requestRedraw();
      }
    });
  });
}

Size measuredOuterSize(Element const& element, MountContext& ctx) {
  ctx.measureContext().pushConstraints(ctx.constraints(), ctx.hints(),
                                       ctx.hasAssignedWidth(), ctx.hasAssignedHeight());
  Size size = element.measure(ctx.measureContext(), ctx.constraints(), ctx.hints(), ctx.textSystem());
  ctx.measureContext().popConstraints();
  return Size{positive(size.width), positive(size.height)};
}

} // namespace

namespace detail {

void ElementDeleter::operator()(Element* element) const noexcept {
  delete element;
}

Popover* popoverOverlayStateIf(Element& el) {
  (void)el;
  return nullptr;
}

} // namespace detail

Element::Element(Element const& other)
    : impl_(other.impl_)
    , options_(other.options_)
    , mountsWhenCollapsed_(other.mountsWhenCollapsed_)
{}

Element& Element::operator=(Element const& other) {
  if (this == &other) {
    return *this;
  }
  impl_ = other.impl_;
  options_ = other.options_;
  mountsWhenCollapsed_ = other.mountsWhenCollapsed_;
  return *this;
}

Element::Element(Spacer spacer)
    : Element(spacer.body()) {}

detail::ElementOptions& Element::writableOptions() {
  if (!options_) {
    options_ = std::make_shared<detail::ElementOptions>();
  } else if (options_.use_count() != 1) {
    options_ = std::make_shared<detail::ElementOptions>(*options_);
  }
  return *options_;
}

detail::ElementModifiers& Element::writableModifiers() {
  detail::ElementOptions& options = writableOptions();
  if (!options.modifiers) {
    options.modifiers = std::make_shared<detail::ElementModifiers>();
  } else if (options.modifiers.use_count() != 1) {
    options.modifiers = std::make_shared<detail::ElementModifiers>(*options.modifiers);
  }
  return *options.modifiers;
}

detail::LayoutOverrides& Element::writableOverrides() {
  detail::ElementOptions& options = writableOptions();
  options.hasLayoutOverrides = true;
  return options.layout;
}

float Element::flexGrow() const {
  if (options_ && options_->hasLayoutOverrides && options_->layout.flexGrow) {
    return *options_->layout.flexGrow;
  }
  return 0.f;
}

float Element::flexShrink() const {
  if (options_ && options_->hasLayoutOverrides && options_->layout.flexShrink) {
    return *options_->layout.flexShrink;
  }
  return 0.f;
}

std::optional<float> Element::flexBasis() const {
  return options_ && options_->hasLayoutOverrides ? options_->layout.flexBasis : std::nullopt;
}

bool Element::mountsWhenCollapsed() const {
  return mountsWhenCollapsed_;
}

float Element::minMainSize() const {
  if (options_ && options_->hasLayoutOverrides && options_->layout.minMainSize) {
    return *options_->layout.minMainSize;
  }
  return 0.f;
}

std::size_t Element::colSpan() const {
  if (options_ && options_->hasLayoutOverrides && options_->layout.colSpan) {
    return *options_->layout.colSpan;
  }
  return 1u;
}

std::size_t Element::rowSpan() const {
  if (options_ && options_->hasLayoutOverrides && options_->layout.rowSpan) {
    return *options_->layout.rowSpan;
  }
  return 1u;
}

Element Element::flex(float grow) && {
  detail::LayoutOverrides& overrides = writableOverrides();
  overrides.flexGrow = grow;
  overrides.flexShrink = 1.f;
  overrides.flexBasis.reset();
  overrides.minMainSize.reset();
  return std::move(*this);
}

Element Element::flex(float grow, float shrink) && {
  detail::LayoutOverrides& overrides = writableOverrides();
  overrides.flexGrow = grow;
  overrides.flexShrink = shrink;
  overrides.flexBasis.reset();
  overrides.minMainSize.reset();
  return std::move(*this);
}

Element Element::flex(float grow, float shrink, float basis) && {
  detail::LayoutOverrides& overrides = writableOverrides();
  overrides.flexGrow = grow;
  overrides.flexShrink = shrink;
  overrides.flexBasis = std::max(0.f, basis);
  overrides.minMainSize.reset();
  return std::move(*this);
}

Element Element::minMainSize(float size) && {
  writableOverrides().minMainSize = std::max(0.f, size);
  return std::move(*this);
}

Element Element::colSpan(std::size_t span) && {
  writableOverrides().colSpan = std::max<std::size_t>(1, span);
  return std::move(*this);
}

Element Element::rowSpan(std::size_t span) && {
  writableOverrides().rowSpan = std::max<std::size_t>(1, span);
  return std::move(*this);
}

Element Element::key(std::string key) && {
  writableOptions().key = std::move(key);
  return std::move(*this);
}

std::unique_ptr<scenegraph::SceneNode> Element::mount(MountContext& ctx) const {
  std::optional<MountContext> scopedEnvironmentContext;
  if (options_ && !options_->envOverrides.empty()) {
    EnvironmentBinding activeEnvironment = ctx.environmentBinding();
    for (auto const& override : options_->envOverrides) {
      activeEnvironment = override->apply(activeEnvironment);
    }
    scopedEnvironmentContext.emplace(
        ctx.owner(), ctx.textSystem(), ctx.measureContext(),
        ctx.constraints(), ctx.hints(), ctx.redrawCallback(),
        std::move(activeEnvironment));
  }
  MountContext& activeCtx = scopedEnvironmentContext ? *scopedEnvironmentContext : ctx;
  detail::CurrentMountContextScope const currentMountContext{activeCtx};

  detail::ElementModifiers const* modifiersPtr = modifiers();
  if (!modifiersPtr || !modifiersPtr->needsModifierPass()) {
    return impl_->mount(activeCtx);
  }

  detail::ElementModifiers const& modifiers = *modifiersPtr;
  EdgeInsets const padding = modifiers.padding.evaluate();
  float const width = modifiers.sizeWidth.evaluate();
  float const height = modifiers.sizeHeight.evaluate();
  bool const hasResolvedWidth =
      detail::hasResolvedModifierWidth(activeCtx.constraints(), activeCtx.hints(),
                                       modifiers.hasSizeWidth);
  bool const hasResolvedHeight =
      detail::hasResolvedModifierHeight(activeCtx.constraints(), activeCtx.hints(),
                                        modifiers.hasSizeHeight);
  LayoutConstraints innerConstraints =
      modifierInnerConstraints(activeCtx.constraints(), padding, activeCtx.hints(), width, height,
                               modifiers.hasSizeWidth, modifiers.hasSizeHeight);
  MountContext innerCtx = activeCtx.childWithSharedScope(
      innerConstraints, activeCtx.hints(),
      activeCtx.hasAssignedWidth() || hasResolvedWidth,
      activeCtx.hasAssignedHeight() || hasResolvedHeight);
  std::unique_ptr<scenegraph::SceneNode> content = impl_->mount(innerCtx);
  if (!content) {
    return nullptr;
  }

  Size outerSize{};
  if (modifiers.overlay) {
    outerSize = resolveModifierOuterSize(
        measuredOuterSize(*this, activeCtx), activeCtx.constraints(), activeCtx.hints(), width, height,
        modifiers.hasSizeWidth, modifiers.hasSizeHeight);
  } else {
    float const padW = std::max(0.f, padding.left) + std::max(0.f, padding.right);
    float const padH = std::max(0.f, padding.top) + std::max(0.f, padding.bottom);
    Size const contentSize = content->size();
    outerSize = Size{contentSize.width + padW, contentSize.height + padH};
    if (hasResolvedWidth) {
      outerSize.width = detail::resolvedModifierWidth(activeCtx.constraints(), activeCtx.hints(), width);
    } else {
      outerSize.width = std::max(outerSize.width, activeCtx.constraints().minWidth);
      if (std::isfinite(activeCtx.constraints().maxWidth)) {
        outerSize.width = std::min(outerSize.width, activeCtx.constraints().maxWidth);
      }
    }
    if (hasResolvedHeight) {
      outerSize.height = detail::resolvedModifierHeight(activeCtx.constraints(), activeCtx.hints(), height);
    } else {
      outerSize.height = std::max(outerSize.height, activeCtx.constraints().minHeight);
      if (std::isfinite(activeCtx.constraints().maxHeight)) {
        outerSize.height = std::min(outerSize.height, activeCtx.constraints().maxHeight);
      }
    }
    outerSize = Size{positive(outerSize.width), positive(outerSize.height)};
  }
  auto wrapper = std::make_unique<scenegraph::RectNode>(
      Rect{0.f, 0.f, positive(outerSize.width), positive(outerSize.height)});

  auto* rawWrapper = wrapper.get();
  if (modifiers.hasInteraction()) {
    auto interaction = std::make_unique<InteractionData>();
    if (ComponentKey const* scopeKey = detail::currentInteractionScopeKey()) {
      ComponentKey targetKey = *scopeKey;
      targetKey.append(ctx.measureContext().currentElementKey());
      interaction->stableTargetKey_ = std::move(targetKey);
    } else {
      interaction->stableTargetKey_ = ctx.measureContext().currentElementKey();
    }
    interaction->onTap = modifiers.onTap;
    interaction->onPointerEnter = modifiers.onPointerEnter;
    interaction->onPointerExit = modifiers.onPointerExit;
    interaction->onFocus = modifiers.onFocus;
    interaction->onBlur = modifiers.onBlur;
    interaction->onPointerDown = modifiers.onPointerDown;
    interaction->onPointerUp = modifiers.onPointerUp;
    interaction->onPointerMove = modifiers.onPointerMove;
    interaction->onScroll = modifiers.onScroll;
    interaction->onKeyDown = modifiers.onKeyDown;
    interaction->onKeyUp = modifiers.onKeyUp;
    interaction->onTextInput = modifiers.onTextInput;
    interaction->onTapWithModifiers = modifiers.onTapWithModifiers;
    interaction->focusable_ = modifiers.focusable;
    interaction->cursor = modifiers.cursor;
    interaction->windowDragRegion = modifiers.windowDragRegion;
    interaction->windowResizeEdge = modifiers.windowResizeEdge;
    auto signalChain = detail::currentInteractionSignalChain();
    if (!signalChain.empty()) {
      for (detail::InteractionSignalBundle const* signals : signalChain) {
        if (signals->hover) {
          interaction->hoverSignals.push_back(*signals->hover);
        }
        if (signals->press) {
          interaction->pressSignals.push_back(*signals->press);
        }
        if (signals->focus) {
          interaction->focusSignals.push_back(*signals->focus);
        }
        if (signals->keyboardFocus) {
          interaction->keyboardFocusSignals.push_back(*signals->keyboardFocus);
        }
      }
      detail::InteractionSignalBundle const* signals = signalChain.back();
      if (signals->hover) {
        interaction->hoverSignal = *signals->hover;
      }
      if (signals->press) {
        interaction->pressSignal = *signals->press;
      }
      if (signals->focus) {
        interaction->focusSignal = *signals->focus;
      }
      if (signals->keyboardFocus) {
        interaction->keyboardFocusSignal = *signals->keyboardFocus;
      }
    }
    rawWrapper->setInteraction(std::move(interaction));
  }
  EnvironmentBinding const& bindingEnvironment = activeCtx.environmentBinding();
  std::optional<Reactive::Signal<Theme>> themeSignal;
  bool themeSignalChecked = false;
  auto getThemeSignal = [&]() -> std::optional<Reactive::Signal<Theme>> const& {
    if (!themeSignalChecked) {
      themeSignal = bindingEnvironment.signal<ThemeKey>();
      themeSignalChecked = true;
    }
    return themeSignal;
  };

  if (!modifiers.fill.isReactive()) {
    FillStyle const& fill = modifiers.fill.value();
    if (!fill.isNone()) {
      if (!fillHasSemanticColor(fill)) {
        rawWrapper->setFill(fill);
      } else if (auto const& ts = getThemeSignal(); ts.has_value()) {
        Reactive::Signal<Theme> sig = *ts;
        Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
        Reactive::withOwner(activeCtx.owner(), [rawWrapper, fill, sig = std::move(sig),
                                                requestRedraw = std::move(requestRedraw)]() mutable {
          Reactive::Effect([rawWrapper, fill, sig = std::move(sig),
                            requestRedraw = std::move(requestRedraw), initialRun = true]() mutable {
            bool const firstRun = initialRun;
            initialRun = false;
            rawWrapper->setFill(resolveFillStyle(fill, sig.get()));
            if (!firstRun && requestRedraw) {
              requestRedraw();
            }
          });
        });
      } else {
        rawWrapper->setFill(resolveFillStyle(fill, bindingEnvironment.peekRef<ThemeKey>()));
      }
    }
  } else {
    installBinding<FillStyle>(activeCtx, modifiers.fill, [rawWrapper, env = bindingEnvironment](FillStyle fill) {
      if (!fillHasSemanticColor(fill)) {
        rawWrapper->setFill(std::move(fill));
      } else {
        rawWrapper->setFill(resolveFillStyle(std::move(fill), activeTheme(env)));
      }
    }, false);
  }

  if (!modifiers.stroke.isReactive()) {
    StrokeStyle const& stroke = modifiers.stroke.value();
    if (stroke.type != StrokeStyle::Type::None) {
      if (!strokeHasSemanticColor(stroke)) {
        rawWrapper->setStroke(stroke);
      } else if (auto const& ts = getThemeSignal(); ts.has_value()) {
        Reactive::Signal<Theme> sig = *ts;
        Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
        Reactive::withOwner(activeCtx.owner(), [rawWrapper, stroke, sig = std::move(sig),
                                                requestRedraw = std::move(requestRedraw)]() mutable {
          Reactive::Effect([rawWrapper, stroke, sig = std::move(sig),
                            requestRedraw = std::move(requestRedraw), initialRun = true]() mutable {
            bool const firstRun = initialRun;
            initialRun = false;
            rawWrapper->setStroke(resolveStrokeStyle(stroke, sig.get()));
            if (!firstRun && requestRedraw) {
              requestRedraw();
            }
          });
        });
      } else {
        rawWrapper->setStroke(resolveStrokeStyle(stroke, bindingEnvironment.peekRef<ThemeKey>()));
      }
    }
  } else {
    installBinding<StrokeStyle>(activeCtx, modifiers.stroke, [rawWrapper, env = bindingEnvironment](StrokeStyle stroke) {
      if (!strokeHasSemanticColor(stroke)) {
        rawWrapper->setStroke(std::move(stroke));
      } else {
        rawWrapper->setStroke(resolveStrokeStyle(std::move(stroke), activeTheme(env)));
      }
    }, false);
  }

  if (!modifiers.shadow.isReactive()) {
    ShadowStyle const& shadow = modifiers.shadow.value();
    if (!shadow.isNone() || shadowHasSemanticColor(shadow)) {
      if (!shadowHasSemanticColor(shadow)) {
        rawWrapper->setShadow(shadow);
      } else if (auto const& ts = getThemeSignal(); ts.has_value()) {
        Reactive::Signal<Theme> sig = *ts;
        Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
        Reactive::withOwner(activeCtx.owner(), [rawWrapper, shadow, sig = std::move(sig),
                                                requestRedraw = std::move(requestRedraw)]() mutable {
          Reactive::Effect([rawWrapper, shadow, sig = std::move(sig),
                            requestRedraw = std::move(requestRedraw), initialRun = true]() mutable {
            bool const firstRun = initialRun;
            initialRun = false;
            rawWrapper->setShadow(resolveShadowStyle(shadow, sig.get()));
            if (!firstRun && requestRedraw) {
              requestRedraw();
            }
          });
        });
      } else {
        rawWrapper->setShadow(resolveShadowStyle(shadow, bindingEnvironment.peekRef<ThemeKey>()));
      }
    }
  } else {
    installBinding<ShadowStyle>(activeCtx, modifiers.shadow, [rawWrapper, env = bindingEnvironment](ShadowStyle shadow) {
      if (!shadowHasSemanticColor(shadow)) {
        rawWrapper->setShadow(shadow);
      } else {
        rawWrapper->setShadow(resolveShadowStyle(shadow, activeTheme(env)));
      }
    }, false);
  }

  if (!modifiers.cornerRadius.isReactive()) {
    CornerRadius const& radius = modifiers.cornerRadius.value();
    if (radius != CornerRadius{}) {
      rawWrapper->setCornerRadius(radius);
    }
  } else {
    installBinding<CornerRadius>(activeCtx, modifiers.cornerRadius, [rawWrapper](CornerRadius radius) {
      rawWrapper->setCornerRadius(radius);
    });
  }

  if (!modifiers.opacity.isReactive()) {
    float const op = modifiers.opacity.value();
    if (op != 1.f) {
      rawWrapper->setOpacity(op);
    }
  } else {
    installBinding<float>(activeCtx, modifiers.opacity, [rawWrapper](float opacity) {
      rawWrapper->setOpacity(opacity);
    });
  }
  rawWrapper->setFlattenOpacity(
      modifiers.flattenOpacity.value_or(scenegraph::kFlattenOpacityByDefault));
  rawWrapper->setClipsContents(modifiers.clip);

  scenegraph::RasterCacheNode* rawRasterNode = nullptr;
  if (modifiers.rasterize) {
    auto raster = std::make_unique<scenegraph::RasterCacheNode>(
        Rect{0.f, 0.f, content->size().width, content->size().height});
    rawRasterNode = raster.get();
    raster->setSubtree(std::move(content));
    content = std::move(raster);
  }
  scenegraph::SceneNode* rawContent = content.get();
  content->setPosition(Point{std::max(0.f, padding.left), std::max(0.f, padding.top)});
  wrapper->appendChild(std::move(content));

  LayoutConstraints const bindingConstraints = activeCtx.constraints();
  LayoutHints const bindingHints = activeCtx.hints();
  bool const reactiveTransform = modifiers.transform.isReactive();
  if (!reactiveTransform) {
    Mat3 const& m = modifiers.transform.value();
    if (!isIdentityMatrix(m)) {
      rawWrapper->setTransform(m);
    }
  } else {
    Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
    Reactive::withOwner(activeCtx.owner(), [rawWrapper, transform = modifiers.transform,
                                            requestRedraw = std::move(requestRedraw)]() mutable {
      Reactive::Effect([rawWrapper, transform = std::move(transform),
                        requestRedraw = std::move(requestRedraw), initialRun = true]() mutable {
        bool const firstRun = initialRun;
        initialRun = false;
        rawWrapper->setTransform(transform.evaluate());
        if (!firstRun && requestRedraw) {
          requestRedraw();
        }
      });
    });
  }
  if (modifiers.hasSizeWidth && modifiers.sizeWidth.isReactive()) {
    installBinding<float>(activeCtx, modifiers.sizeWidth,
                          [rawWrapper, bindingConstraints, bindingHints, reactiveTransform,
                           transform = modifiers.transform](float width) mutable {
                            float const resolvedWidth =
                                detail::resolvedModifierWidth(bindingConstraints, bindingHints, width);
                            Size size = rawWrapper->size();
                            Size const oldSize = size;
                            size.width = resolvedWidth;
                            rawWrapper->setSize(size);
                            if (reactiveTransform) {
                              rawWrapper->setTransform(transform.evaluate());
                            }
                            if (rawWrapper->size() != oldSize) {
                              relayoutStoredAncestors(*rawWrapper);
                            }
                          });
  }
  if (modifiers.hasSizeHeight && modifiers.sizeHeight.isReactive()) {
    installBinding<float>(activeCtx, modifiers.sizeHeight,
                          [rawWrapper, bindingConstraints, bindingHints, reactiveTransform,
                           transform = modifiers.transform](float height) mutable {
                            float const resolvedHeight =
                                detail::resolvedModifierHeight(bindingConstraints, bindingHints, height);
                            Size size = rawWrapper->size();
                            Size const oldSize = size;
                            size.height = resolvedHeight;
                            rawWrapper->setSize(size);
                            if (reactiveTransform) {
                              rawWrapper->setTransform(transform.evaluate());
                            }
                            if (rawWrapper->size() != oldSize) {
                              relayoutStoredAncestors(*rawWrapper);
                            }
                          });
  }
  if (!modifiers.positionX.isReactive() && !modifiers.positionY.isReactive()) {
    float const px = modifiers.positionX.value();
    float const py = modifiers.positionY.value();
    if (px != 0.f || py != 0.f) {
      rawWrapper->setPosition(Point{px, py});
    }
  } else {
    Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
    Reactive::withOwner(activeCtx.owner(), [rawWrapper, px = modifiers.positionX,
                                            py = modifiers.positionY,
                                            requestRedraw = std::move(requestRedraw)]() mutable {
      Reactive::Effect([rawWrapper, px = std::move(px), py = std::move(py),
                        requestRedraw = std::move(requestRedraw),
                        lastPos = std::optional<Point>{}, initialRun = true]() mutable {
        Point const pos{px.evaluate(), py.evaluate()};
        bool const firstRun = initialRun;
        initialRun = false;
        if (lastPos && *lastPos == pos) {
          return;
        }
        lastPos = pos;
        rawWrapper->setPosition(pos);
        if (!firstRun && requestRedraw) {
          requestRedraw();
        }
      });
    });
  }
  if (rawRasterNode) {
    for (Reactive::BindingFn invalidator : modifiers.rasterizeInvalidators) {
      Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
      Reactive::withOwner(activeCtx.owner(), [rawRasterNode, invalidator = std::move(invalidator),
                                              requestRedraw = std::move(requestRedraw)]() mutable {
        Reactive::Effect([rawRasterNode, invalidator = std::move(invalidator),
                          requestRedraw = std::move(requestRedraw)]() mutable {
          invalidator();
          rawRasterNode->invalidateCache();
          if (requestRedraw) {
            requestRedraw();
          }
        });
      });
    }
  }

  if (modifiers.overlay) {
    MountContext overlayCtx = activeCtx.childWithSharedScope(LayoutConstraints{
        .maxWidth = outerSize.width,
        .maxHeight = outerSize.height,
        .minWidth = 0.f,
        .minHeight = 0.f,
    }, activeCtx.hints());
    if (auto overlayNode = modifiers.overlay->mount(overlayCtx)) {
      wrapper->appendChild(std::move(overlayNode));
    }
  }

  LayoutHints const relayoutHints = activeCtx.hints();
  rawWrapper->setLayoutConstraints(activeCtx.constraints());
  bool const hasReactiveLayoutModifier =
      modifiers.padding.isReactive() || modifiers.sizeWidth.isReactive() ||
      modifiers.sizeHeight.isReactive() || reactiveTransform;
  if (!hasReactiveLayoutModifier) {
    bool const hasW = modifiers.hasSizeWidth;
    bool const hasH = modifiers.hasSizeHeight;
    rawWrapper->setRelayout([rawWrapper, rawContent, relayoutHints, padding, width, height,
                             hasW, hasH](LayoutConstraints const& constraints) {
      float const padL = std::max(0.f, padding.left);
      float const padR = std::max(0.f, padding.right);
      float const padT = std::max(0.f, padding.top);
      float const padB = std::max(0.f, padding.bottom);
      float const resolvedWidth = detail::resolvedModifierWidth(constraints, relayoutHints, width);
      float const resolvedHeight = detail::resolvedModifierHeight(constraints, relayoutHints, height);
      bool const hasResolvedWidth =
          detail::hasResolvedModifierWidth(constraints, relayoutHints, hasW);
      bool const hasResolvedHeight =
          detail::hasResolvedModifierHeight(constraints, relayoutHints, hasH);
      LayoutConstraints innerConstraints =
          modifierInnerConstraints(constraints, padding, relayoutHints, width, height, hasW, hasH);
      if (rawContent) {
        rawContent->relayout(innerConstraints);
      }
      Size const contentSize = rawContent ? rawContent->size() : Size{};
      Size nextSize{contentSize.width + padL + padR, contentSize.height + padT + padB};
      if (hasResolvedWidth) {
        nextSize.width = resolvedWidth;
      } else {
        nextSize.width = std::max(nextSize.width, constraints.minWidth);
        if (std::isfinite(constraints.maxWidth)) {
          nextSize.width = std::min(nextSize.width, constraints.maxWidth);
        }
      }
      if (hasResolvedHeight) {
        nextSize.height = resolvedHeight;
      } else {
        nextSize.height = std::max(nextSize.height, constraints.minHeight);
        if (std::isfinite(constraints.maxHeight)) {
          nextSize.height = std::min(nextSize.height, constraints.maxHeight);
        }
      }
      rawWrapper->setSize(Size{positive(nextSize.width), positive(nextSize.height)});
      if (rawContent) {
        rawContent->setPosition(Point{padL, padT});
      }
      auto children = rawWrapper->children();
      for (std::size_t i = 1; i < children.size(); ++i) {
        if (children[i]) {
          children[i]->relayout(fixedConstraints(rawWrapper->size()), false);
        }
      }
    });
  } else {
    struct ReactiveLayoutState {
      Reactive::Bindable<EdgeInsets> padding;
      Reactive::Bindable<float> sizeWidth;
      Reactive::Bindable<float> sizeHeight;
      Reactive::Bindable<Mat3> transform;
      bool hasSizeWidth = false;
      bool hasSizeHeight = false;
    };
    auto state = std::make_shared<ReactiveLayoutState>(ReactiveLayoutState{
        .padding = modifiers.padding,
        .sizeWidth = modifiers.sizeWidth,
        .sizeHeight = modifiers.sizeHeight,
        .transform = modifiers.transform,
        .hasSizeWidth = modifiers.hasSizeWidth,
        .hasSizeHeight = modifiers.hasSizeHeight,
    });
    rawWrapper->setRelayout([rawWrapper, rawContent, relayoutHints,
                             state = std::move(state)](LayoutConstraints const& constraints) mutable {
      EdgeInsets const pad = state->padding.evaluate();
      float const padL = std::max(0.f, pad.left);
      float const padR = std::max(0.f, pad.right);
      float const padT = std::max(0.f, pad.top);
      float const padB = std::max(0.f, pad.bottom);
      float const w = state->sizeWidth.evaluate();
      float const h = state->sizeHeight.evaluate();
      float const resolvedWidth = detail::resolvedModifierWidth(constraints, relayoutHints, w);
      float const resolvedHeight = detail::resolvedModifierHeight(constraints, relayoutHints, h);
      bool const hasResolvedWidth =
          detail::hasResolvedModifierWidth(constraints, relayoutHints, state->hasSizeWidth);
      bool const hasResolvedHeight =
          detail::hasResolvedModifierHeight(constraints, relayoutHints, state->hasSizeHeight);
      LayoutConstraints innerConstraints =
          modifierInnerConstraints(constraints, pad, relayoutHints, w, h,
                                   state->hasSizeWidth, state->hasSizeHeight);
      if (rawContent) {
        rawContent->relayout(innerConstraints);
      }
      Size const contentSize = rawContent ? rawContent->size() : Size{};
      Size nextSize{contentSize.width + padL + padR, contentSize.height + padT + padB};
      if (hasResolvedWidth) {
        nextSize.width = resolvedWidth;
      } else {
        nextSize.width = std::max(nextSize.width, constraints.minWidth);
        if (std::isfinite(constraints.maxWidth)) {
          nextSize.width = std::min(nextSize.width, constraints.maxWidth);
        }
      }
      if (hasResolvedHeight) {
        nextSize.height = resolvedHeight;
      } else {
        nextSize.height = std::max(nextSize.height, constraints.minHeight);
        if (std::isfinite(constraints.maxHeight)) {
          nextSize.height = std::min(nextSize.height, constraints.maxHeight);
        }
      }
      rawWrapper->setSize(Size{positive(nextSize.width), positive(nextSize.height)});
      rawWrapper->setTransform(state->transform.evaluate());
      if (rawContent) {
        rawContent->setPosition(Point{padL, padT});
      }
      auto children = rawWrapper->children();
      for (std::size_t i = 1; i < children.size(); ++i) {
        if (children[i]) {
          children[i]->relayout(fixedConstraints(rawWrapper->size()), false);
        }
      }
    });
  }

  return wrapper;
}

} // namespace lambdaui
