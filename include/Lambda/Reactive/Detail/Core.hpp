#pragma once

#include <Lambda/Reactive/Profile.hpp>
#include <Lambda/Reactive/SmallFn.hpp>

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace lambdaui::Reactive {

struct EffectState;

namespace detail {

enum Flag : std::uint16_t {
  Dirty = 1u << 0u,
  Pending = 1u << 1u,
  Disposed = 1u << 2u,
  Running = 1u << 3u,
};

inline bool hasFlag(std::uint16_t flags, Flag flag) noexcept {
  return (flags & static_cast<std::uint16_t>(flag)) != 0u;
}

inline void setFlag(std::uint16_t& flags, Flag flag) noexcept {
  flags |= static_cast<std::uint16_t>(flag);
}

inline void clearFlag(std::uint16_t& flags, Flag flag) noexcept {
  flags &= static_cast<std::uint16_t>(~static_cast<std::uint16_t>(flag));
}

struct Disposable {
  virtual ~Disposable() = default;
  virtual void dispose() = 0;
  virtual bool disposed() const = 0;
};

struct Observable;
struct Computation;

struct Link {
  Observable* source = nullptr;
  Computation* observer = nullptr;
  std::uint64_t sourceVersion = 0;
  std::uint32_t runVersion = 0;
  Link* nextSource = nullptr;
  Link* prevSource = nullptr;
  Link* nextSubscriber = nullptr;
  Link* prevSubscriber = nullptr;
};

std::size_t debugLiveLinkCount();
std::size_t debugTotalLinkAllocations();
void debugResetLinkAllocationCount();
std::size_t debugSourceScanStepCount();
void debugResetSourceScanStepCount();
std::size_t debugEffectQueueSortComparisonCount();
void debugResetEffectQueueSortComparisonCount();

#if defined(LAMBDAUI_TESTING)
void debugSetEffectFlushIterationLimitForTesting(std::size_t limit) noexcept;
void debugResetEffectFlushIterationLimitForTesting() noexcept;
#endif

struct ScopeState {
  bool disposed = false;
  std::vector<std::shared_ptr<Disposable>> owned;
  std::vector<SmallFn<void()>> cleanups;
  void* hookData = nullptr;
  void (*destroyHookData)(void*) noexcept = nullptr;

  ScopeState() = default;
  ScopeState(ScopeState const&) = delete;
  ScopeState& operator=(ScopeState const&) = delete;
  ScopeState(ScopeState&&) = delete;
  ScopeState& operator=(ScopeState&&) = delete;
  ~ScopeState();

  void own(std::shared_ptr<Disposable> disposable);
  void onCleanup(SmallFn<void()> cleanup);
  void dispose();
};

void ownNode(std::shared_ptr<Disposable> disposable);
void registerCleanupOnCurrentOwner(SmallFn<void()> cleanup);
ScopeState* currentOwner() noexcept;
bool inComputedRecompute() noexcept;

struct ObserverContext {
  Computation* previous = nullptr;
  explicit ObserverContext(Computation* next) noexcept;
  ~ObserverContext();
  ObserverContext(ObserverContext const&) = delete;
  ObserverContext& operator=(ObserverContext const&) = delete;
};

struct OwnerContext {
  ScopeState* previous = nullptr;
  explicit OwnerContext(ScopeState* next) noexcept;
  ~OwnerContext();
  OwnerContext(OwnerContext const&) = delete;
  OwnerContext& operator=(OwnerContext const&) = delete;
};

struct ComputedRecomputeContext {
  bool previous = false;
  ComputedRecomputeContext() noexcept;
  ~ComputedRecomputeContext();
  ComputedRecomputeContext(ComputedRecomputeContext const&) = delete;
  ComputedRecomputeContext& operator=(ComputedRecomputeContext const&) = delete;
};

struct Observable : Disposable {
  Link* subscribers = nullptr;
  std::uint64_t version = 0;
  std::uint16_t flags = 0;

  ~Observable() override;

  bool disposed() const override { return hasFlag(flags, Disposed); }

  void dispose() override;
  virtual bool updateIfNeeded();
  virtual std::uint16_t observerDepthContribution() const;
  void reportRead();
  void subscribe(Computation& observer);
  void propagatePending();
  void propagateDirty();
  void detachSubscribers();
};

struct Computation : Observable {
  Link* sources = nullptr;
  Link* sourcesTail = nullptr;
  Link* sourceReuseCursor = nullptr;
  bool scheduled = false;
  std::uint32_t runVersion = 0;
  std::uint16_t depth = 0;

  ~Computation() override;

  void dispose() override;
  std::uint16_t observerDepthContribution() const override;
  bool pollSourcesChanged();
  bool updateIfNeeded() override = 0;
  void markDirty();
  void markPending();
  void clearSourcesForReuse();
  void beginTrackingRun();
  void sweepStaleSources();
  Link* reuseNextSource(Observable const* source);
  Link* findSource(Observable const* source) const;
  virtual void run() = 0;
  virtual void onDirty() = 0;
  virtual void onPending() = 0;
};

struct TrackingRunGuard {
  Computation* comp;
  explicit TrackingRunGuard(Computation* c) noexcept : comp(c) { comp->beginTrackingRun(); }
  ~TrackingRunGuard() { comp->sweepStaleSources(); }
  TrackingRunGuard(TrackingRunGuard const&) = delete;
  TrackingRunGuard& operator=(TrackingRunGuard const&) = delete;
};

void flushEffects();
void scheduleEffect(EffectState* effect);

struct BatchGuard {
  int uncaughtAtEntry = 0;
  BatchGuard() noexcept;
  ~BatchGuard() noexcept(false);
  BatchGuard(BatchGuard const&) = delete;
  BatchGuard& operator=(BatchGuard const&) = delete;
};

template <typename T>
concept EqualityComparable = requires(T const& a, T const& b) {
  { a == b } -> std::convertible_to<bool>;
};

} // namespace detail

class Scope {
public:
  Scope() : state_(std::make_unique<detail::ScopeState>()) {}

  Scope(Scope const&) = delete;
  Scope& operator=(Scope const&) = delete;

  Scope(Scope&&) noexcept = default;
  Scope& operator=(Scope&&) noexcept = default;

  ~Scope() { dispose(); }

  void dispose() {
    if (state_) {
      state_->dispose();
    }
  }

  bool disposed() const { return !state_ || state_->disposed; }

  void onCleanup(SmallFn<void()> cleanup) { state_->onCleanup(std::move(cleanup)); }

  detail::ScopeState* state() const noexcept { return state_.get(); }

private:
  std::unique_ptr<detail::ScopeState> state_;
};

template <typename Fn>
decltype(auto) withOwner(Scope& scope, Fn&& fn) {
  detail::OwnerContext context(scope.state());
  return std::forward<Fn>(fn)();
}

template <typename Fn>
void onCleanup(Fn&& fn) {
  detail::registerCleanupOnCurrentOwner(SmallFn<void()>(std::forward<Fn>(fn)));
}

template <typename Fn>
decltype(auto) untrack(Fn&& fn) {
  detail::ObserverContext context(nullptr);
  return std::forward<Fn>(fn)();
}

template <typename T>
struct SignalState final : detail::Observable {
  explicit SignalState(T initial) : value(std::move(initial)) {}

  void set(T next) {
    assert(!disposed() && "writing to a disposed Signal");
    assert(!detail::inComputedRecompute() && "Signal written from inside a Computed body");
    if constexpr (detail::EqualityComparable<T>) {
      if (value == next) {
        return;
      }
    }
    detail::BatchGuard batch;
    {
      [[maybe_unused]] detail::profile::ScopedTimer timer{detail::profile::Bucket::SignalSet};
      value = std::move(next);
      ++version;
      propagateDirty();
    }
  }

  T value;
};

template <typename T>
class Signal {
public:
  using Value = T;

  Signal() : Signal(T{}) {}

  static Signal empty() noexcept { return Signal{EmptyTag{}, 0}; }

  explicit Signal(T initial)
      : state_(std::make_shared<SignalState<T>>(std::move(initial))) {
    detail::ownNode(state_);
  }

  T const& get() const {
    assert(state_ && "reading an empty Signal handle");
    assert(!state_->disposed() && "reading a disposed Signal");
    state_->reportRead();
    return state_->value;
  }

  T const& evaluate() const { return get(); }
  T const& operator()() const { return get(); }
  T const& operator*() const { return get(); }

  T const& peek() const {
    assert(state_ && "peeking an empty Signal handle");
    assert(!state_->disposed() && "peeking a disposed Signal");
    return state_->value;
  }

  void set(T next) const {
    assert(state_ && "writing an empty Signal handle");
    state_->set(std::move(next));
  }

  Signal const& operator=(T value) const {
    set(std::move(value));
    return *this;
  }

  explicit operator bool() const requires std::same_as<T, bool> { return get(); }

  bool operator==(Signal const& other) const noexcept { return state_ == other.state_; }

  bool disposed() const { return !state_ || state_->disposed(); }

private:
  struct EmptyTag {};
  Signal(EmptyTag, int) noexcept {}

  std::shared_ptr<SignalState<T>> state_;
};

template <typename T>
struct ComputedState final : detail::Computation {
  template <typename Fn>
  explicit ComputedState(Fn&& compute) : fn(std::forward<Fn>(compute)) {
    recompute();
  }

  void run() override { (void)recompute(); }

  bool updateIfNeeded() override {
    if (disposed()) {
      return false;
    }
    if (!value || detail::hasFlag(flags, detail::Dirty)) {
      return recompute();
    }
    if (detail::hasFlag(flags, detail::Pending)) {
      if (!pollSourcesChanged()) {
        detail::clearFlag(flags, detail::Pending);
        return false;
      }
      return recompute();
    }
    return false;
  }

  void onDirty() override { propagatePending(); }
  void onPending() override { propagatePending(); }

  void refreshIfStale() {
    if (detail::hasFlag(flags, detail::Dirty) ||
        detail::hasFlag(flags, detail::Pending) || !value) {
      (void)updateIfNeeded();
    }
  }

  bool recompute() {
    assert(!disposed() && "recomputing a disposed Computed");
    if (detail::hasFlag(flags, detail::Running)) {
      throw std::logic_error("Cyclic Computed dependency detected");
    }
    auto next = [&] {
      detail::TrackingRunGuard tracking(this);
      detail::ComputedRecomputeContext computedContext;
      detail::ObserverContext context(this);
      return fn();
    }();
    bool changed = !value.has_value();
    if (!changed) {
      if constexpr (detail::EqualityComparable<T>) {
        changed = !(*value == next);
      } else {
        changed = true;
      }
    }
    value = std::move(next);
    if (changed) {
      ++version;
    }
    detail::clearFlag(flags, detail::Pending);
    detail::clearFlag(flags, detail::Dirty);
    return changed;
  }

  SmallFn<T()> fn;
  std::optional<T> value;
};

template <typename T>
class Computed {
public:
  using Value = T;

  Computed() = default;

  template <typename Fn>
    requires(!std::is_same_v<std::decay_t<Fn>, Computed>)
  explicit Computed(Fn&& fn)
      : state_(std::make_shared<ComputedState<T>>(std::forward<Fn>(fn))) {
    detail::ownNode(state_);
  }

  T const& get() const {
    assert(state_ && "reading an empty Computed handle");
    assert(!state_->disposed() && "reading a disposed Computed");
    state_->refreshIfStale();
    state_->reportRead();
    return *state_->value;
  }

  T const& evaluate() const { return get(); }
  T const& operator()() const { return get(); }

  T const& peek() const {
    assert(state_ && "peeking an empty Computed handle");
    assert(!state_->disposed() && "peeking a disposed Computed");
    state_->refreshIfStale();
    return *state_->value;
  }

  bool disposed() const { return !state_ || state_->disposed(); }

private:
  std::shared_ptr<ComputedState<T>> state_;
};

template <typename Fn>
Computed(Fn) -> Computed<std::invoke_result_t<Fn&>>;

struct EffectState final : detail::Computation, std::enable_shared_from_this<EffectState> {
  explicit EffectState(BindingFn body);

  void run() override;
  bool updateIfNeeded() override;
  void onDirty() override;
  void onPending() override;

  BindingFn fn;
};

class Effect {
public:
  Effect() = default;

  template <typename Fn>
  explicit Effect(Fn&& fn)
      : state_(std::make_shared<EffectState>(BindingFn(std::forward<Fn>(fn)))) {
    detail::ownNode(state_);
    detail::BatchGuard batch;
    state_->run();
  }

  void dispose() {
    if (state_) {
      state_->dispose();
    }
  }

  bool disposed() const { return !state_ || state_->disposed(); }

private:
  std::shared_ptr<EffectState> state_;
};

template <typename Fn>
auto makeComputed(Fn&& fn) {
  using Value = std::invoke_result_t<Fn&>;
  return Computed<Value>(std::forward<Fn>(fn));
}

} // namespace lambdaui::Reactive
