#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <simd/simd.h>

#include <Lambda/Graphics/Canvas.hpp>
#include <Lambda/Graphics/Image.hpp>
#include <Lambda/Graphics/RenderTarget.hpp>
#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/Graphics/TextLayout.hpp>

#include "Graphics/BatchPredicates.hpp"
#include "Graphics/CanvasGeometry.hpp"
#include "Graphics/Metal/GlyphAtlas.hpp"
#include "Graphics/Metal/MetalImage.hpp"
#include "Graphics/Metal/MetalCanvasTypes.hpp"
#include "Graphics/Metal/MetalDeviceResources.hpp"
#include "Graphics/Metal/MetalFrameRecorder.hpp"
#include "Graphics/Metal/MetalPathRasterizer.hpp"
#include "Graphics/PathGradient.hpp"
#include "Graphics/PathTessellationCache.hpp"
#include <Lambda/Debug/PerfCounters.hpp>

namespace lambdaui {
class Window;
}

#include "Graphics/Metal/MetalCanvas.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace lambdaui {

namespace {

constexpr NSUInteger kQuadStripCount = 4;
constexpr NSUInteger kFramesInFlight = 3;
constexpr std::uint32_t kPreferredLiveFrameSampleCount = 4;

std::uint32_t chooseLiveFrameSampleCount(id<MTLDevice> device) {
  if (device && [device supportsTextureSampleCount:kPreferredLiveFrameSampleCount]) {
    return kPreferredLiveFrameSampleCount;
  }
  return 1;
}

vector_float4 toSimd4(const Color& c) { return simd_make_float4(c.r, c.g, c.b, c.a); }

vector_float4 cornersToSimd(const CornerRadius& cr) {
  return simd_make_float4(cr.topLeft, cr.topRight, cr.bottomRight, cr.bottomLeft);
}

constexpr float kGradientTypeNone = 0.f;
constexpr float kGradientTypeLinear = 1.f;
constexpr float kGradientTypeRadial = 2.f;
constexpr float kGradientTypeConical = 3.f;

struct EncodedFillStyle {
  bool hasFill = false;
  Color fillColor = Colors::transparent;
  Color gradientColor1 = Colors::transparent;
  Color gradientColor2 = Colors::transparent;
  Color gradientColor3 = Colors::transparent;
  vector_float4 gradientStops = simd_make_float4(0.f, 1.f, 1.f, 1.f);
  vector_float4 gradientPoints = simd_make_float4(0.f, 0.f, 1.f, 1.f);
  float gradientStopCount = 0.f;
  float gradientType = kGradientTypeNone;
};

template <typename Gradient>
void encodeGradientStops(EncodedFillStyle& encoded, Gradient const& gradient) {
  encoded.hasFill = true;
  encoded.fillColor = gradient.stops[0].color;
  encoded.gradientColor1 = gradient.stops[1].color;
  encoded.gradientColor2 = gradient.stopCount > 2 ? gradient.stops[2].color : gradient.stops[1].color;
  encoded.gradientColor3 = gradient.stopCount > 3 ? gradient.stops[3].color : encoded.gradientColor2;
  encoded.gradientStops = simd_make_float4(
      gradient.stops[0].position,
      gradient.stops[1].position,
      gradient.stopCount > 2 ? gradient.stops[2].position : gradient.stops[1].position,
      gradient.stopCount > 3 ? gradient.stops[3].position : gradient.stops[gradient.stopCount - 1].position);
  encoded.gradientStopCount = static_cast<float>(gradient.stopCount);
}

EncodedFillStyle encodeFillStyle(FillStyle const& fs) {
  EncodedFillStyle encoded{};
  Color color{};
  if (fs.solidColor(&color)) {
    encoded.hasFill = true;
    encoded.fillColor = color;
    return encoded;
  }

  LinearGradient gradient{};
  if (fs.linearGradient(&gradient) && gradient.stopCount >= 2) {
    encodeGradientStops(encoded, gradient);
    encoded.gradientPoints =
        simd_make_float4(gradient.start.x, gradient.start.y, gradient.end.x, gradient.end.y);
    encoded.gradientType = kGradientTypeLinear;
    return encoded;
  }
  RadialGradient radial{};
  if (fs.radialGradient(&radial) && radial.stopCount >= 2) {
    encodeGradientStops(encoded, radial);
    encoded.gradientPoints = simd_make_float4(radial.center.x, radial.center.y, radial.radius, 0.f);
    encoded.gradientType = kGradientTypeRadial;
    return encoded;
  }
  ConicalGradient conical{};
  if (fs.conicalGradient(&conical) && conical.stopCount >= 2) {
    encodeGradientStops(encoded, conical);
    encoded.gradientPoints =
        simd_make_float4(conical.center.x, conical.center.y, conical.startAngleRadians, 0.f);
    encoded.gradientType = kGradientTypeConical;
  }
  return encoded;
}

bool intersects(Rect const& a, Rect const& b) { return a.intersects(b); }

float averageLinearScale(Mat3 const& m) {
  float const sx = std::hypot(m.m[0], m.m[1]);
  float const sy = std::hypot(m.m[3], m.m[4]);
  constexpr float eps = 1e-6f;
  if (sx <= eps && sy <= eps) {
    return 1.f;
  }
  if (sx <= eps) {
    return sy;
  }
  if (sy <= eps) {
    return sx;
  }
  return 0.5f * (sx + sy);
}

bool tryDecomposeSimilarity(Mat3 const& m, float* outAngle, float* outScale) {
  const float a = m.m[0], b = m.m[1], c = m.m[3], d = m.m[4];
  const float det = a * d - b * c;
  const float sx = std::hypot(a, b);
  const float sy = std::hypot(c, d);
  constexpr float eps = 1e-5f;
  if (det <= eps || sx <= eps || sy <= eps) {
    return false;
  }
  float const scale = 0.5f * (sx + sy);
  if (std::abs(sx - sy) > std::max(0.01f, scale * 0.02f)) {
    return false;
  }
  if (std::abs(a * c + b * d) > std::max(0.01f, scale * scale * 0.02f)) {
    return false;
  }
  *outAngle = std::atan2(b, a);
  *outScale = scale;
  return true;
}

/** Stroke-only paths that flatten to polylines (Move/Line only). */
bool pathIsMoveLineOnlyStroke(Path const& path) {
  if (path.commandCount() < 2) {
    return false;
  }
  for (size_t i = 0; i < path.commandCount(); ++i) {
    Path::CommandView cv = path.command(i);
    switch (cv.type) {
      case Path::CommandType::MoveTo:
      case Path::CommandType::LineTo:
      case Path::CommandType::SetWinding:
        break;
      default:
        return false;
    }
  }
  return true;
}

template <typename Vec>
void recordVectorCapacityIncrease(std::size_t previousCapacity, Vec const& vec);

void appendGlyphQuad(std::vector<MetalGlyphVertex>& out, Mat3 const& M, float dpiX, float dpiY, Point tlLogical,
                     float gw, float gh, float u0, float v0, float u1, float v1, vector_float4 premulRgba) {
  Point const c0 = tlLogical;
  Point const c1 = {tlLogical.x + gw, tlLogical.y};
  Point const c2 = {tlLogical.x, tlLogical.y + gh};
  Point const c3 = {tlLogical.x + gw, tlLogical.y + gh};
  Point p0 = M.apply(c0);
  Point p1 = M.apply(c1);
  Point p2 = M.apply(c2);
  Point p3 = M.apply(c3);
  p0.x *= dpiX;
  p0.y *= dpiY;
  p1.x *= dpiX;
  p1.y *= dpiY;
  p2.x *= dpiX;
  p2.y *= dpiY;
  p3.x *= dpiX;
  p3.y *= dpiY;
  vector_float2 const uv0 = simd_make_float2(u0, v0);
  vector_float2 const uv1 = simd_make_float2(u1, v0);
  vector_float2 const uv2 = simd_make_float2(u0, v1);
  vector_float2 const uv3 = simd_make_float2(u1, v1);
  auto push = [&](Point const& p, vector_float2 uv) {
    MetalGlyphVertex gv{};
    gv.pos = simd_make_float2(p.x, p.y);
    gv.uv = uv;
    gv.color = premulRgba;
    out.push_back(gv);
  };
  push(p0, uv0);
  push(p1, uv1);
  push(p2, uv2);
  push(p1, uv1);
  push(p3, uv3);
  push(p2, uv2);
}

struct MetalOpBounds {
  float minX = 0.f;
  float minY = 0.f;
  float maxX = 0.f;
  float maxY = 0.f;

  bool empty() const noexcept { return minX >= maxX || minY >= maxY; }
  bool overlaps(MetalOpBounds const& other) const noexcept {
    return minX < other.maxX && other.minX < maxX && minY < other.maxY && other.minY < maxY;
  }
};

MetalOpBounds clampBoundsToScissor(MetalOpBounds b, bool scissorValid, std::uint32_t sx,
                                   std::uint32_t sy, std::uint32_t sw, std::uint32_t sh) noexcept {
  if (!scissorValid) {
    return b;
  }
  float const x0 = static_cast<float>(sx);
  float const y0 = static_cast<float>(sy);
  float const x1 = static_cast<float>(sx + sw);
  float const y1 = static_cast<float>(sy + sh);
  b.minX = std::max(b.minX, x0);
  b.minY = std::max(b.minY, y0);
  b.maxX = std::min(b.maxX, x1);
  b.maxY = std::min(b.maxY, y1);
  return b;
}

MetalOpBounds computeRectInstanceBounds(MetalRectInstance const& inst, vector_float2 translation,
                                        bool isLine) noexcept {
  float const halfW = inst.rect.z * 0.5f;
  float const halfH = inst.rect.w * 0.5f;
  float const cx = inst.rect.x + halfW + translation.x;
  float const cy = inst.rect.y + halfH + translation.y;
  float shadowPad = 0.f;
  if (inst.shadowColor.w > 0.0001f && inst.shadowGeom.z > 0.f) {
    shadowPad = inst.shadowGeom.z + std::hypot(inst.shadowGeom.x, inst.shadowGeom.y);
  }
  float const pad = std::max(std::max(inst.strokeOpacityRotType.x, 1.f), shadowPad);
  if (!isLine && inst.strokeOpacityRotType.z == 0.f) {
    return MetalOpBounds{
        .minX = cx - halfW - pad,
        .minY = cy - halfH - pad,
        .maxX = cx + halfW + pad,
        .maxY = cy + halfH + pad,
    };
  }
  float const radius = std::hypot(halfW + pad, halfH + pad);
  return MetalOpBounds{
      .minX = cx - radius,
      .minY = cy - radius,
      .maxX = cx + radius,
      .maxY = cy + radius,
  };
}

void computePathOpBounds(MetalPathOp& op, std::vector<PathVertex> const& verts) noexcept {
  if (op.pathCount == 0 || op.pathStart + op.pathCount > verts.size()) {
    op.boundsMinX = op.boundsMinY = op.boundsMaxX = op.boundsMaxY = 0.f;
    return;
  }
  PathVertex const& first = verts[op.pathStart];
  float minX = first.x;
  float maxX = first.x;
  float minY = first.y;
  float maxY = first.y;
  for (std::uint32_t i = 1; i < op.pathCount; ++i) {
    PathVertex const& v = verts[op.pathStart + i];
    if (v.x < minX) minX = v.x;
    if (v.x > maxX) maxX = v.x;
    if (v.y < minY) minY = v.y;
    if (v.y > maxY) maxY = v.y;
  }
  op.boundsMinX = minX;
  op.boundsMinY = minY;
  op.boundsMaxX = maxX;
  op.boundsMaxY = maxY;
}

void computeGlyphOpBounds(MetalGlyphOp& op, std::vector<MetalGlyphVertex> const& verts,
                          std::uint32_t ownedStart, std::uint32_t count) noexcept {
  if (count == 0 || ownedStart + count > verts.size()) {
    op.boundsMinX = op.boundsMinY = op.boundsMaxX = op.boundsMaxY = 0.f;
    return;
  }
  MetalGlyphVertex const& first = verts[ownedStart];
  float minX = first.pos.x;
  float maxX = first.pos.x;
  float minY = first.pos.y;
  float maxY = first.pos.y;
  for (std::uint32_t i = 1; i < count; ++i) {
    vector_float2 const p = verts[ownedStart + i].pos;
    if (p.x < minX) minX = p.x;
    if (p.x > maxX) maxX = p.x;
    if (p.y < minY) minY = p.y;
    if (p.y > maxY) maxY = p.y;
  }
  op.boundsMinX = minX;
  op.boundsMinY = minY;
  op.boundsMaxX = maxX;
  op.boundsMaxY = maxY;
}

struct MetalBatchKey {
  std::uint8_t kind = 0; // 0=Rect, 1=Line, 2=Image, 3=Path, 4=Glyph
  bool scissorValid = false;
  bool repeatSampler = false;
  std::uint16_t roundedClipIndex = 0;
  std::uint32_t scissorX = 0;
  std::uint32_t scissorY = 0;
  std::uint32_t scissorW = 0;
  std::uint32_t scissorH = 0;
  void* externalBuffer = nullptr;
  void* texture = nullptr;
  float tx = 0.f;
  float ty = 0.f;

  bool operator==(MetalBatchKey const& o) const noexcept {
    if (kind != o.kind || scissorValid != o.scissorValid || repeatSampler != o.repeatSampler ||
        roundedClipIndex != o.roundedClipIndex || externalBuffer != o.externalBuffer ||
        texture != o.texture || tx != o.tx || ty != o.ty) {
      return false;
    }
    if (!scissorValid) {
      return true;
    }
    return scissorX == o.scissorX && scissorY == o.scissorY && scissorW == o.scissorW &&
           scissorH == o.scissorH;
  }
};

struct MetalBatchScratch {
  static constexpr int kGridW = 16;
  static constexpr int kGridH = 32;
  static constexpr int kGridCells = kGridW * kGridH;

  struct CellNode {
    std::uint32_t opIdx;
    std::int32_t next;
  };
  struct SortItem {
    std::uint64_t packedKey;
    std::uint32_t layer;
    std::uint32_t keyId;
    std::uint32_t origIdx;
    MetalOpRef ref;
  };

