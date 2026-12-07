#include <Lambda/UI/Views/Text.hpp>

#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/SceneGraph/TextNode.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/Theme.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

namespace lambdaui {

namespace {

TextLayoutOptions textLayoutOptions(Text const& text) {
  TextLayoutOptions options{};
  options.horizontalAlignment = text.horizontalAlignment;
  options.verticalAlignment = text.verticalAlignment;
  options.wrapping = text.wrapping;
  options.maxLines = text.maxLines;
  options.firstBaselineOffset = text.firstBaselineOffset;
  return options;
}

bool canUseDirectTextLayout(TextLayoutOptions const& options) noexcept {
  return options.horizontalAlignment == HorizontalAlignment::Leading &&
         options.verticalAlignment == VerticalAlignment::Top;
}

float directTextMaxWidth(TextLayoutOptions const& options, Rect const& box) noexcept {
  return options.wrapping == TextWrapping::NoWrap ? 0.f : box.width;
}

bool sameLayoutScalar(float a, float b) noexcept {
  if (a == b) {
    return true;
  }
  if (!std::isfinite(a) || !std::isfinite(b)) {
    return false;
  }
  return std::fabs(a - b) <= 0.01f;
}

bool sameLayoutConstraints(LayoutConstraints const& a, LayoutConstraints const& b) noexcept {
  return sameLayoutScalar(a.maxWidth, b.maxWidth) &&
         sameLayoutScalar(a.maxHeight, b.maxHeight) &&
         sameLayoutScalar(a.minWidth, b.minWidth) &&
         sameLayoutScalar(a.minHeight, b.minHeight);
}

bool sameTextBox(Rect const& a, Rect const& b) noexcept {
  return sameLayoutScalar(a.x, b.x) && sameLayoutScalar(a.y, b.y) &&
         sameLayoutScalar(a.width, b.width) && sameLayoutScalar(a.height, b.height);
}

bool sameTextLayoutGeometry(TextLayoutOptions const& options, Rect const& a, Rect const& b) noexcept {
  if (!canUseDirectTextLayout(options)) {
    return sameTextBox(a, b);
  }
  return sameLayoutScalar(directTextMaxWidth(options, a), directTextMaxWidth(options, b));
}

bool sameTextLayoutInputs(std::string const& text, Color const& color, Font const& font,
                          Rect const& box, std::string const& lastText, Color const& lastColor,
                          Font const& lastFont, Rect const& lastBox,
                          TextLayoutOptions const& options) noexcept {
  return text == lastText && color == lastColor && font == lastFont &&
         sameTextLayoutGeometry(options, box, lastBox);
}

float finiteOrZero(float value) noexcept {
  return std::isfinite(value) ? std::max(0.f, value) : 0.f;
}

Size measuredTextFrameSize(TextSystem& textSystem, std::string const& text, Font const& font,
                           Color const& color, TextLayoutOptions const& options,
                           TextWrapping wrapping, LayoutConstraints const& constraints) {
  float const maxWidth =
      (wrapping == TextWrapping::NoWrap || !std::isfinite(constraints.maxWidth))
          ? 0.f
          : constraints.maxWidth;
  Size size = textSystem.measure(text, font, color, maxWidth, options);
  if (std::isfinite(constraints.maxWidth) && constraints.maxWidth > 0.f) {
    size.width = std::min(size.width, constraints.maxWidth);
  }
  if (std::isfinite(constraints.maxHeight) && constraints.maxHeight > 0.f) {
    size.height = std::min(size.height, constraints.maxHeight);
  }
  size.width = std::max(size.width, constraints.minWidth);
  size.height = std::max(size.height, constraints.minHeight);
  return size;
}

std::shared_ptr<TextLayout const> createTextLayout(TextSystem& textSystem,
                                                   std::string const& content, Font const& font,
                                                   Color const& color,
                                                   TextLayoutOptions const& options,
                                                   Rect const& box) {
  return canUseDirectTextLayout(options)
             ? textSystem.layout(content, font, color, directTextMaxWidth(options, box), options)
             : textSystem.layout(content, font, color, box, options);
}

struct TextLayoutResult {
  Size size{};
  Rect box{};
  std::shared_ptr<TextLayout const> layout{};
  bool resized = false;
};

TextLayoutResult computeTextLayout(TextSystem& textSystem, std::string const& content,
                                   Font const& font, Color const& color,
                                   TextLayoutOptions const& options, TextWrapping wrapping,
                                   LayoutConstraints const& constraints, Size currentSize) {
  Size const nextSize =
      measuredTextFrameSize(textSystem, content, font, color, options, wrapping, constraints);
  Rect const box{0.f, 0.f, finiteOrZero(nextSize.width), finiteOrZero(nextSize.height)};
  return TextLayoutResult{
      .size = Size{box.width, box.height},
      .box = box,
      .layout = createTextLayout(textSystem, content, font, color, options, box),
      .resized = !sameLayoutScalar(currentSize.width, box.width) ||
                 !sameLayoutScalar(currentSize.height, box.height),
  };
}

void relayoutNearestLayoutOwner(scenegraph::SceneNode& node) {
  for (scenegraph::SceneNode* current = node.parent(); current; current = current->parent()) {
    if (!current->hasLayoutConstraints()) {
      continue;
    }
    current->invalidateSubtreeLayout();
    (void)current->relayoutStoredConstraints();
    return;
  }
}

} // namespace

Size Text::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                   LayoutHints const&, TextSystem& textSystem) const {
  ctx.advanceChildSlot();
  auto theme = useEnvironment<ThemeKey>();
  Font const resolvedFont = resolveFont(font, theme().bodyFont, theme());
  Color const resolvedColor = resolveColor(color.evaluate(), theme().labelColor, theme());
  return measuredTextFrameSize(textSystem, text.evaluate(), resolvedFont, resolvedColor,
                               textLayoutOptions(*this), wrapping, constraints);
}

