#pragma once

/// \file Lambda/Graphics/TextCacheStats.hpp
///
/// Diagnostics for text layout caching layers (see TextSystem::stats()).

#include <cstdint>

namespace lambdaui {

struct TextCacheStats {
  struct LayerStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t currentBytes = 0;
    std::uint64_t peakBytes = 0;
  };

  LayerStats l3_layout{};
  LayerStats l4_boxLayout{};
  LayerStats l2_5_paragraph{};
  LayerStats l2_5_variant{};
  LayerStats l2_5_memo{};
};

} // namespace lambdaui
