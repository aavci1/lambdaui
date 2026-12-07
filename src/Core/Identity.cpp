#include <Lambda/Core/Identity.hpp>
#include <Lambda/Detail/SmallVector.hpp>

#include <cassert>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lambdaui {

namespace {

using ComponentKeyHandle = std::uint32_t;
constexpr ComponentKeyHandle kRootHandle = 0;

struct InternedKeyNode {
  ComponentKeyHandle parent = kRootHandle;
  LocalId tail{};
  std::uint32_t depth = 0;
};

struct EdgeKey {
  ComponentKeyHandle parent = kRootHandle;
  LocalId tail{};

  bool operator==(EdgeKey const&) const = default;
};

struct EdgeKeyHash {
  std::size_t operator()(EdgeKey const& edge) const noexcept {
    std::uint64_t h = static_cast<std::uint64_t>(edge.parent) * 0x9e3779b97f4a7c15ull;
    h ^= edge.tail.value + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h ^= static_cast<std::uint64_t>(edge.tail.kind) << 61u;
    return static_cast<std::size_t>(h);
  }
};

class ComponentKeyTable {
public:
  ComponentKeyTable() {
    nodes_.reserve(256);
    edges_.reserve(256);
    nodes_.push_back(InternedKeyNode{});
  }

  ComponentKeyHandle intern(ComponentKeyHandle parent, LocalId tail) {
    assertOwnerThread();
    assert(parent < nodes_.size());
    EdgeKey const edge{parent, tail};
    if (auto it = edges_.find(edge); it != edges_.end()) {
      return it->second;
    }
    ComponentKeyHandle const handle = static_cast<ComponentKeyHandle>(nodes_.size());
    nodes_.push_back(InternedKeyNode{
        .parent = parent,
        .tail = tail,
        .depth = nodes_[parent].depth + 1u,
    });
    edges_.emplace(edge, handle);
    return handle;
  }

  ComponentKeyHandle intern(LocalId const* values, std::size_t count) {
    assertOwnerThread();
    ComponentKeyHandle handle = kRootHandle;
    for (std::size_t index = 0; index < count; ++index) {
      handle = intern(handle, values[index]);
    }
    return handle;
  }

  ComponentKeyHandle appendKey(ComponentKeyHandle base, ComponentKeyHandle suffix, std::uint32_t suffixDepth) {
    assertOwnerThread();
    if (suffixDepth == 0) {
      return base;
    }
    if (base == kRootHandle) {
      return suffix;
    }
    detail::SmallVector<LocalId, 16> reversedIds;
    ComponentKeyHandle cur = suffix;
    for (std::uint32_t i = 0; i < suffixDepth; ++i) {
      InternedKeyNode const& node = nodes_[cur];
      reversedIds.push_back(node.tail);
      cur = node.parent;
    }
    ComponentKeyHandle handle = base;
    for (std::size_t i = reversedIds.size(); i > 0; --i) {
      handle = intern(handle, reversedIds[i - 1u]);
    }
    return handle;
  }

  ComponentKeyHandle parent(ComponentKeyHandle handle) const noexcept {
    assertOwnerThread();
    return nodes_[handle].parent;
  }

  ComponentKeyHandle ancestorAtDepth(ComponentKeyHandle handle, std::uint32_t depth) const noexcept {
    assertOwnerThread();
    while (nodes_[handle].depth > depth) {
      handle = nodes_[handle].parent;
    }
    return handle;
  }

  bool hasPrefix(ComponentKeyHandle handle, std::uint32_t size,
                 ComponentKeyHandle prefixHandle, std::uint32_t prefixSize) const noexcept {
    assertOwnerThread();
    if (prefixSize == 0) {
      return true;
    }
    if (size < prefixSize) {
      return false;
    }
    return ancestorAtDepth(handle, prefixSize) == prefixHandle;
  }

  LocalId tail(ComponentKeyHandle handle) const noexcept {
    assertOwnerThread();
    return nodes_[handle].tail;
  }

