// SDF shaders adapted from aavci1/lambda (GLSL → Metal).

#include <metal_stdlib>
using namespace metal;

// -----------------------------------------------------------------------------
// Rounded rect (sdf_quad.vert + rect.frag)
// -----------------------------------------------------------------------------

struct RectInstance {
  float4 rect;
  float4 corners;
  float4 fillColor;
  float4 strokeColor;
  // .x = strokeWidth, .y = opacity, .z = rotation radians, .w = gradient type.
  float4 strokeOpacityRotType;
  float4 shadowColor;
  // .xy = shadow offset, .z = shadow blur radius, .w = gradient stop count.
  float4 shadowGeom;
  float4 gradientColor1;
  float4 gradientColor2;
  float4 gradientColor3;
  float4 gradientStops;
  float4 gradientPoints;
};

constant uint kMaxRoundedClipMasks = 4;

struct RoundedClipStack {
  float4 header;
  float4 entries[kMaxRoundedClipMasks * 2];
};

struct DrawUniforms {
  float2 viewport;
  float2 translation;
  float2 atlasInvSize;
  float2 _pad;
};

struct RectVertexOut {
  /// Clip-space output (NDC in xy).
  float4 clip [[position]];
  float2 fragCenter [[flat]];
  float2 fragCosSin [[flat]];
  uint instanceId [[flat]];
};

struct RectFragmentIn {
  float2 fragCenter [[flat]];
  float2 fragCosSin [[flat]];
  uint instanceId [[flat]];
};

vertex RectVertexOut rect_sdf_vert(uint vid [[vertex_id]], uint iid [[instance_id]],
                                   constant float2* quad [[buffer(0)]],
                                   constant RectInstance* instances [[buffer(1)]],
                                   constant DrawUniforms* uniforms [[buffer(2)]]) {
  RectInstance inst = instances[iid];
  float2 halfSize = inst.rect.zw * 0.5f;
  float2 center = inst.rect.xy + halfSize + uniforms[0].translation;
  float shadowPad = 0.0f;
  if (inst.shadowColor.a > 0.0001f && inst.shadowGeom.z > 0.0f) {
    shadowPad = inst.shadowGeom.z + length(inst.shadowGeom.xy);
  }
  float pad = max(max(inst.strokeOpacityRotType.x, 1.0f), shadowPad);
  float2 paddedHalf = halfSize + pad;
  float2 localOffset = quad[vid] * paddedHalf;
  float cr = cos(inst.strokeOpacityRotType.z);
  float sr = sin(inst.strokeOpacityRotType.z);
  float2 worldOffset =
      float2(localOffset.x * cr - localOffset.y * sr, localOffset.x * sr + localOffset.y * cr);
  float2 screenPos = center + worldOffset;
  float2 ndc = (screenPos / uniforms[0].viewport) * 2.0f - 1.0f;
  ndc.y = -ndc.y;

  RectVertexOut out;
  out.clip = float4(ndc, 0.0f, 1.0f);
  out.fragCenter = center;
  out.fragCosSin = float2(cr, sr);
  out.instanceId = iid;
  return out;
}

static float roundedRectSDF(float2 p, float2 halfSize, float4 corners) {
  float r = (p.x > 0.0f) ? ((p.y > 0.0f) ? corners.z : corners.y) : ((p.y > 0.0f) ? corners.w : corners.x);
  float2 q = abs(p) - halfSize + r;
  return min(max(q.x, q.y), 0.0f) + length(max(q, float2(0.0f))) - r;
}

static float roundedClipCoverage(float2 pixel, constant RoundedClipStack& clips) {
  float coverage = 1.0f;
  uint count = min((uint)clips.header.x, kMaxRoundedClipMasks);
  for (uint i = 0; i < count; ++i) {
    float4 clipRect = clips.entries[i * 2];
    float4 clipCorners = clips.entries[i * 2 + 1];
    float2 halfSize = clipRect.zw * 0.5f;
    float2 center = clipRect.xy + halfSize;
    float d = roundedRectSDF(pixel - center, halfSize, clipCorners);
    coverage *= 1.0f - smoothstep(-0.75f, 0.75f, d);
    if (coverage <= 0.001f) {
      return 0.0f;
    }
  }
  return coverage;
}

