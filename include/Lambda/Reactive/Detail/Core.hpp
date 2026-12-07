#pragma once

#include <Lambda/Reactive/Profile.hpp>
#include <Lambda/Reactive/SmallFn.hpp>

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cstdint>
#include <exception>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#if LAMBDAUI_PROFILE_REACTIVE
#include <atomic>
#endif

namespace lambdaui::Reactive {

struct EffectState;

namespace detail {

enum Flag : std::uint16_t {
  Dirty = 1u << 0u,
  Pending = 1u << 1u,
  Disposed = 1u << 2u,
  Running = 1u << 3u,
};

inline bool hasFlag(std::uint16_t flags, Flag flag) {
  return (flags & static_cast<std::uint16_t>(flag)) != 0u;
}

inline void setFlag(std::uint16_t& flags, Flag flag) {
  flags |= static_cast<std::uint16_t>(flag);
}

inline void clearFlag(std::uint16_t& flags, Flag flag) {
  flags &= static_cast<std::uint16_t>(~static_cast<std::uint16_t>(flag));
}

struct Disposable {
  virtual ~Disposable() = default;
  virtual void dispose() = 0;
  virtual bool disposed() const = 0;
};

struct Observable;
struct Computation;

struct EffectQueueEntry {
  std::weak_ptr<EffectState> effect;
  std::uint16_t depth = 0;
};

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

#if LAMBDAUI_PROFILE_REACTIVE
inline std::atomic_size_t gLiveLinks = 0;
inline std::atomic_size_t gTotalLinks = 0;
inline std::atomic_size_t gSourceScanSteps = 0;
inline std::atomic_size_t gEffectQueueSortComparisons = 0;
#endif

inline Link* allocateLink() {
#if LAMBDAUI_PROFILE_REACTIVE
  gLiveLinks.fetch_add(1, std::memory_order_relaxed);
  gTotalLinks.fetch_add(1, std::memory_order_relaxed);
#endif
  return new Link();
}

inline void freeLink(Link* link) {
  if (!link) {
    return;
  }
#if LAMBDAUI_PROFILE_REACTIVE
  gLiveLinks.fetch_sub(1, std::memory_order_relaxed);
#endif
  delete link;
}

inline std::size_t debugLiveLinkCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gLiveLinks.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

inline std::size_t debugTotalLinkAllocations() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gTotalLinks.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

inline void debugResetLinkAllocationCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gTotalLinks.store(0, std::memory_order_relaxed);
#endif
}

inline std::size_t debugSourceScanStepCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gSourceScanSteps.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

inline void debugResetSourceScanStepCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gSourceScanSteps.store(0, std::memory_order_relaxed);
#endif
}

inline std::size_t debugEffectQueueSortComparisonCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gEffectQueueSortComparisons.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

inline void debugResetEffectQueueSortComparisonCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gEffectQueueSortComparisons.store(0, std::memory_order_relaxed);
#endif
}

struct ScopeState {
  bool disposed = false;
  std::vector<std::shared_ptr<Disposable>> owned;
  std::vector<SmallFn<void()>> cleanups;

  ~ScopeState() {
    dispose();
  }

  void own(std::shared_ptr<Disposable> disposable) {
    assert(!disposed && "cannot add reactive owner to a disposed scope");
    owned.push_back(std::move(disposable));
  }

  void onCleanup(SmallFn<void()> cleanup) {
    assert(!disposed && "cannot add cleanup to a disposed scope");
    cleanups.push_back(std::move(cleanup));
  }

  void dispose() {
    if (disposed) {
      return;
    }
    disposed = true;

    for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
      (*it)();
    }
    cleanups.clear();

    for (auto it = owned.rbegin(); it != owned.rend(); ++it) {
      if (*it) {
        (*it)->dispose();
      }
    }
    owned.clear();
  }
};

