#pragma once

#include <Lambda/Graphics/Styles.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include <simd/simd.h>

namespace lambdaui {

/// GPU instance payload for rect/line SDF shaders (matches `RectInstance` in `CanvasShaders.metal`).
struct MetalRectInstance {
  vector_float4 rect;
  vector_float4 corners;
  vector_float4 fillColor;
  vector_float4 strokeColor;
  /// .x = strokeWidth (device px), .y = opacity, .z = rotation radians, .w = gradient type.
  vector_float4 strokeOpacityRotType;
  /// Premultiplied shadow tint; .w is alpha scale.
  vector_float4 shadowColor;
  /// .xy = offset (device px), .z = blur radius (device px, uniform scale), .w = gradient stop count.
  vector_float4 shadowGeom;
  /// Extra gradient stops. `fillColor` is stop 0; these are stops 1-3.
  vector_float4 gradientColor1;
  vector_float4 gradientColor2;
  vector_float4 gradientColor3;
  /// Normalized stop positions for stops 0-3.
  vector_float4 gradientStops;
  /// Linear: start.xy/end.zw. Radial/conical: center.xy, radius/startAngle in .z.
  vector_float4 gradientPoints;
};

static_assert(std::is_trivially_copyable_v<MetalRectInstance>);
static_assert(sizeof(MetalRectInstance) == 192);

/// Per-glyph instanced quad payload (matches `GlyphInstance` in `CanvasShaders.metal`).
/// Supports arbitrary 2D affine transforms via `origin` + `axisX` + `axisY` (40B vs 192B for 6 vertices).
struct MetalGlyphInstance {
  vector_float2 origin{};
  vector_float2 axisX{};
  vector_float2 axisY{};
  std::uint16_t uvTexels[4]{}; // u0, v0, u1, v1 in atlas texels
  __fp16 color[4]{};           // premultiplied RGBA in float16
};

static_assert(std::is_trivially_copyable_v<MetalGlyphInstance>);
static_assert(sizeof(MetalGlyphInstance) == 40);
static_assert(alignof(MetalGlyphInstance) == 8);

/// GPU instance for `image_sdf_vert` / `image_sdf_frag` (matches `ImageInstance` in `CanvasShaders.metal`).
struct MetalImageInstance {
  MetalRectInstance sdf;
  vector_float4 uvBounds; // u0, v0, u1, v1 in normalized texture coordinates
  vector_float2 texSizeInv;
  vector_float2 imageModePad; // x: 0 = clamp UV bounds, 1 = tile; y: sampled texture is premultiplied
};

static_assert(std::is_trivially_copyable_v<MetalImageInstance>);
static_assert(sizeof(MetalImageInstance) == 224);

inline constexpr std::size_t kMetalRoundedClipMaskCapacity = 4;

struct MetalRoundedClipStack {
  vector_float4 header{};
  vector_float4 entries[kMetalRoundedClipMaskCapacity * 2]{};
};

static_assert(std::is_trivially_copyable_v<MetalRoundedClipStack>);

struct MetalDrawUniforms {
  vector_float2 viewport{};
  vector_float2 translation{};
  vector_float2 atlasInvSize{};
  vector_float2 padding{};
};

static_assert(std::is_trivially_copyable_v<MetalDrawUniforms>);
static_assert(sizeof(MetalDrawUniforms) == 32);

struct MetalRectOp {
  MetalRectInstance inst{};
  /// Non-owning MTLBuffer pointer for prepared static rect instances. Null means use the per-frame instance arena.
  void* externalInstanceBuffer = nullptr;
  std::uint32_t externalInstanceIndex = 0;
  std::uint32_t arenaInstanceIndex = 0;
  vector_float2 translation{};
  BlendMode blendMode = BlendMode::Normal;
  /// 0 = no rounded clip; k >= 1 indexes `MetalFrameRecorder::roundedClips[k - 1]`.
  std::uint16_t roundedClipIndex = 0;
  bool isLine = false;
  bool scissorValid = false;
  std::uint32_t scissorX = 0;
  std::uint32_t scissorY = 0;
  std::uint32_t scissorW = 0;
  std::uint32_t scissorH = 0;
};

static_assert(std::is_trivially_copyable_v<MetalRectOp>);

struct MetalImageOp {
  MetalImageInstance inst{};
  /// Non-owning MTLBuffer pointer for prepared static image instances. Null means use the per-frame image arena.
  void* externalInstanceBuffer = nullptr;
  std::uint32_t externalInstanceIndex = 0;
  std::uint32_t arenaInstanceIndex = 0;
  void* texture = nullptr;
  vector_float2 translation{};
  BlendMode blendMode = BlendMode::Normal;
  /// 0 = no rounded clip; k >= 1 indexes `MetalFrameRecorder::roundedClips[k - 1]`.
  std::uint16_t roundedClipIndex = 0;
  bool repeatSampler = false;
  bool scissorValid = false;
  std::uint32_t scissorX = 0;
  std::uint32_t scissorY = 0;
  std::uint32_t scissorW = 0;
  std::uint32_t scissorH = 0;
};

struct MetalPathOp {
  std::uint32_t pathStart = 0;
  std::uint32_t pathCount = 0;
  /// Non-owning MTLBuffer pointer for prepared static path vertices. Null means use the per-frame path arena.
  void* externalVertexBuffer = nullptr;
  vector_float2 translation{};
  float boundsMinX = 0.f;
  float boundsMinY = 0.f;
  float boundsMaxX = 0.f;
  float boundsMaxY = 0.f;
  BlendMode blendMode = BlendMode::Normal;
  /// 0 = no rounded clip; k >= 1 indexes `MetalFrameRecorder::roundedClips[k - 1]`.
  std::uint16_t roundedClipIndex = 0;
  bool scissorValid = false;
  std::uint32_t scissorX = 0;
  std::uint32_t scissorY = 0;
  std::uint32_t scissorW = 0;
  std::uint32_t scissorH = 0;
};

struct MetalGlyphOp {
  std::uint32_t glyphStart = 0;
  std::uint32_t glyphInstanceCount = 0;
  std::uint32_t ownedInstanceStart = 0;
  /// Non-owning pointer to prepared glyph instances; null means read from `recorder.glyphInstances + ownedInstanceStart`.
  MetalGlyphInstance const* borrowedInstances = nullptr;
  /// Non-owning MTLBuffer pointer for prepared static glyph instances. Null means use the per-frame glyph arena.
  void* externalInstanceBuffer = nullptr;
  vector_float2 translation{};
  vector_float2 bakeTranslation{};
  float bakeOpacity = 1.f;
  float boundsMinX = 0.f;
  float boundsMinY = 0.f;
  float boundsMaxX = 0.f;
  float boundsMaxY = 0.f;
  BlendMode blendMode = BlendMode::Normal;
  /// 0 = no rounded clip; k >= 1 indexes `MetalFrameRecorder::roundedClips[k - 1]`.
  std::uint16_t roundedClipIndex = 0;
  bool scissorValid = false;
  std::uint32_t scissorX = 0;
  std::uint32_t scissorY = 0;
  std::uint32_t scissorW = 0;
  std::uint32_t scissorH = 0;
};

struct MetalOpRef {
  enum Kind : std::uint8_t { Rect, Image, Path, Glyph } kind = Rect;
  std::uint32_t index = 0;
};

struct MetalRecorderSlice {
  std::uint32_t orderStart = 0;
  std::uint32_t orderCount = 0;
  std::uint32_t rectStart = 0;
  std::uint32_t rectCount = 0;
  std::uint32_t imageStart = 0;
  std::uint32_t imageCount = 0;
  std::uint32_t pathOpStart = 0;
  std::uint32_t pathOpCount = 0;
  std::uint32_t glyphOpStart = 0;
  std::uint32_t glyphOpCount = 0;
  std::uint32_t pathVertexStart = 0;
  std::uint32_t pathVertexCount = 0;
  std::uint32_t glyphInstanceStart = 0;
  std::uint32_t glyphInstanceCount = 0;
};

static_assert(std::is_trivially_copyable_v<MetalImageOp>);
static_assert(std::is_trivially_copyable_v<MetalPathOp>);
static_assert(std::is_trivially_copyable_v<MetalGlyphOp>);
static_assert(std::is_trivially_copyable_v<MetalOpRef>);
static_assert(std::is_trivially_copyable_v<MetalRecorderSlice>);

} // namespace lambdaui
