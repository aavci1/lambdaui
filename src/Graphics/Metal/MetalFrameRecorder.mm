#import <Metal/Metal.h>

#include "Graphics/Metal/MetalFrameRecorder.hpp"

namespace lambdaui {

MetalFrameRecorder::~MetalFrameRecorder() {
  clear();
}

MetalFrameRecorder::MetalFrameRecorder(MetalFrameRecorder&& other) noexcept
    : rectOps(std::move(other.rectOps)),
      imageOps(std::move(other.imageOps)),
      pathOps(std::move(other.pathOps)),
      glyphOps(std::move(other.glyphOps)),
      opOrder(std::move(other.opOrder)),
      roundedClips(std::move(other.roundedClips)),
      pathVerts(std::move(other.pathVerts)),
      glyphInstances(std::move(other.glyphInstances)),
      glyphInstanceCount(other.glyphInstanceCount),
      preparedRectInstanceBuffer(other.preparedRectInstanceBuffer),
      preparedRectInstanceCapacity(other.preparedRectInstanceCapacity),
      preparedImageInstanceBuffer(other.preparedImageInstanceBuffer),
      preparedImageInstanceCapacity(other.preparedImageInstanceCapacity),
      preparedPathVertexBuffer(other.preparedPathVertexBuffer),
      preparedPathVertexCapacity(other.preparedPathVertexCapacity),
      preparedGlyphInstanceBuffer(other.preparedGlyphInstanceBuffer),
      preparedGlyphInstanceCapacity(other.preparedGlyphInstanceCapacity),
      glyphAtlasGeneration(other.glyphAtlasGeneration) {
  other.rectOps.clear();
  other.imageOps.clear();
  other.pathOps.clear();
  other.glyphOps.clear();
  other.opOrder.clear();
  other.roundedClips.clear();
  other.pathVerts.clear();
  other.glyphInstances.clear();
  other.glyphInstanceCount = 0;
  other.preparedRectInstanceBuffer = nullptr;
  other.preparedRectInstanceCapacity = 0;
  other.preparedImageInstanceBuffer = nullptr;
  other.preparedImageInstanceCapacity = 0;
  other.preparedPathVertexBuffer = nullptr;
  other.preparedPathVertexCapacity = 0;
  other.preparedGlyphInstanceBuffer = nullptr;
  other.preparedGlyphInstanceCapacity = 0;
  other.glyphAtlasGeneration = 0;
}

MetalFrameRecorder& MetalFrameRecorder::operator=(MetalFrameRecorder&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  clear();
  rectOps = std::move(other.rectOps);
  imageOps = std::move(other.imageOps);
  pathOps = std::move(other.pathOps);
  glyphOps = std::move(other.glyphOps);
  opOrder = std::move(other.opOrder);
  roundedClips = std::move(other.roundedClips);
  pathVerts = std::move(other.pathVerts);
  glyphInstances = std::move(other.glyphInstances);
  glyphInstanceCount = other.glyphInstanceCount;
  preparedRectInstanceBuffer = other.preparedRectInstanceBuffer;
  preparedRectInstanceCapacity = other.preparedRectInstanceCapacity;
  preparedImageInstanceBuffer = other.preparedImageInstanceBuffer;
  preparedImageInstanceCapacity = other.preparedImageInstanceCapacity;
  preparedPathVertexBuffer = other.preparedPathVertexBuffer;
  preparedPathVertexCapacity = other.preparedPathVertexCapacity;
  preparedGlyphInstanceBuffer = other.preparedGlyphInstanceBuffer;
  preparedGlyphInstanceCapacity = other.preparedGlyphInstanceCapacity;
  glyphAtlasGeneration = other.glyphAtlasGeneration;
  other.rectOps.clear();
  other.imageOps.clear();
  other.pathOps.clear();
  other.glyphOps.clear();
  other.opOrder.clear();
  other.roundedClips.clear();
  other.pathVerts.clear();
  other.glyphInstances.clear();
  other.glyphInstanceCount = 0;
  other.preparedRectInstanceBuffer = nullptr;
  other.preparedRectInstanceCapacity = 0;
  other.preparedImageInstanceBuffer = nullptr;
  other.preparedImageInstanceCapacity = 0;
  other.preparedPathVertexBuffer = nullptr;
  other.preparedPathVertexCapacity = 0;
  other.preparedGlyphInstanceBuffer = nullptr;
  other.preparedGlyphInstanceCapacity = 0;
  other.glyphAtlasGeneration = 0;
  return *this;
}

void MetalFrameRecorder::clear() {
  for (auto& op : imageOps) {
    if (op.texture) {
      (void)(__bridge_transfer id<MTLTexture>)op.texture;
    }
    op.texture = nullptr;
  }
  if (preparedGlyphInstanceBuffer) {
    (void)(__bridge_transfer id<MTLBuffer>)preparedGlyphInstanceBuffer;
    preparedGlyphInstanceBuffer = nullptr;
    preparedGlyphInstanceCapacity = 0;
  }
  if (preparedPathVertexBuffer) {
    (void)(__bridge_transfer id<MTLBuffer>)preparedPathVertexBuffer;
    preparedPathVertexBuffer = nullptr;
    preparedPathVertexCapacity = 0;
  }
  if (preparedImageInstanceBuffer) {
    (void)(__bridge_transfer id<MTLBuffer>)preparedImageInstanceBuffer;
    preparedImageInstanceBuffer = nullptr;
    preparedImageInstanceCapacity = 0;
  }
  if (preparedRectInstanceBuffer) {
    (void)(__bridge_transfer id<MTLBuffer>)preparedRectInstanceBuffer;
    preparedRectInstanceBuffer = nullptr;
    preparedRectInstanceCapacity = 0;
  }
  rectOps.clear();
  imageOps.clear();
  pathOps.clear();
  glyphOps.clear();
  opOrder.clear();
  roundedClips.clear();
  pathVerts.clear();
  glyphInstances.clear();
  glyphInstanceCount = 0;
  glyphAtlasGeneration = 0;
}

} // namespace lambdaui