  std::vector<MetalOpBounds> bounds;
  std::vector<std::uint32_t> keyIds;
  std::vector<std::uint32_t> layers;
  std::vector<std::uint8_t> isBarrier;
  std::vector<MetalBatchKey> keys;
  std::vector<CellNode> cellNodes;
  std::vector<std::uint32_t> largeOps;
  std::vector<SortItem> sortItems;
  std::array<std::int32_t, kGridCells> cellHead;
  std::array<std::uint32_t, kGridCells> cellMaxLayer;
  std::array<std::uint8_t, kGridCells> cellOccupied;
};

void batchMetalRecorderOps(MetalFrameRecorder& recorder, MetalBatchScratch& scratch) {
  std::size_t const n = recorder.opOrder.size();
  if (n < 3) {
    return;
  }

  scratch.bounds.resize(n);
  scratch.keyIds.resize(n);
  scratch.layers.resize(n);
  scratch.isBarrier.resize(n);
  scratch.keys.clear();
  scratch.cellNodes.clear();
  scratch.largeOps.clear();

  auto internKey = [&](MetalBatchKey const& k) -> std::uint32_t {
    std::size_t const count = scratch.keys.size();
    if (count > 0 && scratch.keys[count - 1] == k) {
      return static_cast<std::uint32_t>(count - 1);
    }
    if (count > 1 && scratch.keys[count - 2] == k) {
      return static_cast<std::uint32_t>(count - 2);
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (scratch.keys[i] == k) {
        return static_cast<std::uint32_t>(i);
      }
    }
    scratch.keys.push_back(k);
    return static_cast<std::uint32_t>(count);
  };

  auto isSrcOver = [](BlendMode m) noexcept {
    return m == BlendMode::Normal || m == BlendMode::SrcOver;
  };

  float sceneMinX = std::numeric_limits<float>::infinity();
  float sceneMinY = std::numeric_limits<float>::infinity();
  float sceneMaxX = -std::numeric_limits<float>::infinity();
  float sceneMaxY = -std::numeric_limits<float>::infinity();

  for (std::size_t i = 0; i < n; ++i) {
    MetalOpRef const ref = recorder.opOrder[i];
    MetalOpBounds b{};
    MetalBatchKey k{};
    bool barrier = false;
    switch (ref.kind) {
    case MetalOpRef::Rect: {
      MetalRectOp const& op = recorder.rectOps[ref.index];
      b = clampBoundsToScissor(computeRectInstanceBounds(op.inst, op.translation, op.isLine),
                               op.scissorValid, op.scissorX, op.scissorY, op.scissorW, op.scissorH);
      barrier = !isSrcOver(op.blendMode);
      k.kind = op.isLine ? 1 : 0;
      k.scissorValid = op.scissorValid;
      k.roundedClipIndex = op.roundedClipIndex;
      k.scissorX = op.scissorX;
      k.scissorY = op.scissorY;
      k.scissorW = op.scissorW;
      k.scissorH = op.scissorH;
      k.externalBuffer = op.externalInstanceBuffer;
      k.tx = op.translation.x;
      k.ty = op.translation.y;
      break;
    }
    case MetalOpRef::Image: {
      MetalImageOp const& op = recorder.imageOps[ref.index];
      b = clampBoundsToScissor(computeRectInstanceBounds(op.inst.sdf, op.translation, false),
                               op.scissorValid, op.scissorX, op.scissorY, op.scissorW, op.scissorH);
      barrier = !isSrcOver(op.blendMode);
      k.kind = 2;
      k.scissorValid = op.scissorValid;
      k.repeatSampler = op.repeatSampler;
      k.roundedClipIndex = op.roundedClipIndex;
      k.scissorX = op.scissorX;
      k.scissorY = op.scissorY;
      k.scissorW = op.scissorW;
      k.scissorH = op.scissorH;
      k.externalBuffer = op.externalInstanceBuffer;
      k.texture = op.texture;
      k.tx = op.translation.x;
      k.ty = op.translation.y;
      break;
    }
    case MetalOpRef::Path: {
      MetalPathOp const& op = recorder.pathOps[ref.index];
      b = clampBoundsToScissor(
          MetalOpBounds{
              .minX = op.boundsMinX + op.translation.x,
              .minY = op.boundsMinY + op.translation.y,
              .maxX = op.boundsMaxX + op.translation.x,
              .maxY = op.boundsMaxY + op.translation.y,
          },
          op.scissorValid, op.scissorX, op.scissorY, op.scissorW, op.scissorH);
      barrier = !isSrcOver(op.blendMode);
      k.kind = 3;
      k.scissorValid = op.scissorValid;
      k.roundedClipIndex = op.roundedClipIndex;
      k.scissorX = op.scissorX;
      k.scissorY = op.scissorY;
      k.scissorW = op.scissorW;
      k.scissorH = op.scissorH;
      k.externalBuffer = op.externalVertexBuffer;
      k.tx = op.translation.x;
      k.ty = op.translation.y;
      break;
    }
    case MetalOpRef::Glyph: {
      MetalGlyphOp const& op = recorder.glyphOps[ref.index];
      b = clampBoundsToScissor(
          MetalOpBounds{
              .minX = op.boundsMinX + op.translation.x,
              .minY = op.boundsMinY + op.translation.y,
              .maxX = op.boundsMaxX + op.translation.x,
              .maxY = op.boundsMaxY + op.translation.y,
          },
          op.scissorValid, op.scissorX, op.scissorY, op.scissorW, op.scissorH);
      barrier = !isSrcOver(op.blendMode);
      k.kind = 4;
      k.scissorValid = op.scissorValid;
      k.roundedClipIndex = op.roundedClipIndex;
      k.scissorX = op.scissorX;
      k.scissorY = op.scissorY;
      k.scissorW = op.scissorW;
      k.scissorH = op.scissorH;
      k.externalBuffer = op.externalVertexBuffer;
      k.tx = op.translation.x;
      k.ty = op.translation.y;
      break;
    }
    }
    scratch.bounds[i] = b;
    scratch.isBarrier[i] = barrier ? 1 : 0;
    scratch.keyIds[i] = internKey(k);
    if (!b.empty()) {
      if (b.minX < sceneMinX) sceneMinX = b.minX;
      if (b.minY < sceneMinY) sceneMinY = b.minY;
      if (b.maxX > sceneMaxX) sceneMaxX = b.maxX;
      if (b.maxY > sceneMaxY) sceneMaxY = b.maxY;
    }
  }

  if (scratch.keys.size() < 2) {
    return;
  }

  scratch.cellHead.fill(-1);
  scratch.cellMaxLayer.fill(0);
  scratch.cellOccupied.fill(0);

  constexpr int kGridW = MetalBatchScratch::kGridW;
  constexpr int kGridH = MetalBatchScratch::kGridH;
  float const spanX = sceneMaxX - sceneMinX;
  float const spanY = sceneMaxY - sceneMinY;
  float const invSpanX = spanX > 1e-3f ? (static_cast<float>(kGridW) / spanX) : 0.f;
  float const invSpanY = spanY > 1e-3f ? (static_cast<float>(kGridH) / spanY) : 0.f;

  auto cellCoord = [](float v, float origin, float invSpan, int maxCoord) noexcept -> int {
    if (invSpan == 0.f) {
      return 0;
    }
    int const c = static_cast<int>((v - origin) * invSpan);
    return std::clamp(c, 0, maxCoord);
  };

  std::uint32_t barrierLayer = 0;
  std::uint32_t maxLayerSeen = 0;
  bool alreadySorted = true;

  for (std::size_t i = 0; i < n; ++i) {
    if (scratch.isBarrier[i]) {
      std::uint32_t const l = maxLayerSeen + 1u;
      scratch.layers[i] = l;
      barrierLayer = l + 1u;
      maxLayerSeen = barrierLayer;
      scratch.largeOps.clear();
      if (i > 0 && (l < scratch.layers[i - 1] ||
                    (l == scratch.layers[i - 1] && scratch.keyIds[i] < scratch.keyIds[i - 1]))) {
        alreadySorted = false;
      }
      continue;
    }

    std::uint32_t myLayer = barrierLayer;
    MetalOpBounds const& b = scratch.bounds[i];
    std::uint32_t const myKey = scratch.keyIds[i];

    if (!b.empty()) {
      for (std::uint32_t const j : scratch.largeOps) {
        std::uint32_t const lj = scratch.layers[j];
        if (lj + 1u <= myLayer) {
          continue;
        }
        if (b.overlaps(scratch.bounds[j])) {
          std::uint32_t const req = (scratch.keyIds[j] == myKey) ? lj : (lj + 1u);
          if (req > myLayer) {
            myLayer = req;
          }
        }
      }

      int const cx0 = cellCoord(b.minX, sceneMinX, invSpanX, kGridW - 1);
      int const cx1 = cellCoord(b.maxX, sceneMinX, invSpanX, kGridW - 1);
      int const cy0 = cellCoord(b.minY, sceneMinY, invSpanY, kGridH - 1);
      int const cy1 = cellCoord(b.maxY, sceneMinY, invSpanY, kGridH - 1);

      for (int cy = cy0; cy <= cy1; ++cy) {
        int const rowBase = cy * kGridW;
        for (int cx = cx0; cx <= cx1; ++cx) {
          int const c = rowBase + cx;
          if (!scratch.cellOccupied[c] || scratch.cellMaxLayer[c] + 1u <= myLayer) {
            continue;
          }
          for (std::int32_t node = scratch.cellHead[c]; node >= 0;
               node = scratch.cellNodes[static_cast<std::size_t>(node)].next) {
            std::uint32_t const j = scratch.cellNodes[static_cast<std::size_t>(node)].opIdx;
            std::uint32_t const lj = scratch.layers[j];
            if (lj + 1u <= myLayer) {
              continue;
            }
            if (b.overlaps(scratch.bounds[j])) {
              std::uint32_t const req = (scratch.keyIds[j] == myKey) ? lj : (lj + 1u);
              if (req > myLayer) {
                myLayer = req;
              }
            }
          }
        }
      }

      scratch.layers[i] = myLayer;
      if (myLayer > maxLayerSeen) {
        maxLayerSeen = myLayer;
      }

      int const cellCount = (cx1 - cx0 + 1) * (cy1 - cy0 + 1);
      if (cellCount > 16) {
        scratch.largeOps.push_back(static_cast<std::uint32_t>(i));
      } else {
        for (int cy = cy0; cy <= cy1; ++cy) {
          int const rowBase = cy * kGridW;
          for (int cx = cx0; cx <= cx1; ++cx) {
            int const c = rowBase + cx;
            std::int32_t const nodeIdx = static_cast<std::int32_t>(scratch.cellNodes.size());
            scratch.cellNodes.push_back(MetalBatchScratch::CellNode{
                .opIdx = static_cast<std::uint32_t>(i),
                .next = scratch.cellHead[c],
            });
            scratch.cellHead[c] = nodeIdx;
            if (!scratch.cellOccupied[c] || myLayer > scratch.cellMaxLayer[c]) {
              scratch.cellMaxLayer[c] = myLayer;
            }
            scratch.cellOccupied[c] = 1;
          }
        }
      }
    } else {
      scratch.layers[i] = myLayer;
    }

    if (i > 0 && (myLayer < scratch.layers[i - 1] ||
                  (myLayer == scratch.layers[i - 1] && myKey < scratch.keyIds[i - 1]))) {
      alreadySorted = false;
    }
  }

  if (alreadySorted) {
    return;
  }

  scratch.sortItems.resize(n);
  bool const canPack =
      n < (std::size_t{1} << 20) && maxLayerSeen < (std::uint32_t{1} << 22) &&
      scratch.keys.size() < (std::size_t{1} << 22);
  for (std::size_t i = 0; i < n; ++i) {
    std::uint32_t const l = scratch.layers[i];
    std::uint32_t const k = scratch.keyIds[i];
    scratch.sortItems[i] = MetalBatchScratch::SortItem{
        .packedKey = canPack ? ((static_cast<std::uint64_t>(l) << 42) |
                                (static_cast<std::uint64_t>(k) << 20) |
                                static_cast<std::uint64_t>(i))
                             : 0,
        .layer = l,
        .keyId = k,
        .origIdx = static_cast<std::uint32_t>(i),
        .ref = recorder.opOrder[i],
    };
  }
  if (canPack) {
    std::sort(scratch.sortItems.begin(), scratch.sortItems.end(),
              [](MetalBatchScratch::SortItem const& a, MetalBatchScratch::SortItem const& b) {
                return a.packedKey < b.packedKey;
              });
  } else {
    std::sort(scratch.sortItems.begin(), scratch.sortItems.end(),
              [](MetalBatchScratch::SortItem const& a, MetalBatchScratch::SortItem const& b) {
                if (a.layer != b.layer) return a.layer < b.layer;
                if (a.keyId != b.keyId) return a.keyId < b.keyId;
                return a.origIdx < b.origIdx;
              });
  }
  for (std::size_t i = 0; i < n; ++i) {
    recorder.opOrder[i] = scratch.sortItems[i].ref;
  }
}

std::uint16_t internRoundedClip(MetalFrameRecorder& recorder, MetalRoundedClipStack const& clip) {
  if (clip.header.x <= 0.f) {
    return 0;
  }
  auto const& clips = recorder.roundedClips;
  if (!clips.empty() &&
      sameBatchPayloadBytes(&clips.back(), &clip, sizeof(MetalRoundedClipStack))) {
    return static_cast<std::uint16_t>(clips.size());
  }
  for (std::size_t i = 0; i < clips.size(); ++i) {
    if (sameBatchPayloadBytes(&clips[i], &clip, sizeof(MetalRoundedClipStack))) {
      return static_cast<std::uint16_t>(i + 1);
    }
  }
  if (recorder.roundedClips.size() >= std::numeric_limits<std::uint16_t>::max()) {
    return static_cast<std::uint16_t>(recorder.roundedClips.size());
  }
  recorder.roundedClips.push_back(clip);
  return static_cast<std::uint16_t>(recorder.roundedClips.size());
}

inline bool sameBlendModeForBatch(BlendMode a, BlendMode b) noexcept {
  if (a == BlendMode::SrcOver) a = BlendMode::Normal;
  if (b == BlendMode::SrcOver) b = BlendMode::Normal;
  return a == b;
}

template <typename T>
void tagOpWithClip(T& op, bool clipValid, MTLScissorRect const& clip, std::uint16_t roundedClipIndex) {
  if (clipValid) {
    op.scissorValid = true;
    op.scissorX = static_cast<std::uint32_t>(clip.x);
    op.scissorY = static_cast<std::uint32_t>(clip.y);
    op.scissorW = static_cast<std::uint32_t>(clip.width);
    op.scissorH = static_cast<std::uint32_t>(clip.height);
  } else {
    op.scissorValid = false;
  }
  op.roundedClipIndex = roundedClipIndex;
}

void* retainTexturePointer(void* texture) {
  if (!texture) {
    return nullptr;
  }
  return (__bridge_retained void*)((__bridge id<MTLTexture>)texture);
}

template <typename T>
bool sameScissorForBatch(T const& a, T const& b) {
  return sameBatchScissor(BatchScissor{.valid = a.scissorValid,
                                       .x = a.scissorX,
                                       .y = a.scissorY,
                                       .width = a.scissorW,
                                       .height = a.scissorH},
                          BatchScissor{.valid = b.scissorValid,
                                       .x = b.scissorX,
                                       .y = b.scissorY,
                                       .width = b.scissorW,
                                       .height = b.scissorH});
}

template <typename T>
bool sameRoundedClipForBatch(T const& a, T const& b) {
  return a.roundedClipIndex == b.roundedClipIndex;
}

template <typename T>
bool sameTranslationForBatch(T const& a, T const& b) {
  return sameBatchTranslation(BatchTranslation{.x = a.translation.x, .y = a.translation.y},
                              BatchTranslation{.x = b.translation.x, .y = b.translation.y});
}

template <typename Vec>
void recordVectorCapacityIncrease(std::size_t previousCapacity, Vec const& vec) {
  if (!debug::perf::enabled() || vec.capacity() <= previousCapacity) {
    return;
  }
  using Value = typename Vec::value_type;
  debug::perf::recordRecorderCapacityGrowth(
      static_cast<std::uint64_t>((vec.capacity() - previousCapacity) * sizeof(Value)));
}

struct RecorderCapacitySnapshot {
  bool enabled = false;
  std::size_t rectOps = 0;
  std::size_t imageOps = 0;
  std::size_t pathOps = 0;
  std::size_t glyphOps = 0;
  std::size_t opOrder = 0;
  std::size_t roundedClips = 0;
  std::size_t pathVerts = 0;
  std::size_t glyphVerts = 0;
};

struct MetalRecorderEncodeState {
  std::uint32_t uniformIndex = 0;
  std::uint32_t clipIndex = 0;
};

RecorderCapacitySnapshot snapshotRecorderCapacity(MetalFrameRecorder const& recorder) {
  if (!debug::perf::enabled()) {
    return {};
  }
  return RecorderCapacitySnapshot{
      .enabled = true,
      .rectOps = recorder.rectOps.capacity(),
      .imageOps = recorder.imageOps.capacity(),
      .pathOps = recorder.pathOps.capacity(),
      .glyphOps = recorder.glyphOps.capacity(),
      .opOrder = recorder.opOrder.capacity(),
      .roundedClips = recorder.roundedClips.capacity(),
      .pathVerts = recorder.pathVerts.capacity(),
      .glyphVerts = recorder.glyphVerts.capacity(),
  };
}

void recordRecorderCapacityIncreases(RecorderCapacitySnapshot const& before, MetalFrameRecorder const& recorder) {
  if (!before.enabled) {
    return;
  }
  recordVectorCapacityIncrease(before.rectOps, recorder.rectOps);
  recordVectorCapacityIncrease(before.imageOps, recorder.imageOps);
  recordVectorCapacityIncrease(before.pathOps, recorder.pathOps);
  recordVectorCapacityIncrease(before.glyphOps, recorder.glyphOps);
  recordVectorCapacityIncrease(before.opOrder, recorder.opOrder);
  recordVectorCapacityIncrease(before.roundedClips, recorder.roundedClips);
  recordVectorCapacityIncrease(before.pathVerts, recorder.pathVerts);
  recordVectorCapacityIncrease(before.glyphVerts, recorder.glyphVerts);
}

MetalDrawUniforms makeDrawUniforms(float viewportW, float viewportH, vector_float2 translation) {
  MetalDrawUniforms uniforms{};
  uniforms.viewport = simd_make_float2(viewportW, viewportH);
  uniforms.translation = translation;
  return uniforms;
}

template <typename T>
void setEncoderScissorForOp(id<MTLRenderCommandEncoder> enc, T const& op, MTLScissorRect fullScissor,
                            MTLScissorRect* last, bool* haveLast) {
  MTLScissorRect sc = fullScissor;
  if (op.scissorValid) {
    sc.x = op.scissorX;
    sc.y = op.scissorY;
    sc.width = op.scissorW;
    sc.height = op.scissorH;
  }
  if (!*haveLast || sc.x != last->x || sc.y != last->y || sc.width != last->width || sc.height != last->height) {
    [enc setScissorRect:sc];
    *last = sc;
    *haveLast = true;
  }
}

class ScopedCanvasPresentTimer {
public:
  ScopedCanvasPresentTimer()
      : enabled_(debug::perf::enabled()),
        startedAt_(enabled_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}

  ~ScopedCanvasPresentTimer() {
    if (!enabled_) {
      return;
    }
    auto elapsed = std::chrono::steady_clock::now() - startedAt_;
    if (elapsed > drawableWait_) {
      elapsed -= drawableWait_;
    } else {
      elapsed = std::chrono::steady_clock::duration::zero();
    }
    debug::perf::recordDuration(debug::perf::TimedMetric::CanvasPresent,
                                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed));
  }

  bool enabled() const { return enabled_; }

  void recordDrawableWaitSince(std::chrono::steady_clock::time_point startedAt) {
    if (!enabled_) {
      return;
    }
    auto const elapsed = std::chrono::steady_clock::now() - startedAt;
    drawableWait_ += elapsed;
    debug::perf::recordDuration(debug::perf::TimedMetric::CanvasDrawableWait,
                                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed));
  }

private:
  bool enabled_ = false;
  std::chrono::steady_clock::time_point startedAt_{};
  std::chrono::steady_clock::duration drawableWait_{};
};

} // namespace

class MetalCanvas final : public Canvas {
public:
  MetalCanvas(Window* /*window*/, CAMetalLayer* layer, unsigned int handle, TextSystem& textSystem,
              std::function<void()> requestRedraw)
      : textSystem_(textSystem)
      , metal_(layer)
      , windowHandle_(handle)
      , requestRedraw_(std::move(requestRedraw)) {
    glyphAtlas_ = std::make_unique<GlyphAtlas>(metal_.device(), textSystem_, metal_.queue());
    glyphAtlas_->setBeforeGrowCallback([this]() {
      return !suppressAtlasGrow_ && frame_.glyphOps.empty() && frame_.glyphVertexCount == 0;
    });
    frameSem_ = dispatch_semaphore_create(static_cast<int>(kFramesInFlight));
    frameSampleCount_ = chooseLiveFrameSampleCount(metal_.device());
    pushState();
  }

  MetalCanvas(MetalRenderTargetSpec const& spec, TextSystem& textSystem)
      : textSystem_(textSystem)
      , metal_(targetDevice(spec), targetPixelFormat(spec))
      , targetSpec_(spec)
      , targetMode_(true) {
    if (!targetTexture()) {
      throw std::runtime_error("Metal RenderTarget requires a valid MTLTexture");
    }
    glyphAtlas_ = std::make_unique<GlyphAtlas>(metal_.device(), textSystem_, metal_.queue());
    glyphAtlas_->setBeforeGrowCallback([this]() {
      return !suppressAtlasGrow_ && frame_.glyphOps.empty() && frame_.glyphVertexCount == 0;
    });
    frameSem_ = dispatch_semaphore_create(static_cast<int>(kFramesInFlight));
    frameSampleCount_ = 1;
    pushState();
  }

  ~MetalCanvas() override { frame_.clear(); }

  Backend backend() const noexcept override { return Backend::Metal; }

  unsigned int windowHandle() const override { return windowHandle_; }

  void resize(int width, int height) override {
    logicalW_ = width;
    logicalH_ = height;
  }

  void updateDpiScale(float scaleX, float scaleY) override {
    dpiScaleX_ = scaleX;
    dpiScaleY_ = scaleY;
    dpiScale_ = std::min(dpiScaleX_, dpiScaleY_);
  }

