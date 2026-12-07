#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <simd/simd.h>

#include "Graphics/Metal/MetalDeviceResources.hpp"
#include "Graphics/Metal/MetalFrameRecorder.hpp"
#include "Graphics/Metal/MetalShaderLibrary.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <stdexcept>

namespace lambdaui {

namespace {

constexpr NSUInteger kQuadStripCount = 4;

std::uint32_t blendModeKey(BlendMode m) { return static_cast<std::uint32_t>(static_cast<int>(m)); }

std::uint32_t normalizedSampleCount(std::uint32_t sampleCount) { return std::max(sampleCount, 1u); }

std::uint32_t pipelineKey(BlendMode mode, std::uint32_t sampleCount, std::uint32_t salt = 0) {
  return blendModeKey(mode) ^ (normalizedSampleCount(sampleCount) << 24) ^ salt;
}

void setPipelineSampleCount(MTLRenderPipelineDescriptor* descriptor, std::uint32_t sampleCount) {
  NSUInteger const count = static_cast<NSUInteger>(normalizedSampleCount(sampleCount));
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 130000
  if (@available(macOS 13.0, *)) {
    descriptor.rasterSampleCount = count;
    return;
  }
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  descriptor.sampleCount = count;
#pragma clang diagnostic pop
}

void setSrcOverBlend(MTLRenderPipelineColorAttachmentDescriptor* att) {
  att.blendingEnabled = YES;
  att.rgbBlendOperation = MTLBlendOperationAdd;
  att.alphaBlendOperation = MTLBlendOperationAdd;
  // Fragment output is premultiplied; matches glyph pipeline and Porter–Duff factors below.
  att.sourceRGBBlendFactor = MTLBlendFactorOne;
  att.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  att.sourceAlphaBlendFactor = MTLBlendFactorOne;
  att.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
}

void applyBlendModeToAttachment(MTLRenderPipelineColorAttachmentDescriptor* att, BlendMode mode) {
  setSrcOverBlend(att);
  switch (mode) {
  case BlendMode::Normal:
  case BlendMode::SrcOver:
    return;
  case BlendMode::Multiply:
    att.sourceRGBBlendFactor = MTLBlendFactorDestinationColor;
    att.sourceAlphaBlendFactor = MTLBlendFactorDestinationAlpha;
    return;
  case BlendMode::Screen:
    att.sourceRGBBlendFactor = MTLBlendFactorOneMinusDestinationColor;
    att.destinationRGBBlendFactor = MTLBlendFactorOne;
    return;
  case BlendMode::Darken:
    att.rgbBlendOperation = MTLBlendOperationMin;
    att.destinationRGBBlendFactor = MTLBlendFactorOne;
    return;
  case BlendMode::Lighten:
    att.rgbBlendOperation = MTLBlendOperationMax;
    att.destinationRGBBlendFactor = MTLBlendFactorOne;
    return;
  case BlendMode::Clear:
    att.sourceRGBBlendFactor = MTLBlendFactorZero;
    att.destinationRGBBlendFactor = MTLBlendFactorZero;
    att.sourceAlphaBlendFactor = MTLBlendFactorZero;
    att.destinationAlphaBlendFactor = MTLBlendFactorZero;
    return;
  case BlendMode::Src:
    att.destinationRGBBlendFactor = MTLBlendFactorZero;
    att.destinationAlphaBlendFactor = MTLBlendFactorZero;
    return;
  case BlendMode::Dst:
    att.sourceRGBBlendFactor = MTLBlendFactorZero;
    att.destinationRGBBlendFactor = MTLBlendFactorOne;
    att.sourceAlphaBlendFactor = MTLBlendFactorZero;
    att.destinationAlphaBlendFactor = MTLBlendFactorOne;
    return;
  case BlendMode::DstOver:
    att.sourceRGBBlendFactor = MTLBlendFactorOneMinusDestinationAlpha;
    att.destinationRGBBlendFactor = MTLBlendFactorOne;
    att.sourceAlphaBlendFactor = MTLBlendFactorOneMinusDestinationAlpha;
    att.destinationAlphaBlendFactor = MTLBlendFactorOne;
    return;
  case BlendMode::SrcIn:
    att.sourceRGBBlendFactor = MTLBlendFactorDestinationAlpha;
    att.destinationRGBBlendFactor = MTLBlendFactorZero;
    att.sourceAlphaBlendFactor = MTLBlendFactorDestinationAlpha;
    att.destinationAlphaBlendFactor = MTLBlendFactorZero;
    return;
  case BlendMode::DstIn:
    att.sourceRGBBlendFactor = MTLBlendFactorZero;
    att.destinationRGBBlendFactor = MTLBlendFactorSourceAlpha;
    att.sourceAlphaBlendFactor = MTLBlendFactorZero;
    att.destinationAlphaBlendFactor = MTLBlendFactorSourceAlpha;
    return;
  case BlendMode::SrcOut:
    att.sourceRGBBlendFactor = MTLBlendFactorOneMinusDestinationAlpha;
    att.destinationRGBBlendFactor = MTLBlendFactorZero;
    att.sourceAlphaBlendFactor = MTLBlendFactorOneMinusDestinationAlpha;
    att.destinationAlphaBlendFactor = MTLBlendFactorZero;
    return;
  case BlendMode::DstOut:
    att.sourceRGBBlendFactor = MTLBlendFactorZero;
    att.sourceAlphaBlendFactor = MTLBlendFactorZero;
    return;
  default:
    // Overlay / soft-light / non-separable / Xor / SrcAtop / DstAtop: approximate as Normal until shader blend.
    return;
  }
}

id<MTLRenderPipelineState> makePipeline(id<MTLDevice> device, id<MTLLibrary> lib, NSString* vert, NSString* frag,
                                        MTLPixelFormat colorFormat, BlendMode blendMode,
                                        std::uint32_t sampleCount) {
  id<MTLFunction> vf = [lib newFunctionWithName:vert];
  id<MTLFunction> ff = [lib newFunctionWithName:frag];
  if (!vf || !ff) {
    return nil;
  }
  MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
  d.vertexFunction = vf;
  d.fragmentFunction = ff;
  setPipelineSampleCount(d, sampleCount);
  d.colorAttachments[0].pixelFormat = colorFormat;
  applyBlendModeToAttachment(d.colorAttachments[0], blendMode);
  NSError* err = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:d error:&err];
  if (!pso && err) {
    NSLog(@"Lambda MetalDeviceResources: pipeline error: %@", err);
  }
  return pso;
}

id<MTLRenderPipelineState> makePathPipeline(id<MTLDevice> device, id<MTLLibrary> lib, MTLPixelFormat colorFormat,
                                            BlendMode blendMode, std::uint32_t sampleCount) {
  id<MTLFunction> vf = [lib newFunctionWithName:@"path_vert"];
  id<MTLFunction> ff = [lib newFunctionWithName:@"path_frag"];
  if (!vf || !ff) {
    return nil;
  }
  MTLVertexDescriptor* vd = [[MTLVertexDescriptor alloc] init];
  vd.attributes[0].format = MTLVertexFormatFloat2;
  vd.attributes[0].offset = 0;
  vd.attributes[0].bufferIndex = 0;
  vd.attributes[1].format = MTLVertexFormatFloat4;
  vd.attributes[1].offset = 8;
  vd.attributes[1].bufferIndex = 0;
  vd.layouts[0].stride = sizeof(PathVertex);
  vd.layouts[0].stepRate = 1;
  vd.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;

  MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
  d.vertexFunction = vf;
  d.fragmentFunction = ff;
  d.vertexDescriptor = vd;
  setPipelineSampleCount(d, sampleCount);
  d.colorAttachments[0].pixelFormat = colorFormat;
  applyBlendModeToAttachment(d.colorAttachments[0], blendMode);
  NSError* err = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:d error:&err];
  if (!pso && err) {
    NSLog(@"Lambda MetalDeviceResources: path pipeline error: %@", err);
  }
  return pso;
}

