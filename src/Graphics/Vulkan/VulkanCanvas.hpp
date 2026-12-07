#pragma once

#include <Lambda/Graphics/Canvas.hpp>

#include <filesystem>
#include <memory>
#include <span>
#include <cstdint>
#include <vector>

#include <vulkan/vulkan.h>

namespace lambdaui {

class TextSystem;
struct VulkanFrameRecorder;
struct VulkanRenderTargetSpec;

struct VulkanCanvasOptions {
  bool transparentSurface = false;
};

void configureVulkanCanvasRuntime(std::span<char const* const> requiredInstanceExtensions,
                                  std::filesystem::path cacheDir);
VkInstance ensureSharedVulkanInstance();
std::unique_ptr<Canvas> createVulkanCanvas(VkSurfaceKHR surface,
                                           unsigned int handle,
                                           TextSystem& textSystem,
                                           VulkanCanvasOptions options = {});
std::unique_ptr<Canvas> createVulkanRenderTargetCanvas(VulkanRenderTargetSpec const& spec,
                                                       TextSystem& textSystem);
bool markVulkanRenderTargetCanvasSubmitted(Canvas* canvas);
void setVulkanCanvasResizeBoundsHint(Canvas* canvas, int logicalWidth, int logicalHeight);
bool setVulkanCanvasTransparentSurface(Canvas* canvas, bool enabled);
bool markVulkanImageContentsChanged(Image* image);
bool vulkanCanvasUsesMailboxPresentMode(Canvas* canvas);

} // namespace lambdaui
