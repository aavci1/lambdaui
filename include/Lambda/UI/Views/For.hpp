#pragma once

#include <Lambda/Reactive/Profile.hpp>
#include <Lambda/Reactive/SmallFn.hpp>

/// \file Lambda/UI/Views/For.hpp
///
/// Reactive keyed list primitive for v5 build-once view trees.

#include <Lambda/Layout/Alignment.hpp>
#include <Lambda/Reactive/Effect.hpp>
#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/UI/Views/ControlFlowDetail.hpp>

#if LAMBDAUI_PROFILE_REACTIVE
#include <atomic>
#endif
#include <concepts>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lambdaui {

namespace detail {

#if LAMBDAUI_PROFILE_REACTIVE
inline std::atomic_size_t gForMatcherLookups = 0;
#endif

inline std::size_t debugForMatcherLookupCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gForMatcherLookups.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

inline void debugResetForMatcherLookupCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gForMatcherLookups.store(0, std::memory_order_relaxed);
#endif
}

} // namespace detail

template<typename T, typename KeyFn, typename Factory>
class ForView {
public:
  using Items = std::vector<T>;
  using Key = std::decay_t<std::invoke_result_t<KeyFn&, T const&>>;
  static constexpr bool mountsWhenCollapsed = true;

  static_assert(std::equality_comparable<Key>,
                "For keys must be equality-comparable so rows can be reconciled.");
  static_assert(requires(Key const& key) {
                  { std::hash<Key>{}(key) } -> std::convertible_to<std::size_t>;
                },
                "For keys must be hashable with std::hash<Key> so rows can be reconciled.");

private:
  struct State;

public:
  ForView(Reactive::Signal<Items> items, KeyFn keyFn, Factory factory,
          float spacing = 0.f, Alignment alignment = Alignment::Start,
          ForLayout layout = ForLayout::VerticalStack)
      : state_(std::make_shared<State>(
            std::move(items), std::move(keyFn), std::move(factory),
            detail::ForLayoutConfig{spacing, alignment, layout})) {}

  Size measure(MeasureContext& ctx, LayoutConstraints const& constraints,
               LayoutHints const&, TextSystem& textSystem) const {
    return state_->measure(ctx, constraints, textSystem);
  }

  std::unique_ptr<scenegraph::SceneNode> mount(MountContext& ctx) const {
    auto group = std::make_unique<scenegraph::SceneNode>(Rect{});
    scenegraph::LayoutFlow flow = scenegraph::LayoutFlow::VerticalStack;
    if (state_->layoutCfg.layout == ForLayout::Overlay) {
      flow = scenegraph::LayoutFlow::None;
    } else if (state_->layoutCfg.layout == ForLayout::HorizontalStack) {
      flow = scenegraph::LayoutFlow::HorizontalStack;
    }
    group->setLayoutFlow(flow);
    group->setLayoutSpacing(state_->layoutCfg.spacing);

    auto controlScope = std::make_shared<Reactive::Scope>();
    auto state = state_;
    ctx.owner().onCleanup([controlScope, state] {
      controlScope->dispose();
      state->dispose();
    });

    state->configureMount(ctx.environmentBinding(), ctx.textSystem(),
                          ctx.constraints(), ctx.redrawCallback(),
                          detail::currentInteractionScopeKeyCopy());

    scenegraph::SceneNode* rawGroup = group.get();
    rawGroup->setLayoutConstraints(ctx.constraints());
    rawGroup->setRelayout([state, rawGroup](LayoutConstraints const& constraints) {
      state->relayout(*rawGroup, constraints);
    });

    Reactive::withOwner(*controlScope, [state, rawGroup] {
      Reactive::Effect([state, rawGroup] {
        Items const& nextItems = state->items.get();
        Reactive::untrack([state, rawGroup, &nextItems] {
          state->reconcile(rawGroup, nextItems);
        });
      });
    });

    return group;
  }

private:
  static constexpr bool kFactoryUsesIndex =
      std::is_invocable_v<Factory&, T const&, Reactive::Signal<std::size_t>>;

  struct Row : detail::ForRowData {
    Key key;
    Reactive::Signal<std::size_t> index;