static float4 gradientColor(constant RectInstance& inst, float2 halfSize, float2 localPos) {
  float gradStopCount = inst.shadowGeom.w;
  float gradType = inst.strokeOpacityRotType.w;
  if (gradStopCount < 2.0f || gradType < 0.5f) {
    return inst.fillColor;
  }
  float2 denom = max(2.0f * halfSize, float2(1e-4f));
  float2 unit = (localPos + halfSize) / denom;
  float t = 0.0f;
  if (gradType < 1.5f) {
    float2 start = inst.gradientPoints.xy;
    float2 end = inst.gradientPoints.zw;
    float2 axis = end - start;
    float axisLenSq = dot(axis, axis);
    t = axisLenSq > 1e-8f ? clamp(dot(unit - start, axis) / axisLenSq, 0.0f, 1.0f) : 0.0f;
  } else if (gradType < 2.5f) {
    float radius = max(inst.gradientPoints.z, 1e-4f);
    t = clamp(distance(unit, inst.gradientPoints.xy) / radius, 0.0f, 1.0f);
  } else {
    const float twoPi = 6.28318530718f;
    float2 delta = unit - inst.gradientPoints.xy;
    float angle = atan2(delta.y, delta.x) - inst.gradientPoints.z;
    t = fract(angle / twoPi);
  }

  float4 colors[4] = {inst.fillColor, inst.gradientColor1, inst.gradientColor2, inst.gradientColor3};
  float stops[4] = {inst.gradientStops.x, inst.gradientStops.y, inst.gradientStops.z, inst.gradientStops.w};
  int stopCount = min(max((int)(gradStopCount + 0.5f), 2), 4);
  if (t <= stops[0]) {
    return colors[0];
  }
  for (int i = 0; i < stopCount - 1; ++i) {
    float a = stops[i];
    float b = stops[i + 1];
    if (t <= b || i == stopCount - 2) {
      float span = max(b - a, 1e-5f);
      float u = clamp((t - a) / span, 0.0f, 1.0f);
      return mix(colors[i], colors[i + 1], u);
    }
  }
  return colors[stopCount - 1];
}

fragment float4 rect_sdf_frag(RectFragmentIn in [[stage_in]], float4 fragCoord [[position]],
                              constant RoundedClipStack* clips [[buffer(0)]],
                              constant RectInstance* instances [[buffer(1)]]) {
  // Built-in fragment position: pixel coordinates in the render target (same space as vertex `screenPos` / inst.rect).
  float2 pixel = fragCoord.xy;
  float clipCoverage = roundedClipCoverage(pixel, clips[0]);
  if (clipCoverage <= 0.001f)
    discard_fragment();
  constant RectInstance& inst = instances[in.instanceId];
  float2 halfSize = inst.rect.zw * 0.5f;
  float2 delta = pixel - in.fragCenter;
  float ca = in.fragCosSin.x;
  float sa = -in.fragCosSin.y;
  float2 p = float2(delta.x * ca - delta.y * sa, delta.x * sa + delta.y * ca);
  float d = roundedRectSDF(p, halfSize, inst.corners);
  float fillCoverage = 1.0f - smoothstep(-0.75f, 0.75f, d);
  float strokeCoverage = 0.0f;
  float4 strokeP = float4(0.0f);
  float strokeWidth = inst.strokeOpacityRotType.x;
  if (strokeWidth > 0.0f) {
    float sd = abs(d) - strokeWidth * 0.5f;
    strokeCoverage = 1.0f - smoothstep(-0.75f, 0.75f, sd);
    float4 strokeCol = inst.strokeColor;
    float strokeA = strokeCol.a * strokeCoverage;
    strokeP = float4(strokeCol.rgb * strokeA, strokeA);
  }
  float4 fillColor = gradientColor(inst, halfSize, p);
  float fillA = fillColor.a * fillCoverage;
  float4 fillP = float4(fillColor.rgb * fillA, fillA);
  float4 blended = strokeP + fillP * (1.0f - strokeP.a);

  float4 shadowP = float4(0.0f);
  if (inst.shadowColor.a > 0.0001f && inst.shadowGeom.z > 0.0f) {
    float2 shadowOff = inst.shadowGeom.xy;
    float2 localShadow = float2(shadowOff.x * ca - shadowOff.y * sa, shadowOff.x * sa + shadowOff.y * ca);
    float2 ps = p - localShadow;
    float ds = roundedRectSDF(ps, halfSize, inst.corners);
    float blur = max(inst.shadowGeom.z, 0.5f);
    float soft = 1.0f - smoothstep(-blur, blur, ds);
    float shA = inst.shadowColor.a * soft;
    shadowP = float4(inst.shadowColor.rgb * shA, shA);
    // Block shadow under the shape's ink using geometric coverage (not premultiplied alpha), so
    // semi-transparent fills (e.g. secondary buttons) do not show shadow through the interior.
    float shapeMask = max(fillCoverage, strokeCoverage);
    shadowP *= (1.0f - shapeMask);
    // Source-over: shape on top of shadow (premultiplied).
    blended = blended + shadowP * (1.0f - blended.a);
  }

  float opacity = inst.strokeOpacityRotType.y;
  float outA = blended.a * opacity;
  if (outA < 0.001f)
    discard_fragment();
  // Premultiplied RGBA; blend state uses (One, OneMinusSourceAlpha) like glyph pipeline.
  return float4(blended.rgb * (opacity * clipCoverage), outA * clipCoverage);
}