  void beginFrame() override {
    frame_.clear();
    // Each frame must start from a clean stack and identity transform. If a prior `render`
    // left extra states (e.g. unbalanced save/restore), transforms would accumulate and later
    // nodes (cards, subtitle) would draw off-screen or with wrong opacity.
    while (stateStack_.size() > 1) {
      stateStack_.pop_back();
    }
    if (!stateStack_.empty()) {
      stateStack_.back() = GpuState{};
      updateClipScissor();
    }
    if (!targetMode_) {
      dispatch_semaphore_wait(frameSem_, DISPATCH_TIME_FOREVER);
    }
    metal_.advanceFrame();
    if (targetMode_) {
      refreshTargetFrameMetrics();
    } else {
      refreshFrameDrawableMetrics();
    }
    drawable_ = nil;
    cmdBuf_ = nil;
    inFrame_ = true;
    const CGSize ds = frameDrawableSize_;
    CGFloat cs = 1.0;
    if (!targetMode_) {
      cs = metal_.layer().contentsScale;
      if (cs < 0.01) {
        cs = 1.0;
      }
      dpiScaleX_ = static_cast<float>(cs);
      dpiScaleY_ = static_cast<float>(cs);
      dpiScale_ = std::min(dpiScaleX_, dpiScaleY_);
    }
    if (!targetMode_ && (logicalW_ <= 0 || logicalH_ <= 0)) {
      logicalW_ = static_cast<int>(std::lround(static_cast<double>(ds.width) / static_cast<double>(cs)));
      logicalH_ = static_cast<int>(std::lround(static_cast<double>(ds.height) / static_cast<double>(cs)));
    }
    glyphAtlas_->prepareForFrameBegin();
  }

  void clear(Color color) override { clearColor_ = color; }

  void setSyncPresent(bool sync) noexcept { syncPresent_ = sync; }

  void present() override {
    @autoreleasepool {
    if (!inFrame_) {
      syncPresent_ = false;
      return;
    }

    if (targetMode_) {
      presentRenderTarget();
      return;
    }

    struct FrameCounter {
      ~FrameCounter() { debug::perf::recordPresentedFrame(); }
    } frameCounter{};
    ScopedCanvasPresentTimer perfTimer;

    const float vw = frameDrawableW_;
    const float vh = frameDrawableH_;
    if (vw < 1.f || vh < 1.f) {
      syncPresent_ = false;
      frame_.clear();
      cmdBuf_ = nil;
      drawable_ = nil;
      dispatch_semaphore_signal(frameSem_);
      inFrame_ = false;
      return;
    }

    uploadRecorder(frame_, /*recordPerf=*/true);

    if (captureNextFrame_ && metal_.layer().framebufferOnly) {
      metal_.layer().framebufferOnly = NO;
    }
    if (!acquireDrawableForFrame()) {
      dispatch_semaphore_signal(frameSem_);
      cmdBuf_ = nil;
      drawable_ = nil;
      inFrame_ = false;
      syncPresent_ = false;
      frame_.clear();
      if (requestRedraw_) {
        requestRedraw_();
      }
      return;
    }

    cmdBuf_ = [metal_.queue() commandBuffer];
    if (!drawable_ || !cmdBuf_) {
      dispatch_semaphore_signal(frameSem_);
      cmdBuf_ = nil;
      drawable_ = nil;
      inFrame_ = false;
      syncPresent_ = false;
      frame_.clear();
      if (requestRedraw_) {
        requestRedraw_();
      }
      return;
    }
    glyphAtlas_->flushUploads(cmdBuf_);

    id<MTLTexture> renderTargetTexture = drawable_.texture;
    std::uint32_t renderSampleCount = 1;
    // Only use 4x MSAA on frames containing triangulated paths; rects/lines/images/glyphs are
    // already analytically antialiased in the fragment shader.
    if (frameSampleCount_ > 1 && !frame_.pathOps.empty()) {
      if (id<MTLTexture> msaaTexture = ensureLiveFrameMsaaTexture(drawable_.texture)) {
        renderTargetTexture = msaaTexture;
        renderSampleCount = frameSampleCount_;
      }
    }

    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = renderTargetTexture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor =
        MTLClearColorMake(clearColor_.r, clearColor_.g, clearColor_.b, clearColor_.a);
    if (renderSampleCount > 1) {
      pass.colorAttachments[0].resolveTexture = drawable_.texture;
      pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    } else {
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    }

    id<MTLRenderCommandEncoder> enc = [cmdBuf_ renderCommandEncoderWithDescriptor:pass];
    if (enc) {
      MTLViewport vp = {0, 0, frameDrawableSize_.width, frameDrawableSize_.height, 0.0, 1.0};
      [enc setViewport:vp];
      encodeRecorderOps(frame_, enc, frameDrawableW_, frameDrawableH_, frameDrawablePixelsW_,
                        frameDrawablePixelsH_, nil, nil, renderSampleCount);
      [enc endEncoding];
    }

    if (captureNextFrame_) {
      captureWidth_ = static_cast<std::uint32_t>(frameDrawablePixelsW_);
      captureHeight_ = static_cast<std::uint32_t>(frameDrawablePixelsH_);
      captureBytesPerRow_ = static_cast<NSUInteger>(captureWidth_) * 4U;
      captureBuffer_ = [metal_.device() newBufferWithLength:captureBytesPerRow_ * captureHeight_
                                                    options:MTLResourceStorageModeShared];
      if (captureBuffer_) {
        id<MTLBlitCommandEncoder> blit = [cmdBuf_ blitCommandEncoder];
        [blit copyFromTexture:drawable_.texture
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(captureWidth_, captureHeight_, 1)
                     toBuffer:captureBuffer_
            destinationOffset:0
       destinationBytesPerRow:captureBytesPerRow_
     destinationBytesPerImage:captureBytesPerRow_ * captureHeight_];
        [blit endEncoding];
      }
      captureNextFrame_ = false;
      metal_.layer().framebufferOnly = YES;
    }

    dispatch_semaphore_t sem = frameSem_;
    [cmdBuf_ addCompletedHandler:^(id<MTLCommandBuffer> /*cb*/) {
      dispatch_semaphore_signal(sem);
    }];
    if (syncPresent_) {
      lastSubmittedCmdBuf_ = cmdBuf_;
      [cmdBuf_ commit];
      [cmdBuf_ waitUntilScheduled];
      [drawable_ present];
      syncPresent_ = false;
    } else {
      [cmdBuf_ presentDrawable:drawable_];
      lastSubmittedCmdBuf_ = cmdBuf_;
      [cmdBuf_ commit];
    }

    frame_.clear();
    glyphAtlas_->afterPresent();

    cmdBuf_ = nil;
    drawable_ = nil;
    inFrame_ = false;
    }
  }

  void save() override { pushState(); }

  void restore() override {
    if (stateStack_.size() <= 1) {
      return;
    }
    popState();
  }

  void setTransform(Mat3 const& m) override {
    currentState().transform = m;
    updateClipScissor();
  }

  void transform(Mat3 const& m) override {
    auto& st = currentState();
    auto const adjustRoundedClips = [&](float cornerScale) {
      for (std::uint32_t i = 0; i < st.roundedClipCount; ++i) {
        RoundedClipState& mask = st.roundedClips[i];
        mask.rect = boundsOfTransformedRect(mask.rect, m.inverse());
        mask.corners.topLeft *= cornerScale;
        mask.corners.topRight *= cornerScale;
        mask.corners.bottomRight *= cornerScale;
        mask.corners.bottomLeft *= cornerScale;
        clampRoundRectCornerRadii(mask.rect.width, mask.rect.height, mask.corners);
      }
    };
    if (st.clip.has_value()) {
      st.clip = boundsOfTransformedRect(*st.clip, m.inverse());
    }
    if (st.roundedClipCount > 0) {
      if (m.isTranslationOnly()) {
        adjustRoundedClips(1.f);
      } else {
        float const sx = std::hypot(m.m[0], m.m[1]);
        float const sy = std::hypot(m.m[3], m.m[4]);
        constexpr float eps = 1e-4f;
        if (sx > eps && sy > eps && std::abs(sx - sy) <= eps && std::abs(m.m[1]) <= eps && std::abs(m.m[3]) <= eps) {
          adjustRoundedClips(1.f / sx);
        } else {
          adjustRoundedClips(0.f);
        }
      }
    }
    st.transform = st.transform * m;
    updateClipScissor();
  }

  Mat3 currentTransform() const override { return currentState().transform; }

  void clipRect(Rect rect, CornerRadius const& cornerRadius, bool /*antiAlias*/) override {
    auto& st = currentState();
    Rect effective = rect;
    if (!st.clip.has_value()) {
      st.clip = rect;
    } else {
      effective = intersectRects(*st.clip, rect);
      st.clip = effective;
    }

    if (effective.width <= 0.f || effective.height <= 0.f || cornerRadius.isZero()) {
      updateClipScissor();
      return;
    }

    CornerRadius adjusted = cornerRadius;
    constexpr float eps = 1e-3f;
    bool const clipped =
        std::abs(effective.x - rect.x) > eps || std::abs(effective.y - rect.y) > eps ||
        std::abs(effective.width - rect.width) > eps || std::abs(effective.height - rect.height) > eps;
    if (clipped) {
      adjusted = cornerRadiiAfterAxisAlignedClip(rect, effective, cornerRadius);
    }
    clampRoundRectCornerRadii(effective.width, effective.height, adjusted);
    if (!adjusted.isZero() && st.roundedClipCount < kMetalRoundedClipMaskCapacity) {
      st.roundedClips[st.roundedClipCount++] = RoundedClipState{
          .rect = effective,
          .corners = adjusted,
      };
    }
    updateClipScissor();
  }

  Rect clipBounds() const override {
    if (stateStack_.empty()) {
      return viewportLogicalRect();
    }
    const auto& st = stateStack_.back();
    if (st.clip.has_value()) {
      return *st.clip;
    }
    return viewportLogicalRect();
  }

  bool quickReject(Rect rect) const override {
    if (captureRecorder_) {
      return false;
    }
    if (currentState().clip.has_value()) {
      return !intersects(rect, *currentState().clip);
    }
    Rect const vp = viewportLogicalRect();
    if (vp.width <= 0.f || vp.height <= 0.f) {
      return false;
    }
    Mat3 const& M = currentState().transform;
    Rect const world = M.isTranslationOnly()
                           ? Rect::sharp(rect.x + M.m[6], rect.y + M.m[7], rect.width, rect.height)
                           : boundsOfTransformedRect(rect, M);
    return !intersects(world, vp);
  }

  void setOpacity(float o) override { currentState().opacity = std::clamp(o, 0.f, 1.f); }

  float opacity() const override { return currentState().opacity; }

  void setBlendMode(BlendMode mode) override { currentState().blendMode = mode; }

  BlendMode blendMode() const override { return currentState().blendMode; }

  void drawRect(Rect const& rect, CornerRadius const& cornerRadius, FillStyle const& fs,
                StrokeStyle const& ss, ShadowStyle const& shadow) override {
    if (!inFrame_) {
      return;
    }
    EncodedFillStyle fill = encodeFillStyle(fs);
    Color strokeC{};
    bool hasStroke = false;
    if (!ss.isNone() && ss.solidColor(&strokeC)) {
      hasStroke = true;
    }
    if (!fill.hasFill && !hasStroke && shadow.isNone()) {
      return;
    }
    {
      float pad = hasStroke ? ss.width * 0.5f : 0.f;
      if (!shadow.isNone()) {
        float const shadowExtent =
            shadow.radius + std::max(std::abs(shadow.offset.x), std::abs(shadow.offset.y));
        pad = std::max(pad, shadowExtent);
      }
      Rect const cullRect =
          pad > 0.f ? Rect::sharp(rect.x - pad, rect.y - pad, rect.width + pad * 2.f, rect.height + pad * 2.f)
                    : rect;
      if (quickReject(cullRect)) {
        return;
      }
    }
    const float op = effectiveOpacity();
    Mat3 const& M = currentState().transform;
    CornerRadius crEffective = cornerRadius;
    clampRoundRectCornerRadii(rect.width, rect.height, crEffective);

    float rotationRad = 0.f;
    float transformScale = 1.f;
    Rect mapped{};
    if (M.isTranslationOnly()) {
      mapped = Rect::sharp(rect.x + M.m[6], rect.y + M.m[7], rect.width, rect.height);
      rotationRad = 0.f;
    } else {
      bool const decomposed = tryDecomposeSimilarity(M, &rotationRad, &transformScale);
      if (decomposed) {
        Point const center = M.apply(rect.center());
        float const mappedWidth = rect.width * transformScale;
        float const mappedHeight = rect.height * transformScale;
        mapped = Rect::sharp(center.x - mappedWidth * 0.5f, center.y - mappedHeight * 0.5f,
                             mappedWidth, mappedHeight);
      } else {
        mapped = boundsOfTransformedRect(rect, M);
        transformScale = averageLinearScale(M);
        rotationRad = 0.f;
      }
    }
    const float s = dpiScale_ * transformScale;
    CornerRadius cr{};
    cr.topLeft = crEffective.topLeft * s;
    cr.topRight = crEffective.topRight * s;
    cr.bottomRight = crEffective.bottomRight * s;
    cr.bottomLeft = crEffective.bottomLeft * s;
    Rect device = Rect::sharp(mapped.x * dpiScaleX_, mapped.y * dpiScaleY_, mapped.width * dpiScaleX_,
                              mapped.height * dpiScaleY_);
    Color shadowC{};
    float shadowOx = 0.f;
    float shadowOy = 0.f;
    float shadowR = 0.f;
    if (!shadow.isNone()) {
      shadowC = shadow.color;
      shadowOx = shadow.offset.x * dpiScaleX_ * transformScale;
      shadowOy = shadow.offset.y * dpiScaleY_ * transformScale;
      shadowR = shadow.radius * s;
    }
    emitRect(device, cr, fill, hasStroke ? strokeC : Color{0, 0, 0, 0},
             hasStroke ? ss.width * s : 0.f, op, rotationRad, shadowC, shadowOx, shadowOy, shadowR);
  }

  void drawLine(Point a, Point b, StrokeStyle const& ss) override {
    if (!inFrame_) {
      return;
    }
    Color stroke{};
    if (!ss.solidColor(&stroke)) {
      return;
    }
    const float paintOpacity = effectiveOpacity();
    const float pad = std::max(ss.width * 2.f, 4.f);
    if (currentState().clip.has_value()) {
      const float minX = std::min(a.x, b.x) - pad;
      const float maxX = std::max(a.x, b.x) + pad;
      const float minY = std::min(a.y, b.y) - pad;
      const float maxY = std::max(a.y, b.y) + pad;
      Rect const lineBoundsLocal = Rect::sharp(minX, minY, maxX - minX, maxY - minY);
      if (!intersects(lineBoundsLocal, *currentState().clip)) {
        return;
      }
    }
    Point ta{};
    Point tb{};
    if (currentState().transform.isTranslationOnly()) {
      ta = Point{a.x + currentState().transform.m[6], a.y + currentState().transform.m[7]};
      tb = Point{b.x + currentState().transform.m[6], b.y + currentState().transform.m[7]};
    } else {
      ta = currentState().transform.apply(a);
      tb = currentState().transform.apply(b);
    }
    const float dx = tb.x - ta.x;
    const float dy = tb.y - ta.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    // Reject only true degenerates. A threshold like 1e-4f dropped vertical carets when
    // `line.bottom - line.top` was tiny-but-positive (Core Text / float noise) or subpixel after transform.
    if (!std::isfinite(len) || len <= 0.f) {
      return;
    }
    const float w = len + pad * 2.f;
    const float h = ss.width + pad * 2.f;
    const float cx = (ta.x + tb.x) * 0.5f;
    const float cy = (ta.y + tb.y) * 0.5f;
    Rect const lineBounds = Rect::sharp(cx - w * 0.5f, cy - h * 0.5f, w, h);

    MetalRectOp op{};
    op.isLine = true;
    op.inst.rect = simd_make_float4(lineBounds.x * dpiScaleX_, lineBounds.y * dpiScaleY_,
                                    lineBounds.width * dpiScaleX_, lineBounds.height * dpiScaleY_);
    const float inv = 1.f / len;
    const float lenDevice = std::hypot(dx * dpiScaleX_, dy * dpiScaleY_);
    op.inst.corners = simd_make_float4(dx * inv, dy * inv, lenDevice * 0.5f, 0.f);
    op.inst.fillColor = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.inst.strokeColor = toSimd4(stroke);
    op.inst.strokeOpacityRotType =
        simd_make_float4(ss.width * dpiScale_, paintOpacity, 0.f, 0.f);
    op.inst.shadowColor = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.inst.shadowGeom = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.blendMode = currentState().blendMode;
    pushRectOp(std::move(op));
  }

  void drawPath(Path const& path, FillStyle const& fs, StrokeStyle const& ss,
                ShadowStyle const& shadow) override {
    if (!inFrame_ || path.isEmpty()) {
      return;
    }
    MetalFrameRecorder& recorder = activeRecorder();

    if (path.commandCount() == 1) {
      Path::CommandView cv = path.command(0);
      if (cv.type == Path::CommandType::Rect && cv.dataCount >= 8) {
        const float* d = cv.data;
        Rect r{d[0], d[1], d[2], d[3]};
        CornerRadius cr{d[4], d[5], d[6], d[7]};
        drawRect(r, cr, fs, ss, shadow);
        return;
      }
      const bool circlePrim = cv.type == Path::CommandType::Circle && cv.dataCount >= 3;
      const bool circularEllipsePrim =
          cv.type == Path::CommandType::Ellipse && cv.dataCount >= 4 &&
          std::abs(cv.data[2] - cv.data[3]) <= 1e-4f;
      if ((circlePrim || circularEllipsePrim) && !fs.isNone()) {
        float const rad = cv.data[2];
        Rect r{cv.data[0] - rad, cv.data[1] - rad, rad * 2.f, rad * 2.f};
        drawRect(r, CornerRadius::pill(r), fs, ss, shadow);
        return;
      }
    }

    // Round stroke on open polylines: `drawLine` uses the capsule SDF (same rounded look as clock
    // hands). CPU path-mesh stroke expansion is a separate pipeline and does not match that shader.
    if (fs.isNone() && ss.cap == StrokeCap::Round && ss.join == StrokeJoin::Round && pathIsMoveLineOnlyStroke(path)) {
      Color sc{};
      if (ss.solidColor(&sc)) {
        auto subpaths = PathFlattener::flattenSubpaths(path);
        std::size_t const nOpsBefore = recorder.opOrder.size();
        for (auto const& sp : subpaths) {
          if (sp.size() < 2) {
            continue;
          }
          for (size_t i = 0; i + 1 < sp.size(); ++i) {
            drawLine(sp[i], sp[i + 1], ss);
          }
        }
        if (recorder.opOrder.size() > nOpsBefore) {
          return;
        }
      }
    }

    // Mesh path: draw translated fill as drop shadow (no SDF blur; matches rect shadow intent via offset).
    if (!shadow.isNone()) {
      Color fillProbe{};
      if (!fs.isNone() && representativeFillColor(fs, &fillProbe)) {
        (void)fillProbe;
        save();
        translate(shadow.offset.x, shadow.offset.y);
        appendPathMesh(path, FillStyle::solid(shadow.color), StrokeStyle::none());
        restore();
      }
    }

    appendPathMesh(path, fs, ss);
  }

