#include <Lambda/UI/Views/Card.hpp>
#include <Lambda/UI/Hooks.hpp>

namespace lambdaui {

namespace {

Reactive::Bindable<Color> resolveBoundColor(Reactive::Bindable<Color> const& binding,
                                            Color themeFallback, Theme const& theme) {
  if (!binding.isReactive()) {
    return resolveColor(binding.value(), themeFallback, theme);
  }
  return Reactive::Bindable<Color>{[binding, themeFallback, theme] {
    return resolveColor(binding.evaluate(), themeFallback, theme);
  }};
}

StrokeStyle borderStroke(Color color, float width) {
  return width <= 0.f || color.a <= 0.001f ? StrokeStyle::none()
                                           : StrokeStyle::solid(color, width);
}

} // namespace

Element Card::body() const {
  Theme const& theme = useEnvironment<ThemeKey>()();
  float const padding = resolveFloat(style.padding, theme.space5);
  float const paddingH = resolveFloat(style.paddingH, padding);
  float const paddingV = resolveFloat(style.paddingV, padding);
  float const cornerRadius = resolveFloat(style.cornerRadius, theme.radiusXLarge);
  float const borderWidth = resolveFloat(style.borderWidth, 1.f);

  Reactive::Bindable<Color> backgroundColor =
      resolveBoundColor(style.backgroundColor, theme.elevatedBackgroundColor, theme);
  Reactive::Bindable<Color> borderColor =
      resolveBoundColor(style.borderColor, theme.separatorColor, theme);
  Reactive::Bindable<StrokeStyle> stroke =
      !borderColor.isReactive()
          ? Reactive::Bindable<StrokeStyle>{borderStroke(borderColor.value(), borderWidth)}
          : Reactive::Bindable<StrokeStyle>{[borderWidth, borderColor = std::move(borderColor)] {
              return borderStroke(borderColor.evaluate(), borderWidth);
            }};

  Element content = child;
  return std::move(content)
      .padding(paddingV, paddingH, paddingV, paddingH)
      .fill(std::move(backgroundColor))
      .stroke(std::move(stroke))
      .cornerRadius(CornerRadius{cornerRadius})
      .shadow(style.shadow);
}

} // namespace lambdaui
