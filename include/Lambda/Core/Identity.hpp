#pragma once

/// \file Lambda/Core/Identity.hpp
///
/// Stable local and component identity primitives.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <vector>

namespace lambdaui {

struct LocalId {
  enum class Kind : std::uint8_t {
    Positional,
    Keyed,
  };

  constexpr LocalId() = default;

  constexpr LocalId(std::size_t index)
      : kind(Kind::Positional)
      , value(static_cast<std::uint64_t>(index) + 1ull) {}

  static constexpr LocalId fromIndex(std::size_t index) { return LocalId{index}; }

  static constexpr LocalId fromString(std::string_view key) noexcept {
    LocalId id;
    id.kind = Kind::Keyed;
    id.value = hashKeyString(key);
    return id;
  }

  constexpr bool operator==(LocalId const&) const = default;

  Kind kind = Kind::Positional;
  std::uint64_t value = 0;

private:
  static constexpr std::uint64_t hashKeyString(std::string_view key) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (char ch : key) {
      h ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
      h *= 1099511628211ull;
    }
    return h == 0 ? 1ull : h;
  }
};

struct LocalIdHash {
  std::size_t operator()(LocalId const& id) const noexcept {
    std::size_t seed = static_cast<std::size_t>(id.value);
    seed ^= static_cast<std::size_t>(id.kind) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
    return seed;
  }
};

class ComponentKey {
public:
  using value_type = LocalId;

  constexpr ComponentKey() = default;
  ComponentKey(std::initializer_list<value_type> init);
  ComponentKey(std::vector<value_type> const& values);
  ComponentKey(std::vector<value_type> const& prefix, value_type tail);

  template<typename It>
  ComponentKey(It first, It last) {
    for (It it = first; it != last; ++it) {
      push_back(*it);
    }
  }

  ComponentKey(ComponentKey const& prefix, value_type tail);

  ComponentKey(ComponentKey const&) noexcept = default;
  ComponentKey(ComponentKey&&) noexcept = default;
  ComponentKey& operator=(ComponentKey const&) noexcept = default;
  ComponentKey& operator=(ComponentKey&&) noexcept = default;
  ~ComponentKey() = default;

  [[nodiscard]] static ComponentKey fromScope(void const* scope);

  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

  constexpr void clear() noexcept {
    handle_ = 0;
    size_ = 0;
  }
  void push_back(value_type value);
  void append(ComponentKey const& suffix);
  void pop_back() noexcept;

  [[nodiscard]] ComponentKey prefix(std::size_t length) const;
  [[nodiscard]] bool hasPrefix(ComponentKey const& prefix) const noexcept;
  [[nodiscard]] value_type tail() const noexcept;
  void appendPrefixTo(std::vector<value_type>& out, std::size_t length) const;
  [[nodiscard]] std::vector<value_type> materialize() const;

  friend constexpr bool operator==(ComponentKey const& lhs, ComponentKey const& rhs) noexcept {
    return lhs.size_ == rhs.size_ && lhs.handle_ == rhs.handle_;
  }
  friend struct ComponentKeyHash;

private:
  void assignFromValues(value_type const* values, std::size_t count);
  [[nodiscard]] static constexpr ComponentKey fromHandle(std::uint32_t handle, std::uint32_t size) noexcept {
    ComponentKey key{};
    key.handle_ = handle;
    key.size_ = size;
    return key;
  }

  std::uint32_t handle_ = 0;
  std::uint32_t size_ = 0;
};

struct ComponentKeyHash {
  constexpr std::size_t operator()(ComponentKey const& k) const noexcept {
    return static_cast<std::size_t>(static_cast<std::uint64_t>(k.handle_) * 0x9e3779b97f4a7c15ull);
  }
};

} // namespace lambdaui