  void drawImage(Image const& image, Rect const& src, Rect const& dst, CornerRadius const& corners,
                 float opacity) override {
    if (!inFrame_) {
      return;
    }
    MetalImage const* mh = tryMetalImage(image);
    if (!mh || !mh->texture()) {
      return;
    }
    Size const sz = image.size();
    if (sz.width <= 0.f || sz.height <= 0.f) {
      return;
    }
    if (src.width <= 0.f || src.height <= 0.f || dst.width <= 0.f || dst.height <= 0.f) {
      return;
    }
    if (quickReject(dst)) {
      return;
    }
    Mat3 const& M = currentState().transform;
    if (currentState().clip.has_value()) {
      Rect const inter = intersectRects(dst, *currentState().clip);
      if (inter.width <= 0.f || inter.height <= 0.f) {
        return;
      }
    }

    float rotationRad = 0.f;
    float transformScale = 1.f;
    Rect mapped{};
    if (M.isTranslationOnly()) {
      mapped = Rect::sharp(dst.x + M.m[6], dst.y + M.m[7], dst.width, dst.height);
    } else if (tryDecomposeSimilarity(M, &rotationRad, &transformScale)) {
      Point const center = M.apply(dst.center());
      float const mappedWidth = dst.width * transformScale;
      float const mappedHeight = dst.height * transformScale;
      mapped = Rect::sharp(center.x - mappedWidth * 0.5f, center.y - mappedHeight * 0.5f,
                           mappedWidth, mappedHeight);
    } else {
      mapped = boundsOfTransformedRect(dst, M);
      transformScale = averageLinearScale(M);
    }

    const float s = dpiScale_ * transformScale;
    CornerRadius crEffective = corners;
    clampRoundRectCornerRadii(dst.width, dst.height, crEffective);
    CornerRadius cr{};
    cr.topLeft = crEffective.topLeft * s;
    cr.topRight = crEffective.topRight * s;
    cr.bottomRight = crEffective.bottomRight * s;
    cr.bottomLeft = crEffective.bottomLeft * s;
    Rect device = Rect::sharp(mapped.x * dpiScaleX_, mapped.y * dpiScaleY_, mapped.width * dpiScaleX_,
                              mapped.height * dpiScaleY_);

    const float op = effectiveOpacity() * opacity;
    float const iw = sz.width;
    float const ih = sz.height;
    float const u0 = src.x / iw;
    float const v0 = src.y / ih;
    float const u1 = (src.x + src.width) / iw;
    float const v1 = (src.y + src.height) / ih;

    emitImage(mh->texture(), device, cr, simd_make_float4(u0, v0, u1, v1), simd_make_float2(0.f, 0.f), 0.f, op,
              rotationRad, false, image.premultipliedAlpha());
  }

  void drawImageTiled(Image const& image, Rect const& dst, CornerRadius const& corners, float opacity) override {
    if (!inFrame_) {
      return;
    }
    MetalImage const* mh = tryMetalImage(image);
    if (!mh || !mh->texture()) {
      return;
    }
    Size const sz = image.size();
    if (sz.width <= 0.f || sz.height <= 0.f) {
      return;
    }
    if (dst.width <= 0.f || dst.height <= 0.f) {
      return;
    }
    if (quickReject(dst)) {
      return;
    }
    Mat3 const& M = currentState().transform;
    if (currentState().clip.has_value()) {
      Rect const inter = intersectRects(dst, *currentState().clip);
      if (inter.width <= 0.f || inter.height <= 0.f) {
        return;
      }
    }

    float rotationRad = 0.f;
    float transformScale = 1.f;
    Rect mapped{};
    if (M.isTranslationOnly()) {
      mapped = Rect::sharp(dst.x + M.m[6], dst.y + M.m[7], dst.width, dst.height);
    } else if (tryDecomposeSimilarity(M, &rotationRad, &transformScale)) {
      Point const center = M.apply(dst.center());
      float const mappedWidth = dst.width * transformScale;
      float const mappedHeight = dst.height * transformScale;
      mapped = Rect::sharp(center.x - mappedWidth * 0.5f, center.y - mappedHeight * 0.5f,
                           mappedWidth, mappedHeight);
    } else {
      mapped = boundsOfTransformedRect(dst, M);
      transformScale = averageLinearScale(M);
    }

    const float s = dpiScale_ * transformScale;
    CornerRadius crEffective = corners;
    clampRoundRectCornerRadii(dst.width, dst.height, crEffective);
    CornerRadius cr{};
    cr.topLeft = crEffective.topLeft * s;
    cr.topRight = crEffective.topRight * s;
    cr.bottomRight = crEffective.bottomRight * s;
    cr.bottomLeft = crEffective.bottomLeft * s;
    Rect device = Rect::sharp(mapped.x * dpiScaleX_, mapped.y * dpiScaleY_, mapped.width * dpiScaleX_,
                              mapped.height * dpiScaleY_);

    const float op = effectiveOpacity() * opacity;
    float const tileWDevice = std::max(1e-4f, sz.width * dpiScaleX_ * transformScale);
    float const tileHDevice = std::max(1e-4f, sz.height * dpiScaleY_ * transformScale);
    vector_float2 const texInv = simd_make_float2(1.f / tileWDevice, 1.f / tileHDevice);
    emitImage(mh->texture(), device, cr, simd_make_float4(0.f, 0.f, 0.f, 0.f), texInv, 1.f, op, rotationRad, true,
              image.premultipliedAlpha());
  }

  void drawTextLayout(TextLayout const& layout, Point origin) override {
    if (!inFrame_) {
      return;
    }
    MetalFrameRecorder& recorder = activeRecorder();

    Mat3 const& M = currentState().transform;
    BlendMode const blend = currentState().blendMode;
    float const op = effectiveOpacity();

    std::size_t totalGlyphs = 0;
    for (auto const& placed : layout.runs) {
      totalGlyphs += std::min(placed.run.glyphIds.size(), placed.run.positions.size());
    }
    std::uint32_t const glyphStart = recorder.glyphVertexCount;
    std::uint32_t const ownedGlyphStart = static_cast<std::uint32_t>(recorder.glyphVerts.size());
    std::size_t const glyphVertsCapacity = recorder.glyphVerts.capacity();
    if (totalGlyphs > 0 && recorder.glyphVerts.size() + totalGlyphs * 6 > recorder.glyphVerts.capacity()) {
      recorder.glyphVerts.reserve(std::max(recorder.glyphVerts.capacity() * 2,
                                           recorder.glyphVerts.size() + totalGlyphs * 6));
    }

    bool emittedBackgrounds = false;
    bool const translationOnly = M.isTranslationOnly();
    float const tx = M.m[6];
    float const ty = M.m[7];
    float boundsMinX = std::numeric_limits<float>::infinity();
    float boundsMinY = std::numeric_limits<float>::infinity();
    float boundsMaxX = -std::numeric_limits<float>::infinity();
    float boundsMaxY = -std::numeric_limits<float>::infinity();
    for (int attempt = 0; attempt < 4; ++attempt) {
      std::uint64_t const startGen = glyphAtlas_->generation();
      float const aw = static_cast<float>(glyphAtlas_->atlasPixelWidth());
      float const ah = static_cast<float>(glyphAtlas_->atlasPixelHeight());
      if (aw < 1.f || ah < 1.f) {
        return;
      }
      float const invAw = 1.f / aw;
      float const invAh = 1.f / ah;
      float const invDpiX = 1.f / dpiScaleX_;
      float const invDpiY = 1.f / dpiScaleY_;
      recorder.glyphVerts.resize(ownedGlyphStart);
      boundsMinX = std::numeric_limits<float>::infinity();
      boundsMinY = std::numeric_limits<float>::infinity();
      boundsMaxX = -std::numeric_limits<float>::infinity();
      boundsMaxY = -std::numeric_limits<float>::infinity();

      bool atlasGrew = false;
      for (auto const& placed : layout.runs) {
        TextRun const& text = placed.run;
        float const baselineY = origin.y + placed.origin.y;
        float const x = origin.x + placed.origin.x;

        if (!emittedBackgrounds && text.backgroundColor.has_value() && text.width > 0.f) {
          drawRect(Rect{x, baselineY - text.ascent, text.width, text.ascent + text.descent}, CornerRadius{},
                   FillStyle::solid(*text.backgroundColor), StrokeStyle::none(), ShadowStyle::none());
        }

        if (text.glyphIds.empty()) {
          continue;
        }

        float const effectiveAlpha = text.color.a * op;
        vector_float4 const premul = simd_make_float4(text.color.r * effectiveAlpha,
                                                      text.color.g * effectiveAlpha,
                                                      text.color.b * effectiveAlpha,
                                                      effectiveAlpha);

        float const physicalFontSize = text.fontSize * dpiScaleX_;
        unsigned const q = static_cast<unsigned>(physicalFontSize * 4.f);
        std::uint16_t const sizeKey = static_cast<std::uint16_t>(std::min(65535u, q));

        std::size_t const glyphCount = std::min(text.glyphIds.size(), text.positions.size());
        for (std::size_t i = 0; i < glyphCount; ++i) {
          GlyphKey key{};
          key.fontId = text.fontId;
          key.glyphId = text.glyphIds[i];
          key.size = sizeKey;

          AtlasEntry const& entry = glyphAtlas_->getOrUpload(key);
          if (glyphAtlas_->generation() != startGen) {
            atlasGrew = true;
          }
          if (atlasGrew || entry.width == 0 || entry.height == 0) {
            continue;
          }

          float const u0 = static_cast<float>(entry.u) * invAw;
          float const u1 = static_cast<float>(entry.u + entry.width) * invAw;
          float const vLo = static_cast<float>(entry.v) * invAh;
          float const vHi = static_cast<float>(entry.v + entry.height) * invAh;

          if (translationOnly) {
            float const x0 = (x + text.positions[i].x + tx) * dpiScaleX_ - entry.bearing.x;
            float const y0 = (baselineY + text.positions[i].y + ty) * dpiScaleY_ - entry.bearing.y;
            float const x1 = x0 + static_cast<float>(entry.width);
            float const y1 = y0 + static_cast<float>(entry.height);
            if (x0 < boundsMinX) boundsMinX = x0;
            if (x1 > boundsMaxX) boundsMaxX = x1;
            if (y0 < boundsMinY) boundsMinY = y0;
            if (y1 > boundsMaxY) boundsMaxY = y1;
            vector_float2 const uv0 = simd_make_float2(u0, vLo);
            vector_float2 const uv1 = simd_make_float2(u1, vLo);
            vector_float2 const uv2 = simd_make_float2(u0, vHi);
            vector_float2 const uv3 = simd_make_float2(u1, vHi);
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x0, y0), uv0, premul});
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x1, y0), uv1, premul});
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x0, y1), uv2, premul});
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x1, y0), uv1, premul});
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x1, y1), uv3, premul});
            recorder.glyphVerts.push_back(MetalGlyphVertex{simd_make_float2(x0, y1), uv2, premul});
          } else {
            Point const ink = {x + text.positions[i].x, baselineY + text.positions[i].y};
            Point const tl = {ink.x - entry.bearing.x * invDpiX, ink.y - entry.bearing.y * invDpiY};
            float const gw = static_cast<float>(entry.width) * invDpiX;
            float const gh = static_cast<float>(entry.height) * invDpiY;
            appendGlyphQuad(recorder.glyphVerts, M, dpiScaleX_, dpiScaleY_, tl, gw, gh, u0, vLo, u1, vHi, premul);
          }
        }
      }
      emittedBackgrounds = true;
      if (!atlasGrew) {
        break;
      }
    }
    recordVectorCapacityIncrease(glyphVertsCapacity, recorder.glyphVerts);

    std::uint32_t const vertCount = static_cast<std::uint32_t>(recorder.glyphVerts.size()) - ownedGlyphStart;
    if (vertCount > 0) {
      recorder.glyphAtlasGeneration = glyphAtlas_->generation();
      recorder.glyphVertexCount += vertCount;
      MetalGlyphOp op{};
      op.glyphStart = glyphStart;
      op.glyphVertexCount = vertCount;
      op.ownedVertexStart = ownedGlyphStart;
      op.blendMode = blend;
      if (translationOnly) {
        op.boundsMinX = boundsMinX;
        op.boundsMinY = boundsMinY;
        op.boundsMaxX = boundsMaxX;
        op.boundsMaxY = boundsMaxY;
      } else {
        computeGlyphOpBounds(op, recorder.glyphVerts, ownedGlyphStart, vertCount);
      }
      pushGlyphOp(std::move(op));
    }
  }

  void* gpuDevice() const override { return (__bridge void*)metal_.device(); }