// -----------------------------------------------------------------------------
// Textured rounded rect (same SDF mask as rect; UV from sub-rect or tile)
// -----------------------------------------------------------------------------

struct ImageInstance {
  RectInstance sdf;
  float4 uvBounds;
  float2 texSizeInv;
  float2 imageModePad;
};

vertex RectVertexOut image_sdf_vert(uint vid [[vertex_id]], uint iid [[instance_id]], constant float2* quad [[buffer(0)]],
                                    constant ImageInstance* instances [[buffer(1)]],
                                    constant DrawUniforms* uniforms [[buffer(2)]]) {
  ImageInstance inst = instances[iid];
  float2 halfSize = inst.sdf.rect.zw * 0.5f;
  float2 center = inst.sdf.rect.xy + halfSize + uniforms[0].translation;
  float shadowPad = 0.0f;
  if (inst.sdf.shadowColor.a > 0.0001f && inst.sdf.shadowGeom.z > 0.0f) {
    shadowPad = inst.sdf.shadowGeom.z + length(inst.sdf.shadowGeom.xy);
  }
  float pad = max(max(inst.sdf.strokeOpacityRotType.x, 1.0f), shadowPad);
  float2 paddedHalf = halfSize + pad;
  float2 localOffset = quad[vid] * paddedHalf;
  float cr = cos(inst.sdf.strokeOpacityRotType.z);
  float sr = sin(inst.sdf.strokeOpacityRotType.z);
  float2 worldOffset =
      float2(localOffset.x * cr - localOffset.y * sr, localOffset.x * sr + localOffset.y * cr);
  float2 screenPos = center + worldOffset;
  float2 ndc = (screenPos / uniforms[0].viewport) * 2.0f - 1.0f;
  ndc.y = -ndc.y;

  RectVertexOut out;
  out.clip = float4(ndc, 0.0f, 1.0f);
  out.fragCenter = center;
  out.fragCosSin = float2(cr, sr);
  out.instanceId = iid;
  return out;
}

