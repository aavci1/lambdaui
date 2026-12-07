#include "Graphics/CoreTextSystem.hpp"
#include "Graphics/Metal/MetalCanvas.hpp"

#include <Lambda/Graphics/RenderTarget.hpp>
#include <Lambda/SceneGraph/RectNode.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/SceneGraph/SceneRenderer.hpp>
#include <Lambda/SceneGraph/TextNode.hpp>

#import <Metal/Metal.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace lambdaui;
using namespace lambdaui::scenegraph;

namespace {

struct HeadlessTarget {
  id<MTLDevice> device = nil;
  id<MTLTexture> texture = nil;
  std::unique_ptr<Canvas> canvas;

  HeadlessTarget(TextSystem& textSystem, int width, int height, float scale = 2.f)
      : device(MTLCreateSystemDefaultDevice()) {
    std::uint32_t const pixelW = static_cast<std::uint32_t>(std::ceil(width * scale));
    std::uint32_t const pixelH = static_cast<std::uint32_t>(std::ceil(height * scale));
    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:pixelW
                                                          height:pixelH
                                                       mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModePrivate;
    texture = [device newTextureWithDescriptor:desc];
    canvas = createMetalRenderTargetCanvas(
        MetalRenderTargetSpec{.texture = (__bridge void*)texture, .width = pixelW, .height = pixelH},
        textSystem);
    canvas->resize(width, height);
    canvas->updateDpiScale(scale, scale);
  }
};

struct DashboardScene {
  std::unique_ptr<SceneGraph> graph = std::make_unique<SceneGraph>();
  std::vector<RectNode*> cards;
  SceneNode* scrollContainer = nullptr;
};

DashboardScene buildDashboard(CoreTextSystem& ts, int cardCount, LayoutFlow flow) {
  DashboardScene out;
  auto root = std::make_unique<SceneNode>(lambdaui::Rect{0.f, 0.f, 1280.f, 800.f});
  root->setLayoutFlow(flow);
  auto container = std::make_unique<SceneNode>(lambdaui::Rect{0.f, 0.f, 1280.f, 800.f});
  container->setLayoutFlow(flow);
  out.scrollContainer = container.get();

  Font font{};
  font.family = ".AppleSystemUIFont";
  font.size = 13.f;
  font.weight = 400.f;

  int const cols = 5;
  for (int i = 0; i < cardCount; ++i) {
    int const col = i % cols;
    int const row = i / cols;
    auto group = std::make_unique<SceneNode>(
        lambdaui::Rect{static_cast<float>(col) * 240.f + 16.f, static_cast<float>(row) * 36.f + 8.f, 224.f, 30.f});
    group->setLayoutFlow(flow);

    auto card = std::make_unique<RectNode>(
        lambdaui::Rect{0.f, 0.f, 224.f, 30.f},
        FillStyle::solid(Color{0.16f + 0.001f * (i % 40), 0.18f, 0.22f, 1.f}),
        StrokeStyle::solid(Color{0.3f, 0.32f, 0.38f, 1.f}, 1.f),
        CornerRadius{6.f});
    out.cards.push_back(card.get());

    auto label = std::make_unique<TextNode>(
        lambdaui::Rect{10.f, 7.f, 200.f, 18.f},
        ts.layout("Dashboard item #" + std::to_string(i), font, Colors::white, 200.f, {}));

    group->appendChild(std::move(card));
    group->appendChild(std::move(label));
    container->appendChild(std::move(group));
  }
  root->appendChild(std::move(container));
  out.graph->setRoot(std::move(root));
  return out;
}

template <typename Fn>
double measureUsPerFrame(int warmup, int frames, Fn&& fn) {
  for (int i = 0; i < warmup; ++i) {
    fn(i);
  }
  auto const t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < frames; ++i) {
    fn(warmup + i);
  }
  auto const t1 = std::chrono::steady_clock::now();
  double const totalUs =
      std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(t1 - t0).count();
  return totalUs / static_cast<double>(frames);
}

} // namespace

