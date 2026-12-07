#include <Lambda/Reactive/Detail/Core.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <utility>

namespace lambdaui::Reactive {

namespace detail {

namespace {

struct EffectQueueEntry {
  std::weak_ptr<EffectState> effect;
  std::uint16_t depth = 0;
};

#if LAMBDAUI_PROFILE_REACTIVE
std::atomic_size_t gLiveLinks = 0;
std::atomic_size_t gTotalLinks = 0;
std::atomic_size_t gSourceScanSteps = 0;
std::atomic_size_t gEffectQueueSortComparisons = 0;
#endif

thread_local Computation* sCurrentObserver = nullptr;
thread_local ScopeState* sCurrentOwner = nullptr;
thread_local int sBatchDepth = 0;
thread_local bool sFlushingEffects = false;
thread_local bool sInComputedRecompute = false;
thread_local std::vector<EffectQueueEntry> sEffectQueue;
thread_local std::vector<EffectQueueEntry> sEffectFlushQueue;
constexpr std::size_t kDefaultMaxEffectFlushIterations = 10000;
#if defined(LAMBDAUI_TESTING)
thread_local std::size_t sEffectFlushIterationLimitForTesting = 0;
#endif

std::size_t effectFlushIterationLimit() noexcept {
#if defined(LAMBDAUI_TESTING)
  if (sEffectFlushIterationLimitForTesting > 0) {
    return sEffectFlushIterationLimitForTesting;
  }
#endif
  return kDefaultMaxEffectFlushIterations;
}

struct LinkSlabState {
  static constexpr std::size_t kChunkAlign = 16384;
  static constexpr std::size_t kChunkLinks = (kChunkAlign - 16) / sizeof(Link);

  struct alignas(kChunkAlign) Chunk {
    LinkSlabState* owner = nullptr;
    Chunk* next = nullptr;
    std::array<Link, kChunkLinks> slots{};
  };

  static_assert(sizeof(Chunk) <= kChunkAlign);

  Chunk* chunks = nullptr;
  Link* freeList = nullptr;
  std::size_t bumpIndex = kChunkLinks;
  std::size_t ownerAllocCount = 0;
  std::size_t ownerFreeCount = 0;
  std::atomic<Link*> remoteFree{nullptr};
  std::atomic<std::size_t> remoteFreeCount{0};
  std::atomic<bool> threadAlive{true};

  ~LinkSlabState() {
    Chunk* cur = chunks;
    while (cur) {
      Chunk* next = cur->next;
      delete cur;
      cur = next;
    }
    chunks = nullptr;
    freeList = nullptr;
  }

  Link* allocateOnOwnerThread() {
    Link* link = nullptr;
    if (freeList) {
      link = freeList;
      freeList = link->nextSource;
      *link = Link{};
    } else if (Link* remote = remoteFree.exchange(nullptr, std::memory_order_acquire)) {
      link = remote;
      freeList = link->nextSource;
      *link = Link{};
    } else {
      if (bumpIndex == kChunkLinks) {
        Chunk* nextChunk = new Chunk{};
        nextChunk->owner = this;
        nextChunk->next = chunks;
        chunks = nextChunk;
        bumpIndex = 0;
      }
      link = &chunks->slots[bumpIndex++];
    }
    ++ownerAllocCount;
    return link;
  }

  static Chunk* chunkFor(Link* link) noexcept {
    auto const addr = reinterpret_cast<std::uintptr_t>(link) & ~(kChunkAlign - 1u);
    return reinterpret_cast<Chunk*>(addr);
  }
};

struct LinkSlabHandle {
  LinkSlabState* state = nullptr;
  bool destroyed = false;

  LinkSlabState* ensureState() {
    if (!state) {
      state = new LinkSlabState{};
      if (destroyed) {
        state->threadAlive.store(false, std::memory_order_relaxed);
      }
    }
    return state;
  }