fragment float4 image_sdf_frag(RectFragmentIn in [[stage_in]], float4 fragCoord [[position]],
                               constant RoundedClipStack* clips [[buffer(0)]],
                               constant ImageInstance* instances [[buffer(1)]],
                               texture2d<float> tex [[texture(0)]],
                               sampler smpl [[sampler(0)]]) {
  float2 pixel = fragCoord.xy;
  float clipCoverage = roundedClipCoverage(pixel, clips[0]);
  if (clipCoverage <= 0.001f)
    discard_fragment();
  constant ImageInstance& inst = instances[in.instanceId];
  float2 halfSize = inst.sdf.rect.zw * 0.5f;
  float2 delta = pixel - in.fragCenter;
  float ca = in.fragCosSin.x;
  float sa = -in.fragCosSin.y;
  float2 p = float2(delta.x * ca - delta.y * sa, delta.x * sa + delta.y * ca);
  float d = roundedRectSDF(p, halfSize, inst.sdf.corners);
  float coverage = 1.0f - smoothstep(-0.75f, 0.75f, d);
  float2 local = p + halfSize;
  float2 denom = max(2.0f * halfSize, float2(1e-4f));
  float2 t = float2(local.x / denom.x, local.y / denom.y);
  float2 uv;
  if (inst.imageModePad.x < 0.5f) {
    uv = float2(mix(inst.uvBounds.x, inst.uvBounds.z, t.x), mix(inst.uvBounds.y, inst.uvBounds.w, t.y));
  } else {
    uv = float2(local.x * inst.texSizeInv.x, local.y * inst.texSizeInv.y);
  }
  float4 c = tex.sample(smpl, uv);
  float4 premul = inst.imageModePad.y > 0.5f ? c : float4(c.rgb * c.a, c.a);
  premul *= coverage * inst.sdf.strokeOpacityRotType.y * clipCoverage;
  if (premul.a < 0.001f)
    discard_fragment();
  return premul;
}

// -----------------------------------------------------------------------------
// Line capsule (sdf_line.vert + line.frag)
// -----------------------------------------------------------------------------

vertex RectVertexOut line_sdf_vert(uint vid [[vertex_id]], uint iid [[instance_id]],
                                   constant float2* quad [[buffer(0)]],
                                   constant RectInstance* instances [[buffer(1)]],
                                   constant DrawUniforms* uniforms [[buffer(2)]]) {
  RectInstance inst = instances[iid];
  float2 halfSize = inst.rect.zw * 0.5f;
  float2 center = inst.rect.xy + halfSize + uniforms[0].translation;
  float pad = max(inst.strokeOpacityRotType.x, 1.0f);
  float2 paddedHalf = halfSize + pad;
  float2 localOffset = quad[vid] * paddedHalf;
  float cosA = inst.corners.x;
  float sinA = inst.corners.y;
  float2 lineRotated =
      float2(localOffset.x * cosA - localOffset.y * sinA, localOffset.x * sinA + localOffset.y * cosA);
  float cr = cos(inst.strokeOpacityRotType.z);
  float sr = sin(inst.strokeOpacityRotType.z);
  float2 rotatedOffset =
      float2(lineRotated.x * cr - lineRotated.y * sr, lineRotated.x * sr + lineRotated.y * cr);
  float2 screenPos = center + rotatedOffset;
  float2 ndc = (screenPos / uniforms[0].viewport) * 2.0f - 1.0f;
  ndc.y = -ndc.y;

  RectVertexOut out;
  out.clip = float4(ndc, 0.0f, 1.0f);
  out.fragCenter = center;
  out.fragCosSin = float2(cr, sr);
  out.instanceId = iid;
  return out;
}

fragment float4 line_sdf_frag(RectFragmentIn in [[stage_in]], float4 fragCoord [[position]],
                              constant RoundedClipStack* clips [[buffer(0)]],
                              constant RectInstance* instances [[buffer(1)]]) {
  // Capsule stroke in line space: +u along segment, v perpendicular.
  // Real half-length is `inst.corners.z` (device px).
  float2 pixel = fragCoord.xy;
  float clipCoverage = roundedClipCoverage(pixel, clips[0]);
  if (clipCoverage <= 0.001f)
    discard_fragment();
  constant RectInstance& inst = instances[in.instanceId];
  float2 delta = pixel - in.fragCenter;
  float cosA = inst.corners.x;
  float sinA = inst.corners.y;
  float cr = in.fragCosSin.x;
  float sr = -in.fragCosSin.y;
  float2 dRot = float2(delta.x * cr - delta.y * sr, delta.x * sr + delta.y * cr);
  float u = dRot.x * cosA + dRot.y * sinA;
  float v = -dRot.x * sinA + dRot.y * cosA;
  float halfLen = inst.corners.z;
  float halfW = inst.strokeOpacityRotType.x * 0.5f;
  float2 p = float2(u, v);
  float2 pa = p - float2(-halfLen, 0.0f);
  float2 ba = float2(2.0f * halfLen, 0.0f);
  float denom = dot(ba, ba);
  float h = denom > 1e-8f ? clamp(dot(pa, ba) / denom, 0.0f, 1.0f) : 0.0f;
  float d = length(pa - ba * h) - halfW;
  float4 strokeColor = inst.strokeColor;
  float alpha = (1.0f - smoothstep(-0.75f, 0.75f, d)) * strokeColor.a * inst.strokeOpacityRotType.y * clipCoverage;
  if (alpha < 0.001f)
    discard_fragment();
  return float4(strokeColor.rgb * alpha, alpha);
}