int main() {
  CoreTextSystem ts;
  HeadlessTarget target{ts, 1280, 800, 2.f};
  if (!target.canvas) {
    std::fprintf(stderr, "Metal device unavailable\n");
    return 1;
  }

  // S1: Static UI Dashboard with LayoutFlow::VerticalStack (realistic VStack/HStack tree)
  {
    auto scene = buildDashboard(ts, 500, LayoutFlow::VerticalStack);
    double const us = measureUsPerFrame(10, 300, [&](int) {
      target.canvas->beginFrame();
      target.canvas->clear(Colors::black);
      scenegraph::render(*target.canvas, *scene.graph);
      target.canvas->present();
    });
    std::printf("S1_static_vstack_500cards: %.1f us/frame\n", us);
  }

  // S2: Static Non-Layout Groups (LayoutFlow::None)
  {
    auto scene = buildDashboard(ts, 500, LayoutFlow::None);
    double const us = measureUsPerFrame(10, 300, [&](int) {
      target.canvas->beginFrame();
      target.canvas->clear(Colors::black);
      scenegraph::render(*target.canvas, *scene.graph);
      target.canvas->present();
    });
    std::printf("S2_static_plain_group_500cards: %.1f us/frame\n", us);
  }

  // S3: Scrolling list (300 cards translating Y each frame)
  {
    auto scene = buildDashboard(ts, 300, LayoutFlow::VerticalStack);
    double const us = measureUsPerFrame(10, 300, [&](int frame) {
      scene.scrollContainer->setPosition(lambdaui::Point{0.f, -static_cast<float>(frame % 200)});
      target.canvas->beginFrame();
      target.canvas->clear(Colors::black);
      scenegraph::render(*target.canvas, *scene.graph);
      target.canvas->present();
    });
    std::printf("S3_scroll_300cards: %.1f us/frame\n", us);
  }

  // S4: Mutating UI (500 cards, 20% changing fill color every frame)
  {
    auto scene = buildDashboard(ts, 500, LayoutFlow::None);
    double const us = measureUsPerFrame(10, 300, [&](int frame) {
      float const shade = 0.15f + 0.002f * static_cast<float>(frame % 100);
      for (std::size_t i = 0; i < scene.cards.size(); i += 5) {
        scene.cards[i]->setFill(FillStyle::solid(Color{shade, 0.2f, 0.3f, 1.f}));
      }
      target.canvas->beginFrame();
      target.canvas->clear(Colors::black);
      scenegraph::render(*target.canvas, *scene.graph);
      target.canvas->present();
    });
    std::printf("S4_mutating_20pct_500cards: %.1f us/frame\n", us);
  }

  // S5: Cold glyph atlas upload (fresh canvas uploading ~280 unique glyphs across 3 font sizes)
  {
    std::string const alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*()-_=+[]{}|;:',.<>?/~`";
    std::vector<std::shared_ptr<TextLayout const>> layouts;
    for (float sz : {11.f, 14.f, 20.f}) {
      Font font{};
      font.family = ".AppleSystemUIFont";
      font.size = sz;
      font.weight = 400.f;
      layouts.push_back(ts.layout(alphabet, font, Colors::white, 0.f, {}));
    }
    constexpr int kIters = 15;
    double totalUs = 0.0;
    for (int iter = 0; iter < kIters; ++iter) {
      HeadlessTarget fresh{ts, 1280, 200, 2.f};
      auto const t0 = std::chrono::steady_clock::now();
      fresh.canvas->beginFrame();
      fresh.canvas->clear(Colors::black);
      float y = 10.f;
      for (auto const& layout : layouts) {
        fresh.canvas->drawTextLayout(*layout, lambdaui::Point{10.f, y});
        y += 40.f;
      }
      fresh.canvas->present();
      auto const t1 = std::chrono::steady_clock::now();
      totalUs += std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(t1 - t0).count();
    }
    std::printf("S5_glyph_cold_upload_280glyphs: %.1f us/run\n", totalUs / kIters);
  }

  return 0;
}
