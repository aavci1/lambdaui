#pragma once

/// \file Lambda/Detail/SmallVector.hpp
///
/// Small inline buffer (stack) with heap spillover when capacity exceeds \p N.

#include <algorithm>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace lambdaui::detail {

template <typename T, std::size_t N>
class SmallVector {
  static_assert(N > 0, "N must be positive");

public:
  using value_type = T;
  using size_type = std::size_t;
  using iterator = T*;
  using const_iterator = T const*;

  SmallVector() noexcept
      : data_(inlinePtr())
      , size_(0)
      , capacity_(N) {}

  SmallVector(SmallVector const& other) requires std::is_copy_constructible_v<T>
      : SmallVector() {
    reserve(other.size_);
    for (std::size_t i = 0; i < other.size_; ++i) {
      std::construct_at(data_ + i, other.data_[i]);
      ++size_;
    }
  }

  SmallVector(SmallVector const&) requires (!std::is_copy_constructible_v<T>) = delete;

  SmallVector& operator=(SmallVector const& other) requires std::is_copy_constructible_v<T> {
    if (this == &other) {
      return *this;
    }
    clear();
    reserve(other.size_);
    for (std::size_t i = 0; i < other.size_; ++i) {
      std::construct_at(data_ + i, other.data_[i]);
      ++size_;
    }
    return *this;
  }

  SmallVector& operator=(SmallVector const&) requires (!std::is_copy_constructible_v<T>) = delete;

  SmallVector(SmallVector&& other) noexcept(std::is_nothrow_move_constructible_v<T>)
      : SmallVector() {
    moveFrom(std::move(other));
  }

  SmallVector& operator=(SmallVector&& other) noexcept(std::is_nothrow_move_constructible_v<T>) {
    if (this == &other) {
      return *this;
    }
    clear();
    freeHeap();
    moveFrom(std::move(other));
    return *this;
  }

  ~SmallVector() {
    clear();
    freeHeap();
  }

  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] T* data() noexcept { return data_; }
  [[nodiscard]] T const* data() const noexcept { return data_; }

  [[nodiscard]] T& operator[](std::size_t i) noexcept { return data_[i]; }
  [[nodiscard]] T const& operator[](std::size_t i) const noexcept { return data_[i]; }

  [[nodiscard]] T& back() noexcept { return data_[size_ - 1]; }
  [[nodiscard]] T const& back() const noexcept { return data_[size_ - 1]; }

  [[nodiscard]] iterator begin() noexcept { return data_; }
  [[nodiscard]] const_iterator begin() const noexcept { return data_; }
  [[nodiscard]] iterator end() noexcept { return data_ + size_; }
  [[nodiscard]] const_iterator end() const noexcept { return data_ + size_; }

  void clear() noexcept {
    std::destroy_n(data_, size_);
    size_ = 0;
  }

  void reserve(std::size_t newCap) {
    if (newCap <= capacity_) {
      return;
    }
    grow(newCap);
  }

  void push_back(T const& v) { emplace_back(v); }
  void push_back(T&& v) { emplace_back(std::move(v)); }

  template <typename... Args>
  T& emplace_back(Args&&... args) {
    if (size_ == capacity_) {
      std::size_t const nextCap = std::max<std::size_t>(capacity_ * 2, N * 2);
      T* newData = static_cast<T*>(
          ::operator new(sizeof(T) * nextCap, std::align_val_t{alignof(T)}));
      std::size_t moved = 0;
      try {
        // Construct the new element BEFORE moving/destroying old storage so args referencing *this stay valid.
        std::construct_at(newData + size_, std::forward<Args>(args)...);
        try {
          for (; moved < size_; ++moved) {
            std::construct_at(newData + moved, std::move_if_noexcept(data_[moved]));
          }
        } catch (...) {
          std::destroy_at(newData + size_);
          throw;
        }
      } catch (...) {
        std::destroy_n(newData, moved);
        ::operator delete(newData, std::align_val_t{alignof(T)});
        throw;
      }
      std::destroy_n(data_, size_);
      if (!isInline()) {
        ::operator delete(data_, std::align_val_t{alignof(T)});
      }
      data_ = newData;
      capacity_ = nextCap;
      return data_[size_++];
    }
    std::construct_at(data_ + size_, std::forward<Args>(args)...);
    return data_[size_++];
  }

  void pop_back() noexcept {
    if (size_ == 0) {
      return;
    }
    --size_;
    std::destroy_at(data_ + size_);
  }

private:
  T* inlinePtr() noexcept {
    return reinterpret_cast<T*>(inlineStorage_);
  }

  bool isInline() const noexcept {
    return data_ == reinterpret_cast<T const*>(inlineStorage_);
  }

  void freeHeap() noexcept {
    if (!isInline()) {
      ::operator delete(data_, std::align_val_t{alignof(T)});
      data_ = inlinePtr();
      capacity_ = N;
    }
  }

  void grow(std::size_t newCap) {
    T* newData = static_cast<T*>(
        ::operator new(sizeof(T) * newCap, std::align_val_t{alignof(T)}));
    std::size_t moved = 0;
    try {
      for (; moved < size_; ++moved) {
        std::construct_at(newData + moved, std::move_if_noexcept(data_[moved]));
      }
    } catch (...) {
      std::destroy_n(newData, moved);
      ::operator delete(newData, std::align_val_t{alignof(T)});
      throw;
    }
    std::destroy_n(data_, size_);
    if (!isInline()) {
      ::operator delete(data_, std::align_val_t{alignof(T)});
    }
    data_ = newData;
    capacity_ = newCap;
  }

  void moveFrom(SmallVector&& other) noexcept(std::is_nothrow_move_constructible_v<T>) {
    if (!other.isInline()) {
      data_ = other.data_;
      size_ = other.size_;
      capacity_ = other.capacity_;
      other.data_ = other.inlinePtr();
      other.size_ = 0;
      other.capacity_ = N;
    } else {
      for (std::size_t i = 0; i < other.size_; ++i) {
        std::construct_at(data_ + i, std::move(other.data_[i]));
        ++size_;
      }
      other.clear();
    }
  }

  T* data_;
  std::size_t size_;
  std::size_t capacity_;
  alignas(T) std::byte inlineStorage_[sizeof(T) * N];
};

} // namespace lambdaui::detail