private:
  struct RoundedClipState {
    Rect rect{};
    CornerRadius corners{};
  };

  struct GpuState {
    Mat3 transform = Mat3::identity();
    float opacity = 1.f;
    BlendMode blendMode = BlendMode::Normal;
    std::optional<Rect> clip;
    std::array<RoundedClipState, kMetalRoundedClipMaskCapacity> roundedClips{};
    std::uint32_t roundedClipCount = 0;
  };

  TextSystem& textSystem_;
  std::unique_ptr<GlyphAtlas> glyphAtlas_;
  MetalDeviceResources metal_;
  unsigned int windowHandle_{0};
  std::function<void()> requestRedraw_;
  MetalRenderTargetSpec targetSpec_{};
  bool targetMode_{false};

  dispatch_semaphore_t frameSem_{nullptr};
  id<MTLCommandBuffer> cmdBuf_{nil};
  id<MTLCommandBuffer> lastSubmittedCmdBuf_{nil};
  id<CAMetalDrawable> drawable_{nil};
  id<MTLTexture> liveFrameMsaaTexture_{nil};
  id<MTLBuffer> captureBuffer_{nil};
  NSUInteger captureBytesPerRow_{0};
  std::uint32_t captureWidth_{0};
  std::uint32_t captureHeight_{0};
  bool captureNextFrame_{false};
  bool inFrame_{false};
  bool syncPresent_{false};
  bool suppressAtlasGrow_{false};
  std::uint32_t frameSampleCount_{1};
  id<MTLSharedEvent> renderTargetCompletionEvent_{nil};
  std::uint64_t renderTargetCompletionValue_{0};

  Color clearColor_{0.f, 0.f, 0.f, 1.f};
  int logicalW_{0};
  int logicalH_{0};
  float dpiScaleX_{1.f};
  float dpiScaleY_{1.f};
  float dpiScale_{1.f};
  CGSize frameDrawableSize_{};
  float frameDrawableW_{0.f};
  float frameDrawableH_{0.f};
  NSUInteger frameDrawablePixelsW_{0};
  NSUInteger frameDrawablePixelsH_{0};

  MetalFrameRecorder frame_;
  MetalFrameRecorder* captureRecorder_{nullptr};
  MetalBatchScratch batchScratch_;
  PathTessellationCache pathCache_;
  std::vector<GpuState> stateStack_;

  MTLScissorRect clipScissor_{};
  bool clipScissorValid_{false};
  MetalRoundedClipStack clipRoundedStack_{};

  GpuState& currentState() { return stateStack_.back(); }
  GpuState const& currentState() const { return stateStack_.back(); }
  MetalFrameRecorder& activeRecorder() { return captureRecorder_ ? *captureRecorder_ : frame_; }
  MetalFrameRecorder const& activeRecorder() const { return captureRecorder_ ? *captureRecorder_ : frame_; }

  PathTessellationCacheKey pathMeshCacheKey(Path const& path, FillStyle const& fill,
                                            StrokeStyle const& stroke) const {
    // Metal's path vertex shader applies viewport & translation via DrawUniforms,
    // so cached tessellated meshes are viewport-independent and survive window resizes.
    return PathTessellationCacheKey{
        .pathHash = path.contentHash(),
        .styleHash = pathTessellationStyleHash(fill, stroke, currentState().transform, effectiveOpacity(),
                                               pathTessellationScaleHash(dpiScaleX_, dpiScaleY_)),
        .viewportW = 0,
        .viewportH = 0,
    };
  }

  bool appendCachedPathMesh(MetalFrameRecorder& recorder, std::vector<PathVertex> const& vertices) {
    if (vertices.empty()) {
      return false;
    }
    std::uint32_t const firstVertex = static_cast<std::uint32_t>(recorder.pathVerts.size());
    std::size_t const vertexCapacity = recorder.pathVerts.capacity();
    recorder.pathVerts.insert(recorder.pathVerts.end(), vertices.begin(), vertices.end());
    recordVectorCapacityIncrease(vertexCapacity, recorder.pathVerts);

    MetalPathOp op{};
    op.pathStart = firstVertex;
    op.pathCount = static_cast<std::uint32_t>(vertices.size());
    op.blendMode = currentState().blendMode;
    computePathOpBounds(op, recorder.pathVerts);
    tagOpWithClip(op, clipScissorValid_, clipScissor_, internRoundedClip(recorder, clipRoundedStack_));

    std::size_t const orderCapacity = recorder.opOrder.capacity();
    std::size_t const pathOpCapacity = recorder.pathOps.capacity();
    recorder.opOrder.push_back(MetalOpRef{
        .kind = MetalOpRef::Path,
        .index = static_cast<std::uint32_t>(recorder.pathOps.size()),
    });
    recorder.pathOps.push_back(op);
    recordVectorCapacityIncrease(orderCapacity, recorder.opOrder);
    recordVectorCapacityIncrease(pathOpCapacity, recorder.pathOps);
    return true;
  }

  bool appendPathMesh(Path const& path, FillStyle const& fill, StrokeStyle const& stroke) {
    if (frameDrawableW_ < 1.f || frameDrawableH_ < 1.f) {
      return false;
    }
    MetalFrameRecorder& recorder = activeRecorder();
    PathTessellationCacheKey const cacheKey = pathMeshCacheKey(path, fill, stroke);
    if (auto const* cached = pathCache_.find(cacheKey)) {
      return appendCachedPathMesh(recorder, *cached);
    }

    std::size_t const pathBegin = recorder.pathVerts.size();
    std::size_t const nOpsBefore = recorder.pathOps.size();
    metalPathRasterizeToMesh(path, fill, stroke, currentState().transform, dpiScaleX_, dpiScaleY_,
                             effectiveOpacity(), recorder.pathVerts,
                             recorder.pathOps, recorder.opOrder, currentState().blendMode);
    if (recorder.pathOps.size() <= nOpsBefore) {
      return false;
    }
    computePathOpBounds(recorder.pathOps.back(), recorder.pathVerts);
    tagOpWithClip(recorder.pathOps.back(), clipScissorValid_, clipScissor_,
                  internRoundedClip(recorder, clipRoundedStack_));
    pathCache_.insert(cacheKey, PathTessellationCache::VertexList(recorder.pathVerts.begin() + pathBegin,
                                                                  recorder.pathVerts.end()));
    return true;
  }

  static id<MTLTexture> textureFromSpec(MetalRenderTargetSpec const& spec) {
    return (__bridge id<MTLTexture>)spec.texture;
  }

  static id<MTLDevice> targetDevice(MetalRenderTargetSpec const& spec) {
    id<MTLTexture> texture = textureFromSpec(spec);
    return texture && texture.device ? texture.device : MTLCreateSystemDefaultDevice();
  }

  static MTLPixelFormat targetPixelFormat(MetalRenderTargetSpec const& spec) {
    if (spec.format != 0) {
      return static_cast<MTLPixelFormat>(spec.format);
    }
    id<MTLTexture> texture = textureFromSpec(spec);
    return texture ? texture.pixelFormat : MTLPixelFormatBGRA8Unorm;
  }

  id<MTLTexture> targetTexture() const {
    return (__bridge id<MTLTexture>)targetSpec_.texture;
  }

  id<MTLCommandBuffer> targetCommandBuffer() const {
    return (__bridge id<MTLCommandBuffer>)targetSpec_.commandBuffer;
  }

  id<MTLSharedEvent> targetSharedEvent() const {
    return (__bridge id<MTLSharedEvent>)targetSpec_.sharedEvent;
  }

  bool acquireDrawableForFrame() {
    auto const startedAt =
        debug::perf::enabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    drawable_ = [metal_.layer() nextDrawable];
    if (debug::perf::enabled()) {
      auto const elapsed = std::chrono::steady_clock::now() - startedAt;
      debug::perf::recordDuration(debug::perf::TimedMetric::CanvasDrawableWait,
                                  std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed));
    }
    return drawable_ != nil;
  }

  id<MTLSharedEvent> internalRenderTargetCompletionEvent() {
    if (@available(macOS 10.14, *)) {
      if (!renderTargetCompletionEvent_) {
        renderTargetCompletionEvent_ = [metal_.device() newSharedEvent];
      }
      return renderTargetCompletionEvent_;
    }
    return nil;
  }

  bool waitForSharedEvent(id<MTLSharedEvent> event, std::uint64_t value) {
    if (!event) {
      return false;
    }
    if (@available(macOS 10.14, *)) {
      return [event waitUntilSignaledValue:value timeoutMS:UINT64_MAX] == YES;
    }
    return false;
  }

  id<MTLTexture> ensureLiveFrameMsaaTexture(id<MTLTexture> resolveTexture) {
    if (frameSampleCount_ <= 1 || !resolveTexture) {
      return nil;
    }
    if (liveFrameMsaaTexture_ && liveFrameMsaaTexture_.width == resolveTexture.width &&
        liveFrameMsaaTexture_.height == resolveTexture.height &&
        liveFrameMsaaTexture_.pixelFormat == resolveTexture.pixelFormat &&
        liveFrameMsaaTexture_.sampleCount == frameSampleCount_) {
      return liveFrameMsaaTexture_;
    }

    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:resolveTexture.pixelFormat
                                                           width:resolveTexture.width
                                                          height:resolveTexture.height
                                                       mipmapped:NO];
    desc.textureType = MTLTextureType2DMultisample;
    desc.sampleCount = frameSampleCount_;
    if (@available(macOS 11.0, *)) {
      desc.storageMode = [metal_.device() supportsFamily:MTLGPUFamilyApple1]
                             ? MTLStorageModeMemoryless
                             : MTLStorageModePrivate;
    } else {
      desc.storageMode = MTLStorageModePrivate;
    }
    desc.usage = MTLTextureUsageRenderTarget;
    liveFrameMsaaTexture_ = [metal_.device() newTextureWithDescriptor:desc];
    return liveFrameMsaaTexture_;
  }

  bool recordedGlyphAtlasCurrent(MetalFrameRecorder const& recorded,
                                 MetalRecorderSlice const& slice) const {
    if (slice.glyphVertexCount == 0 && slice.glyphOpCount == 0) {
      return true;
    }
    return recorded.glyphAtlasGeneration == glyphAtlas_->generation();
  }

  void pushState() { stateStack_.push_back(stateStack_.empty() ? GpuState{} : stateStack_.back()); }

  void popState() {
    stateStack_.pop_back();
    updateClipScissor();
  }

  float effectiveOpacity() const { return currentState().opacity; }

  void refreshFrameDrawableMetrics() {
    CGSize const ds = metal_.layer().drawableSize;
    frameDrawableSize_ = ds;
    frameDrawableW_ = static_cast<float>(ds.width);
    frameDrawableH_ = static_cast<float>(ds.height);
    frameDrawablePixelsW_ = static_cast<NSUInteger>(ds.width);
    frameDrawablePixelsH_ = static_cast<NSUInteger>(ds.height);
  }

  void refreshTargetFrameMetrics() {
    id<MTLTexture> texture = targetTexture();
    NSUInteger const pixelW = targetSpec_.width > 0 ? static_cast<NSUInteger>(targetSpec_.width)
                                                    : (texture ? texture.width : 0);
    NSUInteger const pixelH = targetSpec_.height > 0 ? static_cast<NSUInteger>(targetSpec_.height)
                                                     : (texture ? texture.height : 0);
    frameDrawableSize_ = CGSizeMake(static_cast<CGFloat>(pixelW), static_cast<CGFloat>(pixelH));
    frameDrawableW_ = static_cast<float>(pixelW);
    frameDrawableH_ = static_cast<float>(pixelH);
    frameDrawablePixelsW_ = pixelW;
    frameDrawablePixelsH_ = pixelH;
    if (logicalW_ <= 0) {
      logicalW_ = static_cast<int>(std::ceil(static_cast<float>(pixelW) / std::max(dpiScaleX_, 0.01f)));
    }
    if (logicalH_ <= 0) {
      logicalH_ = static_cast<int>(std::ceil(static_cast<float>(pixelH) / std::max(dpiScaleY_, 0.01f)));
    }
  }

  Rect viewportLogicalRect() const {
    if (logicalW_ > 0 && logicalH_ > 0) {
      return Rect::sharp(0, 0, static_cast<float>(logicalW_), static_cast<float>(logicalH_));
    }
    CGSize ds = inFrame_ ? frameDrawableSize_ : metal_.layer().drawableSize;
    return Rect::sharp(0, 0, static_cast<float>(ds.width) / dpiScaleX_, static_cast<float>(ds.height) / dpiScaleY_);
  }

  CornerRadius deviceCornerRadii(CornerRadius corners, Mat3 const& transform, Rect const& deviceRect) const {
    float const sx = std::hypot(transform.m[0], transform.m[1]);
    float const sy = std::hypot(transform.m[3], transform.m[4]);
    float scale = 1.f;
    constexpr float eps = 1e-4f;
    if (sx > eps && sy > eps && std::abs(sx - sy) <= 0.01f) {
      scale = 0.5f * (sx + sy);
    }
    corners.topLeft *= dpiScale_ * scale;
    corners.topRight *= dpiScale_ * scale;
    corners.bottomRight *= dpiScale_ * scale;
    corners.bottomLeft *= dpiScale_ * scale;
    clampRoundRectCornerRadii(deviceRect.width, deviceRect.height, corners);
    return corners;
  }

  void updateRoundedClipStack() {
    clipRoundedStack_ = {};
    GpuState const& st = currentState();
    if (st.roundedClipCount == 0) {
      return;
    }
    Mat3 const& M = st.transform;
    for (std::uint32_t i = 0; i < st.roundedClipCount && i < kMetalRoundedClipMaskCapacity; ++i) {
      RoundedClipState const& mask = st.roundedClips[i];
      Rect const world = boundsOfTransformedRect(mask.rect, M);
      Rect const device = Rect::sharp(world.x * dpiScaleX_, world.y * dpiScaleY_, world.width * dpiScaleX_,
                                      world.height * dpiScaleY_);
      if (device.width <= 0.f || device.height <= 0.f) {
        continue;
      }
      CornerRadius const deviceCorners = deviceCornerRadii(mask.corners, M, device);
      std::uint32_t const slot = static_cast<std::uint32_t>(clipRoundedStack_.header.x);
      clipRoundedStack_.entries[slot * 2] = simd_make_float4(device.x, device.y, device.width, device.height);
      clipRoundedStack_.entries[slot * 2 + 1] = cornersToSimd(deviceCorners);
      clipRoundedStack_.header.x = static_cast<float>(slot + 1);
    }
  }

  void updateClipScissor() {
    updateRoundedClipStack();
    if (!currentState().clip.has_value()) {
      clipScissorValid_ = false;
      return;
    }
    Mat3 const& M = currentState().transform;
    Rect const world = boundsOfTransformedRect(*currentState().clip, M);
    float const minX = world.x * dpiScaleX_;
    float const minY = world.y * dpiScaleY_;
    float const maxX = (world.x + world.width) * dpiScaleX_;
    float const maxY = (world.y + world.height) * dpiScaleY_;
    NSUInteger const dw = inFrame_ ? frameDrawablePixelsW_ : static_cast<NSUInteger>(metal_.layer().drawableSize.width);
    NSUInteger const dh = inFrame_ ? frameDrawablePixelsH_ : static_cast<NSUInteger>(metal_.layer().drawableSize.height);
    float const clampedMinX = std::clamp(minX, 0.f, static_cast<float>(dw));
    float const clampedMinY = std::clamp(minY, 0.f, static_cast<float>(dh));
    float const clampedMaxX = std::clamp(maxX, 0.f, static_cast<float>(dw));
    float const clampedMaxY = std::clamp(maxY, 0.f, static_cast<float>(dh));

    // Expand to the covered pixel envelope instead of truncating. This avoids
    // thin or partially clipped primitives blinking out when their visible
    // extent is subpixel but still non-zero in logical space.
    NSUInteger const x0 = static_cast<NSUInteger>(std::floor(clampedMinX));
    NSUInteger const y0 = static_cast<NSUInteger>(std::floor(clampedMinY));
    NSUInteger const x1 = static_cast<NSUInteger>(std::ceil(clampedMaxX));
    NSUInteger const y1 = static_cast<NSUInteger>(std::ceil(clampedMaxY));
    clipScissor_.x = std::min(x0, dw);
    clipScissor_.y = std::min(y0, dh);
    clipScissor_.width = x1 > clipScissor_.x ? std::min(x1 - clipScissor_.x, dw - clipScissor_.x) : 0;
    clipScissor_.height = y1 > clipScissor_.y ? std::min(y1 - clipScissor_.y, dh - clipScissor_.y) : 0;
    clipScissorValid_ = clipScissor_.width > 0 && clipScissor_.height > 0;
  }

  void pushRectOp(MetalRectOp&& op) {
    MetalFrameRecorder& recorder = activeRecorder();
    RecorderCapacitySnapshot const capacityBefore = snapshotRecorderCapacity(recorder);
    tagOpWithClip(op, clipScissorValid_, clipScissor_, internRoundedClip(recorder, clipRoundedStack_));
    recorder.opOrder.push_back(MetalOpRef{
        .kind = MetalOpRef::Rect,
        .index = static_cast<std::uint32_t>(recorder.rectOps.size()),
    });
    recorder.rectOps.push_back(std::move(op));
    recordRecorderCapacityIncreases(capacityBefore, recorder);
  }

  void pushImageOp(MetalImageOp&& op) {
    MetalFrameRecorder& recorder = activeRecorder();
    RecorderCapacitySnapshot const capacityBefore = snapshotRecorderCapacity(recorder);
    tagOpWithClip(op, clipScissorValid_, clipScissor_, internRoundedClip(recorder, clipRoundedStack_));
    recorder.opOrder.push_back(MetalOpRef{
        .kind = MetalOpRef::Image,
        .index = static_cast<std::uint32_t>(recorder.imageOps.size()),
    });
    recorder.imageOps.push_back(std::move(op));
    recordRecorderCapacityIncreases(capacityBefore, recorder);
  }

  void pushGlyphOp(MetalGlyphOp&& op) {
    MetalFrameRecorder& recorder = activeRecorder();
    RecorderCapacitySnapshot const capacityBefore = snapshotRecorderCapacity(recorder);
    tagOpWithClip(op, clipScissorValid_, clipScissor_, internRoundedClip(recorder, clipRoundedStack_));
    recorder.opOrder.push_back(MetalOpRef{
        .kind = MetalOpRef::Glyph,
        .index = static_cast<std::uint32_t>(recorder.glyphOps.size()),
    });
    recorder.glyphOps.push_back(std::move(op));
    recordRecorderCapacityIncreases(capacityBefore, recorder);
  }

  void emitRect(Rect const& deviceRect, CornerRadius const& corners, EncodedFillStyle const& fill,
                Color const& strokeColor, float strokeWidth, float opacity, float rotationRad,
                Color const& shadowColor, float shadowOffsetX, float shadowOffsetY, float shadowRadius) {
    MetalRectOp op{};
    op.inst.rect = simd_make_float4(deviceRect.x, deviceRect.y, deviceRect.width, deviceRect.height);
    op.inst.corners = cornersToSimd(corners);
    op.inst.fillColor = toSimd4(fill.fillColor);
    op.inst.strokeColor = toSimd4(strokeColor);
    op.inst.strokeOpacityRotType = simd_make_float4(strokeWidth, opacity, rotationRad, fill.gradientType);
    op.inst.shadowColor = toSimd4(shadowColor);
    op.inst.shadowGeom = simd_make_float4(shadowOffsetX, shadowOffsetY, shadowRadius, fill.gradientStopCount);
    op.inst.gradientColor1 = toSimd4(fill.gradientColor1);
    op.inst.gradientColor2 = toSimd4(fill.gradientColor2);
    op.inst.gradientColor3 = toSimd4(fill.gradientColor3);
    op.inst.gradientStops = fill.gradientStops;
    op.inst.gradientPoints = fill.gradientPoints;
    op.blendMode = currentState().blendMode;
    pushRectOp(std::move(op));
  }

  void emitImage(id<MTLTexture> tex, Rect const& deviceRect, CornerRadius const& corners, vector_float4 const& uvBounds,
                 vector_float2 const& texSizeInv, float imageMode, float opacity, float rotationRad, bool repeat,
                 bool premultipliedAlpha) {
    MetalImageOp op{};
    op.inst.sdf.rect = simd_make_float4(deviceRect.x, deviceRect.y, deviceRect.width, deviceRect.height);
    op.inst.sdf.corners = cornersToSimd(corners);
    op.inst.sdf.fillColor = simd_make_float4(1.f, 1.f, 1.f, 1.f);
    op.inst.sdf.strokeColor = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.inst.sdf.strokeOpacityRotType = simd_make_float4(0.f, opacity, rotationRad, 0.f);
    op.inst.sdf.shadowColor = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.inst.sdf.shadowGeom = simd_make_float4(0.f, 0.f, 0.f, 0.f);
    op.inst.uvBounds = uvBounds;
    op.inst.texSizeInv = texSizeInv;
    op.inst.imageModePad = simd_make_float2(imageMode, premultipliedAlpha ? 1.f : 0.f);
    op.blendMode = currentState().blendMode;
    op.texture = (__bridge_retained void*)tex;
    op.repeatSampler = repeat;
    pushImageOp(std::move(op));
  }

  void uploadRecorder(MetalFrameRecorder& recorder, bool recordPerf = false) {
    batchMetalRecorderOps(recorder, batchScratch_);
    std::uint32_t const uploadedRectInstances = metal_.uploadRectOps(recorder.rectOps, recorder.opOrder);
    std::uint32_t const uploadedImageInstances = metal_.uploadImageOps(recorder.imageOps, recorder.opOrder);
    metal_.uploadPathVertices(recorder.pathVerts);
    std::uint32_t const uploadedGlyphVerts = metal_.uploadGlyphVertices(recorder);
    metal_.reserveDrawStateBuffers(static_cast<std::uint32_t>(recorder.opOrder.size()) + 1u,
                                   static_cast<std::uint32_t>(recorder.roundedClips.size()) + 1u);
    if (recordPerf) {
      debug::perf::recordUploadBytes(debug::perf::RenderCounterKind::Rect,
                                     static_cast<std::uint64_t>(uploadedRectInstances) *
                                         sizeof(MetalRectInstance));
      debug::perf::recordUploadBytes(debug::perf::RenderCounterKind::Image,
                                     static_cast<std::uint64_t>(uploadedImageInstances) *
                                         sizeof(MetalImageInstance));
      debug::perf::recordUploadBytes(debug::perf::RenderCounterKind::Path,
                                     recorder.pathVerts.size() * sizeof(PathVertex));
      debug::perf::recordUploadBytes(debug::perf::RenderCounterKind::Glyph,
                                     static_cast<std::uint64_t>(uploadedGlyphVerts) *
                                         sizeof(MetalGlyphVertex));
    }
  }

  void encodeRecorderOps(MetalFrameRecorder& recorder, id<MTLRenderCommandEncoder> enc,
                         float viewportW, float viewportH,
                         NSUInteger viewportPixelsW, NSUInteger viewportPixelsH,
                         id<MTLBuffer> uniformBufferOverride = nil,
                         id<MTLBuffer> clipBufferOverride = nil,
                         std::uint32_t renderSampleCount = 1,
                         std::size_t orderStart = 0,
                         std::size_t orderEnd = std::numeric_limits<std::size_t>::max(),
                         MetalRecorderEncodeState* encodeState = nullptr) {
    MTLScissorRect const fullScissor = {0, 0, viewportPixelsW, viewportPixelsH};
    MTLScissorRect lastScissor = {0, 0, 0, 0};
    bool haveScissor = false;

    id<MTLBuffer> pathBuf = metal_.pathVertexArenaBuffer();
    id<MTLBuffer> uniformBuf = uniformBufferOverride ? uniformBufferOverride : metal_.drawUniformArenaBuffer();
    id<MTLBuffer> clipBuf = clipBufferOverride ? clipBufferOverride : metal_.roundedClipArenaBuffer();
    auto* uniformDst = uniformBuf ? static_cast<MetalDrawUniforms*>([uniformBuf contents]) : nullptr;
    auto* clipDst = clipBuf ? static_cast<MetalRoundedClipStack*>([clipBuf contents]) : nullptr;
    std::uint32_t uniformIndex = encodeState ? encodeState->uniformIndex : 0;
    std::uint32_t clipIndex = encodeState ? encodeState->clipIndex : 0;

    // Upload the frame's interned rounded-clip table once: slot baseClipSlot = empty clip,
    // slots baseClipSlot + 1..N = recorder.roundedClips[0..N-1].
    std::uint32_t const baseClipSlot = clipIndex;
    if (clipDst) {
      clipDst[baseClipSlot] = MetalRoundedClipStack{};
      if (!recorder.roundedClips.empty()) {
        std::memcpy(clipDst + baseClipSlot + 1, recorder.roundedClips.data(),
                    recorder.roundedClips.size() * sizeof(MetalRoundedClipStack));
      }
      clipIndex = baseClipSlot + 1u + static_cast<std::uint32_t>(recorder.roundedClips.size());
    }

    // Track last bound Metal encoder state to suppress redundant driver calls & PSO map lookups.
    id<MTLRenderPipelineState> lastPSO = nil;
    bool quadBound = false;
    id<MTLTexture> lastFragTex = nil;
    id<MTLSamplerState> lastFragSampler = nil;
    bool haveClipBound = false;
    std::uint16_t lastClipIndex = 0;
    bool haveUniformAt1 = false;
    MetalDrawUniforms lastUniform1{};
    bool haveUniformAt2 = false;
    MetalDrawUniforms lastUniform2{};

    auto bindPSO = [&](id<MTLRenderPipelineState> pso) {
      if (pso != lastPSO) {
        [enc setRenderPipelineState:pso];
        lastPSO = pso;
      }
    };
    auto bindQuad = [&]() {
      if (!quadBound) {
        [enc setVertexBuffer:metal_.quadBuffer() offset:0 atIndex:0];
        quadBound = true;
      }
    };
    auto bindFragTex = [&](id<MTLTexture> tex) {
      if (tex != lastFragTex) {
        [enc setFragmentTexture:tex atIndex:0];
        lastFragTex = tex;
      }
    };
    auto bindFragSampler = [&](id<MTLSamplerState> smpl) {
      if (smpl != lastFragSampler) {
        [enc setFragmentSamplerState:smpl atIndex:0];
        lastFragSampler = smpl;
      }
    };
    auto bindRoundedClip = [&](std::uint16_t idx) {
      if (haveClipBound && lastClipIndex == idx) {
        return;
      }
      NSUInteger const off =
          static_cast<NSUInteger>(baseClipSlot + idx) * sizeof(MetalRoundedClipStack);
      [enc setFragmentBuffer:clipBuf offset:off atIndex:0];
      haveClipBound = true;
      lastClipIndex = idx;
    };
    auto bindUniform = [&](MetalDrawUniforms const& u, NSUInteger bufferIndex) {
      if (bufferIndex == 1 && haveUniformAt1 &&
          lastUniform1.viewport.x == u.viewport.x && lastUniform1.viewport.y == u.viewport.y &&
          lastUniform1.translation.x == u.translation.x && lastUniform1.translation.y == u.translation.y) {
        return;
      }
      if (bufferIndex == 2 && haveUniformAt2 &&
          lastUniform2.viewport.x == u.viewport.x && lastUniform2.viewport.y == u.viewport.y &&
          lastUniform2.translation.x == u.translation.x && lastUniform2.translation.y == u.translation.y) {
        return;
      }
      uniformDst[uniformIndex] = u;
      NSUInteger const off = static_cast<NSUInteger>(uniformIndex) * sizeof(MetalDrawUniforms);
      [enc setVertexBuffer:uniformBuf offset:off atIndex:bufferIndex];
      ++uniformIndex;
      if (bufferIndex == 1) {
        haveUniformAt1 = true;
        lastUniform1 = u;
      } else if (bufferIndex == 2) {
        haveUniformAt2 = true;
        lastUniform2 = u;
      }
    };

    std::size_t const opCount = std::min(orderEnd, recorder.opOrder.size());
    std::size_t i = std::min(orderStart, opCount);
    while (i < opCount) {
      MetalOpRef const ref = recorder.opOrder[i];
      if (ref.kind == MetalOpRef::Rect) {
        MetalRectOp const& op = recorder.rectOps[ref.index];
        std::size_t j = i + 1;
        while (j < opCount) {
          MetalOpRef const nextRef = recorder.opOrder[j];
          if (nextRef.kind != MetalOpRef::Rect) {
            break;
          }
          MetalRectOp const& o2 = recorder.rectOps[nextRef.index];
          MetalOpRef const prevRef = recorder.opOrder[j - 1];
          MetalRectOp const& prev = recorder.rectOps[prevRef.index];
          std::uint32_t const prevInstanceIndex =
              prev.externalInstanceBuffer ? prev.externalInstanceIndex : prev.arenaInstanceIndex;
          std::uint32_t const nextInstanceIndex =
              o2.externalInstanceBuffer ? o2.externalInstanceIndex : o2.arenaInstanceIndex;
          if (o2.externalInstanceBuffer != op.externalInstanceBuffer ||
              o2.isLine != op.isLine || !sameBlendModeForBatch(op.blendMode, o2.blendMode) ||
              !sameScissorForBatch(op, o2) ||
              !sameRoundedClipForBatch(op, o2) || !sameTranslationForBatch(op, o2) ||
              nextInstanceIndex != prevInstanceIndex + 1) {
            break;
          }
          ++j;
        }
        std::size_t const runLen = j - i;
        setEncoderScissorForOp(enc, op, fullScissor, &lastScissor, &haveScissor);
        MetalDrawUniforms const uniforms = makeDrawUniforms(viewportW, viewportH, op.translation);
        bindRoundedClip(op.roundedClipIndex);
        id<MTLBuffer> instanceBuf =
            op.externalInstanceBuffer ? (__bridge id<MTLBuffer>)op.externalInstanceBuffer
                                      : metal_.instanceArenaBuffer();
        std::uint32_t const instanceIndex =
            op.externalInstanceBuffer ? op.externalInstanceIndex : op.arenaInstanceIndex;
        bindUniform(uniforms, 2);
        bindPSO(!op.isLine ? metal_.rectPSO(op.blendMode, renderSampleCount)
                           : metal_.linePSO(op.blendMode, renderSampleCount));
        bindQuad();
        const NSUInteger off = static_cast<NSUInteger>(instanceIndex) * sizeof(MetalRectInstance);
        [enc setVertexBuffer:instanceBuf offset:off atIndex:1];
        [enc setFragmentBuffer:instanceBuf offset:off atIndex:1];
        haveUniformAt1 = false;
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:kQuadStripCount
                instanceCount:static_cast<NSUInteger>(runLen)];
        debug::perf::recordDrawCall(debug::perf::RenderCounterKind::Rect);
        i = j;
        continue;
      }
      if (ref.kind == MetalOpRef::Glyph) {
        MetalGlyphOp const& op = recorder.glyphOps[ref.index];
        std::size_t j = i + 1;
        std::uint32_t runStart = op.glyphStart;
        std::uint32_t runVerts = op.glyphVertexCount;
        while (j < opCount) {
          MetalOpRef const nextRef = recorder.opOrder[j];
          if (nextRef.kind != MetalOpRef::Glyph) {
            break;
          }
          MetalGlyphOp const& o2 = recorder.glyphOps[nextRef.index];
          if (o2.externalVertexBuffer != op.externalVertexBuffer ||
              !sameBlendModeForBatch(op.blendMode, o2.blendMode) || !sameScissorForBatch(op, o2) ||
              !sameRoundedClipForBatch(op, o2) || !sameTranslationForBatch(op, o2) ||
              o2.glyphStart != runStart + runVerts) {
            break;
          }
          runVerts += o2.glyphVertexCount;
          ++j;
        }
        setEncoderScissorForOp(enc, op, fullScissor, &lastScissor, &haveScissor);
        bindRoundedClip(op.roundedClipIndex);
        bindPSO(metal_.glyphPSO(op.blendMode, renderSampleCount));
        id<MTLBuffer> gbuf =
            op.externalVertexBuffer ? (__bridge id<MTLBuffer>)op.externalVertexBuffer : metal_.glyphVertexArenaBuffer();
        const NSUInteger goff = static_cast<NSUInteger>(runStart) * sizeof(MetalGlyphVertex);
        [enc setVertexBuffer:gbuf offset:goff atIndex:0];
        quadBound = false;
        MetalDrawUniforms const uniforms = makeDrawUniforms(viewportW, viewportH, op.translation);
        bindUniform(uniforms, 1);
        bindFragTex(glyphAtlas_->texture());
        bindFragSampler(metal_.linearSampler());
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:static_cast<NSUInteger>(runVerts)];
        debug::perf::recordDrawCall(debug::perf::RenderCounterKind::Glyph);
        i = j;
        continue;
      }

      if (ref.kind == MetalOpRef::Image) {
        MetalImageOp const& op = recorder.imageOps[ref.index];
        if (!op.texture) {
          ++i;
          continue;
        }
        std::size_t j = i + 1;
        while (j < opCount) {
          MetalOpRef const nextRef = recorder.opOrder[j];
          if (nextRef.kind != MetalOpRef::Image) {
            break;
          }
          MetalImageOp const& o2 = recorder.imageOps[nextRef.index];
          MetalOpRef const prevRef = recorder.opOrder[j - 1];
          MetalImageOp const& prev = recorder.imageOps[prevRef.index];
          std::uint32_t const prevInstanceIndex =
              prev.externalInstanceBuffer ? prev.externalInstanceIndex : prev.arenaInstanceIndex;
          std::uint32_t const nextInstanceIndex =
              o2.externalInstanceBuffer ? o2.externalInstanceIndex : o2.arenaInstanceIndex;
          if (o2.texture != op.texture || o2.repeatSampler != op.repeatSampler ||
              o2.externalInstanceBuffer != op.externalInstanceBuffer ||
              !sameBlendModeForBatch(op.blendMode, o2.blendMode) || !sameScissorForBatch(op, o2) ||
              !sameRoundedClipForBatch(op, o2) || !sameTranslationForBatch(op, o2) ||
              nextInstanceIndex != prevInstanceIndex + 1) {
            break;
          }
          ++j;
        }
        std::size_t const runLen = j - i;
        setEncoderScissorForOp(enc, op, fullScissor, &lastScissor, &haveScissor);
        bindRoundedClip(op.roundedClipIndex);
        bindPSO(metal_.imagePSO(op.blendMode, renderSampleCount));
        bindQuad();
        id<MTLBuffer> imageInstanceBuf =
            op.externalInstanceBuffer ? (__bridge id<MTLBuffer>)op.externalInstanceBuffer
                                      : metal_.imageInstanceArenaBuffer();
        std::uint32_t const imageInstanceIndex =
            op.externalInstanceBuffer ? op.externalInstanceIndex : op.arenaInstanceIndex;
        const NSUInteger off = static_cast<NSUInteger>(imageInstanceIndex) * sizeof(MetalImageInstance);
        [enc setVertexBuffer:imageInstanceBuf offset:off atIndex:1];
        [enc setFragmentBuffer:imageInstanceBuf offset:off atIndex:1];
        haveUniformAt1 = false;
        MetalDrawUniforms const uniforms = makeDrawUniforms(viewportW, viewportH, op.translation);
        bindUniform(uniforms, 2);
        bindFragTex((__bridge id<MTLTexture>)op.texture);
        bindFragSampler(op.repeatSampler ? metal_.repeatSampler() : metal_.linearSampler());
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:kQuadStripCount
                instanceCount:static_cast<NSUInteger>(runLen)];
        debug::perf::recordDrawCall(debug::perf::RenderCounterKind::Image);
        i = j;
        continue;
      }
      if (ref.kind == MetalOpRef::Path) {
        MetalPathOp const& op = recorder.pathOps[ref.index];
        if (op.pathCount == 0) {
          ++i;
          continue;
        }
        std::size_t j = i + 1;
        std::uint32_t runStart = op.pathStart;
        std::uint32_t runVerts = op.pathCount;
        while (j < opCount) {
          MetalOpRef const nextRef = recorder.opOrder[j];
          if (nextRef.kind != MetalOpRef::Path) {
            break;
          }
          MetalPathOp const& o2 = recorder.pathOps[nextRef.index];
          if (o2.pathCount == 0 || o2.externalVertexBuffer != op.externalVertexBuffer ||
              !sameBlendModeForBatch(op.blendMode, o2.blendMode) || !sameScissorForBatch(op, o2) ||
              !sameRoundedClipForBatch(op, o2) || !sameTranslationForBatch(op, o2) ||
              o2.pathStart != runStart + runVerts) {
            break;
          }
          runVerts += o2.pathCount;
          ++j;
        }
        setEncoderScissorForOp(enc, op, fullScissor, &lastScissor, &haveScissor);
        bindRoundedClip(op.roundedClipIndex);
        bindPSO(metal_.pathPSO(op.blendMode, renderSampleCount));
        const NSUInteger off = static_cast<NSUInteger>(runStart) * sizeof(PathVertex);
        id<MTLBuffer> effectivePathBuf =
            op.externalVertexBuffer ? (__bridge id<MTLBuffer>)op.externalVertexBuffer : pathBuf;
        [enc setVertexBuffer:effectivePathBuf offset:off atIndex:0];
        quadBound = false;
        MetalDrawUniforms const uniforms = makeDrawUniforms(viewportW, viewportH, op.translation);
        bindUniform(uniforms, 1);
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:static_cast<NSUInteger>(runVerts)];
        debug::perf::recordDrawCall(debug::perf::RenderCounterKind::Path);
        i = j;
        continue;
      }
      assert(false && "unsupported Metal op ref kind");
    }
    if (encodeState) {
      encodeState->uniformIndex = uniformIndex;
      encodeState->clipIndex = clipIndex;
    }
  }

  static MetalFrameRecorder* asMetalRecordedOps(RecordedOps* recorded) noexcept {
    return recorded && recorded->backend() == Backend::Metal
               ? static_cast<MetalFrameRecorder*>(recorded)
               : nullptr;
  }

  static MetalFrameRecorder const* asMetalRecordedOps(RecordedOps const& recorded) noexcept {
    return recorded.backend() == Backend::Metal
               ? static_cast<MetalFrameRecorder const*>(&recorded)
               : nullptr;
  }

  static MetalRecorderSlice fullRecordedSlice(MetalFrameRecorder const& recorded) noexcept {
    return MetalRecorderSlice{
        .orderStart = 0,
        .orderCount = static_cast<std::uint32_t>(recorded.opOrder.size()),
        .rectStart = 0,
        .rectCount = static_cast<std::uint32_t>(recorded.rectOps.size()),
        .imageStart = 0,
        .imageCount = static_cast<std::uint32_t>(recorded.imageOps.size()),
        .pathOpStart = 0,
        .pathOpCount = static_cast<std::uint32_t>(recorded.pathOps.size()),
        .glyphOpStart = 0,
        .glyphOpCount = static_cast<std::uint32_t>(recorded.glyphOps.size()),
        .pathVertexStart = 0,
        .pathVertexCount = static_cast<std::uint32_t>(recorded.pathVerts.size()),
        .glyphVertexStart = 0,
        .glyphVertexCount = recorded.glyphVertexCount,
    };
  }

  template <typename Op>
  static bool opHasRecordedClip(Op const& op) noexcept {
    return op.scissorValid || op.roundedClipIndex != 0;
  }

  static bool recordedOpsContainClipState(MetalFrameRecorder const& recorded) noexcept {
    return std::any_of(recorded.rectOps.begin(), recorded.rectOps.end(), opHasRecordedClip<MetalRectOp>) ||
           std::any_of(recorded.imageOps.begin(), recorded.imageOps.end(), opHasRecordedClip<MetalImageOp>) ||
           std::any_of(recorded.pathOps.begin(), recorded.pathOps.end(), opHasRecordedClip<MetalPathOp>) ||
           std::any_of(recorded.glyphOps.begin(), recorded.glyphOps.end(), opHasRecordedClip<MetalGlyphOp>);
  }

  class MetalCanvasPreparedRenderOps final : public scenegraph::PreparedRenderOps {
  public:
    explicit MetalCanvasPreparedRenderOps(MetalFrameRecorder recorded)
        : recorded_(std::move(recorded))
        , slice_(fullRecordedSlice(recorded_)) {}

    bool replay(Canvas& canvas) const override {
      return replayTranslated(canvas, Point{}, 1.f);
    }

    bool replayTranslated(Canvas& canvas, Point translation, float opacity) const override {
      atlasMismatchOnLastReplay_ = false;
      MetalCanvas* metalCanvas =
          canvas.backend() == Backend::Metal ? static_cast<MetalCanvas*>(&canvas) : nullptr;
      if (!metalCanvas) {
        return false;
      }
      if (recorded_.glyphAtlasGeneration != 0 &&
          !metalCanvas->recordedGlyphAtlasCurrent(recorded_, slice_)) {
        atlasMismatchOnLastReplay_ = true;
        return false;
      }
      return metalCanvas->replayRecordedLocalOps(recorded_, slice_, translation, opacity);
    }

    bool reusableAfterReplayFailure() const override {
      return !atlasMismatchOnLastReplay_;
    }

  private:
    MetalFrameRecorder recorded_;
    MetalRecorderSlice slice_{};
    mutable bool atlasMismatchOnLastReplay_ = false;
  };

  static MetalRecorderSlice const* asMetalReplaySlice(RecordedOpsReplaySlice const* slice) noexcept {
    if (!slice || slice->backend != Backend::Metal || !slice->native) {
      return nullptr;
    }
    return static_cast<MetalRecorderSlice const*>(slice->native);
  }

