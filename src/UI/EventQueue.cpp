#include <Lambda/UI/EventQueue.hpp>

#include <Lambda/UI/Application.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <deque>
#include <functional>
#include <iterator>
#include <mutex>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace lambdaui {

namespace {

constexpr std::size_t kLifecycle = 0;
constexpr std::size_t kWindow = 1;
constexpr std::size_t kInput = 2;
constexpr std::size_t kTimer = 3;
constexpr std::size_t kFrame = 4;
constexpr std::size_t kCustom = 5;
constexpr std::size_t kBucketCount = kCustom + 1;
static_assert(kBucketCount == 6);

template<typename T>
constexpr std::size_t bucketFor() {
  if constexpr (std::is_same_v<T, WindowLifecycleEvent>) {
    return kLifecycle;
  } else if constexpr (std::is_same_v<T, WindowEvent>) {
    return kWindow;
  } else if constexpr (std::is_same_v<T, InputEvent>) {
    return kInput;
  } else if constexpr (std::is_same_v<T, TimerEvent>) {
    return kTimer;
  } else if constexpr (std::is_same_v<T, FrameEvent>) {
    return kFrame;
  } else if constexpr (std::is_same_v<T, CustomEvent>) {
    return kCustom;
  } else {
    static_assert(sizeof(T) == 0, "unknown event type");
    return 0;
  }
}

} // namespace

struct EventQueue::Impl {
  using FrameworkHandler = Reactive::SmallFn<void(void const*)>;
  using CustomHandler = Reactive::SmallFn<void(std::any const&)>;

  struct FrameworkEntry {
    std::uint64_t id = 0;
    FrameworkHandler handler;
    bool removed = false;
  };

  struct CustomEntry {
    std::uint64_t id = 0;
    CustomHandler handler;
    bool removed = false;
  };

  std::mutex mutex_{};
  std::array<std::deque<Event>, kBucketCount> buckets_{};
  std::array<std::vector<FrameworkEntry>, kBucketCount> frameworkHandlers_{};
  std::unordered_map<std::type_index, std::vector<CustomEntry>> customPayloadHandlers_;
  std::uint64_t nextHandlerId_ = 1;

  bool dispatching_ = false;
  bool anyRemovedDuringDispatch_ = false;

  struct DispatchScope {
    Impl& impl;

    explicit DispatchScope(Impl& implIn)
        : impl(implIn) {
      impl.dispatching_ = true;
    }

    ~DispatchScope() {
      impl.dispatching_ = false;
      if (impl.anyRemovedDuringDispatch_) {
        impl.anyRemovedDuringDispatch_ = false;
        impl.compactRemovedHandlers();
      }
    }
  };

  std::uint64_t nextHandlerId() noexcept {
    std::uint64_t const id = nextHandlerId_++;
    if (nextHandlerId_ == 0) {
      nextHandlerId_ = 1;
    }
    return id == 0 ? nextHandlerId() : id;
  }

  void removeFramework(std::size_t bucket, std::uint64_t id) noexcept {
    if (bucket >= kBucketCount) {
      return;
    }
    auto& entries = frameworkHandlers_[bucket];
    auto entryIt = std::find_if(entries.begin(), entries.end(), [&](FrameworkEntry const& entry) {
      return entry.id == id;
    });
    if (entryIt == entries.end()) {
      return;
    }
    if (dispatching_) {
      entryIt->removed = true;
      entryIt->handler = {};
      anyRemovedDuringDispatch_ = true;
      return;
    }
    entries.erase(entryIt);
  }

  void removeCustom(std::type_index tid, std::uint64_t id) noexcept {
    auto it = customPayloadHandlers_.find(tid);
    if (it == customPayloadHandlers_.end()) {
      return;
    }
    auto& entries = it->second;
    auto entryIt = std::find_if(entries.begin(), entries.end(), [&](CustomEntry const& entry) {
      return entry.id == id;
    });
    if (entryIt == entries.end()) {
      return;
    }
    if (dispatching_) {
      entryIt->removed = true;
      entryIt->handler = {};
      anyRemovedDuringDispatch_ = true;
      return;
    }
    entries.erase(entryIt);
    if (entries.empty()) {
      customPayloadHandlers_.erase(it);
    }
  }

