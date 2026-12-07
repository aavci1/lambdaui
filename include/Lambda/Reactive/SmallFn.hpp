#pragma once

#include <cassert>
#include <cstddef>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

namespace lambdaui::Reactive {

namespace detail {

template <typename>
struct IsStdFunction : std::false_type {};

template <typename R, typename... Args>
struct IsStdFunction<std::function<R(Args...)>> : std::true_type {};

} // namespace detail

template <typename Signature, std::size_t InlineSize = 32>
class SmallFn;

/// Wider inline budget for framework-generated UI binding closures that capture retained-node plumbing.
using BindingFn = SmallFn<void(), 192>;

template <typename R, typename... Args, std::size_t InlineSize>
class SmallFn<R(Args...), InlineSize> {
public:
  static constexpr std::size_t inlineCapacity = InlineSize;

  SmallFn() = default;
  SmallFn(std::nullptr_t) {}

  SmallFn(SmallFn const& other) {
    copyFrom(other);
  }

  SmallFn(SmallFn&& other) noexcept {
    moveFrom(std::move(other));
  }

  template <typename Fn>
    requires(!std::is_same_v<std::decay_t<Fn>, SmallFn> &&
             std::is_invocable_r_v<R, std::decay_t<Fn>&, Args...>)
  SmallFn(Fn&& fn) {
    using FnType = std::decay_t<Fn>;
    if constexpr (detail::IsStdFunction<FnType>::value || std::is_pointer_v<FnType> ||
                  std::is_member_pointer_v<FnType>) {
      if (!fn) {
        return;
      }
    }
    emplace<FnType>(std::forward<Fn>(fn));
  }

  ~SmallFn() {
    reset();
  }

  SmallFn& operator=(SmallFn const& other) {
    if (this != &other) {
      reset();
      copyFrom(other);
    }
    return *this;
  }

  SmallFn& operator=(SmallFn&& other) noexcept {
    if (this != &other) {
      reset();
      moveFrom(std::move(other));
    }
    return *this;
  }

  SmallFn& operator=(std::nullptr_t) {
    reset();
    return *this;
  }

  template <typename Fn>
    requires(!std::is_same_v<std::decay_t<Fn>, SmallFn> &&
             std::is_invocable_r_v<R, std::decay_t<Fn>&, Args...>)
  SmallFn& operator=(Fn&& fn) {
    SmallFn next(std::forward<Fn>(fn));
    *this = std::move(next);
    return *this;
  }

  explicit operator bool() const {
    return table_ != nullptr;
  }

  R operator()(Args... args) const {
    assert(table_ && "SmallFn called without a target");
    return table_->call(ptr(), std::forward<Args>(args)...);
  }

  void reset() {
    if (!table_) {
      return;
    }
    VTable const* oldTable = std::exchange(table_, nullptr);
    void* oldPtr = oldTable->heap ? std::exchange(storage_.heap, nullptr)
                                  : static_cast<void*>(storage_.inlineBytes);
    oldTable->destroy(oldPtr);
    if (oldTable->heap) {
      ::operator delete(oldPtr, std::align_val_t{oldTable->align});
    }
  }

  bool usesHeapStorage() const {
    return table_ != nullptr && table_->heap;
  }

private:
  struct VTable {
    R (*call)(void*, Args&&...);
    void (*destroy)(void*);
    void (*copy)(void const*, void*);
    void (*move)(void*, void*) noexcept;
    std::size_t size;
    std::size_t align;
    bool heap;
  };

  template <typename Fn>
  static constexpr bool fitsInline =
      sizeof(Fn) <= InlineSize &&
      alignof(Fn) <= alignof(std::max_align_t) &&
      std::is_nothrow_move_constructible_v<Fn>;

  template <typename Fn>
  static VTable const* tableFor() {
    static_assert(std::is_copy_constructible_v<Fn>,
      "SmallFn targets must be copy constructible");

    static VTable const table = {
      [](void* object, Args&&... args) -> R {
        if constexpr (std::is_void_v<R>) {
          (void)(*static_cast<Fn*>(object))(std::forward<Args>(args)...);
        } else {
          return (*static_cast<Fn*>(object))(std::forward<Args>(args)...);
        }
      },
      [](void* object) {
        static_cast<Fn*>(object)->~Fn();
      },
      [](void const* source, void* target) {
        new (target) Fn(*static_cast<Fn const*>(source));
      },
      [](void* source, void* target) noexcept {
        new (target) Fn(std::move(*static_cast<Fn*>(source)));
        static_cast<Fn*>(source)->~Fn();
      },
      sizeof(Fn),
      alignof(Fn),
      !fitsInline<Fn>,
    };
    return &table;
  }

  template <typename Fn, typename Arg>
  void emplace(Arg&& arg) {
    table_ = tableFor<Fn>();
    if constexpr (fitsInline<Fn>) {
      new (storage_.inlineBytes) Fn(std::forward<Arg>(arg));
    } else {
      storage_.heap = ::operator new(sizeof(Fn), std::align_val_t{alignof(Fn)});
      try {
        new (storage_.heap) Fn(std::forward<Arg>(arg));
      } catch (...) {
        ::operator delete(storage_.heap, std::align_val_t{alignof(Fn)});
        table_ = nullptr;
        storage_.heap = nullptr;
        throw;
      }
    }
  }

  void copyFrom(SmallFn const& other) {
    if (!other.table_) {
      return;
    }
    if (other.table_->heap) {
      void* heap = ::operator new(other.table_->size,
                                  std::align_val_t{other.table_->align});
      try {
        other.table_->copy(other.ptr(), heap);
      } catch (...) {
        ::operator delete(heap, std::align_val_t{other.table_->align});
        throw;
      }
      storage_.heap = heap;
    } else {
      other.table_->copy(other.ptr(), storage_.inlineBytes);
    }
    table_ = other.table_;
  }

  void moveFrom(SmallFn&& other) noexcept {
    if (!other.table_) {
      return;
    }
    table_ = other.table_;
    if (table_->heap) {
      storage_.heap = other.storage_.heap;
      other.storage_.heap = nullptr;
      other.table_ = nullptr;
    } else {
      other.table_->move(other.storage_.inlineBytes, storage_.inlineBytes);
      other.table_ = nullptr;
    }
  }

  void* ptr() const {
    return table_->heap ? storage_.heap : const_cast<unsigned char*>(storage_.inlineBytes);
  }

  union Storage {
    alignas(std::max_align_t) unsigned char inlineBytes[InlineSize];
    void* heap;

    Storage() : heap(nullptr) {}
  } storage_;

  VTable const* table_ = nullptr;
};

} // namespace lambdaui::Reactive