inline thread_local Computation* sCurrentObserver = nullptr;
inline thread_local ScopeState* sCurrentOwner = nullptr;
inline thread_local int sBatchDepth = 0;
inline thread_local bool sFlushingEffects = false;
inline thread_local bool sInComputedRecompute = false;
inline thread_local std::vector<EffectQueueEntry> sEffectQueue;
inline thread_local std::vector<EffectQueueEntry> sEffectFlushQueue;
inline constexpr std::size_t kDefaultMaxEffectFlushIterations = 10000;
#if defined(LAMBDAUI_TESTING)
inline thread_local std::size_t sEffectFlushIterationLimitForTesting = 0;
#endif

inline std::size_t effectFlushIterationLimit() noexcept {
#if defined(LAMBDAUI_TESTING)
  if (sEffectFlushIterationLimitForTesting > 0) {
    return sEffectFlushIterationLimitForTesting;
  }
#endif
  return kDefaultMaxEffectFlushIterations;
}

#if defined(LAMBDAUI_TESTING)
inline void debugSetEffectFlushIterationLimitForTesting(std::size_t limit) noexcept {
  sEffectFlushIterationLimitForTesting = limit;
}

inline void debugResetEffectFlushIterationLimitForTesting() noexcept {
  sEffectFlushIterationLimitForTesting = 0;
}
#endif

inline void ownNode(std::shared_ptr<Disposable> disposable) {
  if (sCurrentOwner) {
    sCurrentOwner->own(std::move(disposable));
  }
}

struct ObserverContext {
  Computation* previous = nullptr;

  explicit ObserverContext(Computation* next)
      : previous(sCurrentObserver) {
    sCurrentObserver = next;
  }

  ~ObserverContext() {
    sCurrentObserver = previous;
  }
};

struct OwnerContext {
  ScopeState* previous = nullptr;

  explicit OwnerContext(ScopeState* next)
      : previous(sCurrentOwner) {
    sCurrentOwner = next;
  }

  ~OwnerContext() {
    sCurrentOwner = previous;
  }
};

struct ComputedRecomputeContext {
  bool previous = false;

  ComputedRecomputeContext()
      : previous(sInComputedRecompute) {
    sInComputedRecompute = true;
  }

  ~ComputedRecomputeContext() {
    sInComputedRecompute = previous;
  }
};

struct Observable : Disposable {
  Link* subscribers = nullptr;
  std::uint64_t version = 0;
  std::uint16_t flags = 0;

  ~Observable() override {
    dispose();
  }

  bool disposed() const override {
    return hasFlag(flags, Disposed);
  }

  void dispose() override;
  virtual bool updateIfNeeded();
  virtual std::uint16_t observerDepthContribution() const;
  void reportRead();
  void subscribe(Computation& observer);
  template <typename MarkFn>
  void propagateSubscribers(MarkFn&& mark);
  void propagatePending();
  void propagateDirty();
  void detachSubscribers();
};

struct Computation : Observable {
  Link* sources = nullptr;
  Link* sourcesTail = nullptr;
  Link* sourceReuseCursor = nullptr;
  Link* spareLinks = nullptr;
  bool scheduled = false;
  std::uint32_t runVersion = 0;
  std::uint16_t depth = 0;

  ~Computation() override {
    dispose();
    deleteSpareLinks();
  }

  void dispose() override;
  std::uint16_t observerDepthContribution() const override;
  bool pollSourcesChanged();
  bool updateIfNeeded() override = 0;
  void markDirty();
  void markPending();
  void clearSourcesForReuse();
  void beginTrackingRun();
  void sweepStaleSources();
  void deleteSpareLinks();
  Link* reuseNextSource(Observable const* source);
  Link* findSource(Observable const* source) const;
  Link* acquireLink();
  void retireLink(Link* link);
  virtual void run() = 0;
  virtual void onDirty() = 0;
  virtual void onPending() = 0;
};

inline void unlinkFromSourceList(Link* link) {
  auto* observer = link->observer;
  if (!observer) {
    return;
  }
  if (link->prevSource) {
    link->prevSource->nextSource = link->nextSource;
  } else {
    observer->sources = link->nextSource;
  }
  if (link->nextSource) {
    link->nextSource->prevSource = link->prevSource;
  } else {
    observer->sourcesTail = link->prevSource;
  }
  link->nextSource = nullptr;
  link->prevSource = nullptr;
}

