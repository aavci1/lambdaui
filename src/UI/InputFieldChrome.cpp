#include <Lambda/UI/InputFieldChrome.hpp>

#include <Lambda/Graphics/TextLayoutOptions.hpp>
#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/UI/Application.hpp>
#include <Lambda/UI/Theme.hpp>

#include <algorithm>

namespace lambdaui {

namespace {
constexpr float kSelectionVerticalSlackPx = 4.f;
} // namespace

ResolvedInputFieldChrome resolveInputFieldChrome(InputFieldChromeSpec const& spec, Theme const& theme) {
  return ResolvedInputFieldChrome{
      .textColor = resolveColor(spec.textColor, theme.labelColor, theme),
      .placeholderColor = resolveColor(spec.placeholderColor, theme.placeholderTextColor, theme),
      .backgroundColor = resolveColor(spec.backgroundColor, theme.textBackgroundColor, theme),
      .borderColor = resolveColor(spec.borderColor, theme.separatorColor, theme),
      .borderFocusColor = resolveColor(spec.borderFocusColor, theme.keyboardFocusIndicatorColor, theme),
      .caretColor = resolveColor(spec.caretColor, theme.accentColor, theme),
      .selectionColor = resolveColor(spec.selectionColor, theme.selectedContentBackgroundColor, theme),
      .disabledColor = resolveColor(spec.disabledColor, theme.disabledControlBackgroundColor, theme),
      .borderWidth = resolveFloat(spec.borderWidth, 1.f),
      .borderFocusWidth = resolveFloat(spec.borderFocusWidth, 2.f),
      .cornerRadius = resolveFloat(spec.cornerRadius, theme.radiusLarge),
      .paddingH = resolveFloat(spec.paddingH, theme.paddingFieldH),
      .paddingV = resolveFloat(spec.paddingV, theme.paddingFieldV),
  };
}

float resolvedInputFieldHeight(TextSystem& textSystem, Font const& font, Color textInkColor,
                               float paddingV, float explicitHeight) {
  TextLayoutOptions mopts{};
  mopts.wrapping = TextWrapping::NoWrap;
  Size const line = textSystem.measure("Agy", font, textInkColor, 0.f, mopts);
  float const minBodyH = line.height + 2.f * paddingV + kSelectionVerticalSlackPx;
  return explicitHeight > 0.f ? std::max(explicitHeight, minBodyH) : minBodyH;
}

float resolvedInputFieldHeight(Font const& font, Color textInkColor,
                               float paddingV, float explicitHeight) {
  return resolvedInputFieldHeight(Application::instance().textSystem(), font, textInkColor,
                                  paddingV, explicitHeight);
}

} // namespace lambdaui