// -----------------------------------------------------------------------------
// Path mesh (triangulated fill / expanded stroke — same convention as upstream lambda path shaders)
// -----------------------------------------------------------------------------

struct PathVertexIn {
  float2 pos [[attribute(0)]];
  float4 color [[attribute(1)]];
};

struct PathVertexOut {
  float4 clip [[position]];
  float2 fragPixelPos;
  float4 color;
};

vertex PathVertexOut path_vert(PathVertexIn in [[stage_in]], constant DrawUniforms* uniforms [[buffer(1)]]) {
  PathVertexOut out;
  float2 pixelPos = in.pos + uniforms[0].translation;
  float2 ndc = (pixelPos / uniforms[0].viewport) * 2.0f - 1.0f;
  ndc.y = -ndc.y;
  out.clip = float4(ndc, 0.0f, 1.0f);
  out.fragPixelPos = pixelPos;
  out.color = in.color;
  return out;
}

fragment float4 path_frag(PathVertexOut in [[stage_in]], constant RoundedClipStack* clips [[buffer(0)]]) {
  float clipCoverage = roundedClipCoverage(in.fragPixelPos, clips[0]);
  if (clipCoverage <= 0.001f)
    discard_fragment();
  float4 c = in.color;
  return float4(c.rgb * c.a * clipCoverage, c.a * clipCoverage);
}

// -----------------------------------------------------------------------------
// Glyph atlas (R8 coverage × premultiplied run color)
// -----------------------------------------------------------------------------

struct GlyphInstance {
  float2 origin;
  float2 axisX;
  float2 axisY;
  ushort4 uvTexels;
  half4 color;
};

struct GlyphVertexOut {
  float4 clip [[position]];
  float2 fragPixelPos;
  float2 uv;
  half4 color;
};

vertex GlyphVertexOut glyph_vert(uint vid [[vertex_id]], uint iid [[instance_id]],
                                 constant float2* quad [[buffer(0)]],
                                 constant GlyphInstance* instances [[buffer(1)]],
                                 constant DrawUniforms* uniforms [[buffer(2)]]) {
  GlyphInstance inst = instances[iid];
  float2 t = quad[vid] * 0.5f + 0.5f;
  float2 pixelPos = inst.origin + inst.axisX * t.x + inst.axisY * t.y + uniforms[0].translation;
  float2 ndc = (pixelPos / uniforms[0].viewport) * 2.0f - 1.0f;
  ndc.y = -ndc.y;
  float2 uvTex = mix(float2(inst.uvTexels.xy), float2(inst.uvTexels.zw), t);
  GlyphVertexOut out;
  out.clip = float4(ndc, 0.0f, 1.0f);
  out.fragPixelPos = pixelPos;
  out.uv = uvTex * uniforms[0].atlasInvSize;
  out.color = inst.color;
  return out;
}

fragment float4 glyph_frag(GlyphVertexOut in [[stage_in]], constant RoundedClipStack* clips [[buffer(0)]],
                           texture2d<float> atlas [[texture(0)]], sampler atlasSmpl [[sampler(0)]]) {
  // in.color is premultiplied (rgb already multiplied by alpha * opacity).
  // Scale by R8 coverage and return; the pipeline uses (One, OneMinusSrcAlpha) premul blending.
  float clipCoverage = roundedClipCoverage(in.fragPixelPos, clips[0]);
  if (clipCoverage <= 0.001f)
    discard_fragment();
  float cov = atlas.sample(atlasSmpl, in.uv).r;
  if (cov < 0.001f)
    discard_fragment();
  float4 c = float4(in.color);
  return float4(c.rgb * cov * clipCoverage, c.a * cov * clipCoverage);
}