    Row(Key keyIn, Reactive::Signal<std::size_t> indexIn,
        std::shared_ptr<Reactive::Scope> scopeIn, Element elementIn)
        : detail::ForRowData(std::move(scopeIn), std::move(elementIn))
        , key(std::move(keyIn))
        , index(std::move(indexIn)) {}
  };

  struct State {
    Reactive::Signal<Items> items;
    KeyFn keyFn;
    Factory factory;
    detail::ForLayoutConfig layoutCfg;
    EnvironmentBinding environment;
    TextSystem* textSystem = nullptr;
    LayoutConstraints constraints;
    Reactive::SmallFn<void()> requestRedraw;
    std::optional<ComponentKey> parentInteractionScopeKey;
    std::vector<Row> rows;
    bool disposed = false;

    State(Reactive::Signal<Items> itemsIn, KeyFn keyFnIn, Factory factoryIn,
          detail::ForLayoutConfig layoutCfgIn)
        : items(std::move(itemsIn))
        , keyFn(std::move(keyFnIn))
        , factory(std::move(factoryIn))
        , layoutCfg(layoutCfgIn) {}

    ~State() { dispose(); }

    Size measure(MeasureContext& ctx, LayoutConstraints const& nextConstraints,
                 TextSystem& measureTextSystem) {
      ctx.advanceChildSlot();
      if (disposed) {
        return detail::forClampSize({}, nextConstraints);
      }
      environment = ctx.environmentBinding();
      textSystem = &measureTextSystem;
      constraints = nextConstraints;
      if (auto key = detail::currentInteractionScopeKeyCopy()) {
        parentInteractionScopeKey = std::move(key);
      }
      reconcile(nullptr, items.peek());
      std::vector<detail::ForRowData const*> rowPtrs;
      rowPtrs.reserve(rows.size());
      for (Row const& row : rows) {
        rowPtrs.push_back(&row);
      }
      return detail::forMeasuredStackSize(rowPtrs, layoutCfg, nextConstraints);
    }

    void configureMount(EnvironmentBinding environmentIn, TextSystem& textSystemIn,
                        LayoutConstraints constraintsIn, Reactive::SmallFn<void()> requestRedrawIn,
                        std::optional<ComponentKey> parentInteractionScopeKeyIn) {
      disposed = false;
      environment = std::move(environmentIn);
      textSystem = &textSystemIn;
      constraints = constraintsIn;
      requestRedraw = std::move(requestRedrawIn);
      parentInteractionScopeKey = std::move(parentInteractionScopeKeyIn);
    }

    void dispose() {
      if (disposed) {
        return;
      }
      disposed = true;
      disposeRows(rows);
    }