public:
  float dpiScale() const noexcept override { return dpiScale_; }

  std::unique_ptr<RecordedOps> beginRecordedOpsCapture() override {
    auto recorded = std::make_unique<MetalFrameRecorder>();
    beginRecordedOpsCapture(recorded.get());
    return recorded;
  }

  void beginRecordedOpsCapture(MetalFrameRecorder* target) {
    if (!target) {
      return;
    }
    target->clear();
    captureRecorder_ = target;
    stateStack_.push_back(GpuState{});
    updateClipScissor();
  }

  void endRecordedOpsCapture() override {
    captureRecorder_ = nullptr;
    if (!stateStack_.empty()) {
      stateStack_.pop_back();
    }
    updateClipScissor();
  }

  std::unique_ptr<scenegraph::PreparedRenderOps> finalizeRecordedOps(
      std::unique_ptr<RecordedOps> recorded) override {
    MetalFrameRecorder* metalRecorded = asMetalRecordedOps(recorded.get());
    if (!metalRecorded) {
      return nullptr;
    }
    if (recordedOpsContainClipState(*metalRecorded)) {
      return nullptr;
    }
    return std::make_unique<MetalCanvasPreparedRenderOps>(std::move(*metalRecorded));
  }

  std::shared_ptr<Image> rasterizeWithRenderTarget(Size logicalSize, RasterizeDrawCallback const& draw,
                                                   float dpiScale) {
    @autoreleasepool {
    if (logicalSize.width <= 0.f || logicalSize.height <= 0.f || dpiScale <= 0.f) {
      return nullptr;
    }
    NSUInteger const pixelW = static_cast<NSUInteger>(std::ceil(logicalSize.width * dpiScale));
    NSUInteger const pixelH = static_cast<NSUInteger>(std::ceil(logicalSize.height * dpiScale));
    if (pixelW == 0 || pixelH == 0 || !metal_.device() || !metal_.queue()) {
      return nullptr;
    }

    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:pixelW
                                                          height:pixelH
                                                       mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModePrivate;
    id<MTLTexture> texture = [metal_.device() newTextureWithDescriptor:desc];
    if (!texture) {
      return nullptr;
    }

    // Reuse this canvas's existing MetalDeviceResources (MTLCommandQueue, PSO caches, samplers,
    // quad buffer, frame arenas) and GlyphAtlas instead of allocating a throwaway MetalCanvas.
    struct SavedCanvasState {
      MetalCanvas& self;
      MetalFrameRecorder frame;
      MetalFrameRecorder* captureRecorder;
      std::vector<GpuState> stateStack;
      MTLScissorRect clipScissor;
      bool clipScissorValid;
      MetalRoundedClipStack clipRoundedStack;
      Color clearColor;
      int logicalW;
      int logicalH;
      float dpiScaleX;
      float dpiScaleY;
      float dpiScale;
      CGSize frameDrawableSize;
      float frameDrawableW;
      float frameDrawableH;
      NSUInteger frameDrawablePixelsW;
      NSUInteger frameDrawablePixelsH;
      bool inFrame;

      explicit SavedCanvasState(MetalCanvas& s)
          : self(s)
          , frame(std::move(s.frame_))
          , captureRecorder(s.captureRecorder_)
          , stateStack(std::move(s.stateStack_))
          , clipScissor(s.clipScissor_)
          , clipScissorValid(s.clipScissorValid_)
          , clipRoundedStack(s.clipRoundedStack_)
          , clearColor(s.clearColor_)
          , logicalW(s.logicalW_)
          , logicalH(s.logicalH_)
          , dpiScaleX(s.dpiScaleX_)
          , dpiScaleY(s.dpiScaleY_)
          , dpiScale(s.dpiScale_)
          , frameDrawableSize(s.frameDrawableSize_)
          , frameDrawableW(s.frameDrawableW_)
          , frameDrawableH(s.frameDrawableH_)
          , frameDrawablePixelsW(s.frameDrawablePixelsW_)
          , frameDrawablePixelsH(s.frameDrawablePixelsH_)
          , inFrame(s.inFrame_) {}

      ~SavedCanvasState() {
        self.frame_.clear();
        self.frame_ = std::move(frame);
        self.captureRecorder_ = captureRecorder;
        self.stateStack_ = std::move(stateStack);
        self.clipScissor_ = clipScissor;
        self.clipScissorValid_ = clipScissorValid;
        self.clipRoundedStack_ = clipRoundedStack;
        self.clearColor_ = clearColor;
        self.logicalW_ = logicalW;
        self.logicalH_ = logicalH;
        self.dpiScaleX_ = dpiScaleX;
        self.dpiScaleY_ = dpiScaleY;
        self.dpiScale_ = dpiScale;
        self.frameDrawableSize_ = frameDrawableSize;
        self.frameDrawableW_ = frameDrawableW;
        self.frameDrawableH_ = frameDrawableH;
        self.frameDrawablePixelsW_ = frameDrawablePixelsW;
        self.frameDrawablePixelsH_ = frameDrawablePixelsH;
        self.inFrame_ = inFrame;
      }
    };

    bool const acquiredStandaloneSlot = !inFrame_;
    struct StandaloneSlotGuard {
      MetalCanvas& self;
      bool acquired;
      ~StandaloneSlotGuard() {
        if (acquired && !self.targetMode_) {
          dispatch_semaphore_signal(self.frameSem_);
        }
      }
    } slotGuard{*this, acquiredStandaloneSlot};
    if (acquiredStandaloneSlot) {
      if (!targetMode_) {
        dispatch_semaphore_wait(frameSem_, DISPATCH_TIME_FOREVER);
      }
      metal_.advanceFrame();
    }

    {
      SavedCanvasState saved{*this};
      bool const prevSuppressAtlasGrow = suppressAtlasGrow_;
      if (!saved.frame.glyphOps.empty() || saved.frame.glyphVertexCount > 0) {
        suppressAtlasGrow_ = true;
      }
      struct RestoreSuppressGrow {
        bool& flag;
        bool prev;
        ~RestoreSuppressGrow() { flag = prev; }
      } suppressGuard{suppressAtlasGrow_, prevSuppressAtlasGrow};

      frame_.clear();
      captureRecorder_ = nullptr;
      stateStack_.clear();
      stateStack_.push_back(GpuState{});
      logicalW_ = static_cast<int>(std::ceil(logicalSize.width));
      logicalH_ = static_cast<int>(std::ceil(logicalSize.height));
      dpiScaleX_ = dpiScale;
      dpiScaleY_ = dpiScale;
      dpiScale_ = dpiScale;
      frameDrawableSize_ = CGSizeMake(static_cast<CGFloat>(pixelW), static_cast<CGFloat>(pixelH));
      frameDrawableW_ = static_cast<float>(pixelW);
      frameDrawableH_ = static_cast<float>(pixelH);
      frameDrawablePixelsW_ = pixelW;
      frameDrawablePixelsH_ = pixelH;
      clearColor_ = Colors::transparent;
      inFrame_ = true;
      updateClipScissor();

      draw(*this, Rect::sharp(0.f, 0.f, logicalSize.width, logicalSize.height));

      uploadRecorder(frame_, /*recordPerf=*/false);

      id<MTLCommandBuffer> offCmdBuf = [metal_.queue() commandBuffer];
      if (!offCmdBuf) {
        return nullptr;
      }
      glyphAtlas_->flushUploads(offCmdBuf);

      MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = texture;
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].clearColor =
          MTLClearColorMake(clearColor_.r, clearColor_.g, clearColor_.b, clearColor_.a);
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;

      id<MTLRenderCommandEncoder> enc = [offCmdBuf renderCommandEncoderWithDescriptor:pass];
      if (enc) {
        MTLViewport vp = {0, 0, frameDrawableSize_.width, frameDrawableSize_.height, 0.0, 1.0};
        [enc setViewport:vp];
        encodeRecorderOps(frame_, enc, frameDrawableW_, frameDrawableH_, frameDrawablePixelsW_,
                          frameDrawablePixelsH_);
        [enc endEncoding];
      }

      id<MTLSharedEvent> signalEvent = internalRenderTargetCompletionEvent();
      std::uint64_t signalValue = 0;
      if (signalEvent) {
        signalValue = ++renderTargetCompletionValue_;
        [offCmdBuf encodeSignalEvent:signalEvent value:signalValue];
      }
      [offCmdBuf commit];
      if (signalEvent) {
        (void)waitForSharedEvent(signalEvent, signalValue);
      } else {
        [offCmdBuf waitUntilCompleted];
      }
    }
    // Run after SavedCanvasState restores the outer frame_, so beforeGrow_ accurately sees
    // whether the outer frame still has live glyph UVs referencing the current atlas.
    glyphAtlas_->afterPresent();

    return std::make_shared<MetalImage>(texture, static_cast<std::uint32_t>(pixelW),
                                        static_cast<std::uint32_t>(pixelH), true);
    }
  }

  void* preparedRectInstanceBuffer(MetalFrameRecorder const& recorded) {
    std::uint32_t const instanceCount = static_cast<std::uint32_t>(recorded.rectOps.size());
    if (instanceCount == 0) {
      return nullptr;
    }
    if (recorded.preparedRectInstanceBuffer && recorded.preparedRectInstanceCapacity >= instanceCount) {
      return recorded.preparedRectInstanceBuffer;
    }
    if (recorded.preparedRectInstanceBuffer) {
      (void)(__bridge_transfer id<MTLBuffer>)recorded.preparedRectInstanceBuffer;
      recorded.preparedRectInstanceBuffer = nullptr;
      recorded.preparedRectInstanceCapacity = 0;
    }
    NSUInteger const bytes = static_cast<NSUInteger>(instanceCount * sizeof(MetalRectInstance));
    id<MTLBuffer> buffer = [metal_.device() newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!buffer) {
      return nullptr;
    }
    auto* dst = static_cast<MetalRectInstance*>([buffer contents]);
    for (std::size_t i = 0; i < recorded.rectOps.size(); ++i) {
      dst[i] = recorded.rectOps[i].inst;
    }
    recorded.preparedRectInstanceBuffer = (__bridge_retained void*)buffer;
    recorded.preparedRectInstanceCapacity = instanceCount;
    return recorded.preparedRectInstanceBuffer;
  }

  void* preparedImageInstanceBuffer(MetalFrameRecorder const& recorded) {
    std::uint32_t const instanceCount = static_cast<std::uint32_t>(recorded.imageOps.size());
    if (instanceCount == 0) {
      return nullptr;
    }
    if (recorded.preparedImageInstanceBuffer && recorded.preparedImageInstanceCapacity >= instanceCount) {
      return recorded.preparedImageInstanceBuffer;
    }
    if (recorded.preparedImageInstanceBuffer) {
      (void)(__bridge_transfer id<MTLBuffer>)recorded.preparedImageInstanceBuffer;
      recorded.preparedImageInstanceBuffer = nullptr;
      recorded.preparedImageInstanceCapacity = 0;
    }
    NSUInteger const bytes = static_cast<NSUInteger>(instanceCount * sizeof(MetalImageInstance));
    id<MTLBuffer> buffer = [metal_.device() newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!buffer) {
      return nullptr;
    }
    auto* dst = static_cast<MetalImageInstance*>([buffer contents]);
    for (std::size_t i = 0; i < recorded.imageOps.size(); ++i) {
      dst[i] = recorded.imageOps[i].inst;
    }
    recorded.preparedImageInstanceBuffer = (__bridge_retained void*)buffer;
    recorded.preparedImageInstanceCapacity = instanceCount;
    return recorded.preparedImageInstanceBuffer;
  }

  void* preparedPathVertexBuffer(MetalFrameRecorder const& recorded) {
    std::uint32_t const vertexCount = static_cast<std::uint32_t>(recorded.pathVerts.size());
    if (vertexCount == 0) {
      return nullptr;
    }
    if (recorded.preparedPathVertexBuffer && recorded.preparedPathVertexCapacity >= vertexCount) {
      return recorded.preparedPathVertexBuffer;
    }
    if (recorded.preparedPathVertexBuffer) {
      (void)(__bridge_transfer id<MTLBuffer>)recorded.preparedPathVertexBuffer;
      recorded.preparedPathVertexBuffer = nullptr;
      recorded.preparedPathVertexCapacity = 0;
    }
    NSUInteger const bytes = static_cast<NSUInteger>(vertexCount * sizeof(PathVertex));
    id<MTLBuffer> buffer = [metal_.device() newBufferWithBytes:recorded.pathVerts.data()
                                                        length:bytes
                                                       options:MTLResourceStorageModeShared];
    if (!buffer) {
      return nullptr;
    }
    recorded.preparedPathVertexBuffer = (__bridge_retained void*)buffer;
    recorded.preparedPathVertexCapacity = vertexCount;
    return recorded.preparedPathVertexBuffer;
  }

  void* preparedGlyphVertexBuffer(MetalFrameRecorder const& recorded) {
    std::uint32_t const vertexCount = static_cast<std::uint32_t>(recorded.glyphVerts.size());
    if (vertexCount == 0) {
      return nullptr;
    }
    if (recorded.preparedGlyphVertexBuffer && recorded.preparedGlyphVertexCapacity >= vertexCount) {
      return recorded.preparedGlyphVertexBuffer;
    }
    if (recorded.preparedGlyphVertexBuffer) {
      (void)(__bridge_transfer id<MTLBuffer>)recorded.preparedGlyphVertexBuffer;
      recorded.preparedGlyphVertexBuffer = nullptr;
      recorded.preparedGlyphVertexCapacity = 0;
    }
    NSUInteger const bytes = static_cast<NSUInteger>(vertexCount * sizeof(MetalGlyphVertex));
    id<MTLBuffer> buffer = [metal_.device() newBufferWithBytes:recorded.glyphVerts.data()
                                                        length:bytes
                                                       options:MTLResourceStorageModeShared];
    if (!buffer) {
      return nullptr;
    }
    recorded.preparedGlyphVertexBuffer = (__bridge_retained void*)buffer;
    recorded.preparedGlyphVertexCapacity = vertexCount;
    return recorded.preparedGlyphVertexBuffer;
  }

  void replayRecordedOps(MetalFrameRecorder const& recorded, MetalRecorderSlice const& slice) {
    if (!recordedGlyphAtlasCurrent(recorded, slice)) {
      return;
    }
    MetalFrameRecorder& frame = activeRecorder();
    RecorderCapacitySnapshot const capacityBefore = snapshotRecorderCapacity(frame);
    void* const externalRectBuffer = slice.rectCount > 0 ? preparedRectInstanceBuffer(recorded) : nullptr;
    void* const externalImageBuffer = slice.imageCount > 0 ? preparedImageInstanceBuffer(recorded) : nullptr;
    void* const externalPathBuffer = slice.pathVertexCount > 0 ? preparedPathVertexBuffer(recorded) : nullptr;
    void* const externalGlyphBuffer = slice.glyphVertexCount > 0 ? preparedGlyphVertexBuffer(recorded) : nullptr;
    std::uint32_t const framePathVertexBase = static_cast<std::uint32_t>(frame.pathVerts.size());
    std::uint32_t const frameGlyphVertexBase = frame.glyphVertexCount;
    std::uint32_t const frameRectBase = static_cast<std::uint32_t>(frame.rectOps.size());
    std::uint32_t const frameImageBase = static_cast<std::uint32_t>(frame.imageOps.size());
    std::uint32_t const framePathOpBase = static_cast<std::uint32_t>(frame.pathOps.size());
    std::uint32_t const frameGlyphOpBase = static_cast<std::uint32_t>(frame.glyphOps.size());

    if (slice.pathVertexCount > 0 && !externalPathBuffer) {
      frame.pathVerts.insert(frame.pathVerts.end(),
                              recorded.pathVerts.begin() + static_cast<std::ptrdiff_t>(slice.pathVertexStart),
                              recorded.pathVerts.begin() +
                                  static_cast<std::ptrdiff_t>(slice.pathVertexStart + slice.pathVertexCount));
    }
    if (slice.glyphVertexCount > 0 && !externalGlyphBuffer) {
      frame.glyphVertexCount += slice.glyphVertexCount;
    }
    auto remapClipIndex = [&](std::uint16_t idx) -> std::uint16_t {
      if (idx == 0 || recorded.roundedClips.empty()) {
        return 0;
      }
      return internRoundedClip(frame, recorded.roundedClips[idx - 1]);
    };
    if (slice.rectCount > 0) {
      frame.rectOps.insert(frame.rectOps.end(),
                            recorded.rectOps.begin() + static_cast<std::ptrdiff_t>(slice.rectStart),
                            recorded.rectOps.begin() + static_cast<std::ptrdiff_t>(slice.rectStart + slice.rectCount));
      if (externalRectBuffer || !recorded.roundedClips.empty()) {
        for (std::uint32_t i = 0; i < slice.rectCount; ++i) {
          MetalRectOp& op = frame.rectOps[frameRectBase + static_cast<std::size_t>(i)];
          if (externalRectBuffer) {
            op.externalInstanceBuffer = externalRectBuffer;
            op.externalInstanceIndex = slice.rectStart + i;
          }
          if (!recorded.roundedClips.empty()) {
            op.roundedClipIndex = remapClipIndex(op.roundedClipIndex);
          }
        }
      }
    }
    if (slice.imageCount > 0) {
      frame.imageOps.insert(frame.imageOps.end(),
                             recorded.imageOps.begin() + static_cast<std::ptrdiff_t>(slice.imageStart),
                             recorded.imageOps.begin() +
                                 static_cast<std::ptrdiff_t>(slice.imageStart + slice.imageCount));
      for (std::uint32_t i = 0; i < slice.imageCount; ++i) {
        MetalImageOp& op = frame.imageOps[frameImageBase + static_cast<std::size_t>(i)];
        op.externalInstanceBuffer = externalImageBuffer;
        if (externalImageBuffer) {
          op.externalInstanceIndex = slice.imageStart + i;
        }
        if (op.texture) {
          op.texture = retainTexturePointer(op.texture);
        }
        if (!recorded.roundedClips.empty()) {
          op.roundedClipIndex = remapClipIndex(op.roundedClipIndex);
        }
      }
    }
    if (slice.pathOpCount > 0) {
      frame.pathOps.insert(frame.pathOps.end(),
                            recorded.pathOps.begin() + static_cast<std::ptrdiff_t>(slice.pathOpStart),
                            recorded.pathOps.begin() +
                                static_cast<std::ptrdiff_t>(slice.pathOpStart + slice.pathOpCount));
      for (std::uint32_t i = 0; i < slice.pathOpCount; ++i) {
        MetalPathOp& op = frame.pathOps[framePathOpBase + static_cast<std::size_t>(i)];
        op.externalVertexBuffer = externalPathBuffer;
        if (!externalPathBuffer) {
          op.pathStart = framePathVertexBase + (op.pathStart - slice.pathVertexStart);
        }
        if (!recorded.roundedClips.empty()) {
          op.roundedClipIndex = remapClipIndex(op.roundedClipIndex);
        }
      }
    }
    if (slice.glyphOpCount > 0) {
      frame.glyphOps.insert(frame.glyphOps.end(),
                             recorded.glyphOps.begin() + static_cast<std::ptrdiff_t>(slice.glyphOpStart),
                             recorded.glyphOps.begin() +
                                 static_cast<std::ptrdiff_t>(slice.glyphOpStart + slice.glyphOpCount));
      for (std::uint32_t i = 0; i < slice.glyphOpCount; ++i) {
        MetalGlyphOp& op = frame.glyphOps[frameGlyphOpBase + static_cast<std::size_t>(i)];
        op.externalVertexBuffer = externalGlyphBuffer;
        if (!op.externalVertexBuffer) {
          op.borrowedVertices = recorded.glyphVerts.data() + op.ownedVertexStart;
          op.bakeTranslation = simd_make_float2(0.f, 0.f);
          op.bakeOpacity = 1.f;
          op.glyphStart = frameGlyphVertexBase + (op.glyphStart - slice.glyphVertexStart);
        } else {
          op.glyphStart = op.ownedVertexStart;
          op.borrowedVertices = nullptr;
        }
        if (!recorded.roundedClips.empty()) {
          op.roundedClipIndex = remapClipIndex(op.roundedClipIndex);
        }
      }
    }
    if (slice.orderCount > 0) {
      frame.opOrder.insert(frame.opOrder.end(),
                            recorded.opOrder.begin() + static_cast<std::ptrdiff_t>(slice.orderStart),
                            recorded.opOrder.begin() + static_cast<std::ptrdiff_t>(slice.orderStart + slice.orderCount));
      for (std::uint32_t i = 0; i < slice.orderCount; ++i) {
        MetalOpRef& ref = frame.opOrder[frame.opOrder.size() - slice.orderCount + i];
        switch (ref.kind) {
        case MetalOpRef::Rect:
          ref.index = frameRectBase + (ref.index - slice.rectStart);
          break;
        case MetalOpRef::Image:
          ref.index = frameImageBase + (ref.index - slice.imageStart);
          break;
        case MetalOpRef::Path:
          ref.index = framePathOpBase + (ref.index - slice.pathOpStart);
          break;
        case MetalOpRef::Glyph:
          ref.index = frameGlyphOpBase + (ref.index - slice.glyphOpStart);
          break;
        }
      }
    }
    recordRecorderCapacityIncreases(capacityBefore, frame);
  }

  bool replayRecordedOps(RecordedOps const& recorded,
                         RecordedOpsReplaySlice const* slice = nullptr) override {
    MetalFrameRecorder const* metalRecorded = asMetalRecordedOps(recorded);
    if (!metalRecorded) {
      return false;
    }
    MetalRecorderSlice const fullSlice = fullRecordedSlice(*metalRecorded);
    MetalRecorderSlice const* selectedSlice = asMetalReplaySlice(slice);
    if (!selectedSlice) {
      selectedSlice = &fullSlice;
    }
    if (!recordedGlyphAtlasCurrent(*metalRecorded, *selectedSlice)) {
      return false;
    }
    replayRecordedOps(*metalRecorded, *selectedSlice);
    return true;
  }

  bool replayRecordedLocalOps(MetalFrameRecorder const& recorded, MetalRecorderSlice const& slice,
                              Point extraTranslation = {}, float extraOpacity = 1.f) {
    if (!inFrame_) {
      return false;
    }
    if (!recordedGlyphAtlasCurrent(recorded, slice)) {
      return false;
    }
    if (!currentState().transform.isTranslationOnly()) {
      return false;
    }

    float const dx = (currentState().transform.m[6] + extraTranslation.x) * dpiScaleX_;
    float const dy = (currentState().transform.m[7] + extraTranslation.y) * dpiScaleY_;
    vector_float2 const translation = simd_make_float2(dx, dy);
    float const opacityScale = std::clamp(currentState().opacity * extraOpacity, 0.f, 1.f);
    MetalFrameRecorder& frame = activeRecorder();
    RecorderCapacitySnapshot const capacityBefore = snapshotRecorderCapacity(frame);
    // For small per-node rect/glyph prepared slices, bake translation directly into the shared frame arena
    // instead of allocating dedicated page-aligned MTLBuffers that break instanced draw batching.
    constexpr std::uint32_t kMinPreparedRectInstances = 32;
    constexpr std::uint32_t kMinPreparedGlyphVertices = 1024;
    void* const externalGlyphBuffer =
        (slice.glyphVertexCount >= kMinPreparedGlyphVertices && opacityScale >= 0.9999f)
            ? preparedGlyphVertexBuffer(recorded)
            : nullptr;
    void* const externalRectBuffer =
        (slice.rectCount >= kMinPreparedRectInstances && opacityScale >= 0.9999f)
            ? preparedRectInstanceBuffer(recorded)
            : nullptr;
    void* const externalImageBuffer =
        (slice.imageCount > 0 && opacityScale >= 0.9999f)
            ? preparedImageInstanceBuffer(recorded)
            : nullptr;
    void* const externalPathBuffer =
        (slice.pathVertexCount > 0 && opacityScale >= 0.9999f)
            ? preparedPathVertexBuffer(recorded)
            : nullptr;
    std::uint32_t const framePathVertexBase = static_cast<std::uint32_t>(frame.pathVerts.size());
    std::uint32_t const frameGlyphVertexBase = frame.glyphVertexCount;
    std::uint32_t const frameRectBase = static_cast<std::uint32_t>(frame.rectOps.size());
    std::uint32_t const frameImageBase = static_cast<std::uint32_t>(frame.imageOps.size());
    std::uint32_t const framePathOpBase = static_cast<std::uint32_t>(frame.pathOps.size());
    std::uint32_t const frameGlyphOpBase = static_cast<std::uint32_t>(frame.glyphOps.size());
    bool const bakeGlyphTranslation = !externalGlyphBuffer;
    bool const bakePathTranslation = !externalPathBuffer;

    if (slice.pathVertexCount > 0 && !externalPathBuffer) {
      std::size_t const start = static_cast<std::size_t>(slice.pathVertexStart);
      std::size_t const count = static_cast<std::size_t>(slice.pathVertexCount);
      frame.pathVerts.insert(frame.pathVerts.end(), recorded.pathVerts.begin() + static_cast<std::ptrdiff_t>(start),
                             recorded.pathVerts.begin() + static_cast<std::ptrdiff_t>(start + count));
      if (bakePathTranslation && (dx != 0.f || dy != 0.f)) {
        for (std::size_t i = 0; i < count; ++i) {
          PathVertex& vertex = frame.pathVerts[static_cast<std::size_t>(framePathVertexBase) + i];
          vertex.x += dx;
          vertex.y += dy;
        }
      }
      if (opacityScale < 0.9999f) {
        for (std::size_t i = 0; i < count; ++i) {
          PathVertex& vertex = frame.pathVerts[static_cast<std::size_t>(framePathVertexBase) + i];
          vertex.color[3] *= opacityScale;
        }
      }
    }

    if (slice.glyphVertexCount > 0 && !externalGlyphBuffer) {
      frame.glyphVertexCount += slice.glyphVertexCount;
    }

    std::uint16_t const activeClipIdx = internRoundedClip(frame, clipRoundedStack_);

    if (slice.rectCount > 0) {
      std::size_t const start = static_cast<std::size_t>(slice.rectStart);
      std::size_t const count = static_cast<std::size_t>(slice.rectCount);
      frame.rectOps.insert(frame.rectOps.end(), recorded.rectOps.begin() + static_cast<std::ptrdiff_t>(start),
                           recorded.rectOps.begin() + static_cast<std::ptrdiff_t>(start + count));
      for (std::size_t i = 0; i < count; ++i) {
        MetalRectOp& op = frame.rectOps[static_cast<std::size_t>(frameRectBase) + i];
        op.externalInstanceBuffer = externalRectBuffer;
        if (externalRectBuffer) {
          op.translation = translation;
          op.externalInstanceIndex = static_cast<std::uint32_t>(start + i);
        } else {
          op.inst.rect.x += dx;
          op.inst.rect.y += dy;
          op.translation = simd_make_float2(0.f, 0.f);
          op.inst.strokeOpacityRotType.y *= opacityScale;
        }
        tagOpWithClip(op, clipScissorValid_, clipScissor_, activeClipIdx);
      }
    }

    if (slice.imageCount > 0) {
      std::size_t const start = static_cast<std::size_t>(slice.imageStart);
      std::size_t const count = static_cast<std::size_t>(slice.imageCount);
      frame.imageOps.insert(frame.imageOps.end(), recorded.imageOps.begin() + static_cast<std::ptrdiff_t>(start),
                            recorded.imageOps.begin() + static_cast<std::ptrdiff_t>(start + count));
      for (std::size_t i = 0; i < count; ++i) {
        MetalImageOp& op = frame.imageOps[static_cast<std::size_t>(frameImageBase) + i];
        op.externalInstanceBuffer = externalImageBuffer;
        if (externalImageBuffer) {
          op.translation = translation;
          op.externalInstanceIndex = static_cast<std::uint32_t>(start + i);
        } else {
          op.inst.sdf.rect.x += dx;
          op.inst.sdf.rect.y += dy;
          op.translation = simd_make_float2(0.f, 0.f);
          op.inst.sdf.strokeOpacityRotType.y *= opacityScale;
        }
        if (op.texture) {
          op.texture = retainTexturePointer(op.texture);
        }
        tagOpWithClip(op, clipScissorValid_, clipScissor_, activeClipIdx);
      }
    }

    if (slice.pathOpCount > 0) {
      std::size_t const start = static_cast<std::size_t>(slice.pathOpStart);
      std::size_t const count = static_cast<std::size_t>(slice.pathOpCount);
      frame.pathOps.insert(frame.pathOps.end(), recorded.pathOps.begin() + static_cast<std::ptrdiff_t>(start),
                           recorded.pathOps.begin() + static_cast<std::ptrdiff_t>(start + count));
      for (std::size_t i = 0; i < count; ++i) {
        MetalPathOp& op = frame.pathOps[static_cast<std::size_t>(framePathOpBase) + i];
        op.externalVertexBuffer = externalPathBuffer;
        if (!externalPathBuffer) {
          op.pathStart = framePathVertexBase + (op.pathStart - slice.pathVertexStart);
          op.translation = simd_make_float2(0.f, 0.f);
          op.boundsMinX += dx;
          op.boundsMaxX += dx;
          op.boundsMinY += dy;
          op.boundsMaxY += dy;
        } else {
          op.translation = translation;
        }
        tagOpWithClip(op, clipScissorValid_, clipScissor_, activeClipIdx);
      }
    }

    if (slice.glyphOpCount > 0) {
      std::size_t const start = static_cast<std::size_t>(slice.glyphOpStart);
      std::size_t const count = static_cast<std::size_t>(slice.glyphOpCount);
      frame.glyphOps.insert(frame.glyphOps.end(), recorded.glyphOps.begin() + static_cast<std::ptrdiff_t>(start),
                            recorded.glyphOps.begin() + static_cast<std::ptrdiff_t>(start + count));
      for (std::size_t i = 0; i < count; ++i) {
        MetalGlyphOp& op = frame.glyphOps[static_cast<std::size_t>(frameGlyphOpBase) + i];
        op.externalVertexBuffer = externalGlyphBuffer;
        if (!externalGlyphBuffer) {
          op.borrowedVertices = recorded.glyphVerts.data() + op.ownedVertexStart;
          op.bakeTranslation = bakeGlyphTranslation ? translation : simd_make_float2(0.f, 0.f);
          op.bakeOpacity = opacityScale;
          op.glyphStart = frameGlyphVertexBase + (op.glyphStart - slice.glyphVertexStart);
          op.translation = simd_make_float2(0.f, 0.f);
          op.boundsMinX += dx;
          op.boundsMaxX += dx;
          op.boundsMinY += dy;
          op.boundsMaxY += dy;
        } else {
          op.glyphStart = op.ownedVertexStart;
          op.borrowedVertices = nullptr;
          op.translation = translation;
        }
        tagOpWithClip(op, clipScissorValid_, clipScissor_, activeClipIdx);
      }
    }
    if (slice.orderCount > 0) {
      std::size_t const start = static_cast<std::size_t>(slice.orderStart);
      std::size_t const count = static_cast<std::size_t>(slice.orderCount);
      frame.opOrder.insert(frame.opOrder.end(), recorded.opOrder.begin() + static_cast<std::ptrdiff_t>(start),
                           recorded.opOrder.begin() + static_cast<std::ptrdiff_t>(start + count));
      for (std::size_t i = 0; i < count; ++i) {
        MetalOpRef& ref = frame.opOrder[frame.opOrder.size() - count + i];
        switch (ref.kind) {
        case MetalOpRef::Rect:
          ref.index = frameRectBase + (ref.index - slice.rectStart);
          break;
        case MetalOpRef::Image:
          ref.index = frameImageBase + (ref.index - slice.imageStart);
          break;
        case MetalOpRef::Path:
          ref.index = framePathOpBase + (ref.index - slice.pathOpStart);
          break;
        case MetalOpRef::Glyph:
          ref.index = frameGlyphOpBase + (ref.index - slice.glyphOpStart);
          break;
        }
      }
    }

    recordRecorderCapacityIncreases(capacityBefore, frame);
    return true;
  }

  bool replayRecordedLocalOps(RecordedOps const& recorded,
                              RecordedOpsReplaySlice const* slice = nullptr) override {
    MetalFrameRecorder const* metalRecorded = asMetalRecordedOps(recorded);
    if (!metalRecorded) {
      return false;
    }
    MetalRecorderSlice const fullSlice = fullRecordedSlice(*metalRecorded);
    MetalRecorderSlice const* selectedSlice = asMetalReplaySlice(slice);
    if (!selectedSlice) {
      selectedSlice = &fullSlice;
    }
    return replayRecordedLocalOps(*metalRecorded, *selectedSlice);
  }

  void presentRenderTarget() {
    @autoreleasepool {
    id<MTLTexture> texture = targetTexture();
    if (!texture || frameDrawablePixelsW_ == 0 || frameDrawablePixelsH_ == 0) {
      frame_.clear();
      cmdBuf_ = nil;
      inFrame_ = false;
      return;
    }

    uploadRecorder(frame_, /*recordPerf=*/true);

    id<MTLCommandBuffer> externalCommandBuffer = targetCommandBuffer();
    cmdBuf_ = externalCommandBuffer ? externalCommandBuffer : [metal_.queue() commandBuffer];
    if (!cmdBuf_) {
      frame_.clear();
      inFrame_ = false;
      return;
    }
    glyphAtlas_->flushUploads(cmdBuf_);

    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor =
        MTLClearColorMake(clearColor_.r, clearColor_.g, clearColor_.b, clearColor_.a);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;

    id<MTLRenderCommandEncoder> enc = [cmdBuf_ renderCommandEncoderWithDescriptor:pass];
    if (enc) {
      MTLViewport vp = {0, 0, frameDrawableSize_.width, frameDrawableSize_.height, 0.0, 1.0};
      [enc setViewport:vp];
      encodeRecorderOps(frame_, enc, frameDrawableW_, frameDrawableH_, frameDrawablePixelsW_,
                        frameDrawablePixelsH_);
      [enc endEncoding];
    }

    id<MTLSharedEvent> externalEvent = targetSharedEvent();
    id<MTLSharedEvent> signalEvent = externalEvent;
    std::uint64_t signalValue = targetSpec_.signalValue;
    bool waitForInternalEvent = false;
    if (!signalEvent && !externalCommandBuffer) {
      signalEvent = internalRenderTargetCompletionEvent();
      if (signalEvent) {
        signalValue = ++renderTargetCompletionValue_;
        waitForInternalEvent = true;
      }
    }
    if (signalEvent) {
      [cmdBuf_ encodeSignalEvent:signalEvent value:signalValue];
    }

    lastSubmittedCmdBuf_ = cmdBuf_;
    if (!externalCommandBuffer) {
      [cmdBuf_ commit];
      if (waitForInternalEvent) {
        (void)waitForSharedEvent(signalEvent, signalValue);
      } else if (!externalEvent) {
        [cmdBuf_ waitUntilCompleted];
      }
      debug::perf::recordPresentedFrame();
    }

    frame_.clear();
    glyphAtlas_->afterPresent();
    cmdBuf_ = nil;
    inFrame_ = false;
    }
  }

  void waitForLastPresentComplete() {
    if (!lastSubmittedCmdBuf_) {
      return;
    }
    [lastSubmittedCmdBuf_ waitUntilCompleted];
  }

  bool requestNextFrameCapture() override {
    captureNextFrame_ = true;
    return true;
  }

  bool takeCapturedFrame(std::vector<std::uint8_t>& out, std::uint32_t& width, std::uint32_t& height) override {
    if (!captureBuffer_ || captureWidth_ == 0 || captureHeight_ == 0) {
      return false;
    }
    waitForLastPresentComplete();
    std::size_t const size = static_cast<std::size_t>(captureBytesPerRow_) * captureHeight_;
    out.resize(size);
    std::memcpy(out.data(), [captureBuffer_ contents], size);
    width = captureWidth_;
    height = captureHeight_;
    captureBuffer_ = nil;
    captureBytesPerRow_ = 0;
    captureWidth_ = 0;
    captureHeight_ = 0;
    return true;
  }
};