inline void unlinkFromSubscriberList(Link* link) {
  auto* source = link->source;
  if (!source) {
    return;
  }
  if (link->prevSubscriber) {
    link->prevSubscriber->nextSubscriber = link->nextSubscriber;
  } else {
    source->subscribers = link->nextSubscriber;
  }
  if (link->nextSubscriber) {
    link->nextSubscriber->prevSubscriber = link->prevSubscriber;
  }
  link->nextSubscriber = nullptr;
  link->prevSubscriber = nullptr;
}

inline void Observable::dispose() {
  if (disposed()) {
    return;
  }
  setFlag(flags, Disposed);
  detachSubscribers();
}

inline bool Observable::updateIfNeeded() {
  return false;
}

inline std::uint16_t Observable::observerDepthContribution() const {
  return 0;
}

inline void Observable::reportRead() {
  if (!sCurrentObserver || disposed()) {
    return;
  }
  subscribe(*sCurrentObserver);
}

inline void Observable::subscribe(Computation& observer) {
  if (std::uint16_t const sourceDepth = observerDepthContribution()) {
    observer.depth = std::max(observer.depth, sourceDepth);
  }
  if (auto* reused = observer.reuseNextSource(this)) {
    reused->sourceVersion = version;
    reused->runVersion = observer.runVersion;
    return;
  }
  if (auto* existing = observer.findSource(this)) {
    existing->sourceVersion = version;
    existing->runVersion = observer.runVersion;
    return;
  }

  auto* link = observer.acquireLink();
  link->source = this;
  link->observer = &observer;
  link->sourceVersion = version;
  link->runVersion = observer.runVersion;

  link->nextSubscriber = subscribers;
  if (subscribers) {
    subscribers->prevSubscriber = link;
  }
  subscribers = link;

  link->nextSource = observer.sources;
  if (observer.sources) {
    observer.sources->prevSource = link;
  } else {
    observer.sourcesTail = link;
  }
  observer.sources = link;
}

template <typename MarkFn>
inline void Observable::propagateSubscribers(MarkFn&& mark) {
  auto* link = subscribers;
  while (link) {
    auto* next = link->nextSubscriber;
    if (link->observer) {
      bool const staleDuringRun =
          hasFlag(link->observer->flags, Running) &&
          link->runVersion != link->observer->runVersion;
      if (!staleDuringRun) {
        std::forward<MarkFn>(mark)(*link->observer);
      }
    }
    link = next;
  }
}

inline void Observable::propagatePending() {
  [[maybe_unused]] profile::ScopedTimer timer{profile::Bucket::PropagatePending};
  propagateSubscribers([](Computation& observer) {
    observer.markPending();
  });
}

inline void Observable::propagateDirty() {
  propagateSubscribers([](Computation& observer) {
    observer.markDirty();
  });
}

inline void Observable::detachSubscribers() {
  while (subscribers) {
    auto* link = subscribers;
    auto* observer = link->observer;
    unlinkFromSubscriberList(link);
    unlinkFromSourceList(link);
    link->source = nullptr;
    link->observer = nullptr;
    if (observer) {
      observer->retireLink(link);
    } else {
      freeLink(link);
    }
  }
}

inline void Computation::dispose() {
  if (disposed()) {
    return;
  }
  setFlag(flags, Disposed);
  scheduled = false;
  detachSubscribers();
  clearSourcesForReuse();
}

inline std::uint16_t Computation::observerDepthContribution() const {
  // Depth is an ordering heuristic; saturate instead of wrapping at the limit.
  return depth == std::numeric_limits<std::uint16_t>::max()
             ? depth
             : static_cast<std::uint16_t>(depth + 1u);
}

inline bool Computation::pollSourcesChanged() {
  [[maybe_unused]] profile::ScopedTimer timer{profile::Bucket::PollSourcesChanged};
  auto* link = sources;
  while (link) {
    auto* next = link->nextSource;
    Observable* source = link->source;
    if (source) {
      bool const sourceChanged = source->updateIfNeeded();
      if (sourceChanged || link->sourceVersion != source->version) {
        link->sourceVersion = source->version;
        return true;
      }
      link->sourceVersion = source->version;
    }
    link = next;
  }
  return false;
}

