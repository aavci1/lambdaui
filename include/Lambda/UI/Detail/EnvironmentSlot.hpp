#pragma once

#include <Lambda/Reactive/Signal.hpp>

#include <concepts>
#include <cstdint>
#include <memory>
#include <typeinfo>
#include <utility>

namespace lambdaui::detail {

inline constexpr std::uint16_t kMaxEnvironmentSlots = 256;

class EnvironmentSlot {
public:
  explicit constexpr EnvironmentSlot(std::uint16_t index) noexcept
      : index_(index) {}

  constexpr std::uint16_t index() const noexcept { return index_; }

private:
  std::uint16_t index_ = 0;
};

std::uint16_t allocateEnvironmentSlot(std::type_info const& tag);

enum class EnvironmentEntryKind : std::uint8_t {
  None,
  Value,
  Signal,
};

class EnvironmentEntry {
public:
  EnvironmentEntry() = default;
  EnvironmentEntry(EnvironmentEntry const&) = default;
  EnvironmentEntry& operator=(EnvironmentEntry const&) = default;
  EnvironmentEntry(EnvironmentEntry&& other) noexcept
      : kind_(std::exchange(other.kind_, EnvironmentEntryKind::None))
      , type_(std::exchange(other.type_, nullptr))
      , equals_(std::exchange(other.equals_, nullptr))
      , storage_(std::move(other.storage_)) {}
  EnvironmentEntry& operator=(EnvironmentEntry&& other) noexcept {
    if (this != &other) {
      kind_ = std::exchange(other.kind_, EnvironmentEntryKind::None);
      type_ = std::exchange(other.type_, nullptr);
      equals_ = std::exchange(other.equals_, nullptr);
      storage_ = std::move(other.storage_);
    }
    return *this;
  }
  ~EnvironmentEntry() = default;

  EnvironmentEntryKind kind() const noexcept { return kind_; }
  bool empty() const noexcept { return kind_ == EnvironmentEntryKind::None; }

  template<typename T>
  T const* asValue() const noexcept {
    if (kind_ != EnvironmentEntryKind::Value || type_ != &typeid(T)) {
      return nullptr;
    }
    return static_cast<T const*>(storage_.get());
  }

  template<typename T>
  Reactive::Signal<T> const* asSignal() const noexcept {
    if (kind_ != EnvironmentEntryKind::Signal || type_ != &typeid(Reactive::Signal<T>)) {
      return nullptr;
    }
    return static_cast<Reactive::Signal<T> const*>(storage_.get());
  }

  template<typename T>
  void setValue(T value) {
    static_assert(std::copy_constructible<T>,
                  "Environment values must be copy-constructible.");
    static_assert(std::equality_comparable<T>,
                  "Environment values must define operator==.");
    storage_ = std::make_shared<T>(std::move(value));
    type_ = &typeid(T);
    equals_ = [](void const* a, void const* b) {
      return *static_cast<T const*>(a) == *static_cast<T const*>(b);
    };
    kind_ = EnvironmentEntryKind::Value;
  }

  template<typename T>
  void setSignal(Reactive::Signal<T> signal) {
    static_assert(std::copy_constructible<T>,
                  "Environment signal values must be copy-constructible.");
    static_assert(std::equality_comparable<T>,
                  "Environment signal values must define operator==.");
    using SignalT = Reactive::Signal<T>;
    storage_ = std::make_shared<SignalT>(std::move(signal));
    type_ = &typeid(SignalT);
    equals_ = [](void const* a, void const* b) {
      return *static_cast<SignalT const*>(a) == *static_cast<SignalT const*>(b);
    };
    kind_ = EnvironmentEntryKind::Signal;
  }

  bool equals(EnvironmentEntry const& other) const noexcept {
    if (kind_ != other.kind_ || type_ != other.type_) {
      return false;
    }
    if (kind_ == EnvironmentEntryKind::None) {
      return true;
    }
    if (storage_.get() == other.storage_.get()) {
      return true;
    }
    return equals_ && equals_(storage_.get(), other.storage_.get());
  }

private:
  EnvironmentEntryKind kind_ = EnvironmentEntryKind::None;
  std::type_info const* type_ = nullptr;
  bool (*equals_)(void const*, void const*) = nullptr;
  std::shared_ptr<void const> storage_;
};

} // namespace lambdaui::detail
