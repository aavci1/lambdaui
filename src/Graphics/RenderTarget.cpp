#include <Lambda/Graphics/RenderTarget.hpp>
#include <Lambda/Graphics/TextSystem.hpp>

#if LAMBDAUI_METAL
#include "Graphics/CoreTextSystem.hpp"
#include "Graphics/Metal/MetalCanvas.hpp"
#endif

#if LAMBDAUI_VULKAN
#include "Graphics/Linux/FreeTypeTextSystem.hpp"
#include "Graphics/Vulkan/VulkanCanvas.hpp"
#endif

#include <stdexcept>
#include <utility>

namespace lambdaui {

namespace {

Canvas& checkedCanvas(std::unique_ptr<Canvas> const& canvas) {
  if (!canvas) {
    throw std::runtime_error("Lambda RenderTarget backend is unavailable");
  }
  return *canvas;
}

#if LAMBDAUI_METAL
TextSystem& defaultMetalRenderTargetTextSystem() {
  static CoreTextSystem textSystem;
  return textSystem;
}
#endif

#if LAMBDAUI_VULKAN
TextSystem& defaultVulkanRenderTargetTextSystem() {
  static FreeTypeTextSystem textSystem;
  return textSystem;
}
#endif

} // namespace

#if LAMBDAUI_VULKAN
RenderTarget::RenderTarget(VulkanRenderTargetSpec const& spec)
    : canvas_(createVulkanRenderTargetCanvas(
          spec, spec.textSystem ? *spec.textSystem : defaultVulkanRenderTargetTextSystem())) {
  if (!canvas_) {
    throw std::runtime_error("Failed to create Vulkan RenderTarget canvas");
  }
}
#endif

#if LAMBDAUI_METAL
RenderTarget::RenderTarget(MetalRenderTargetSpec const& spec)
    : canvas_(createMetalRenderTargetCanvas(
          spec, spec.textSystem ? *spec.textSystem : defaultMetalRenderTargetTextSystem())) {
  if (!canvas_) {
    throw std::runtime_error("Failed to create Metal RenderTarget canvas");
  }
}
#endif

RenderTarget::~RenderTarget() = default;
RenderTarget::RenderTarget(RenderTarget&&) noexcept = default;
RenderTarget& RenderTarget::operator=(RenderTarget&&) noexcept = default;

Canvas& RenderTarget::canvas() {
  return checkedCanvas(canvas_);
}

void RenderTarget::beginFrame() {
  checkedCanvas(canvas_).beginFrame();
}

void RenderTarget::endFrame() {
  checkedCanvas(canvas_).present();
}

} // namespace lambdaui
