#pragma once

/// \file Lambda/UI/Views/Switch.hpp
///
/// Reactive multi-branch primitive for v5 build-once view trees.

#include <Lambda/Reactive/SmallFn.hpp>
#include <Lambda/UI/Views/ControlFlowDetail.hpp>
#include <Lambda/UI/Views/Rectangle.hpp>

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace lambdaui {

template<typename T>
struct SwitchCase {
  T value;
  Reactive::SmallFn<Element()> factory;
};

template<typename T, typename Factory>
SwitchCase<std::decay_t<T>> Case(T&& value, Factory&& factory) {
  using Value = std::decay_t<T>;
  return SwitchCase<Value>{
      .value = std::forward<T>(value),
      .factory = [factory = std::forward<Factory>(factory)]() mutable -> Element {
        return detail::invokeElementFactory(factory);
      },
  };
}

template<typename T, typename Selector>
class SwitchView {
public:
  using Value = std::decay_t<T>;
  static constexpr bool mountsWhenCollapsed = true;

  SwitchView(Selector selector, std::vector<SwitchCase<Value>> cases,
             Reactive::SmallFn<Element()> defaultFactory)
      : selector_(std::move(selector))
      , cases_(std::move(cases))
      , defaultFactory_(std::move(defaultFactory)) {}

  Size measure(MeasureContext& ctx, LayoutConstraints const& constraints,
               LayoutHints const& hints, TextSystem& textSystem) const {
    return detail::controlMeasureBranch(ctx, constraints, hints, textSystem, [this] {
      auto sel = selector_;
      Value const value = detail::readSelector(sel);
      for (SwitchCase<Value> const& candidate : cases_) {
        if (candidate.value == value) {
          return candidate.factory();
        }
      }
      return defaultFactory_();
    });
  }

  std::unique_ptr<scenegraph::SceneNode> mount(MountContext& ctx) const {
    auto sharedCases = std::make_shared<std::vector<SwitchCase<Value>>>(cases_);
    return detail::controlMountBranch(
        ctx,
        [selector = selector_, sharedCases]() mutable -> std::size_t {
          Value const value = detail::readSelector(selector);
          for (std::size_t i = 0; i < sharedCases->size(); ++i) {
            if ((*sharedCases)[i].value == value) {
              return i;
            }
          }
          return sharedCases->size();
        },
        [sharedCases, defaultFactory = defaultFactory_](std::size_t branch) mutable -> Element {
          return branch < sharedCases->size() ? (*sharedCases)[branch].factory()
                                              : defaultFactory();
        });
  }

private:
  Selector selector_;
  std::vector<SwitchCase<Value>> cases_;
  Reactive::SmallFn<Element()> defaultFactory_;
};

template<typename Selector, typename Value = std::decay_t<std::invoke_result_t<Selector&>>>
SwitchView<Value, std::decay_t<Selector>>
Switch(Selector&& selector, std::vector<SwitchCase<Value>> cases,
       Reactive::SmallFn<Element()> defaultFactory = [] {
         return Element{Rectangle{}}.size(0.f, 0.f);
       }) {
  return SwitchView<Value, std::decay_t<Selector>>{
      std::forward<Selector>(selector), std::move(cases), std::move(defaultFactory)};
}

} // namespace lambdaui
