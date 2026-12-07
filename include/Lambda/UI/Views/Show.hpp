#pragma once

/// \file Lambda/UI/Views/Show.hpp
///
/// Reactive conditional primitive for v5 build-once view trees.

#include <Lambda/UI/Views/ControlFlowDetail.hpp>
#include <Lambda/UI/Views/Rectangle.hpp>

#include <memory>
#include <type_traits>
#include <utility>

namespace lambdaui {

template<typename Condition, typename ThenFactory, typename ElseFactory>
class ShowView {
public:
  static constexpr bool mountsWhenCollapsed = true;

  ShowView(Condition condition, ThenFactory thenFactory, ElseFactory elseFactory)
      : condition_(std::move(condition))
      , thenFactory_(std::move(thenFactory))
      , elseFactory_(std::move(elseFactory)) {}

  Size measure(MeasureContext& ctx, LayoutConstraints const& constraints,
               LayoutHints const& hints, TextSystem& textSystem) const {
    return detail::controlMeasureBranch(ctx, constraints, hints, textSystem, [this] {
      auto cond = condition_;
      if (detail::readCondition(cond)) {
        auto factory = thenFactory_;
        return detail::invokeElementFactory(factory);
      }
      auto factory = elseFactory_;
      return detail::invokeElementFactory(factory);
    });
  }

  std::unique_ptr<scenegraph::SceneNode> mount(MountContext& ctx) const {
    return detail::controlMountBranch(
        ctx,
        [condition = condition_]() mutable -> std::size_t {
          return detail::readCondition(condition) ? 1u : 0u;
        },
        [thenFactory = thenFactory_, elseFactory = elseFactory_](std::size_t branch) mutable -> Element {
          return branch == 1u ? detail::invokeElementFactory(thenFactory)
                              : detail::invokeElementFactory(elseFactory);
        });
  }

private:
  Condition condition_;
  ThenFactory thenFactory_;
  ElseFactory elseFactory_;
};

template<typename Condition, typename ThenFactory, typename ElseFactory>
ShowView<std::decay_t<Condition>, std::decay_t<ThenFactory>, std::decay_t<ElseFactory>>
Show(Condition&& condition, ThenFactory&& thenFactory, ElseFactory&& elseFactory) {
  return ShowView<std::decay_t<Condition>, std::decay_t<ThenFactory>, std::decay_t<ElseFactory>>{
      std::forward<Condition>(condition), std::forward<ThenFactory>(thenFactory),
      std::forward<ElseFactory>(elseFactory)};
}

template<typename Condition, typename ThenFactory>
auto Show(Condition&& condition, ThenFactory&& thenFactory) {
  auto empty = [] {
    return Element{Rectangle{}}.size(0.f, 0.f);
  };
  return Show(std::forward<Condition>(condition), std::forward<ThenFactory>(thenFactory),
              std::move(empty));
}

} // namespace lambdaui