inline void Computation::markDirty() {
  if (disposed() || hasFlag(flags, Dirty)) {
    return;
  }
  clearFlag(flags, Pending);
  setFlag(flags, Dirty);
  onDirty();
}

inline void Computation::markPending() {
  if (disposed() || hasFlag(flags, Dirty) || hasFlag(flags, Pending)) {
    return;
  }
  setFlag(flags, Pending);
  onPending();
}

inline void Computation::clearSourcesForReuse() {
  sourceReuseCursor = nullptr;
  while (sources) {
    auto* link = sources;
    unlinkFromSubscriberList(link);
    unlinkFromSourceList(link);
    link->source = nullptr;
    link->observer = nullptr;
    retireLink(link);
  }
}

inline void Computation::beginTrackingRun() {
  ++runVersion;
  if (runVersion == 0) {
    ++runVersion;
  }
  depth = 0;
  sourceReuseCursor = sourcesTail;
  setFlag(flags, Running);
}

struct TrackingRunGuard {
  Computation* comp;
  explicit TrackingRunGuard(Computation* c) noexcept : comp(c) {
    comp->beginTrackingRun();
  }
  ~TrackingRunGuard() {
    comp->sweepStaleSources();
  }
  TrackingRunGuard(TrackingRunGuard const&) = delete;
  TrackingRunGuard& operator=(TrackingRunGuard const&) = delete;
};

inline void Computation::sweepStaleSources() {
  auto* link = sources;
  while (link) {
    auto* next = link->nextSource;
    if (link->runVersion != runVersion) {
      unlinkFromSubscriberList(link);
      unlinkFromSourceList(link);
      link->source = nullptr;
      link->observer = nullptr;
      retireLink(link);
    }
    link = next;
  }
  sourceReuseCursor = nullptr;
  clearFlag(flags, Running);
}

inline void Computation::deleteSpareLinks() {
  while (spareLinks) {
    auto* link = spareLinks;
    spareLinks = spareLinks->nextSource;
    link->nextSource = nullptr;
    freeLink(link);
  }
}

inline Link* Computation::reuseNextSource(Observable const* source) {
  Link* link = sourceReuseCursor;
  if (!link || link->source != source) {
    return nullptr;
  }
  sourceReuseCursor = link->prevSource;
  return link;
}

inline Link* Computation::findSource(Observable const* source) const {
  auto* link = sources;
  while (link) {
#if LAMBDAUI_PROFILE_REACTIVE
    gSourceScanSteps.fetch_add(1, std::memory_order_relaxed);
#endif
    if (link->source == source) {
      return link;
    }
    link = link->nextSource;
  }
  return nullptr;
}

inline Link* Computation::acquireLink() {
  if (!spareLinks) {
    return allocateLink();
  }
  auto* link = spareLinks;
  spareLinks = spareLinks->nextSource;
  return link;
}

inline void Computation::retireLink(Link* link) {
  *link = Link{};
  link->nextSource = spareLinks;
  spareLinks = link;
}

inline void flushEffects();

struct BatchGuard {
  BatchGuard() {
    ++sBatchDepth;
  }

  ~BatchGuard() noexcept(false) {
    --sBatchDepth;
    if (sBatchDepth == 0 && std::uncaught_exceptions() == 0) {
      flushEffects();
    }
  }
};

inline void scheduleEffect(EffectState* effect);

template <typename T>
concept EqualityComparable = requires(T const& a, T const& b) {
  { a == b } -> std::convertible_to<bool>;
};

} // namespace detail

class Scope {
public:
  Scope()
      : state_(std::make_shared<detail::ScopeState>()) {}

  Scope(Scope const&) = delete;
  Scope& operator=(Scope const&) = delete;

  Scope(Scope&&) noexcept = default;
  Scope& operator=(Scope&&) noexcept = default;

  ~Scope() {
    dispose();
  }

