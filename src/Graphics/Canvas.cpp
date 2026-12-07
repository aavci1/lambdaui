#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/Graphics/Image.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>

namespace lambdaui {

namespace {

Rect imageSourceRect(Size imageSize, Rect const& dst, ImageFillMode mode) {
  if (imageSize.width <= 0.f || imageSize.height <= 0.f || dst.width <= 0.f || dst.height <= 0.f) {
    return Rect::sharp(0.f, 0.f, 0.f, 0.f);
  }

  switch (mode) {
  case ImageFillMode::Stretch:
    return Rect::sharp(0.f, 0.f, imageSize.width, imageSize.height);

  case ImageFillMode::Fit: {
    float const scale =
        std::min(dst.width / imageSize.width, dst.height / imageSize.height);
    if (scale <= 0.f) {
      return Rect::sharp(0.f, 0.f, 0.f, 0.f);
    }
    float const sw = dst.width / scale;
    float const sh = dst.height / scale;
    float const ox = (imageSize.width - sw) * 0.5f;
    float const oy = (imageSize.height - sh) * 0.5f;
    return Rect::sharp(ox, oy, sw, sh);
  }

  case ImageFillMode::Cover: {
    float const scale =
        std::max(dst.width / imageSize.width, dst.height / imageSize.height);
    if (scale <= 0.f) {
      return Rect::sharp(0.f, 0.f, 0.f, 0.f);
    }
    float const sw = dst.width / scale;
    float const sh = dst.height / scale;
    float const ox = (imageSize.width - sw) * 0.5f;
    float const oy = (imageSize.height - sh) * 0.5f;
    return Rect::sharp(ox, oy, sw, sh);
  }

  case ImageFillMode::Center: {
    float const sx = std::clamp(dst.width, 0.f, imageSize.width);
    float const sy = std::clamp(dst.height, 0.f, imageSize.height);
    float const ox = (imageSize.width - sx) * 0.5f;
    float const oy = (imageSize.height - sy) * 0.5f;
    return Rect::sharp(ox, oy, sx, sy);
  }

  case ImageFillMode::Tile:
    assert(false && "Tile must be handled via drawImageTiled before imageSourceRect");
    return Rect::sharp(0.f, 0.f, 0.f, 0.f);
  }
  return Rect::sharp(0.f, 0.f, 0.f, 0.f);
}

} // namespace

Canvas::~Canvas() = default;

bool scenegraph::PreparedRenderOps::replayTranslated(Canvas& canvas, Point translation,
                                                     float opacity) const {
  bool const hasOffset = translation.x != 0.f || translation.y != 0.f;
  bool const needsState = hasOffset || opacity != 1.f;
  if (needsState) {
    canvas.save();
    if (hasOffset) {
      canvas.translate(translation);
    }
    if (opacity != 1.f) {
      canvas.setOpacity(opacity);
    }
  }
  bool const replayed = replay(canvas);
  if (needsState) {
    canvas.restore();
  }
  return replayed;
}

void Canvas::translate(Point offset) { transform(Mat3::translate(offset)); }
void Canvas::translate(float x, float y) { translate(Point{x, y}); }
void Canvas::scale(float sx, float sy) { transform(Mat3::scale(sx, sy)); }
void Canvas::scale(float s) { scale(s, s); }
void Canvas::rotate(float radians) { transform(Mat3::rotate(radians)); }
void Canvas::rotate(float radians, Point pivot) { transform(Mat3::rotate(radians, pivot)); }

void Canvas::drawCircle(Point center, float radius, FillStyle const& fill, StrokeStyle const& stroke) {
  Rect const r{center.x - radius, center.y - radius, radius * 2.f, radius * 2.f};
  drawRect(r, CornerRadius::pill(r), fill, stroke, ShadowStyle::none());
}

void Canvas::drawImage(Image const& image, Rect const& dst, ImageFillMode fillMode,
                       CornerRadius const& corners, float opacity) {
  if (fillMode == ImageFillMode::Tile) {
    drawImageTiled(image, dst, corners, opacity);
    return;
  }
  Rect const src = imageSourceRect(image.size(), dst, fillMode);
  drawImage(image, src, dst, corners, opacity);
}

} // namespace lambdaui