  void compactRemovedHandlers() {
    for (auto& entries : frameworkHandlers_) {
      entries.erase(std::remove_if(entries.begin(), entries.end(), [](FrameworkEntry const& entry) {
        return entry.removed;
      }), entries.end());
    }
    for (auto it = customPayloadHandlers_.begin(); it != customPayloadHandlers_.end();) {
      auto& entries = it->second;
      entries.erase(std::remove_if(entries.begin(), entries.end(), [](CustomEntry const& entry) {
        return entry.removed;
      }), entries.end());
      if (entries.empty()) {
        it = customPayloadHandlers_.erase(it);
      } else {
        ++it;
      }
    }
  }

  std::size_t liveCount() const {
    std::size_t count = 0;
    for (auto const& entries : frameworkHandlers_) {
      for (FrameworkEntry const& entry : entries) {
        if (!entry.removed && entry.handler) {
          ++count;
        }
      }
    }
    for (auto const& [_, entries] : customPayloadHandlers_) {
      for (CustomEntry const& entry : entries) {
        if (!entry.removed && entry.handler) {
          ++count;
        }
      }
    }
    return count;
  }
};

EventQueue::EventQueue() : d(std::make_unique<Impl>()) {}

EventQueue::~EventQueue() = default;

EventSubscription::EventSubscription(EventQueue* queue, Kind kind, std::size_t frameworkBucket,
                                     std::type_index customType, std::uint64_t id) noexcept
    : queue_(queue)
    , kind_(kind)
    , frameworkBucket_(frameworkBucket)
    , customType_(customType)
    , id_(id) {}

EventSubscription::~EventSubscription() {
  reset();
}

EventSubscription::EventSubscription(EventSubscription&& other) noexcept
    : queue_(std::exchange(other.queue_, nullptr))
    , kind_(std::exchange(other.kind_, Kind::None))
    , frameworkBucket_(std::exchange(other.frameworkBucket_, 0))
    , customType_(std::exchange(other.customType_, std::type_index(typeid(void))))
    , id_(std::exchange(other.id_, 0)) {}

EventSubscription& EventSubscription::operator=(EventSubscription&& other) noexcept {
  if (this != &other) {
    reset();
    queue_ = std::exchange(other.queue_, nullptr);
    kind_ = std::exchange(other.kind_, Kind::None);
    frameworkBucket_ = std::exchange(other.frameworkBucket_, 0);
    customType_ = std::exchange(other.customType_, std::type_index(typeid(void)));
    id_ = std::exchange(other.id_, 0);
  }
  return *this;
}

void EventSubscription::reset() noexcept {
  if (!queue_ || id_ == 0) {
    return;
  }
  detail::EventQueueImplAccess::removeHandler(*queue_, kind_, frameworkBucket_, customType_, id_);
  queue_ = nullptr;
  kind_ = Kind::None;
  frameworkBucket_ = 0;
  customType_ = std::type_index(typeid(void));
  id_ = 0;
}

void EventQueue::dispatch() {
  if (d->dispatching_) {
    return;
  }
  Impl::DispatchScope dispatchScope{*d};
  std::deque<Event> localBatch;
  bool progress = true;
  while (progress) {
    progress = false;
    for (auto& bucket : d->buckets_) {
      while (true) {
        {
          std::lock_guard lock(d->mutex_);
          if (bucket.empty()) {
            break;
          }
          localBatch.swap(bucket);
        }
        progress = true;
        while (!localBatch.empty()) {
          Event e = std::move(localBatch.front());
          localBatch.pop_front();
          detail::EventQueueImplAccess::dispatchOne(*this, e);
        }
      }
    }
  }
}

void EventQueue::dispatch(DispatchFilter filter) {
  if (!filter) {
    dispatch();
    return;
  }
  if (d->dispatching_) {
    return;
  }
  Impl::DispatchScope dispatchScope{*d};
  bool progress = true;
  while (progress) {
    progress = false;
    for (auto& bucket : d->buckets_) {
      std::deque<Event> retained;
      while (true) {
        Event e;
        {
          std::lock_guard lock(d->mutex_);
          if (bucket.empty()) {
            break;
          }
          e = std::move(bucket.front());
          bucket.pop_front();
        }
        if (filter(e)) {
          detail::EventQueueImplAccess::dispatchOne(*this, e);
          progress = true;
        } else {
          retained.push_back(std::move(e));
        }
      }
      if (!retained.empty()) {
        std::lock_guard lock(d->mutex_);
        retained.insert(retained.end(),
                        std::make_move_iterator(bucket.begin()),
                        std::make_move_iterator(bucket.end()));
        bucket = std::move(retained);
      }
    }
  }
}