std::unique_ptr<scenegraph::SceneNode> Text::mount(MountContext& ctx) const {
  EnvironmentBinding const& env = ctx.environmentBinding();
  std::optional<Reactive::Signal<Theme>> themeSignal = env.signal<ThemeKey>();
  Theme const& theme = themeSignal ? themeSignal->peek() : env.peekRef<ThemeKey>();
  Font const& baseFont = font;
  Font const resolvedFont = resolveFont(baseFont, theme.bodyFont, theme);
  Color const rawInitialColor = color.evaluate();
  Color const resolvedColor = resolveColor(rawInitialColor, theme.labelColor, theme);
  TextLayoutOptions const options = textLayoutOptions(*this);
  std::string const initialText = text.evaluate();

  TextLayoutResult initialLayout =
      computeTextLayout(ctx.textSystem(), initialText, resolvedFont, resolvedColor, options,
                        wrapping, ctx.constraints(), Size{});
  auto node = std::make_unique<scenegraph::TextNode>(initialLayout.box, initialLayout.layout);

  auto* rawNode = node.get();
  rawNode->setLayoutConstraints(ctx.constraints());
  TextSystem* textSystemForRelayout = &ctx.textSystem();
  bool const textReactive = text.isReactive();
  bool const colorReactive = color.isReactive();
  bool const themeDependent =
      themeSignal.has_value() &&
      (baseFont.isSemantic() || colorReactive || rawInitialColor.isSemantic());
  bool const needsReactiveEffect = textReactive || colorReactive || themeDependent;

  if (!needsReactiveEffect) {
    struct StaticTextRelayout {
      scenegraph::TextNode* node;
      TextSystem* textSystem;
      std::string text;
      Font font;
      Color color;
      TextLayoutOptions options;
      TextWrapping wrapping;
      Rect lastBox;
    };
    auto state = std::make_shared<StaticTextRelayout>(StaticTextRelayout{
        .node = rawNode,
        .textSystem = textSystemForRelayout,
        .text = initialText,
        .font = resolvedFont,
        .color = resolvedColor,
        .options = options,
        .wrapping = wrapping,
        .lastBox = initialLayout.box,
    });
    rawNode->setRelayout([state = std::move(state)](LayoutConstraints const& constraints) {
      Size const nextSize = measuredTextFrameSize(
          *state->textSystem, state->text, state->font, state->color,
          state->options, state->wrapping, constraints);
      Rect const nextBox{0.f, 0.f, finiteOrZero(nextSize.width), finiteOrZero(nextSize.height)};
      state->node->setSize(Size{nextBox.width, nextBox.height});
      if (sameTextLayoutGeometry(state->options, nextBox, state->lastBox)) {
        return;
      }
      state->node->setLayout(createTextLayout(
          *state->textSystem, state->text, state->font, state->color, state->options, nextBox));
      state->lastBox = nextBox;
    });
    return node;
  }

  struct ReactiveTextState {
    scenegraph::TextNode* node;
    TextSystem* textSystem;
    Reactive::Bindable<std::string> textBinding;
    Reactive::Bindable<Color> colorBinding;
    EnvironmentBinding env;
    std::optional<Reactive::Signal<Theme>> themeSignal;
    Font baseFont;
    TextLayoutOptions options;
    TextWrapping wrapping;
    std::string lastText;
    Color lastColor;
    Font lastFont;
    Rect lastBox;
    LayoutConstraints lastConstraints{};
    LayoutConstraints effectiveConstraints{};
    bool initialWidthTight = false;
    bool initialHeightTight = false;
  };
  LayoutConstraints const initialConstraints = ctx.constraints();
  bool const initialWidthTight =
      std::isfinite(initialConstraints.maxWidth) &&
      sameLayoutScalar(initialConstraints.minWidth, initialConstraints.maxWidth);
  bool const initialHeightTight =
      std::isfinite(initialConstraints.maxHeight) &&
      sameLayoutScalar(initialConstraints.minHeight, initialConstraints.maxHeight);
  auto state = std::make_shared<ReactiveTextState>(ReactiveTextState{
      .node = rawNode,
      .textSystem = textSystemForRelayout,
      .textBinding = text,
      .colorBinding = color,
      .env = env,
      .themeSignal = themeSignal,
      .baseFont = baseFont,
      .options = options,
      .wrapping = wrapping,
      .lastText = initialText,
      .lastColor = resolvedColor,
      .lastFont = resolvedFont,
      .lastBox = initialLayout.box,
      .lastConstraints = initialConstraints,
      .effectiveConstraints = initialConstraints,
      .initialWidthTight = initialWidthTight,
      .initialHeightTight = initialHeightTight,
  });

  rawNode->setRelayout([state](LayoutConstraints const& constraints) {
    bool const widthTight =
        std::isfinite(constraints.maxWidth) &&
        sameLayoutScalar(constraints.minWidth, constraints.maxWidth);
    bool const heightTight =
        std::isfinite(constraints.maxHeight) &&
        sameLayoutScalar(constraints.minHeight, constraints.maxHeight);
    if (!widthTight || state->initialWidthTight) {
      state->effectiveConstraints.minWidth = constraints.minWidth;
      state->effectiveConstraints.maxWidth = constraints.maxWidth;
    }
    if (!heightTight || state->initialHeightTight) {
      state->effectiveConstraints.minHeight = constraints.minHeight;
      state->effectiveConstraints.maxHeight = constraints.maxHeight;
    }
    Theme const& currentTheme =
        state->themeSignal ? state->themeSignal->peek() : state->env.peekRef<ThemeKey>();
    Font const currentFont = resolveFont(state->baseFont, currentTheme.bodyFont, currentTheme);
    std::string const currentText = state->textBinding.evaluate();
    Color const currentColor =
        resolveColor(state->colorBinding.evaluate(), currentTheme.labelColor, currentTheme);
    Size const nextSize = measuredTextFrameSize(
        *state->textSystem, currentText, currentFont, currentColor,
        state->options, state->wrapping, constraints);
    Rect const nextBox{0.f, 0.f, finiteOrZero(nextSize.width), finiteOrZero(nextSize.height)};
    state->lastConstraints = constraints;
    state->node->setSize(Size{nextBox.width, nextBox.height});
    if (sameTextLayoutInputs(currentText, currentColor, currentFont, nextBox,
                             state->lastText, state->lastColor, state->lastFont,
                             state->lastBox, state->options)) {
      return;
    }
    state->node->setLayout(createTextLayout(
        *state->textSystem, currentText, currentFont, currentColor, state->options, nextBox));
    state->lastText = currentText;
    state->lastColor = currentColor;
    state->lastFont = currentFont;
    state->lastBox = nextBox;
  });

  Reactive::SmallFn<void()> requestRedraw = ctx.redrawCallback();
  Reactive::withOwner(ctx.owner(), [state = std::move(state),
                                    requestRedraw = std::move(requestRedraw),
                                    themeDependent]() mutable {
    Reactive::Effect([state = std::move(state),
                      requestRedraw = std::move(requestRedraw),
                      themeDependent, initialRun = true]() mutable {
      Theme const& currentTheme =
          state->themeSignal
              ? (themeDependent ? state->themeSignal->get() : state->themeSignal->peek())
              : state->env.peekRef<ThemeKey>();
      Font const currentFont = resolveFont(state->baseFont, currentTheme.bodyFont, currentTheme);
      std::string const currentText = state->textBinding.evaluate();
      Color const currentColor =
          resolveColor(state->colorBinding.evaluate(), currentTheme.labelColor, currentTheme);
      bool const firstRun = initialRun;
      initialRun = false;
      if (firstRun && currentText == state->lastText && currentColor == state->lastColor &&
          currentFont == state->lastFont) {
        return;
      }
      LayoutConstraints const activeConstraints = state->effectiveConstraints;
      if (currentText == state->lastText && currentColor == state->lastColor &&
          currentFont == state->lastFont &&
          sameLayoutConstraints(activeConstraints, state->lastConstraints)) {
        return;
      }
      TextLayoutResult currentLayout =
          computeTextLayout(*state->textSystem, currentText, currentFont, currentColor,
                            state->options, state->wrapping, activeConstraints,
                            state->node->size());
      state->lastConstraints = activeConstraints;
      if (sameTextLayoutInputs(currentText, currentColor, currentFont, currentLayout.box,
                               state->lastText, state->lastColor, state->lastFont,
                               state->lastBox, state->options)) {
        return;
      }
      state->lastText = currentText;
      state->lastColor = currentColor;
      state->lastFont = currentFont;
      state->lastBox = currentLayout.box;
      state->node->setSize(currentLayout.size);
      state->node->setLayout(std::move(currentLayout.layout));
      if (currentLayout.resized) {
        relayoutNearestLayoutOwner(*state->node);
      }
      if (!firstRun && requestRedraw) {
        requestRedraw();
      }
    });
  });

  return node;
}

} // namespace lambdaui
