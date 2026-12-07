#pragma once

#include <Lambda/Graphics/Styles.hpp>

#include "Graphics/Metal/MetalCanvasTypes.hpp"
#include "Graphics/PathFlattener.hpp"

#include <cstdint>
#include <array>
#include <memory>
#include <vector>

#if defined(__APPLE__)
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#endif

namespace lambdaui {

struct MetalFrameRecorder;

/**
 * Metal device, pipelines, static geometry, and per-frame GPU arenas for instance/path data.
 * Owned by `MetalCanvas`; keeps buffer pools co-located with the PSOs that consume them.
 */
class MetalDeviceResources {
public:
  static constexpr std::size_t kFramesInFlight = 3;

  explicit MetalDeviceResources(CAMetalLayer* layer);
  MetalDeviceResources(id<MTLDevice> device, MTLPixelFormat pixelFormat);
  ~MetalDeviceResources();

  MetalDeviceResources(const MetalDeviceResources&) = delete;
  MetalDeviceResources& operator=(const MetalDeviceResources&) = delete;
  MetalDeviceResources(MetalDeviceResources&&) = delete;
  MetalDeviceResources& operator=(MetalDeviceResources&&) = delete;

  CAMetalLayer* layer() const { return layer_; }
  MTLPixelFormat pixelFormat() const { return pixelFormat_; }
  id<MTLDevice> device() const;
  id<MTLCommandQueue> queue() const;
  id<MTLRenderPipelineState> rectPSO(BlendMode mode, std::uint32_t sampleCount = 1);
  id<MTLRenderPipelineState> linePSO(BlendMode mode, std::uint32_t sampleCount = 1);
  id<MTLRenderPipelineState> pathPSO(BlendMode mode, std::uint32_t sampleCount = 1);
  id<MTLRenderPipelineState> glyphPSO(BlendMode mode, std::uint32_t sampleCount = 1);
  id<MTLRenderPipelineState> imagePSO(BlendMode mode, std::uint32_t sampleCount = 1);
  id<MTLSamplerState> linearSampler() const;
  id<MTLSamplerState> repeatSampler() const;
  id<MTLBuffer> quadBuffer() const;
  void advanceFrame();

  std::uint32_t uploadRectOps(std::vector<MetalRectOp>& ops, std::vector<MetalOpRef> const& opOrder);
  std::uint32_t uploadImageOps(std::vector<MetalImageOp>& ops, std::vector<MetalOpRef> const& opOrder);
  /// Copy path vertices into the path arena (no-op if empty).
  void uploadPathVertices(const std::vector<PathVertex>& pathVerts);

  std::uint32_t uploadGlyphInstances(MetalFrameRecorder& recorder);
  void reserveDrawStateBuffers(std::uint32_t uniformCount, std::uint32_t roundedClipCount);

  id<MTLBuffer> instanceArenaBuffer() const { return instanceArena_.buffer(currentFrameIndex_); }
  id<MTLBuffer> imageInstanceArenaBuffer() const { return imageInstanceArena_.buffer(currentFrameIndex_); }
  id<MTLBuffer> pathVertexArenaBuffer() const { return pathVertexArena_.buffer(currentFrameIndex_); }
  id<MTLBuffer> glyphInstanceArenaBuffer() const { return glyphInstanceArena_.buffer(currentFrameIndex_); }
  id<MTLBuffer> drawUniformArenaBuffer() const { return drawUniformArena_.buffer(currentFrameIndex_); }
  id<MTLBuffer> roundedClipArenaBuffer() const { return roundedClipArena_.buffer(currentFrameIndex_); }
  std::size_t currentFrameIndex() const noexcept { return currentFrameIndex_; }

private:
  struct MetalRingArena {
    std::array<id<MTLBuffer>, kFramesInFlight> buffers{};
    std::array<std::size_t, kFramesInFlight> capacities{};

    id<MTLBuffer> buffer(std::size_t frameIdx) const { return buffers[frameIdx]; }
    void ensureCapacity(id<MTLDevice> device, std::size_t frameIdx, std::size_t requiredBytes);
  };

  struct SharedContext;
  static std::shared_ptr<SharedContext> acquireSharedContext(id<MTLDevice> device);

  CAMetalLayer* layer_{nil};
  MTLPixelFormat pixelFormat_{MTLPixelFormatBGRA8Unorm};
  std::shared_ptr<SharedContext> shared_;

  MetalRingArena instanceArena_;
  MetalRingArena imageInstanceArena_;
  MetalRingArena pathVertexArena_;
  MetalRingArena glyphInstanceArena_;
  MetalRingArena drawUniformArena_;
  MetalRingArena roundedClipArena_;
  std::size_t currentFrameIndex_ = kFramesInFlight - 1;
};

} // namespace lambdaui