void EventQueue::post(Event event) {
  detail::EventQueueImplAccess::postInner(*this, std::move(event));
  if (Application::hasInstance() && !Application::instance().isMainThread()) {
    Application::instance().wakeEventLoop();
  }
}

EventSubscription detail::EventQueueImplAccess::addFrameworkHandler(
    EventQueue& q, std::size_t bucket, Reactive::SmallFn<void(void const*)> handler) {
  std::uint64_t const id = q.d->nextHandlerId();
  q.d->frameworkHandlers_[bucket].push_back(EventQueue::Impl::FrameworkEntry{
      .id = id,
      .handler = std::move(handler),
      .removed = false,
  });
  return EventSubscription{&q, EventSubscription::Kind::Framework, bucket,
                           std::type_index(typeid(void)), id};
}

EventSubscription detail::EventQueueImplAccess::addCustomHandler(
    EventQueue& q, std::type_index tid, Reactive::SmallFn<void(std::any const&)> handler) {
  std::uint64_t const id = q.d->nextHandlerId();
  q.d->customPayloadHandlers_[tid].push_back(EventQueue::Impl::CustomEntry{
      .id = id,
      .handler = std::move(handler),
      .removed = false,
  });
  return EventSubscription{&q, EventSubscription::Kind::Custom, 0, tid, id};
}

void detail::EventQueueImplAccess::removeHandler(EventQueue& q, EventSubscription::Kind kind,
                                                 std::size_t frameworkBucket,
                                                 std::type_index customType,
                                                 std::uint64_t id) noexcept {
  if (id == 0) {
    return;
  }
  if (kind == EventSubscription::Kind::Framework) {
    q.d->removeFramework(frameworkBucket, id);
  } else if (kind == EventSubscription::Kind::Custom) {
    q.d->removeCustom(customType, id);
  }
}

void detail::EventQueueImplAccess::postInner(EventQueue& q, Event&& event) {
  std::visit(
      [&q](auto&& ev) {
        using T = std::decay_t<decltype(ev)>;
        constexpr std::size_t b = bucketFor<T>();
        std::lock_guard lock(q.d->mutex_);
        q.d->buckets_[b].push_back(Event(std::move(ev)));
      },
      std::move(event));
}

void detail::EventQueueImplAccess::dispatchOne(EventQueue& q, Event& event) {
  std::visit(
      [&q](auto& ev) {
        using T = std::decay_t<decltype(ev)>;
        constexpr std::size_t bucket = bucketFor<T>();
        auto& frameworkEntries = q.d->frameworkHandlers_[bucket];
        std::size_t const initialCount = frameworkEntries.size();
        for (std::size_t i = 0; i < initialCount; ++i) {
          if (i >= frameworkEntries.size() || frameworkEntries[i].removed || !frameworkEntries[i].handler) {
            continue;
          }
          auto handler = frameworkEntries[i].handler;
          handler(&ev);
        }
        if constexpr (std::is_same_v<T, CustomEvent>) {
          auto it = q.d->customPayloadHandlers_.find(ev.type);
          if (it != q.d->customPayloadHandlers_.end()) {
            std::size_t const customCount = it->second.size();
            for (std::size_t i = 0; i < customCount; ++i) {
              auto curIt = q.d->customPayloadHandlers_.find(ev.type);
              if (curIt == q.d->customPayloadHandlers_.end() || i >= curIt->second.size()) {
                break;
              }
              auto& entry = curIt->second[i];
              if (entry.removed || !entry.handler) {
                continue;
              }
              auto handler = entry.handler;
              handler(ev.payload);
            }
          }
        }
      },
      event);
}

std::size_t detail::EventQueueImplAccess::liveHandlerCountForTesting(EventQueue const& q) {
  return q.d->liveCount();
}

} // namespace lambdaui