  void appendPrefix(ComponentKeyHandle handle, std::uint32_t length, std::vector<LocalId>& out) const {
    assertOwnerThread();
    if (length == 0) {
      return;
    }
    ComponentKeyHandle cur = ancestorAtDepth(handle, length);
    std::size_t const startOffset = out.size();
    out.resize(startOffset + length);
    for (std::uint32_t i = length; i > 0; --i) {
      InternedKeyNode const& node = nodes_[cur];
      out[startOffset + i - 1u] = node.tail;
      cur = node.parent;
    }
  }

private:
  void assertOwnerThread() const noexcept {
#if !defined(NDEBUG)
    std::thread::id const current = std::this_thread::get_id();
    if (ownerThread_ == std::thread::id{}) {
      ownerThread_ = current;
      return;
    }
    assert(ownerThread_ == current && "ComponentKey is UI-thread-only");
#endif
  }

  std::vector<InternedKeyNode> nodes_{};
  std::unordered_map<EdgeKey, ComponentKeyHandle, EdgeKeyHash> edges_{};
#if !defined(NDEBUG)
  mutable std::thread::id ownerThread_{};
#endif
};

ComponentKeyTable& componentKeyTable() {
  static ComponentKeyTable table{};
  return table;
}

} // namespace

ComponentKey::ComponentKey(std::initializer_list<value_type> init) {
  assignFromValues(init.begin(), init.size());
}

ComponentKey::ComponentKey(std::vector<value_type> const& values) {
  assignFromValues(values.data(), values.size());
}

ComponentKey::ComponentKey(std::vector<value_type> const& prefix, value_type tail) {
  handle_ = componentKeyTable().intern(prefix.data(), prefix.size());
  handle_ = componentKeyTable().intern(handle_, tail);
  size_ = static_cast<std::uint32_t>(prefix.size() + 1u);
}

ComponentKey::ComponentKey(ComponentKey const& prefix, value_type tail) {
  handle_ = componentKeyTable().intern(prefix.handle_, tail);
  size_ = prefix.size_ + 1u;
}

ComponentKey ComponentKey::fromScope(void const* scope) {
  if (!scope) {
    return {};
  }
  std::uint64_t bits = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(scope));
  bits ^= bits >> 33u;
  bits *= 0xff51afd7ed558ccdull;
  bits ^= bits >> 33u;
  bits *= 0xc4ceb9fe1a85ec53ull;
  bits ^= bits >> 33u;
  if (bits == 0) {
    bits = 1;
  }
  LocalId scopeId;
  scopeId.kind = LocalId::Kind::Keyed;
  scopeId.value = bits;
  return ComponentKey{LocalId::fromString("__lambda_scope__"), scopeId};
}

void ComponentKey::push_back(value_type value) {
  handle_ = componentKeyTable().intern(handle_, value);
  ++size_;
}

void ComponentKey::append(ComponentKey const& suffix) {
  if (suffix.empty()) {
    return;
  }
  handle_ = componentKeyTable().appendKey(handle_, suffix.handle_, suffix.size_);
  size_ += suffix.size_;
}

void ComponentKey::pop_back() noexcept {
  if (size_ == 0) {
    return;
  }
  handle_ = componentKeyTable().parent(handle_);
  --size_;
}

ComponentKey ComponentKey::prefix(std::size_t length) const {
  if (length >= size_) {
    return *this;
  }
  if (length == 0) {
    return {};
  }
  return fromHandle(componentKeyTable().ancestorAtDepth(handle_, static_cast<std::uint32_t>(length)),
                    static_cast<std::uint32_t>(length));
}

bool ComponentKey::hasPrefix(ComponentKey const& prefix) const noexcept {
  if (prefix.empty()) {
    return true;
  }
  if (size_ < prefix.size_) {
    return false;
  }
  return componentKeyTable().hasPrefix(handle_, size_, prefix.handle_, prefix.size_);
}

ComponentKey::value_type ComponentKey::tail() const noexcept {
  if (empty()) {
    return {};
  }
  return componentKeyTable().tail(handle_);
}

void ComponentKey::appendPrefixTo(std::vector<value_type>& out, std::size_t length) const {
  assert(length <= size_);
  componentKeyTable().appendPrefix(handle_, static_cast<std::uint32_t>(length), out);
}

std::vector<ComponentKey::value_type> ComponentKey::materialize() const {
  std::vector<value_type> values{};
  values.reserve(size_);
  appendPrefixTo(values, size_);
  return values;
}

void ComponentKey::assignFromValues(value_type const* values, std::size_t count) {
  size_ = static_cast<std::uint32_t>(count);
  handle_ = componentKeyTable().intern(values, count);
}

} // namespace lambdaui
