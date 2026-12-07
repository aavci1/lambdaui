#pragma once

/// \file Lambda/UI/Views/Card.hpp
///
/// Part of the Lambda public API.

#include <Lambda/Graphics/Styles.hpp>
#include <Lambda/Reactive/Bindable.hpp>
#include <Lambda/UI/Element.hpp>
#include <Lambda/UI/Theme.hpp>

namespace lambdaui {

/// Surface container for card-like content: padded elevated background, optional border, radius, and shadow.
struct Card : ViewModifiers<Card> {
  struct Style {
    /// Uniform content inset. `paddingH` / `paddingV` override per-axis when set.
    float padding = kFloatFromTheme;
    /// Horizontal content inset override.
    float paddingH = kFloatFromTheme;
    /// Vertical content inset override.
    float paddingV = kFloatFromTheme;
    /// Card corner radius.
    float cornerRadius = kFloatFromTheme;
    /// Border thickness.
    float borderWidth = kFloatFromTheme;
    /// Card fill color.
    Reactive::Bindable<Color> backgroundColor{Color::theme()};
    /// Card stroke color.
    Reactive::Bindable<Color> borderColor{Color::theme()};
    /// Card shadow style.
    Reactive::Bindable<ShadowStyle> shadow{ShadowStyle::none()};
  };

  /// Card body content.
  Element child;
  /// Optional token overrides.
  Style style {};

  Element body() const;
};

} // namespace lambdaui