id<MTLRenderPipelineState> makeGlyphPipeline(id<MTLDevice> device, id<MTLLibrary> lib, MTLPixelFormat colorFormat, BlendMode blendMode,
                                             std::uint32_t sampleCount) {
  (void)blendMode;

  id<MTLFunction> vf = [lib newFunctionWithName:@"glyph_vert"];
  id<MTLFunction> ff = [lib newFunctionWithName:@"glyph_frag"];
  if (!vf || !ff) {
    return nil;
  }
  MTLVertexDescriptor* vd = [[MTLVertexDescriptor alloc] init];
  vd.attributes[0].format = MTLVertexFormatFloat2;
  vd.attributes[0].offset = 0;
  vd.attributes[0].bufferIndex = 0;
  vd.attributes[1].format = MTLVertexFormatFloat2;
  vd.attributes[1].offset = 8;
  vd.attributes[1].bufferIndex = 0;
  vd.attributes[2].format = MTLVertexFormatFloat4;
  vd.attributes[2].offset = 16;
  vd.attributes[2].bufferIndex = 0;
  // Must match `sizeof(MetalGlyphVertex)` (pos + uv + premul color).
  vd.layouts[0].stride = sizeof(MetalGlyphVertex);
  vd.layouts[0].stepRate = 1;
  vd.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;

  MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
  d.vertexFunction = vf;
  d.fragmentFunction = ff;
  d.vertexDescriptor = vd;
  setPipelineSampleCount(d, sampleCount);
  d.colorAttachments[0].pixelFormat = colorFormat;
  // Glyphs are composited as premultiplied alpha: source rgb is already multiplied by alpha,
  // so use (One, OneMinusSrcAlpha) rather than the straight-alpha (SourceAlpha, OneMinusSrcAlpha).
  auto* att = d.colorAttachments[0];
  att.blendingEnabled = YES;
  att.rgbBlendOperation = MTLBlendOperationAdd;
  att.alphaBlendOperation = MTLBlendOperationAdd;
  att.sourceRGBBlendFactor = MTLBlendFactorOne;
  att.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  att.sourceAlphaBlendFactor = MTLBlendFactorOne;
  att.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  NSError* err = nil;
  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:d error:&err];
  if (!pso && err) {
    NSLog(@"Lambda MetalDeviceResources: glyph pipeline error: %@", err);
  }
  return pso;
}