  ~LinkSlabHandle() {
    destroyed = true;
    if (!state) {
      return;
    }
    LinkSlabState* s = state;
    state = nullptr;
    s->threadAlive.store(false, std::memory_order_release);
    if (s->ownerFreeCount + s->remoteFreeCount.load(std::memory_order_acquire) == s->ownerAllocCount) {
      delete s;
    }
  }
};

thread_local LinkSlabHandle sLinkPool;

Link* allocateLink() {
#if LAMBDAUI_PROFILE_REACTIVE
  gLiveLinks.fetch_add(1, std::memory_order_relaxed);
  gTotalLinks.fetch_add(1, std::memory_order_relaxed);
#endif
  return sLinkPool.ensureState()->allocateOnOwnerThread();
}

void freeLink(Link* link) {
  if (!link) {
    return;
  }
#if LAMBDAUI_PROFILE_REACTIVE
  gLiveLinks.fetch_sub(1, std::memory_order_relaxed);
#endif
  LinkSlabState::Chunk* chunk = LinkSlabState::chunkFor(link);
  LinkSlabState* owner = chunk->owner;
  if (owner == sLinkPool.state && !sLinkPool.destroyed) {
    link->nextSource = owner->freeList;
    owner->freeList = link;
    ++owner->ownerFreeCount;
    return;
  }
  // Cross-thread or post-TLS-teardown deallocation.
  Link* head = owner->remoteFree.load(std::memory_order_relaxed);
  do {
    link->nextSource = head;
  } while (!owner->remoteFree.compare_exchange_weak(
      head, link, std::memory_order_release, std::memory_order_relaxed));
  std::size_t const remoteCount = owner->remoteFreeCount.fetch_add(1, std::memory_order_acq_rel) + 1u;
  if (!owner->threadAlive.load(std::memory_order_acquire) &&
      owner->ownerFreeCount + remoteCount == owner->ownerAllocCount) {
    if (owner == sLinkPool.state) {
      sLinkPool.state = nullptr;
    }
    delete owner;
  }
}

void unlinkFromSourceList(Link* link) noexcept {
  auto* observer = link->observer;
  if (!observer) {
    return;
  }
  if (observer->sourceReuseCursor == link) {
    observer->sourceReuseCursor = link->prevSource;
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

void unlinkFromSubscriberList(Link* link) noexcept {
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

template <typename MarkFn>
void propagateSubscribersImpl(Link* subscribers, MarkFn&& mark) {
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

} // namespace

std::size_t debugLiveLinkCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gLiveLinks.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

std::size_t debugTotalLinkAllocations() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gTotalLinks.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

void debugResetLinkAllocationCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gTotalLinks.store(0, std::memory_order_relaxed);
#endif
}

std::size_t debugSourceScanStepCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gSourceScanSteps.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

void debugResetSourceScanStepCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gSourceScanSteps.store(0, std::memory_order_relaxed);
#endif
}

std::size_t debugEffectQueueSortComparisonCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  return gEffectQueueSortComparisons.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

void debugResetEffectQueueSortComparisonCount() {
#if LAMBDAUI_PROFILE_REACTIVE
  gEffectQueueSortComparisons.store(0, std::memory_order_relaxed);
#endif
}

#if defined(LAMBDAUI_TESTING)
void debugSetEffectFlushIterationLimitForTesting(std::size_t limit) noexcept {
  sEffectFlushIterationLimitForTesting = limit;
}

void debugResetEffectFlushIterationLimitForTesting() noexcept {
  sEffectFlushIterationLimitForTesting = 0;
}
#endif

ScopeState::~ScopeState() {
  try {
    dispose();
  } catch (...) {
  }
}

void ScopeState::own(std::shared_ptr<Disposable> disposable) {
  assert(!disposed && "cannot add reactive owner to a disposed scope");
  owned.push_back(std::move(disposable));
}

void ScopeState::onCleanup(SmallFn<void()> cleanup) {
  assert(!disposed && "cannot add cleanup to a disposed scope");
  cleanups.push_back(std::move(cleanup));
}

void ScopeState::dispose() {
  if (disposed) {
    return;
  }
  disposed = true;

  auto localCleanups = std::move(cleanups);
  cleanups.clear();
  auto localOwned = std::move(owned);
  owned.clear();
  void* localHookData = std::exchange(hookData, nullptr);
  auto localDestroyHookData = std::exchange(destroyHookData, nullptr);

  struct FinishDispose {
    std::vector<std::shared_ptr<Disposable>>& ownedList;
    void* hookPtr;
    void (*hookDestroy)(void*) noexcept;
    ~FinishDispose() {
      for (auto it = ownedList.rbegin(); it != ownedList.rend(); ++it) {
        if (*it) {
          (*it)->dispose();
        }
      }
      ownedList.clear();
      if (hookPtr && hookDestroy) {
        hookDestroy(hookPtr);
      }
    }
  } finish{localOwned, localHookData, localDestroyHookData};

  std::exception_ptr firstException;
  for (auto it = localCleanups.rbegin(); it != localCleanups.rend(); ++it) {
    try {
      (*it)();
    } catch (...) {
      if (!firstException) {
        firstException = std::current_exception();
      }
    }
  }
  if (firstException) {
    std::rethrow_exception(firstException);
  }
}

void ownNode(std::shared_ptr<Disposable> disposable) {
  if (sCurrentOwner) {
    sCurrentOwner->own(std::move(disposable));
  }
}

void registerCleanupOnCurrentOwner(SmallFn<void()> cleanup) {
  assert(sCurrentOwner && "onCleanup called without an active owner");
  sCurrentOwner->onCleanup(std::move(cleanup));
}

ScopeState* currentOwner() noexcept {
  return sCurrentOwner;
}

bool inComputedRecompute() noexcept {
  return sInComputedRecompute;
}

ObserverContext::ObserverContext(Computation* next) noexcept : previous(sCurrentObserver) {
  sCurrentObserver = next;
}

ObserverContext::~ObserverContext() { sCurrentObserver = previous; }

OwnerContext::OwnerContext(ScopeState* next) noexcept : previous(sCurrentOwner) {
  sCurrentOwner = next;
}

OwnerContext::~OwnerContext() { sCurrentOwner = previous; }

ComputedRecomputeContext::ComputedRecomputeContext() noexcept : previous(sInComputedRecompute) {
  sInComputedRecompute = true;
}

ComputedRecomputeContext::~ComputedRecomputeContext() { sInComputedRecompute = previous; }

Observable::~Observable() { dispose(); }

void Observable::dispose() {
  if (disposed()) {
    return;
  }
  setFlag(flags, Disposed);
  detachSubscribers();
}

bool Observable::updateIfNeeded() { return false; }

std::uint16_t Observable::observerDepthContribution() const { return 0; }

void Observable::reportRead() {
  if (!sCurrentObserver || disposed()) {
    return;
  }
  subscribe(*sCurrentObserver);
}

void Observable::subscribe(Computation& observer) {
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

  auto* link = allocateLink();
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

void Observable::propagatePending() {
  [[maybe_unused]] profile::ScopedTimer timer{profile::Bucket::PropagatePending};
  propagateSubscribersImpl(subscribers, [](Computation& observer) { observer.markPending(); });
}

void Observable::propagateDirty() {
  propagateSubscribersImpl(subscribers, [](Computation& observer) { observer.markDirty(); });
}

void Observable::detachSubscribers() {
  while (subscribers) {
    auto* link = subscribers;
    unlinkFromSubscriberList(link);
    unlinkFromSourceList(link);
    link->source = nullptr;
    link->observer = nullptr;
    freeLink(link);
  }
}

Computation::~Computation() {
  dispose();
}

void Computation::dispose() {
  if (disposed()) {
    return;
  }
  setFlag(flags, Disposed);
  scheduled = false;
  detachSubscribers();
  clearSourcesForReuse();
}

std::uint16_t Computation::observerDepthContribution() const {
  return depth == std::numeric_limits<std::uint16_t>::max()
             ? depth
             : static_cast<std::uint16_t>(depth + 1u);
}

bool Computation::pollSourcesChanged() {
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

void Computation::markDirty() {
  if (disposed() || hasFlag(flags, Dirty)) {
    return;
  }
  clearFlag(flags, Pending);
  setFlag(flags, Dirty);
  onDirty();
}

void Computation::markPending() {
  if (disposed() || hasFlag(flags, Dirty) || hasFlag(flags, Pending)) {
    return;
  }
  setFlag(flags, Pending);
  onPending();
}

void Computation::clearSourcesForReuse() {
  sourceReuseCursor = nullptr;
  while (sources) {
    auto* link = sources;
    unlinkFromSubscriberList(link);
    unlinkFromSourceList(link);
    link->source = nullptr;
    link->observer = nullptr;
    freeLink(link);
  }
}

void Computation::beginTrackingRun() {
  ++runVersion;
  if (runVersion == 0) {
    ++runVersion;
  }
  depth = 0;
  sourceReuseCursor = sourcesTail;
  setFlag(flags, Running);
}

void Computation::sweepStaleSources() {
  auto* link = sources;
  while (link) {
    auto* next = link->nextSource;
    if (link->runVersion != runVersion) {
      unlinkFromSubscriberList(link);
      unlinkFromSourceList(link);
      link->source = nullptr;
      link->observer = nullptr;
      freeLink(link);
    }
    link = next;
  }
  sourceReuseCursor = nullptr;
  clearFlag(flags, Running);
}

Link* Computation::reuseNextSource(Observable const* source) {
  Link* link = sourceReuseCursor;
  if (!link || link->source != source) {
    return nullptr;
  }
  sourceReuseCursor = link->prevSource;
  return link;
}

Link* Computation::findSource(Observable const* source) const {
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

BatchGuard::BatchGuard() noexcept : uncaughtAtEntry(std::uncaught_exceptions()) { ++sBatchDepth; }

BatchGuard::~BatchGuard() noexcept(false) {
  --sBatchDepth;
  if (sBatchDepth == 0 && std::uncaught_exceptions() == uncaughtAtEntry) {
    flushEffects();
  }
}

void scheduleEffect(EffectState* effect) {
  if (effect->scheduled || effect->disposed()) {
    return;
  }
  effect->scheduled = true;
  sEffectQueue.push_back(EffectQueueEntry{
      .effect = effect->weak_from_this(),
      .depth = effect->depth,
  });
}

void flushEffects() {
  if (sFlushingEffects) {
    return;
  }
  sFlushingEffects = true;
  struct FlushScope {
    ~FlushScope() {
      for (EffectQueueEntry const& entry : sEffectFlushQueue) {
        if (std::shared_ptr<EffectState> effect = entry.effect.lock()) {
          effect->scheduled = false;
          clearFlag(effect->flags, Dirty);
          clearFlag(effect->flags, Pending);
        }
      }
      sEffectFlushQueue.clear();
      sFlushingEffects = false;
    }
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
          (hasFlag(effect->flags, Dirty) || hasFlag(effect->flags, Pending))) {
        (void)effect->updateIfNeeded();
      }
    }
    sEffectFlushQueue.clear();
  }
}

} // namespace detail

EffectState::EffectState(BindingFn body) : fn(std::move(body)) {}

void EffectState::run() {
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

bool EffectState::updateIfNeeded() {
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

void EffectState::onDirty() { detail::scheduleEffect(this); }
void EffectState::onPending() { detail::scheduleEffect(this); }

} // namespace lambdaui::Reactive
