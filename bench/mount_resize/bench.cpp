#include "Graphics/CoreTextSystem.hpp"

#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Scope.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/UI/Detail/RootHolder.hpp>
#include <Lambda/UI/EnvironmentBinding.hpp>
#include <Lambda/UI/Hooks.hpp>
#include <Lambda/UI/MountRoot.hpp>
#include <Lambda/UI/Theme.hpp>
#include <Lambda/UI/Views/HStack.hpp>
#include <Lambda/UI/Views/Rectangle.hpp>
#include <Lambda/UI/Views/Text.hpp>
#include <Lambda/UI/Views/VStack.hpp>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace lambdaui;

namespace {

struct BenchCard : ViewModifiers<BenchCard> {
  std::string title;
  std::string subtitle;
  int index = 0;

  Element body() const {
    auto hovered = useHover();
    auto pressed = usePress();
    return HStack{
        .spacing = 8.f,
        .alignment = Alignment::Center,
        .children = children(
            Rectangle{}
                .size(28.f, 28.f)
                .fill([hovered] {
                  return hovered() ? Colors::blue : Colors::gray;
                })
                .cornerRadius(6.f),
            VStack{
                .spacing = 2.f,
                .children = children(
                    Text{.text = title, .font = Font::headline()},
                    Text{.text = subtitle, .font = Font::caption()}
                ),
            }.padding(2.f, 4.f, 2.f, 4.f).flex(1.f),
            Text{.text = std::to_string(index), .font = Font::caption()}
                .padding(2.f, 6.f, 2.f, 6.f)
        ),
    }
        .padding(8.f, 12.f, 8.f, 12.f)
        .onTap([pressed] { (void)pressed.peek(); });
  }
};

struct DashboardRoot {
  int count = 500;

  Element body() const {
    std::vector<Element> rows;
    rows.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      rows.push_back(BenchCard{
          .title = "Item #" + std::to_string(i),
          .subtitle = "Secondary caption text for card row",
          .index = i,
      });
    }
    return VStack{
        .spacing = 6.f,
        .alignment = Alignment::Stretch,
        .children = std::move(rows),
    }.padding(12.f);
  }
};

EnvironmentBinding benchEnv() {
  return EnvironmentBinding{}.withValue<ThemeKey>(Theme::light());
}

} // namespace

int main() {
  CoreTextSystem textSystem;
  EnvironmentBinding const env = benchEnv();

  // M1: Mount 500 interactive cards (VStack + HStack + Hooks + padding/onTap wrappers)
  {
    constexpr int kWarmup = 2;
    constexpr int kIters = 10;
    for (int i = 0; i < kWarmup; ++i) {
      scenegraph::SceneGraph sg;
      MountRoot root{
          std::make_unique<TypedRootHolder<DashboardRoot>>(std::in_place, DashboardRoot{500}),
          textSystem, env, Size{1280.f, 800.f},
      };
      root.mount(sg);
    }
    auto const t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kIters; ++i) {
      scenegraph::SceneGraph sg;
      MountRoot root{
          std::make_unique<TypedRootHolder<DashboardRoot>>(std::in_place, DashboardRoot{500}),
          textSystem, env, Size{1280.f, 800.f},
      };
      root.mount(sg);
    }
    auto const t1 = std::chrono::steady_clock::now();
    double const ms =
        std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(t1 - t0).count() / kIters;
    std::printf("M1_mount_500_cards: %.2f ms/mount\n", ms);
  }

  // M2: 100 live window resize relayouts of 500-card nested stack tree
  {
    scenegraph::SceneGraph sg;
    MountRoot root{
        std::make_unique<TypedRootHolder<DashboardRoot>>(std::in_place, DashboardRoot{500}),
        textSystem, env, Size{1280.f, 800.f},
    };
    root.mount(sg);

    for (int i = 0; i < 5; ++i) {
      root.resize(Size{900.f + static_cast<float>(i * 10), 700.f}, sg);
    }
    constexpr int kIters = 100;
    auto const t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kIters; ++i) {
      float const w = 800.f + static_cast<float>((i * 7) % 600);
      float const h = 600.f + static_cast<float>((i * 5) % 400);
      root.resize(Size{w, h}, sg);
    }
    auto const t1 = std::chrono::steady_clock::now();
    double const us =
        std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(t1 - t0).count() / kIters;
    std::printf("M2_resize_500_cards: %.1f us/resize\n", us);
  }

  // M3 & M4: Reactive 10,000 link mount + 50 propagation rounds
  {
    constexpr int kSignals = 100;
    constexpr int kEffectsPerSignal = 100;
    constexpr int kMountIters = 10;

    auto const tm0 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < kMountIters; ++iter) {
      Reactive::Scope scope;
      std::vector<Reactive::Signal<int>> signals;
      signals.reserve(kSignals);
      for (int s = 0; s < kSignals; ++s) {
        signals.emplace_back(s);
      }
      int sink = 0;
      Reactive::withOwner(scope, [&] {
        for (int s = 0; s < kSignals; ++s) {
          auto sig = signals[static_cast<std::size_t>(s)];
          auto nextSig = signals[static_cast<std::size_t>((s + 1) % kSignals)];
          for (int e = 0; e < kEffectsPerSignal; ++e) {
            Reactive::Effect([sig, nextSig, &sink] { sink += sig.get() + nextSig.get(); });
          }
        }
      });
      (void)sink;
    }
    auto const tm1 = std::chrono::steady_clock::now();
    double const mountMs =
        std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(tm1 - tm0).count() /
        kMountIters;
    std::printf("M3_reactive_20k_links_mount: %.2f ms\n", mountMs);

    Reactive::Scope scope;
    std::vector<Reactive::Signal<int>> signals;
    signals.reserve(kSignals);
    for (int s = 0; s < kSignals; ++s) {
      signals.emplace_back(s);
    }
    int volatile sink = 0;
    Reactive::withOwner(scope, [&] {
      for (int s = 0; s < kSignals; ++s) {
        auto sig = signals[static_cast<std::size_t>(s)];
        auto nextSig = signals[static_cast<std::size_t>((s + 1) % kSignals)];
        for (int e = 0; e < kEffectsPerSignal; ++e) {
          Reactive::Effect([sig, nextSig, &sink] { sink = sink + sig.get() + nextSig.get(); });
        }
      }
    });

    constexpr int kRounds = 50;
    auto const tp0 = std::chrono::steady_clock::now();
    for (int r = 0; r < kRounds; ++r) {
      Reactive::detail::BatchGuard batch;
      for (int s = 0; s < kSignals; ++s) {
        signals[static_cast<std::size_t>(s)].set(r + s);
      }
    }
    auto const tp1 = std::chrono::steady_clock::now();
    double const propUs =
        std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(tp1 - tp0).count() / kRounds;
    std::printf("M4_reactive_20k_links_propagate: %.1f us/round\n", propUs);
  }

  return 0;
}