template <typename Factory>
id<MTLRenderPipelineState> cachedPSO(
    std::unordered_map<std::uint32_t, id<MTLRenderPipelineState>>& cache,
    std::uint32_t key, char const* errorMessage, Factory&& create) {
  if (auto it = cache.find(key); it != cache.end()) {
    return it->second;
  }
  id<MTLRenderPipelineState> pso = create();
  if (!pso) {
    throw std::runtime_error(errorMessage);
  }
  cache[key] = pso;
  return pso;
}

template <typename Op, typename Instance, typename Arena, MetalOpRef::Kind Kind>
std::uint32_t uploadInstanceOps(id<MTLDevice> device, std::size_t frameIdx,
                                std::vector<Op>& ops, std::vector<MetalOpRef> const& opOrder,
                                Arena& arena) {
  std::uint32_t uploadCount = 0;
  for (Op const& op : ops) {
    if (!op.externalInstanceBuffer) {
      ++uploadCount;
    }
  }
  arena.ensureCapacity(device, frameIdx, static_cast<std::size_t>(uploadCount) * sizeof(Instance));
  if (uploadCount == 0) {
    return 0;
  }
  auto* dst = static_cast<Instance*>([arena.buffer(frameIdx) contents]);
  std::uint32_t cursor = 0;
  for (MetalOpRef const& ref : opOrder) {
    if (ref.kind != Kind) {
      continue;
    }
    Op& op = ops[ref.index];
    if (op.externalInstanceBuffer) {
      continue;
    }
    op.arenaInstanceIndex = cursor;
    dst[cursor] = op.inst;
    ++cursor;
  }
  return cursor;
}

} // namespace