  void dispose() {
    if (state_) {
      state_->dispose();
    }
  }

  bool disposed() const {
    return !state_ || state_->disposed;
  }

  void onCleanup(SmallFn<void()> cleanup) {
    state_->onCleanup(std::move(cleanup));
  }

  detail::ScopeState* state() const {
    return state_.get();
  }

private:
  std::shared_ptr<detail::ScopeState> state_;
};

template <typename Fn>
decltype(auto) withOwner(Scope& scope, Fn&& fn) {
  detail::OwnerContext context(scope.state());
  return std::forward<Fn>(fn)();
}

template <typename Fn>
void onCleanup(Fn&& fn) {
  assert(detail::sCurrentOwner && "onCleanup called without an active owner");
  detail::sCurrentOwner->onCleanup(SmallFn<void()>(std::forward<Fn>(fn)));
}

template <typename Fn>
decltype(auto) untrack(Fn&& fn) {
  detail::ObserverContext context(nullptr);
  return std::forward<Fn>(fn)();
}

template <typename T>
struct SignalState final : detail::Observable {
  explicit SignalState(T initial)
      : value(std::move(initial)) {}

  void set(T next) {
    assert(!disposed() && "writing to a disposed Signal");
    assert(!detail::sInComputedRecompute &&
           "Signal written from inside a Computed body");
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

  Signal()
      : Signal(T{}) {}

  static Signal empty() noexcept {
    return Signal{EmptyTag{}, 0};
  }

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

  T const& evaluate() const {
    return get();
  }

  T const& operator()() const {
    return get();
  }

  T const& operator*() const {
    return get();
  }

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

  explicit operator bool() const requires std::same_as<T, bool> {
    return get();
  }

  bool operator==(Signal const& other) const noexcept {
    return state_ == other.state_;
  }

  bool disposed() const {
    return !state_ || state_->disposed();
  }

private:
  struct EmptyTag {};
  Signal(EmptyTag, int) noexcept {}

  std::shared_ptr<SignalState<T>> state_;
};

template <typename T>
struct ComputedState final : detail::Computation {
  template <typename Fn>
  explicit ComputedState(Fn&& compute)
      : fn(std::forward<Fn>(compute)) {
    // Establish dependencies immediately; later reads remain lazy through updateIfNeeded().
    recompute();
  }

  void run() override {
    (void)recompute();
  }

