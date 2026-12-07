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

Mat3 applyTransformOrigin(Mat3 const& m, Vec2 origin, Size size) noexcept {
  if ((origin.x == 0.f && origin.y == 0.f) || isIdentityMatrix(m)) {
    return m;
  }
  Point const pivot{size.width * origin.x, size.height * origin.y};
  return Mat3::translate(pivot) * m * Mat3::translate(Point{-pivot.x, -pivot.y});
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
    for (auto const& overrideFn : options_->envOverrides) {
      activeEnvironment = overrideFn(activeEnvironment);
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
  bool const needsRectWrapper =
      modifiers.fill.isReactive() || !modifiers.fill.value().isNone() ||
      modifiers.stroke.isReactive() || modifiers.stroke.value().type != StrokeStyle::Type::None ||
      modifiers.shadow.isReactive() || !modifiers.shadow.value().isNone() ||
      shadowHasSemanticColor(modifiers.shadow.value()) ||
      modifiers.opacity.isReactive() || modifiers.opacity.value() != 1.f ||
      modifiers.flattenOpacity.has_value() || modifiers.clip;
  Rect const wrapperBounds{0.f, 0.f, positive(outerSize.width), positive(outerSize.height)};
  std::unique_ptr<scenegraph::SceneNode> wrapper;
  scenegraph::RectNode* rawRectWrapper = nullptr;
  if (needsRectWrapper) {
    auto rectWrapper = std::make_unique<scenegraph::RectNode>(wrapperBounds);
    rawRectWrapper = rectWrapper.get();
    wrapper = std::move(rectWrapper);
  } else {
    wrapper = std::make_unique<scenegraph::SceneNode>(wrapperBounds);
  }

  scenegraph::SceneNode* rawWrapper = wrapper.get();
  if (modifiers.hasInteraction()) {
    auto interaction = std::make_unique<InteractionData>();
    if (ComponentKey const* scopeKey = detail::currentInteractionScopeKey()) {
      ComponentKey targetKey = *scopeKey;
      targetKey.append(ctx.measureContext().currentElementKey());
      interaction->stableTargetKey_ = std::move(targetKey);
    } else {
      interaction->stableTargetKey_ = ctx.measureContext().currentElementKey();
    }
    static_cast<InteractionSpec&>(*interaction) = modifiers;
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
    }
    rawWrapper->setInteraction(std::move(interaction));
  }
  if (rawRectWrapper) {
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

    auto bindThemedStyle = [&]<typename Style, typename IsActiveFn, typename HasSemanticFn,
                               typename ResolveFn, typename ApplyFn>(
                               Reactive::Bindable<Style> const& binding,
                               IsActiveFn&& isActive,
                               HasSemanticFn&& hasSemantic,
                               ResolveFn&& resolve,
                               ApplyFn&& apply) {
      if (!binding.isReactive()) {
        Style const& val = binding.value();
        if (!isActive(val)) {
          return;
        }
        if (!hasSemantic(val)) {
          apply(val);
        } else if (auto const& ts = getThemeSignal(); ts.has_value()) {
          Reactive::Signal<Theme> sig = *ts;
          Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
          Reactive::withOwner(
              activeCtx.owner(),
              [val, sig = std::move(sig), requestRedraw = std::move(requestRedraw),
               resolve = std::forward<ResolveFn>(resolve),
               apply = std::forward<ApplyFn>(apply)]() mutable {
                Reactive::Effect(
                    [val, sig = std::move(sig), requestRedraw = std::move(requestRedraw),
                     resolve = std::move(resolve), apply = std::move(apply),
                     initialRun = true]() mutable {
                      bool const firstRun = initialRun;
                      initialRun = false;
                      apply(resolve(val, sig.get()));
                      if (!firstRun && requestRedraw) {
                        requestRedraw();
                      }
                    });
              });
        } else {
          apply(resolve(val, bindingEnvironment.peekRef<ThemeKey>()));
        }
      } else {
        installBinding<Style>(
            activeCtx, binding,
            [env = bindingEnvironment, hasSemantic = std::forward<HasSemanticFn>(hasSemantic),
             resolve = std::forward<ResolveFn>(resolve),
             apply = std::forward<ApplyFn>(apply)](Style val) mutable {
              if (!hasSemantic(val)) {
                apply(std::move(val));
              } else {
                apply(resolve(std::move(val), activeTheme(env)));
              }
            },
            false);
      }
    };

    bindThemedStyle(
        modifiers.fill,
        [](FillStyle const& f) { return !f.isNone(); },
        fillHasSemanticColor,
        resolveFillStyle,
        [rawRectWrapper](FillStyle f) { rawRectWrapper->setFill(std::move(f)); });

    bindThemedStyle(
        modifiers.stroke,
        [](StrokeStyle const& s) { return s.type != StrokeStyle::Type::None; },
        strokeHasSemanticColor,
        resolveStrokeStyle,
        [rawRectWrapper](StrokeStyle s) { rawRectWrapper->setStroke(std::move(s)); });

    bindThemedStyle(
        modifiers.shadow,
        [](ShadowStyle const& sh) { return !sh.isNone() || shadowHasSemanticColor(sh); },
        shadowHasSemanticColor,
        resolveShadowStyle,
        [rawRectWrapper](ShadowStyle sh) { rawRectWrapper->setShadow(sh); });

    if (!modifiers.cornerRadius.isReactive()) {
      CornerRadius const& radius = modifiers.cornerRadius.value();
      if (radius != CornerRadius{}) {
        rawRectWrapper->setCornerRadius(radius);
      }
    } else {
      installBinding<CornerRadius>(activeCtx, modifiers.cornerRadius,
                                   [rawRectWrapper](CornerRadius radius) {
                                     rawRectWrapper->setCornerRadius(radius);
                                   });
    }

    if (!modifiers.opacity.isReactive()) {
      float const op = modifiers.opacity.value();
      if (op != 1.f) {
        rawRectWrapper->setOpacity(op);
      }
    } else {
      installBinding<float>(activeCtx, modifiers.opacity, [rawRectWrapper](float opacity) {
        rawRectWrapper->setOpacity(opacity);
      });
    }
    rawRectWrapper->setFlattenOpacity(
        modifiers.flattenOpacity.value_or(scenegraph::kFlattenOpacityByDefault));
    rawRectWrapper->setClipsContents(modifiers.clip);
  }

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
  Vec2 const transformOrigin = modifiers.transformOrigin;
  bool const hasTransformOrigin = transformOrigin.x != 0.f || transformOrigin.y != 0.f;
  bool const reactiveTransform = modifiers.transform.isReactive();
  if (!reactiveTransform) {
    Mat3 const& m = modifiers.transform.value();
    if (!isIdentityMatrix(m)) {
      rawWrapper->setTransform(applyTransformOrigin(m, transformOrigin, rawWrapper->size()));
    }
  } else {
    Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
    Reactive::withOwner(activeCtx.owner(), [rawWrapper, transform = modifiers.transform,
                                            transformOrigin,
                                            requestRedraw = std::move(requestRedraw)]() mutable {
      Reactive::Effect([rawWrapper, transform = std::move(transform), transformOrigin,
                        requestRedraw = std::move(requestRedraw), initialRun = true]() mutable {
        bool const firstRun = initialRun;
        initialRun = false;
        rawWrapper->setTransform(
            applyTransformOrigin(transform.evaluate(), transformOrigin, rawWrapper->size()));
        if (!firstRun && requestRedraw) {
          requestRedraw();
        }
      });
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

  auto applyModifierRelayout = [](scenegraph::SceneNode* wrapperNode,
                                  scenegraph::SceneNode* contentNode,
                                  LayoutConstraints const& constraints,
                                  LayoutHints const& hints,
                                  EdgeInsets const& pad,
                                  float w,
                                  float h,
                                  bool hasW,
                                  bool hasH,
                                  Mat3 const* updatedTransform,
                                  Vec2 origin) {
    float const padL = std::max(0.f, pad.left);
    float const padR = std::max(0.f, pad.right);
    float const padT = std::max(0.f, pad.top);
    float const padB = std::max(0.f, pad.bottom);
    float const resolvedWidth = detail::resolvedModifierWidth(constraints, hints, w);
    float const resolvedHeight = detail::resolvedModifierHeight(constraints, hints, h);
    bool const hasResolvedWidth = detail::hasResolvedModifierWidth(constraints, hints, hasW);
    bool const hasResolvedHeight = detail::hasResolvedModifierHeight(constraints, hints, hasH);
    LayoutConstraints const innerConstraints =
        modifierInnerConstraints(constraints, pad, hints, w, h, hasW, hasH);
    if (contentNode) {
      contentNode->relayout(innerConstraints);
    }
    Size const contentSize = contentNode ? contentNode->size() : Size{};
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
    wrapperNode->setSize(Size{positive(nextSize.width), positive(nextSize.height)});
    if (updatedTransform) {
      wrapperNode->setTransform(applyTransformOrigin(*updatedTransform, origin, wrapperNode->size()));
    }
    if (contentNode) {
      contentNode->setPosition(Point{padL, padT});
    }
    auto children = wrapperNode->children();
    for (std::size_t i = 1; i < children.size(); ++i) {
      if (children[i]) {
        children[i]->relayout(fixedConstraints(wrapperNode->size()), false);
      }
    }
  };

  LayoutHints const relayoutHints = activeCtx.hints();
  rawWrapper->setLayoutConstraints(activeCtx.constraints());
  bool const hasReactiveSizeOrPadding =
      modifiers.padding.isReactive() ||
      (modifiers.hasSizeWidth && modifiers.sizeWidth.isReactive()) ||
      (modifiers.hasSizeHeight && modifiers.sizeHeight.isReactive());
  bool const hasStaticPivotedTransform =
      !reactiveTransform && hasTransformOrigin && !isIdentityMatrix(modifiers.transform.value());
  bool const hasReactiveLayoutModifier =
      hasReactiveSizeOrPadding || reactiveTransform || hasStaticPivotedTransform;
  if (!hasReactiveLayoutModifier) {
    bool const hasW = modifiers.hasSizeWidth;
    bool const hasH = modifiers.hasSizeHeight;
    rawWrapper->setRelayout([rawWrapper, rawContent, relayoutHints, padding, width, height,
                             hasW, hasH, applyModifierRelayout](LayoutConstraints const& constraints) {
      applyModifierRelayout(rawWrapper, rawContent, constraints, relayoutHints,
                            padding, width, height, hasW, hasH, nullptr, Vec2{});
    });
  } else {
    auto isTightAxis = [](float minV, float maxV) noexcept {
      return std::isfinite(maxV) && std::fabs(minV - maxV) <= 0.01f;
    };
    struct ReactiveLayoutState {
      Reactive::Bindable<EdgeInsets> padding;
      Reactive::Bindable<float> sizeWidth;
      Reactive::Bindable<float> sizeHeight;
      Reactive::Bindable<Mat3> transform;
      Vec2 transformOrigin{};
      LayoutConstraints effectiveConstraints{};
      bool hasSizeWidth = false;
      bool hasSizeHeight = false;
      bool initialWidthTight = false;
      bool initialHeightTight = false;
    };
    auto state = std::make_shared<ReactiveLayoutState>(ReactiveLayoutState{
        .padding = modifiers.padding,
        .sizeWidth = modifiers.sizeWidth,
        .sizeHeight = modifiers.sizeHeight,
        .transform = modifiers.transform,
        .transformOrigin = transformOrigin,
        .effectiveConstraints = bindingConstraints,
        .hasSizeWidth = modifiers.hasSizeWidth,
        .hasSizeHeight = modifiers.hasSizeHeight,
        .initialWidthTight = isTightAxis(bindingConstraints.minWidth, bindingConstraints.maxWidth),
        .initialHeightTight = isTightAxis(bindingConstraints.minHeight, bindingConstraints.maxHeight),
    });
    if (hasReactiveSizeOrPadding) {
      Reactive::SmallFn<void()> requestRedraw = activeCtx.redrawCallback();
      bool const needsTransformUpdate = reactiveTransform || hasStaticPivotedTransform;
      Reactive::withOwner(
          activeCtx.owner(),
          [rawWrapper, rawContent, relayoutHints, applyModifierRelayout,
           state, needsTransformUpdate, requestRedraw = std::move(requestRedraw)]() mutable {
            Reactive::Effect([rawWrapper, rawContent, relayoutHints,
                              applyModifierRelayout, state = std::move(state),
                              needsTransformUpdate, requestRedraw = std::move(requestRedraw),
                              initialRun = true]() mutable {
              EdgeInsets const nextPadding = state->padding.evaluate();
              float const nextWidth = state->hasSizeWidth ? state->sizeWidth.evaluate() : 0.f;
              float const nextHeight = state->hasSizeHeight ? state->sizeHeight.evaluate() : 0.f;
              bool const firstRun = initialRun;
              initialRun = false;
              if (firstRun) {
                return;
              }
              Reactive::untrack([&] {
                LayoutConstraints const constraints = state->effectiveConstraints;
                Size const oldSize = rawWrapper->size();
                Mat3 currentTransform{};
                Mat3 const* transformPtr = nullptr;
                if (needsTransformUpdate) {
                  currentTransform = state->transform.evaluate();
                  transformPtr = &currentTransform;
                }
                applyModifierRelayout(rawWrapper, rawContent, constraints, relayoutHints,
                                      nextPadding, nextWidth, nextHeight, state->hasSizeWidth,
                                      state->hasSizeHeight, transformPtr, state->transformOrigin);
                if (rawWrapper->size() != oldSize) {
                  relayoutStoredAncestors(*rawWrapper);
                }
              });
              if (requestRedraw) {
                requestRedraw();
              }
            });
          });
    }
    rawWrapper->setRelayout([rawWrapper, rawContent, relayoutHints, applyModifierRelayout,
                             isTightAxis,
                             state = std::move(state)](LayoutConstraints const& constraints) mutable {
      if (!isTightAxis(constraints.minWidth, constraints.maxWidth) || state->initialWidthTight) {
        state->effectiveConstraints.minWidth = constraints.minWidth;
        state->effectiveConstraints.maxWidth = constraints.maxWidth;
      }
      if (!isTightAxis(constraints.minHeight, constraints.maxHeight) || state->initialHeightTight) {
        state->effectiveConstraints.minHeight = constraints.minHeight;
        state->effectiveConstraints.maxHeight = constraints.maxHeight;
      }
      Reactive::untrack([&] {
        Mat3 const nextTransform = state->transform.evaluate();
        applyModifierRelayout(rawWrapper, rawContent, constraints, relayoutHints,
                              state->padding.evaluate(), state->sizeWidth.evaluate(),
                              state->sizeHeight.evaluate(), state->hasSizeWidth,
                              state->hasSizeHeight, &nextTransform, state->transformOrigin);
      });
    });
  }

  return wrapper;
}

} // namespace lambdaui