id<MTLRenderPipelineState> MetalDeviceResources::rectPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(rectPSOCache_, pipelineKey(mode, sampleCount),
                   "MetalDeviceResources: rect pipeline creation failed", [&] {
                     return makePipeline(device_, lib_, @"rect_sdf_vert", @"rect_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::linePSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(linePSOCache_, pipelineKey(mode, sampleCount),
                   "MetalDeviceResources: line pipeline creation failed", [&] {
                     return makePipeline(device_, lib_, @"line_sdf_vert", @"line_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::pathPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(pathPSOCache_, pipelineKey(mode, sampleCount),
                   "MetalDeviceResources: path pipeline creation failed", [&] {
                     return makePathPipeline(device_, lib_, pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::glyphPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(glyphPSOCache_, pipelineKey(mode, sampleCount, 0x47595049u),
                   "MetalDeviceResources: glyph pipeline creation failed", [&] {
                     return makeGlyphPipeline(device_, lib_, pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::imagePSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(imagePSOCache_, pipelineKey(mode, sampleCount, 0x494d4749u),
                   "MetalDeviceResources: image pipeline creation failed", [&] {
                     return makePipeline(device_, lib_, @"image_sdf_vert", @"image_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

void MetalDeviceResources::initCommonResources() {
  queue_ = [device_ newCommandQueue];
  lib_ = lambdaui::detail::lambdauiLoadShaderLibrary(device_);

  static const vector_float2 kQuadStrip[kQuadStripCount] = {
      {-1.f, -1.f},
      {1.f, -1.f},
      {-1.f, 1.f},
      {1.f, 1.f},
  };
  quadBuffer_ = [device_ newBufferWithBytes:kQuadStrip length:sizeof(kQuadStrip) options:MTLResourceStorageModeShared];

  auto makeSampler = [&](MTLSamplerAddressMode addressMode) {
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterLinear;
    sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.sAddressMode = addressMode;
    sd.tAddressMode = addressMode;
    return [device_ newSamplerStateWithDescriptor:sd];
  };
  linearSampler_ = makeSampler(MTLSamplerAddressModeClampToEdge);
  repeatSampler_ = makeSampler(MTLSamplerAddressModeRepeat);
}

MetalDeviceResources::MetalDeviceResources(CAMetalLayer* layer) : layer_(layer) {
  device_ = layer_.device ? layer_.device : MTLCreateSystemDefaultDevice();
  layer_.device = device_;
  layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
  layer_.framebufferOnly = YES;
  pixelFormat_ = layer_.pixelFormat;
  initCommonResources();
}

MetalDeviceResources::MetalDeviceResources(id<MTLDevice> device, MTLPixelFormat pixelFormat)
    : pixelFormat_(pixelFormat == MTLPixelFormatInvalid ? MTLPixelFormatBGRA8Unorm : pixelFormat),
      device_(device ? device : MTLCreateSystemDefaultDevice()) {
  initCommonResources();
}

MetalDeviceResources::~MetalDeviceResources() = default;

void MetalDeviceResources::advanceFrame() {
  currentFrameIndex_ = (currentFrameIndex_ + 1) % kFramesInFlight;
}

void MetalDeviceResources::MetalRingArena::ensureCapacity(id<MTLDevice> device,
                                                          std::size_t frameIdx,
                                                          std::size_t requiredBytes) {
  if (requiredBytes == 0 || requiredBytes <= capacities[frameIdx]) {
    return;
  }
  std::size_t const newCap =
      capacities[frameIdx] == 0 ? requiredBytes : std::max(requiredBytes, capacities[frameIdx] * 2);
  buffers[frameIdx] = [device newBufferWithLength:static_cast<NSUInteger>(newCap)
                                          options:MTLResourceStorageModeShared];
  capacities[frameIdx] = newCap;
}

std::uint32_t MetalDeviceResources::uploadRectOps(std::vector<MetalRectOp>& ops,
                                                  std::vector<MetalOpRef> const& opOrder) {
  return uploadInstanceOps<MetalRectOp, MetalRectInstance, MetalRingArena, MetalOpRef::Rect>(
      device_, currentFrameIndex_, ops, opOrder, instanceArena_);
}

void MetalDeviceResources::uploadPathVertices(const std::vector<PathVertex>& pathVerts) {
  const std::size_t pathVertBytes = pathVerts.size() * sizeof(PathVertex);
  pathVertexArena_.ensureCapacity(device_, currentFrameIndex_, pathVertBytes);
  if (pathVertBytes == 0) {
    return;
  }
  std::memcpy([pathVertexArena_.buffer(currentFrameIndex_) contents], pathVerts.data(), pathVertBytes);
}

std::uint32_t MetalDeviceResources::uploadGlyphVertices(MetalFrameRecorder& recorder) {
  std::uint32_t uploadVerts = 0;
  for (MetalGlyphOp const& op : recorder.glyphOps) {
    if (!op.externalVertexBuffer) {
      uploadVerts += op.glyphVertexCount;
    }
  }
  const std::size_t bytes = static_cast<std::size_t>(uploadVerts) * sizeof(MetalGlyphVertex);
  glyphVertexArena_.ensureCapacity(device_, currentFrameIndex_, bytes);
  if (bytes == 0) {
    return 0;
  }
  auto* dst = static_cast<MetalGlyphVertex*>([glyphVertexArena_.buffer(currentFrameIndex_) contents]);
  std::uint32_t cursor = 0;
  for (MetalOpRef const& ref : recorder.opOrder) {
    if (ref.kind != MetalOpRef::Glyph) {
      continue;
    }
    MetalGlyphOp& op = recorder.glyphOps[ref.index];
    if (op.externalVertexBuffer || op.glyphVertexCount == 0) {
      continue;
    }
    MetalGlyphVertex const* src =
        op.borrowedVertices ? op.borrowedVertices : (recorder.glyphVerts.data() + op.ownedVertexStart);
    assert(src != nullptr);
    op.glyphStart = cursor;
    bool const hasTranslation = op.bakeTranslation.x != 0.f || op.bakeTranslation.y != 0.f;
    bool const hasOpacity = op.bakeOpacity < 0.9999f;
    if (!hasTranslation && !hasOpacity) {
      std::memcpy(dst + cursor, src, static_cast<std::size_t>(op.glyphVertexCount) * sizeof(MetalGlyphVertex));
    } else if (!hasOpacity) {
      vector_float2 const t = op.bakeTranslation;
      MetalGlyphVertex* out = dst + cursor;
      for (std::uint32_t i = 0; i < op.glyphVertexCount; ++i) {
        MetalGlyphVertex v = src[i];
        v.pos += t;
        out[i] = v;
      }
    } else {
      vector_float2 const t = op.bakeTranslation;
      float const opacity = op.bakeOpacity;
      MetalGlyphVertex* out = dst + cursor;
      for (std::uint32_t i = 0; i < op.glyphVertexCount; ++i) {
        MetalGlyphVertex v = src[i];
        v.pos += t;
        v.color *= opacity;
        out[i] = v;
      }
    }
    cursor += op.glyphVertexCount;
  }
  return cursor;
}

std::uint32_t MetalDeviceResources::uploadImageOps(std::vector<MetalImageOp>& ops,
                                                   std::vector<MetalOpRef> const& opOrder) {
  return uploadInstanceOps<MetalImageOp, MetalImageInstance, MetalRingArena, MetalOpRef::Image>(
      device_, currentFrameIndex_, ops, opOrder, imageInstanceArena_);
}

void MetalDeviceResources::reserveDrawStateBuffers(std::uint32_t uniformCount, std::uint32_t roundedClipCount) {
  drawUniformArena_.ensureCapacity(device_, currentFrameIndex_,
                                   static_cast<std::size_t>(uniformCount) * sizeof(MetalDrawUniforms));
  roundedClipArena_.ensureCapacity(device_, currentFrameIndex_,
                                   static_cast<std::size_t>(roundedClipCount) * sizeof(MetalRoundedClipStack));
}

} // namespace lambdaui