  bool updateIfNeeded() override {
    if (disposed()) {
      return false;
    }
    if (!value) {
      return recompute();
    }
    if (detail::hasFlag(flags, detail::Dirty)) {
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

  void onDirty() override {
    propagatePending();
  }

  void onPending() override {
    propagatePending();
  }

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

  T const& evaluate() const {
    return get();
  }

  T const& operator()() const {
    return get();
  }

  T const& peek() const {
    assert(state_ && "peeking an empty Computed handle");
    assert(!state_->disposed() && "peeking a disposed Computed");
    state_->refreshIfStale();
    return *state_->value;
  }

  bool disposed() const {
    return !state_ || state_->disposed();
  }

private:
  std::shared_ptr<ComputedState<T>> state_;
};

template <typename Fn>
Computed(Fn) -> Computed<std::invoke_result_t<Fn&>>;

struct EffectState final : detail::Computation, std::enable_shared_from_this<EffectState> {
  template <typename Fn>
  explicit EffectState(Fn&& body)
      : fn(std::forward<Fn>(body)) {}

  void run() override {
    if (disposed()) {
      return;
    }
    [[maybe_unused]] detail::profile::ScopedTimer timer{detail::profile::Bucket::EffectRun};
    detail::clearFlag(flags, detail::Pending);
    detail::clearFlag(flags, detail::Dirty);
    {
      detail::TrackingRunGuard tracking(this);
      detail::ObserverContext context(this);
      fn();
    }
  }

  bool updateIfNeeded() override {
    if (disposed()) {
      return false;
    }
    if (detail::hasFlag(flags, detail::Dirty)) {
      run();
      return true;
    }
    if (detail::hasFlag(flags, detail::Pending)) {
      if (pollSourcesChanged()) {
        run();
        return true;
      }
      detail::clearFlag(flags, detail::Pending);
    }
    return false;
  }

  void onDirty() override {
    detail::scheduleEffect(this);
  }

  void onPending() override {
    detail::scheduleEffect(this);
  }

  BindingFn fn;
};

namespace detail {

inline void scheduleEffect(EffectState* effect) {
  if (effect->scheduled || effect->disposed()) {
    return;
  }
  effect->scheduled = true;
  EffectQueueEntry entry{
      .effect = effect->weak_from_this(),
      .depth = effect->depth,
  };
  sEffectQueue.push_back(std::move(entry));
}

inline void flushEffects() {
  // Effects can write signals while running; the nested BatchGuard then
  // re-enters flushEffects and would clobber sEffectFlushQueue mid-iteration.
  // Bail out and let the outer flush loop drain newly scheduled effects.
  if (sFlushingEffects) {
    return;
  }
  sFlushingEffects = true;
  struct FlushScope {
    ~FlushScope() { sFlushingEffects = false; }
  } flushScope;
  [[maybe_unused]] profile::ScopedTimer timer{profile::Bucket::FlushEffects};
  std::size_t flushIterations = 0;
  while (!sEffectQueue.empty()) {
    std::size_t const maxEffectFlushIterations = effectFlushIterationLimit();
    if (++flushIterations > maxEffectFlushIterations) {
      std::fprintf(stderr,
                   "Lambda Reactive: effect flush exceeded %zu iterations; "
                   "dropping the remaining scheduled effects.\n",
                   maxEffectFlushIterations);
      for (EffectQueueEntry const& entry : sEffectQueue) {
        if (std::shared_ptr<EffectState> effect = entry.effect.lock()) {
          effect->scheduled = false;
        }
      }
      sEffectQueue.clear();
      break;
    }
    sEffectFlushQueue.clear();
    sEffectFlushQueue.swap(sEffectQueue);
    if (sEffectFlushQueue.size() > 1) {
      bool needsSort = false;
      for (std::size_t i = 1; i < sEffectFlushQueue.size(); ++i) {
#if LAMBDAUI_PROFILE_REACTIVE
        gEffectQueueSortComparisons.fetch_add(1, std::memory_order_relaxed);
#endif
        if (sEffectFlushQueue[i].depth < sEffectFlushQueue[i - 1].depth) {
          needsSort = true;
          break;
        }
      }
      if (needsSort) {
        std::stable_sort(
            sEffectFlushQueue.begin(), sEffectFlushQueue.end(),
            [](EffectQueueEntry const& lhs, EffectQueueEntry const& rhs) {
#if LAMBDAUI_PROFILE_REACTIVE
              gEffectQueueSortComparisons.fetch_add(1, std::memory_order_relaxed);
#endif
              return lhs.depth < rhs.depth;
            });
      }
    }
    for (EffectQueueEntry const& entry : sEffectFlushQueue) {
      std::shared_ptr<EffectState> effect = entry.effect.lock();
      if (!effect) {
        continue;
      }
      effect->scheduled = false;
      if (!effect->disposed() &&
          (hasFlag(effect->flags, Dirty) ||
           hasFlag(effect->flags, Pending))) {
        (void)effect->updateIfNeeded();
      }
    }
    sEffectFlushQueue.clear();
  }
}

} // namespace detail

class Effect {
public:
  Effect() = default;

  template <typename Fn>
  explicit Effect(Fn&& fn)
      : state_(std::make_shared<EffectState>(std::forward<Fn>(fn))) {
    detail::ownNode(state_);
    detail::BatchGuard batch;
    state_->run();
  }

  void dispose() {
    if (state_) {
      state_->dispose();
    }
  }

  bool disposed() const {
    return !state_ || state_->disposed();
  }

private:
  std::shared_ptr<EffectState> state_;
};

template <typename Fn>
auto makeComputed(Fn&& fn) {
  using Value = std::invoke_result_t<Fn&>;
  return Computed<Value>(std::forward<Fn>(fn));
}

} // namespace lambdaui::Reactive