std::unique_ptr<Canvas> createMetalCanvas(Window* window, void* caMetalLayer, unsigned int handle,
                                          TextSystem& textSystem,
                                          std::function<void()> requestRedraw) {
  return std::make_unique<MetalCanvas>(window, (__bridge CAMetalLayer*)caMetalLayer, handle,
                                       textSystem, std::move(requestRedraw));
}

std::unique_ptr<Canvas> createMetalRenderTargetCanvas(MetalRenderTargetSpec const& spec,
                                                      TextSystem& textSystem) {
  return std::make_unique<MetalCanvas>(spec, textSystem);
}

void setSyncPresentForCanvas(Canvas* canvas, bool sync) {
  if (!canvas) {
    return;
  }
  if (auto* mc = dynamic_cast<MetalCanvas*>(canvas)) {
    mc->setSyncPresent(sync);
  }
}

std::shared_ptr<Image> rasterizeToImage(Canvas& canvas, Size logicalSize,
                                        RasterizeDrawCallback draw, float dpiScale) {
  if (!draw || logicalSize.width <= 0.f || logicalSize.height <= 0.f) {
    return nullptr;
  }
  auto* mc = dynamic_cast<MetalCanvas*>(&canvas);
  if (!mc) {
    return nullptr;
  }
  float const resolvedDpiScale = dpiScale > 0.f ? dpiScale : mc->dpiScale();
  return mc->rasterizeWithRenderTarget(logicalSize, draw, resolvedDpiScale);
}

} // namespace lambdaui
