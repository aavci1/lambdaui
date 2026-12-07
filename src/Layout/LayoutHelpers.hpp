#pragma once

#include <Lambda/Layout/Alignment.hpp>
#include <Lambda/Layout/LayoutEngine.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace lambdaui::layout {

/// Ensures `minWidth` / `minHeight` do not exceed finite `maxWidth` / `maxHeight` (e.g. when a parent
/// root uses min=max=window and a stack assigns a smaller cross-axis or main-axis cap to a child).
inline void clampLayoutMinToMax(LayoutConstraints& c) noexcept {
  if (std::isfinite(c.maxWidth) && c.minWidth > c.maxWidth) {
    c.minWidth = c.maxWidth;
  }
  if (std::isfinite(c.maxHeight) && c.minHeight > c.maxHeight) {
    c.minHeight = c.maxHeight;
  }
}

inline float hAlignOffset(float childW, float innerW, Alignment a) {
  switch (a) {
  case Alignment::Start:
  case Alignment::Stretch:
    return 0.f;
  case Alignment::Center:
    return (innerW - childW) * 0.5f;
  case Alignment::End:
    return innerW - childW;
  }
  return 0.f;
}

inline float vAlignOffset(float childH, float innerH, Alignment a) {
  switch (a) {
  case Alignment::Start:
  case Alignment::Stretch:
    return 0.f;
  case Alignment::Center:
    return (innerH - childH) * 0.5f;
  case Alignment::End:
    return innerH - childH;
  }
  return 0.f;
}

constexpr float kFlexEpsilon = 1e-4f;

} // namespace lambdaui::layout
