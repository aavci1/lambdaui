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
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace lambdaui {

namespace {

constexpr NSUInteger kQuadStripCount = 4;

std::uint32_t blendModeKey(BlendMode m) {
  if (m == BlendMode::SrcOver) {
    m = BlendMode::Normal;
  }
  return static_cast<std::uint32_t>(static_cast<int>(m));
}

std::uint32_t normalizedSampleCount(std::uint32_t sampleCount) { return std::max(sampleCount, 1u); }

std::uint64_t pipelineKey(MTLPixelFormat pixelFormat, BlendMode mode, std::uint32_t sampleCount,
                          std::uint32_t salt = 0) {
  std::uint32_t const low = blendModeKey(mode) ^ (normalizedSampleCount(sampleCount) << 24) ^ salt;
  return (static_cast<std::uint64_t>(pixelFormat) << 32) | static_cast<std::uint64_t>(low);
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

template <typename Factory>
id<MTLRenderPipelineState> cachedPSO(
    std::mutex& mutex,
    std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>>& cache,
    std::uint64_t key, char const* errorMessage, Factory&& create) {
  std::lock_guard<std::mutex> lock(mutex);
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

struct MetalDeviceResources::SharedContext {
  id<MTLDevice> device{nil};
  id<MTLCommandQueue> queue{nil};
  id<MTLLibrary> lib{nil};
  id<MTLBuffer> quadBuffer{nil};
  id<MTLSamplerState> linearSampler{nil};
  id<MTLSamplerState> repeatSampler{nil};
  std::mutex psoMutex;
  std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>> rectPSOCache;
  std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>> linePSOCache;
  std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>> pathPSOCache;
  std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>> glyphPSOCache;
  std::unordered_map<std::uint64_t, id<MTLRenderPipelineState>> imagePSOCache;

  explicit SharedContext(id<MTLDevice> dev) : device(dev) {
    queue = [device newCommandQueue];
    lib = lambdaui::detail::lambdauiLoadShaderLibrary(device);

    static const vector_float2 kQuadStrip[kQuadStripCount] = {
        {-1.f, -1.f},
        {1.f, -1.f},
        {-1.f, 1.f},
        {1.f, 1.f},
    };
    quadBuffer = [device newBufferWithBytes:kQuadStrip length:sizeof(kQuadStrip) options:MTLResourceStorageModeShared];

    auto makeSampler = [&](MTLSamplerAddressMode addressMode) {
      MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
      sd.minFilter = MTLSamplerMinMagFilterLinear;
      sd.magFilter = MTLSamplerMinMagFilterLinear;
      sd.sAddressMode = addressMode;
      sd.tAddressMode = addressMode;
      return [device newSamplerStateWithDescriptor:sd];
    };
    linearSampler = makeSampler(MTLSamplerAddressModeClampToEdge);
    repeatSampler = makeSampler(MTLSamplerAddressModeRepeat);
  }
};

std::shared_ptr<MetalDeviceResources::SharedContext> MetalDeviceResources::acquireSharedContext(id<MTLDevice> device) {
  static std::mutex cacheMutex;
  static std::unordered_map<void*, std::weak_ptr<MetalDeviceResources::SharedContext>> cache;
  void* const key = (__bridge void*)device;
  std::lock_guard<std::mutex> lock(cacheMutex);
  if (auto it = cache.find(key); it != cache.end()) {
    if (auto existing = it->second.lock()) {
      return existing;
    }
  }
  auto created = std::make_shared<MetalDeviceResources::SharedContext>(device);
  cache[key] = created;
  return created;
}

id<MTLDevice> MetalDeviceResources::device() const { return shared_->device; }
id<MTLCommandQueue> MetalDeviceResources::queue() const { return shared_->queue; }
id<MTLSamplerState> MetalDeviceResources::linearSampler() const { return shared_->linearSampler; }
id<MTLSamplerState> MetalDeviceResources::repeatSampler() const { return shared_->repeatSampler; }
id<MTLBuffer> MetalDeviceResources::quadBuffer() const { return shared_->quadBuffer; }

id<MTLRenderPipelineState> MetalDeviceResources::rectPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(shared_->psoMutex, shared_->rectPSOCache, pipelineKey(pixelFormat_, mode, sampleCount),
                   "MetalDeviceResources: rect pipeline creation failed", [&] {
                     return makePipeline(shared_->device, shared_->lib, @"rect_sdf_vert", @"rect_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::linePSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(shared_->psoMutex, shared_->linePSOCache, pipelineKey(pixelFormat_, mode, sampleCount),
                   "MetalDeviceResources: line pipeline creation failed", [&] {
                     return makePipeline(shared_->device, shared_->lib, @"line_sdf_vert", @"line_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::pathPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(shared_->psoMutex, shared_->pathPSOCache, pipelineKey(pixelFormat_, mode, sampleCount),
                   "MetalDeviceResources: path pipeline creation failed", [&] {
                     return makePathPipeline(shared_->device, shared_->lib, pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::glyphPSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(shared_->psoMutex, shared_->glyphPSOCache,
                   pipelineKey(pixelFormat_, mode, sampleCount, 0x47595049u),
                   "MetalDeviceResources: glyph pipeline creation failed", [&] {
                     return makePipeline(shared_->device, shared_->lib, @"glyph_vert", @"glyph_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

id<MTLRenderPipelineState> MetalDeviceResources::imagePSO(BlendMode mode, std::uint32_t sampleCount) {
  sampleCount = normalizedSampleCount(sampleCount);
  return cachedPSO(shared_->psoMutex, shared_->imagePSOCache,
                   pipelineKey(pixelFormat_, mode, sampleCount, 0x494d4749u),
                   "MetalDeviceResources: image pipeline creation failed", [&] {
                     return makePipeline(shared_->device, shared_->lib, @"image_sdf_vert", @"image_sdf_frag",
                                         pixelFormat_, mode, sampleCount);
                   });
}

MetalDeviceResources::MetalDeviceResources(CAMetalLayer* layer) : layer_(layer) {
  id<MTLDevice> dev = layer_.device ? layer_.device : MTLCreateSystemDefaultDevice();
  layer_.device = dev;
  layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
  layer_.framebufferOnly = YES;
  pixelFormat_ = layer_.pixelFormat;
  shared_ = acquireSharedContext(dev);
}

MetalDeviceResources::MetalDeviceResources(id<MTLDevice> device, MTLPixelFormat pixelFormat)
    : pixelFormat_(pixelFormat == MTLPixelFormatInvalid ? MTLPixelFormatBGRA8Unorm : pixelFormat),
      shared_(acquireSharedContext(device ? device : MTLCreateSystemDefaultDevice())) {}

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
  id<MTLBuffer> buf = [device newBufferWithLength:static_cast<NSUInteger>(newCap)
                                          options:MTLResourceStorageModeShared];
  if (!buf) {
    throw std::runtime_error("MetalDeviceResources: failed to allocate ring buffer");
  }
  buffers[frameIdx] = buf;
  capacities[frameIdx] = newCap;
}

std::uint32_t MetalDeviceResources::uploadRectOps(std::vector<MetalRectOp>& ops,
                                                  std::vector<MetalOpRef> const& opOrder) {
  return uploadInstanceOps<MetalRectOp, MetalRectInstance, MetalRingArena, MetalOpRef::Rect>(
      shared_->device, currentFrameIndex_, ops, opOrder, instanceArena_);
}

void MetalDeviceResources::uploadPathVertices(const std::vector<PathVertex>& pathVerts) {
  const std::size_t pathVertBytes = pathVerts.size() * sizeof(PathVertex);
  pathVertexArena_.ensureCapacity(shared_->device, currentFrameIndex_, pathVertBytes);
  if (pathVertBytes == 0) {
    return;
  }
  std::memcpy([pathVertexArena_.buffer(currentFrameIndex_) contents], pathVerts.data(), pathVertBytes);
}

std::uint32_t MetalDeviceResources::uploadGlyphInstances(MetalFrameRecorder& recorder) {
  std::uint32_t uploadInstances = 0;
  for (MetalGlyphOp const& op : recorder.glyphOps) {
    if (!op.externalInstanceBuffer) {
      uploadInstances += op.glyphInstanceCount;
    }
  }
  const std::size_t bytes = static_cast<std::size_t>(uploadInstances) * sizeof(MetalGlyphInstance);
  glyphInstanceArena_.ensureCapacity(shared_->device, currentFrameIndex_, bytes);
  if (bytes == 0) {
    return 0;
  }
  auto* dst = static_cast<MetalGlyphInstance*>([glyphInstanceArena_.buffer(currentFrameIndex_) contents]);
  std::uint32_t cursor = 0;
  for (MetalOpRef const& ref : recorder.opOrder) {
    if (ref.kind != MetalOpRef::Glyph) {
      continue;
    }
    MetalGlyphOp& op = recorder.glyphOps[ref.index];
    if (op.externalInstanceBuffer || op.glyphInstanceCount == 0) {
      continue;
    }
    MetalGlyphInstance const* src =
        op.borrowedInstances ? op.borrowedInstances : (recorder.glyphInstances.data() + op.ownedInstanceStart);
    assert(src != nullptr);
    op.glyphStart = cursor;
    bool const hasTranslation = op.bakeTranslation.x != 0.f || op.bakeTranslation.y != 0.f;
    bool const hasOpacity = op.bakeOpacity < 0.9999f;
    if (!hasTranslation && !hasOpacity) {
      std::memcpy(dst + cursor, src, static_cast<std::size_t>(op.glyphInstanceCount) * sizeof(MetalGlyphInstance));
    } else if (!hasOpacity) {
      vector_float2 const t = op.bakeTranslation;
      MetalGlyphInstance* out = dst + cursor;
      for (std::uint32_t i = 0; i < op.glyphInstanceCount; ++i) {
        MetalGlyphInstance inst = src[i];
        inst.origin += t;
        out[i] = inst;
      }
    } else {
      vector_float2 const t = op.bakeTranslation;
      float const opacity = op.bakeOpacity;
      MetalGlyphInstance* out = dst + cursor;
      for (std::uint32_t i = 0; i < op.glyphInstanceCount; ++i) {
        MetalGlyphInstance inst = src[i];
        inst.origin += t;
        inst.color[0] = static_cast<__fp16>(static_cast<float>(inst.color[0]) * opacity);
        inst.color[1] = static_cast<__fp16>(static_cast<float>(inst.color[1]) * opacity);
        inst.color[2] = static_cast<__fp16>(static_cast<float>(inst.color[2]) * opacity);
        inst.color[3] = static_cast<__fp16>(static_cast<float>(inst.color[3]) * opacity);
        out[i] = inst;
      }
    }
    cursor += op.glyphInstanceCount;
  }
  return cursor;
}

std::uint32_t MetalDeviceResources::uploadImageOps(std::vector<MetalImageOp>& ops,
                                                   std::vector<MetalOpRef> const& opOrder) {
  return uploadInstanceOps<MetalImageOp, MetalImageInstance, MetalRingArena, MetalOpRef::Image>(
      shared_->device, currentFrameIndex_, ops, opOrder, imageInstanceArena_);
}

void MetalDeviceResources::reserveDrawStateBuffers(std::uint32_t uniformCount, std::uint32_t roundedClipCount) {
  drawUniformArena_.ensureCapacity(shared_->device, currentFrameIndex_,
                                   static_cast<std::size_t>(uniformCount) * sizeof(MetalDrawUniforms));
  roundedClipArena_.ensureCapacity(shared_->device, currentFrameIndex_,
                                   static_cast<std::size_t>(roundedClipCount) * sizeof(MetalRoundedClipStack));
}

} // namespace lambdaui