    // Reconciles `rows` against `nextItems`. When `group` is non-null, also reconciles and
    // lays out the retained scene-graph child nodes; when null, only measures rows.
    void reconcile(scenegraph::SceneNode* group, Items const& nextItems) {
      if (disposed || !textSystem) {
        return;
      }
      Size const oldSize = group ? group->size() : Size{};
      std::vector<std::unique_ptr<scenegraph::SceneNode>> oldNodes;
      if (group) {
        oldNodes = group->releaseChildren();
      }
      std::vector<Row> oldRows = std::move(rows);
      std::vector<bool> used(oldRows.size(), false);
      RowMatcher matcher{oldRows};
      std::vector<Key> nextKeys;
      std::vector<std::optional<std::size_t>> matches;
      std::vector<Row> nextRows;
      std::vector<std::unique_ptr<scenegraph::SceneNode>> nextNodes;
      nextKeys.reserve(nextItems.size());
      matches.reserve(nextItems.size());
      nextRows.reserve(nextItems.size());
      if (group) {
        nextNodes.reserve(nextItems.size());
      }

      LayoutConstraints const childConstraints =
          detail::forRowConstraints(constraints, layoutCfg.layout);
      LayoutHints const childHints = detail::forRowHints(layoutCfg);

      std::vector<std::size_t> deferredIndexUpdates;
      try {
        for (std::size_t index = 0; index < nextItems.size(); ++index) {
          Key key = std::invoke(keyFn, nextItems[index]);
          std::optional<std::size_t> match = matcher.take(key);
          if (match) {
            used[*match] = true;
          }
          matches.push_back(match);
          nextKeys.push_back(std::move(key));
        }

        for (std::size_t index = 0; index < nextItems.size(); ++index) {
          T const& item = nextItems[index];
          std::optional<std::size_t> match = matches[index];
          if (match) {
            std::size_t const oldIndex = *match;
            Row& row = oldRows[oldIndex];
            bool indexChanged = false;
            if constexpr (kFactoryUsesIndex) {
              indexChanged = row.index.peek() != index;
              if (indexChanged) {
                row.hasCachedSize = false;
                deferredIndexUpdates.push_back(index);
              }
            }
            if (group) {
              std::unique_ptr<scenegraph::SceneNode> node;
              if (oldIndex < oldNodes.size()) {
                node = std::move(oldNodes[oldIndex]);
              }
              if (node) {
                if (!indexChanged &&
                    (!row.hasCachedSize ||
                     !detail::forConstraintsEqual(row.cachedConstraints, childConstraints) ||
                     !detail::forHintsEqual(row.cachedHints, childHints) ||
                     node->isSubtreeLayoutDirty())) {
                  detail::forRelayoutMountedRow(row, *node, childConstraints, childHints);
                }
              } else {
                detail::forEnsureMeasured(row, environment, *textSystem, childConstraints,
                                          childHints, parentInteractionScopeKey);
                node = detail::forMountRowNode(row, environment, *textSystem, constraints,
                                               childHints, layoutCfg.layout, requestRedraw,
                                               parentInteractionScopeKey);
                if (node) {
                  detail::forRelayoutMountedRow(row, *node, childConstraints, childHints);
                }
              }
              nextNodes.push_back(std::move(node));
            } else {
              detail::forEnsureMeasured(row, environment, *textSystem, childConstraints,
                                        childHints, parentInteractionScopeKey);
            }
            nextRows.push_back(std::move(oldRows[oldIndex]));
          } else {
            nextRows.push_back(createRow(item, index, std::move(nextKeys[index])));
            Row& newRow = nextRows.back();
            detail::forEnsureMeasured(newRow, environment, *textSystem, childConstraints,
                                      childHints, parentInteractionScopeKey);
            if (group) {
              auto node = detail::forMountRowNode(newRow, environment, *textSystem, constraints,
                                                  childHints, layoutCfg.layout, requestRedraw,
                                                  parentInteractionScopeKey);
              if (node) {
                detail::forRelayoutMountedRow(newRow, *node, childConstraints, childHints);
              }
              nextNodes.push_back(std::move(node));
            }
          }
        }

        for (std::size_t i = 0; i < oldRows.size(); ++i) {
          if (!used[i] && oldRows[i].scope) {
            oldRows[i].scope->dispose();
          }
        }

        if (group) {
          group->replaceChildren(std::move(nextNodes));
        }
        rows = std::move(nextRows);
      } catch (...) {
        disposeRows(nextRows);
        disposeRows(oldRows);
        rows.clear();
        throw;
      }

      // Update row index signals after children and `rows` are committed so effects see attached nodes.
      if constexpr (kFactoryUsesIndex) {
        if (!deferredIndexUpdates.empty()) {
          {
            Reactive::detail::BatchGuard batch;
            for (std::size_t const idx : deferredIndexUpdates) {
              if (idx < rows.size()) {
                rows[idx].index.set(idx);
              }
            }
          }
          if (group) {
            auto children = group->children();
            for (std::size_t const idx : deferredIndexUpdates) {
              if (idx < rows.size() && idx < children.size() && children[idx]) {
                detail::forRelayoutMountedRow(rows[idx], *children[idx], childConstraints, childHints);
              }
            }
          } else {
            for (std::size_t const idx : deferredIndexUpdates) {
              if (idx < rows.size()) {
                detail::forEnsureMeasured(rows[idx], environment, *textSystem, childConstraints,
                                          childHints, parentInteractionScopeKey);
              }
            }
          }
        }
      }

      if (group) {
        detail::forApplyGroupLayout(*group, layoutCfg);
        detail::controlPropagateLayoutChange(*group, oldSize);
        if (requestRedraw) {
          requestRedraw();
        }
      }
    }

    void relayout(scenegraph::SceneNode& group, LayoutConstraints const& nextConstraints) {
      if (disposed) {
        return;
      }
      constraints = nextConstraints;
      LayoutConstraints const childConstraints =
          detail::forRowConstraints(nextConstraints, layoutCfg.layout);
      LayoutHints const childHints = detail::forRowHints(layoutCfg);
      auto children = group.children();
      for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i < children.size() && children[i]) {
          detail::forRelayoutMountedRow(rows[i], *children[i], childConstraints, childHints);
        }
      }
      detail::forApplyGroupLayout(group, layoutCfg);
    }

    static void disposeRows(std::vector<Row>& rowsToDispose) {
      for (Row& row : rowsToDispose) {
        if (row.scope) {
          row.scope->dispose();
        }
      }
      rowsToDispose.clear();
    }

    Row createRow(T const& item, std::size_t index, Key key) {
      return Reactive::untrack([&] {
        auto rowScope = std::make_shared<Reactive::Scope>();
        Reactive::Signal<std::size_t> indexSignal = Reactive::Signal<std::size_t>::empty();
        if constexpr (kFactoryUsesIndex) {
          indexSignal = Reactive::withOwner(*rowScope, [&] {
            return Reactive::Signal<std::size_t>(index);
          });
        }

        Element element = Reactive::withOwner(*rowScope, [&] {
          MeasureContext factoryMeasureContext{*textSystem, environment};
          MountContext factoryMountContext{*rowScope, *textSystem, factoryMeasureContext,
                                           constraints, detail::forRowHints(layoutCfg),
                                           requestRedraw, environment};
          detail::CurrentMountContextScope const currentMountContext{factoryMountContext};
          detail::ScopedInteractionScopeKey const parentScope{parentInteractionScopeKey};
          detail::HookInteractionSignalScope const rowInteractionScope{*rowScope};
          return detail::invokeForFactory(factory, item, indexSignal);
        });

        return Row{std::move(key), std::move(indexSignal), std::move(rowScope),
                   std::move(element)};
      });
    }

    // RowMatcher borrows keys from oldRows. All take() calls must complete before
    // any Row is moved out of oldRows, because moving a Row moves its key.
    struct RowMatcher {
      struct KeyRef {
        Key const* key = nullptr;
      };
      struct KeyRefHash {
        std::size_t operator()(KeyRef ref) const { return std::hash<Key>{}(*ref.key); }
      };
      struct KeyRefEqual {
        bool operator()(KeyRef lhs, KeyRef rhs) const { return *lhs.key == *rhs.key; }
      };

      static constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);
      struct Bucket {
        std::size_t head = kNoIndex;
        std::size_t tail = kNoIndex;
      };

      explicit RowMatcher(std::vector<Row> const& oldRows)
          : nextInChain(oldRows.size(), kNoIndex) {
        index.reserve(oldRows.size());
        for (std::size_t i = 0; i < oldRows.size(); ++i) {
          auto [it, inserted] = index.try_emplace(KeyRef{&oldRows[i].key}, Bucket{i, i});
          if (!inserted) {
            nextInChain[it->second.tail] = i;
            it->second.tail = i;
          }
        }
      }

      std::optional<std::size_t> take(Key const& key) {
#if LAMBDAUI_PROFILE_REACTIVE
        detail::gForMatcherLookups.fetch_add(1, std::memory_order_relaxed);
#endif
        auto it = index.find(KeyRef{&key});
        if (it == index.end() || it->second.head == kNoIndex) {
          return std::nullopt;
        }
        std::size_t const matched = it->second.head;
        it->second.head = nextInChain[matched];
        return matched;
      }

      std::vector<std::size_t> nextInChain;
      std::unordered_map<KeyRef, Bucket, KeyRefHash, KeyRefEqual> index;
    };
  };

  std::shared_ptr<State> state_;
};

/// Reactive keyed list view. Keys produced by \p keyFn must be equality-comparable
/// and hashable with `std::hash<Key>`; duplicate keys retain first-match encounter
/// order during reconciliation.
template<typename T, typename KeyFn, typename Factory>
ForView<T, std::decay_t<KeyFn>, std::decay_t<Factory>>
For(Reactive::Signal<std::vector<T>> items, KeyFn&& keyFn, Factory&& factory,
    float spacing = 0.f, Alignment alignment = Alignment::Start,
    ForLayout layout = ForLayout::VerticalStack) {
  return ForView<T, std::decay_t<KeyFn>, std::decay_t<Factory>>{
      std::move(items), std::forward<KeyFn>(keyFn), std::forward<Factory>(factory),
      spacing, alignment, layout};
}

} // namespace lambdaui
