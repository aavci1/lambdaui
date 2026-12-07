#include "Graphics/Linux/FreeTypeTextSystem.hpp"

#include <Lambda/Debug/PerfCounters.hpp>
#include <Lambda/Graphics/AttributedString.hpp>

#include "Graphics/TextSystemPrivate.hpp"
/* Stack XXH3_state_t / streaming helpers need full state layouts from xxhash.h. */
#define XXH_STATIC_LINKING_ONLY
#include "xxhash.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <hb-ft.h>
#include <hb.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits.h>
#include <list>
#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lambdaui {

namespace {

Font resolvedFont(Font f);

struct TextContentHash {
  std::uint64_t low = 0;
  std::uint64_t high = 0;

  bool operator==(TextContentHash const&) const = default;
};

struct TextContentHashMapHash {
  std::size_t operator()(TextContentHash const& key) const noexcept {
    std::uint64_t h = key.low;
    h ^= key.high + 0x9e3779b97f4a7c15ULL + (h << 6u) + (h >> 2u);
    return static_cast<std::size_t>(h);
  }
};

class TextContentHasher {
public:
  TextContentHasher() {
    XXH3_128bits_reset(&state_);
  }

  void appendBytes(void const* data, std::size_t size) noexcept {
    if (size > 0) {
      XXH3_128bits_update(&state_, data, size);
    }
  }

  template <typename T>
  void appendPod(T const& value) noexcept {
    appendBytes(&value, sizeof(value));
  }

  void appendString(std::string_view value) noexcept {
    appendPod(static_cast<std::uint64_t>(value.size()));
    if (!value.empty()) {
      appendBytes(value.data(), value.size());
    }
  }

  void appendFloat(float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendPod(bits);
  }

  void appendColor(Color const& color) noexcept {
    appendFloat(color.r);
    appendFloat(color.g);
    appendFloat(color.b);
    appendFloat(color.a);
    appendPod(color.semantic);
  }

  [[nodiscard]] TextContentHash finish() const noexcept {
    XXH128_hash_t const h = XXH3_128bits_digest(&state_);
    return TextContentHash{h.low64, h.high64};
  }

private:
  XXH3_state_t state_{};
};

void hashLayoutOptions(TextContentHasher& hasher,
                       float maxWidth,
                       TextLayoutOptions const& options,
                       bool includeBoxPlacementOptions = true) {
  hasher.appendFloat(maxWidth);
  hasher.appendPod(static_cast<std::uint8_t>(options.horizontalAlignment));
  if (includeBoxPlacementOptions) {
    hasher.appendPod(static_cast<std::uint8_t>(options.verticalAlignment));
  }
  hasher.appendPod(static_cast<std::uint8_t>(options.wrapping));
  hasher.appendFloat(options.lineHeight);
  hasher.appendFloat(options.lineHeightMultiple);
  hasher.appendPod(options.maxLines);
  if (includeBoxPlacementOptions) {
    hasher.appendFloat(options.firstBaselineOffset);
  }
}

void hashAttributedRuns(TextContentHasher& hasher, std::vector<AttributedRun> const& runs) {
  hasher.appendPod(static_cast<std::uint64_t>(runs.size()));
  for (AttributedRun const& run : runs) {
    Font const font = resolvedFont(run.font);
    hasher.appendPod(run.start);
    hasher.appendPod(run.end);
    hasher.appendString(font.family);
    hasher.appendFloat(font.size);
    hasher.appendFloat(font.weight);
    hasher.appendPod(static_cast<std::uint8_t>(font.italic ? 1u : 0u));
    hasher.appendPod(font.semantic);
    hasher.appendColor(run.color);
    hasher.appendPod(static_cast<std::uint8_t>(run.backgroundColor.has_value() ? 1u : 0u));
    if (run.backgroundColor) {
      hasher.appendColor(*run.backgroundColor);
    }
  }
}

TextContentHash makeLayoutCacheKey(AttributedString const& text,
                                   float maxWidth,
                                   TextLayoutOptions const& options) {
  TextContentHasher hasher;
  hasher.appendString(text.utf8);
  hashLayoutOptions(hasher, maxWidth, options);
  hashAttributedRuns(hasher, text.runs);
  return hasher.finish();
}

TextContentHash makeShapeCacheKey(AttributedString const& text, TextLayoutOptions const& options) {
  TextContentHasher hasher;
  hasher.appendString(text.utf8);
  hasher.appendFloat(options.lineHeight);
  hasher.appendFloat(options.lineHeightMultiple);
  hashAttributedRuns(hasher, text.runs);
  return hasher.finish();
}

TextContentHash makeBoxedCacheKey(AttributedString const& text,
                                  Rect const& box,
                                  TextLayoutOptions const& options) {
  TextContentHasher hasher;
  float const maxWidth = options.wrapping == TextWrapping::NoWrap ? 0.f : box.width;
  hasher.appendString(text.utf8);
  hashLayoutOptions(hasher, maxWidth, options);
  hashAttributedRuns(hasher, text.runs);
  hasher.appendFloat(box.width);
  hasher.appendFloat(box.height);
  return hasher.finish();
}

struct Codepoint {
  char32_t value = 0;
  std::uint32_t byteBegin = 0;
  std::uint32_t byteEnd = 0;
};

std::vector<Codepoint> decodeUtf8(std::string_view text) {
  std::vector<Codepoint> out;
  for (std::uint32_t i = 0; i < text.size();) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    char32_t cp = c;
    std::uint32_t len = 1;
    if ((c & 0xE0u) == 0xC0u && i + 1 < text.size()) {
      cp = ((c & 0x1Fu) << 6u) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
      len = 2;
    } else if ((c & 0xF0u) == 0xE0u && i + 2 < text.size()) {
      cp = ((c & 0x0Fu) << 12u) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6u) |
           (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
      len = 3;
    } else if ((c & 0xF8u) == 0xF0u && i + 3 < text.size()) {
      cp = ((c & 0x07u) << 18u) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12u) |
           ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6u) |
           (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
      len = 4;
    }
    out.push_back(Codepoint{cp, i, static_cast<std::uint32_t>(std::min<std::size_t>(text.size(), i + len))});
    i += len;
  }
  return out;
}

Font resolvedFont(Font f) {
  if (f.size <= 0.f) {
    f.size = 16.f;
  }
  if (f.weight <= 0.f) {
    f.weight = 400.f;
  }
  return f;
}

std::filesystem::path const& executableDir() {
  static std::filesystem::path const cached = []() -> std::filesystem::path {
    std::array<char, PATH_MAX> buffer{};
    ssize_t const n = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (n <= 0) {
      return {};
    }
    buffer[static_cast<std::size_t>(n)] = '\0';
    return std::filesystem::path(buffer.data()).parent_path();
  }();
  return cached;
}

std::string firstExisting(std::initializer_list<std::filesystem::path> paths) {
  for (std::filesystem::path const& p : paths) {
    if (std::filesystem::exists(p)) {
      return p.string();
    }
  }
  return {};
}

std::string findFontPathFc(std::string_view family, float weight, bool italic, std::optional<char32_t> codepoint) {
  FcPattern* pattern = FcPatternCreate();
  if (!pattern) return {};

  std::string const familyName = family.empty() || family == "System" || family == ".System"
                                     ? "sans-serif"
                                     : std::string(family);
  FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<FcChar8 const*>(familyName.c_str()));
  FcPatternAddInteger(pattern, FC_WEIGHT, weight >= 700.f ? FC_WEIGHT_BOLD
                                                          : weight >= 600.f ? FC_WEIGHT_SEMIBOLD
                                                                            : FC_WEIGHT_REGULAR);
  FcPatternAddInteger(pattern, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
  if (codepoint) {
    FcCharSet* charset = FcCharSetCreate();
    if (charset) {
      FcCharSetAddChar(charset, static_cast<FcChar32>(*codepoint));
      FcPatternAddCharSet(pattern, FC_CHARSET, charset);
      FcCharSetDestroy(charset);
    }
  }

  FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);
  FcResult result = FcResultNoMatch;
  FcPattern* match = FcFontMatch(nullptr, pattern, &result);
  FcPatternDestroy(pattern);
  if (!match) return {};
  FcChar8* file = nullptr;
  std::string path;
  if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file) {
    path = reinterpret_cast<char const*>(file);
  }
  FcPatternDestroy(match);
  return path;
}

std::string findFontPath(std::string_view family, float weight, bool italic,
                         std::string const& appName) {
  std::filesystem::path const& exeDir = executableDir();
  if (family == "Material Symbols Rounded") {
    std::string path = firstExisting({
        exeDir / "fonts/MaterialSymbolsRounded.ttf",
        exeDir / "../share" / appName / "fonts/MaterialSymbolsRounded.ttf",
        exeDir / "../share/lambda/fonts/MaterialSymbolsRounded.ttf",
        std::filesystem::current_path() / "lambda/resources/fonts/MaterialSymbolsRounded.ttf",
        std::filesystem::current_path() / "fonts/MaterialSymbolsRounded.ttf",
        std::filesystem::current_path() / "../fonts/MaterialSymbolsRounded.ttf",
    });
    if (!path.empty()) return path;
  }
  return findFontPathFc(family, weight, italic, std::nullopt);
}

std::string findFontPathForChar(std::string_view family, float weight, bool italic, char32_t ch) {
  return findFontPathFc(family, weight, italic, ch);
}

} // namespace

struct FreeTypeTextSystem::Impl {
  struct ShapedGlyph {
    std::uint32_t fontId = 0;
    float fontSize = 0.f;
    Color color{};
    float ascent = 0.f;
    float descent = 0.f;
    float lineHeight = 0.f;
    std::uint32_t glyphId = 0;
    float advance = 0.f;
    float offsetX = 0.f;
    float offsetY = 0.f;
    std::uint32_t byteBegin = 0;
    std::uint32_t byteEnd = 0;
  };

  struct ShapedParagraph {
    std::vector<ShapedGlyph> glyphs;
    float ascent = 0.f;
    float descent = 0.f;
    float lineHeight = 0.f;
  };

  struct FallbackFontKey {
    std::string family;
    int weightBucket = 0;
    bool italic = false;
    char32_t codepoint = 0;

    bool operator==(FallbackFontKey const&) const = default;
  };

  struct FallbackFontKeyHash {
    std::size_t operator()(FallbackFontKey const& k) const noexcept {
      std::size_t h = std::hash<std::string>{}(k.family);
      h ^= std::hash<int>{}(k.weightBucket) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
      h ^= (static_cast<std::size_t>(k.italic) << 1u) ^
           (static_cast<std::size_t>(k.codepoint) * 2654435761u);
      return h;
    }
  };

  std::function<std::string()> appNameProvider;
  FT_Library library = nullptr;
  std::vector<FT_Face> faces;
  std::vector<FT_UInt> facePixelSizes;
  std::vector<hb_font_t*> hbFonts;
  hb_buffer_t* shapeBuffer = nullptr;
  std::unordered_map<std::string, std::uint32_t> ids;
  std::unordered_map<std::string, std::uint32_t> idsByPath;
  std::unordered_map<FallbackFontKey, std::int32_t, FallbackFontKeyHash> fallbackCache;
  struct LayoutCacheEntry {
    std::shared_ptr<TextLayout const> layout;
    std::list<TextContentHash>::iterator order;
  };
  struct ShapedCacheEntry {
    std::shared_ptr<ShapedParagraph const> paragraph;
    std::list<TextContentHash>::iterator order;
  };
  struct BoxedCacheEntry {
    std::shared_ptr<TextLayout const> layout;
    std::list<TextContentHash>::iterator order;
  };
  std::unordered_map<TextContentHash, LayoutCacheEntry, TextContentHashMapHash> layoutCache;
  std::list<TextContentHash> layoutCacheOrder;
  std::unordered_map<TextContentHash, ShapedCacheEntry, TextContentHashMapHash> shapedCache;
  std::list<TextContentHash> shapedCacheOrder;
  std::unordered_map<TextContentHash, BoxedCacheEntry, TextContentHashMapHash> boxedCache;
  std::list<TextContentHash> boxedCacheOrder;
  TextCacheStats stats{};

  Impl() {
    if (!FcInit()) {
      throw std::runtime_error("Fontconfig initialization failed");
    }
    if (FT_Init_FreeType(&library) != 0) {
      throw std::runtime_error("FreeType initialization failed");
    }
  }

  ~Impl() {
    if (shapeBuffer) {
      hb_buffer_destroy(shapeBuffer);
      shapeBuffer = nullptr;
    }
    for (hb_font_t* font : hbFonts) {
      hb_font_destroy(font);
    }
    for (FT_Face face : faces) {
      FT_Done_Face(face);
    }
    if (library) {
      FT_Done_FreeType(library);
    }
    FcFini();
  }

  FT_Face face(std::uint32_t id) const {
    if (id >= faces.size()) {
      return faces.empty() ? nullptr : faces.front();
    }
    return faces[id];
  }

  hb_font_t* hbFont(std::uint32_t id) const {
    if (id >= hbFonts.size()) {
      return hbFonts.empty() ? nullptr : hbFonts.front();
    }
    return hbFonts[id];
  }

  void ensureFaceSize(std::uint32_t id, float fontSize) {
    if (id >= faces.size()) {
      if (faces.empty()) return;
      id = 0;
    }
    FT_UInt const targetPx = static_cast<FT_UInt>(std::max(1.f, fontSize));
    if (facePixelSizes[id] == targetPx) {
      return;
    }
    FT_Set_Pixel_Sizes(faces[id], 0, targetPx);
    if (hb_font_t* hb = hbFonts[id]) {
      hb_ft_font_changed(hb);
    }
    facePixelSizes[id] = targetPx;
  }

  hb_buffer_t* reusableShapeBuffer() {
    if (!shapeBuffer) {
      shapeBuffer = hb_buffer_create();
    } else {
      hb_buffer_clear_contents(shapeBuffer);
    }
    return shapeBuffer;
  }

  std::uint32_t loadPath(std::string const& path, std::string const& key) {
    if (auto it = idsByPath.find(path); it != idsByPath.end()) {
      ids[key] = it->second;
      return it->second;
    }
    FT_Face face = nullptr;
    if (FT_New_Face(library, path.c_str(), 0, &face) != 0) {
      throw std::runtime_error("Failed to load font: " + path);
    }
    std::uint32_t const id = static_cast<std::uint32_t>(faces.size());
    faces.push_back(face);
    facePixelSizes.push_back(0);
    hbFonts.push_back(hb_ft_font_create_referenced(face));
    idsByPath[path] = id;
    ids[key] = id;
    return id;
  }

  void cacheLayout(TextContentHash key, std::shared_ptr<TextLayout const> layout) {
    constexpr std::size_t kMaxLayoutCacheEntries = 1024;
    if (auto it = layoutCache.find(key); it != layoutCache.end()) {
      it->second.layout = std::move(layout);
      promoteLayout(it);
      return;
    }
    layoutCacheOrder.push_back(key);
    auto orderIt = std::prev(layoutCacheOrder.end());
    layoutCache.emplace(std::move(key), LayoutCacheEntry{std::move(layout), orderIt});
    while (layoutCache.size() > kMaxLayoutCacheEntries) {
      layoutCache.erase(layoutCacheOrder.front());
      layoutCacheOrder.pop_front();
      ++stats.l3_layout.evictions;
    }
  }

  void promoteLayout(decltype(layoutCache)::iterator it) {
    if (it == layoutCache.end()) return;
    layoutCacheOrder.splice(layoutCacheOrder.end(), layoutCacheOrder, it->second.order);
  }

  void cacheShaped(TextContentHash key, std::shared_ptr<ShapedParagraph const> paragraph) {
    constexpr std::size_t kMaxShapedCacheEntries = 256;
    if (auto it = shapedCache.find(key); it != shapedCache.end()) {
      it->second.paragraph = std::move(paragraph);
      promoteShaped(it);
      return;
    }
    shapedCacheOrder.push_back(key);
    auto orderIt = std::prev(shapedCacheOrder.end());
    shapedCache.emplace(std::move(key), ShapedCacheEntry{std::move(paragraph), orderIt});
    while (shapedCache.size() > kMaxShapedCacheEntries) {
      shapedCache.erase(shapedCacheOrder.front());
      shapedCacheOrder.pop_front();
      ++stats.l2_5_paragraph.evictions;
    }
  }

  void promoteShaped(decltype(shapedCache)::iterator it) {
    if (it == shapedCache.end()) return;
    shapedCacheOrder.splice(shapedCacheOrder.end(), shapedCacheOrder, it->second.order);
  }

  void cacheBoxed(TextContentHash key, std::shared_ptr<TextLayout const> layout) {
    constexpr std::size_t kMaxBoxedCacheEntries = 512;
    if (auto it = boxedCache.find(key); it != boxedCache.end()) {
      it->second.layout = std::move(layout);
      promoteBoxed(it);
      return;
    }
    boxedCacheOrder.push_back(key);
    auto orderIt = std::prev(boxedCacheOrder.end());
    boxedCache.emplace(std::move(key), BoxedCacheEntry{std::move(layout), orderIt});
    while (boxedCache.size() > kMaxBoxedCacheEntries) {
      boxedCache.erase(boxedCacheOrder.front());
      boxedCacheOrder.pop_front();
      ++stats.l4_boxLayout.evictions;
    }
  }

  void promoteBoxed(decltype(boxedCache)::iterator it) {
    if (it == boxedCache.end()) return;
    boxedCacheOrder.splice(boxedCacheOrder.end(), boxedCacheOrder, it->second.order);
  }

  void clearCaches() {
    layoutCache.clear();
    layoutCacheOrder.clear();
    shapedCache.clear();
    shapedCacheOrder.clear();
    boxedCache.clear();
    boxedCacheOrder.clear();
  }
};

FreeTypeTextSystem::FreeTypeTextSystem(std::function<std::string()> appNameProvider)
    : d(std::make_unique<Impl>()) {
  d->appNameProvider = std::move(appNameProvider);
}
FreeTypeTextSystem::~FreeTypeTextSystem() = default;

std::uint32_t FreeTypeTextSystem::resolveFontId(std::string_view fontFamily, float weight, bool italic) {
  std::string const family = fontFamily.empty() ? "sans" : std::string(fontFamily);
  std::string const key = family + ":" + std::to_string(static_cast<int>(std::lround(weight))) +
                          (italic ? ":i" : ":r");
  if (auto it = d->ids.find(key); it != d->ids.end()) {
    return it->second;
  }
  std::string const appName = d->appNameProvider ? d->appNameProvider() : "lambda";
  std::string path = findFontPath(family, weight, italic, appName.empty() ? "lambda" : appName);
  if (path.empty()) {
    throw std::runtime_error("No usable Linux font found");
  }
  return d->loadPath(path, key);
}

std::shared_ptr<TextLayout const> FreeTypeTextSystem::layout(std::string_view utf8, Font const& font,
                                                             Color const& color, float maxWidth,
                                                             TextLayoutOptions const& options) {
  AttributedString as = AttributedString::plain(utf8, font, color);
  return layout(as, maxWidth, options);
}

std::shared_ptr<TextLayout const> FreeTypeTextSystem::layout(AttributedString const& text, float maxWidth,
                                                             TextLayoutOptions const& options) {
  TextContentHash const cacheKey = makeLayoutCacheKey(text, maxWidth, options);

  debug::perf::recordTextLayoutCall();
  if (auto it = d->layoutCache.find(cacheKey); it != d->layoutCache.end()) {
    if (!options.suppressCacheStats) {
      debug::perf::recordTextLayoutCacheHit();
      ++d->stats.l3_layout.hits;
    }
    d->promoteLayout(it);
    return it->second.layout;
  }
  if (!options.suppressCacheStats) {
    debug::perf::recordTextLayoutCacheMiss();
    ++d->stats.l3_layout.misses;
  }

  auto result = std::make_shared<TextLayout>();
  result->ownedStorage = std::make_unique<TextLayoutStorage>();
  if (text.utf8.empty()) {
    d->cacheLayout(std::move(cacheKey), result);
    return result;
  }

  TextContentHash const shapeKey = makeShapeCacheKey(text, options);

  std::shared_ptr<Impl::ShapedParagraph const> paragraph;
  if (auto shapedIt = d->shapedCache.find(shapeKey); shapedIt != d->shapedCache.end()) {
    if (!options.suppressCacheStats) {
      ++d->stats.l2_5_paragraph.hits;
    }
    d->promoteShaped(shapedIt);
    paragraph = shapedIt->second.paragraph;
  } else {
    if (!options.suppressCacheStats) {
      ++d->stats.l2_5_paragraph.misses;
    }
    std::vector<AttributedRun> runs = text.runs;
    if (runs.empty()) {
      runs.push_back(AttributedRun{.start = 0,
                                   .end = static_cast<std::uint32_t>(text.utf8.size()),
                                   .font = Font::body(),
                                   .color = Colors::black,
                                   .backgroundColor = std::nullopt});
    }
    std::sort(runs.begin(), runs.end(), [](AttributedRun const& a, AttributedRun const& b) {
      return a.start < b.start;
    });

    struct ResolvedRun {
      AttributedRun source;
      Font font;
      std::uint32_t fontId = 0;
      FT_Face face = nullptr;
      float ascent = 0.f;
      float descent = 0.f;
      float lineHeight = 0.f;
    };
    std::vector<ResolvedRun> resolved;
    resolved.reserve(runs.size());
    for (AttributedRun const& source : runs) {
      Font font = resolvedFont(source.font);
      std::uint32_t fontId = resolveFontId(font.family, font.weight, font.italic);
      FT_Face face = d->face(fontId);
      d->ensureFaceSize(fontId, font.size);
      float const ascent = static_cast<float>(face->size->metrics.ascender >> 6);
      float const descent = static_cast<float>(-(face->size->metrics.descender >> 6));
      float lineHeight = static_cast<float>((face->size->metrics.height >> 6) > 0
                                                ? (face->size->metrics.height >> 6)
                                                : std::lround(font.size * 1.25f));
      if (options.lineHeight > 0.f) {
        lineHeight = std::max(lineHeight, options.lineHeight);
      } else if (options.lineHeightMultiple > 0.f) {
        lineHeight = std::max(lineHeight, static_cast<float>(std::lround(font.size * options.lineHeightMultiple)));
      }
      resolved.push_back(ResolvedRun{source, font, fontId, face, ascent, descent, lineHeight});
    }

    auto shapedParagraph = std::make_shared<Impl::ShapedParagraph>();
    shapedParagraph->ascent = resolved.front().ascent;
    shapedParagraph->descent = resolved.front().descent;
    shapedParagraph->lineHeight = resolved.front().lineHeight;

    std::vector<Impl::ShapedGlyph>& shaped = shapedParagraph->glyphs;

    auto resolvedForFallback = [&](ResolvedRun const& base, char32_t ch) {
      if (FT_Get_Char_Index(base.face, static_cast<FT_ULong>(ch)) != 0) return base;
      int const weightBucket = base.font.weight >= 700.f ? 700 : (base.font.weight >= 600.f ? 600 : 400);
      Impl::FallbackFontKey const fbKey{base.font.family, weightBucket, base.font.italic, ch};
      std::uint32_t fontId = base.fontId;
      if (auto fbIt = d->fallbackCache.find(fbKey); fbIt != d->fallbackCache.end()) {
        if (fbIt->second < 0) return base;
        fontId = static_cast<std::uint32_t>(fbIt->second);
      } else {
        std::string const path = findFontPathForChar(base.font.family, base.font.weight, base.font.italic, ch);
        if (d->fallbackCache.size() >= 4096) {
          d->fallbackCache.clear();
        }
        if (path.empty()) {
          d->fallbackCache.emplace(fbKey, -1);
          return base;
        }
        std::string const key = "fallback:" + path + ":" +
                                std::to_string(static_cast<int>(std::lround(base.font.size)));
        fontId = d->loadPath(path, key);
        d->fallbackCache.emplace(fbKey, static_cast<std::int32_t>(fontId));
      }
      FT_Face face = d->face(fontId);
      d->ensureFaceSize(fontId, base.font.size);
      float const ascent = static_cast<float>(face->size->metrics.ascender >> 6);
      float const descent = static_cast<float>(-(face->size->metrics.descender >> 6));
      float lineHeight = static_cast<float>((face->size->metrics.height >> 6) > 0
                                                ? (face->size->metrics.height >> 6)
                                                : std::lround(base.font.size * 1.25f));
      if (options.lineHeight > 0.f) lineHeight = std::max(lineHeight, options.lineHeight);
      else if (options.lineHeightMultiple > 0.f) {
        lineHeight = std::max(lineHeight,
                              static_cast<float>(std::lround(base.font.size * options.lineHeightMultiple)));
      }
      return ResolvedRun{base.source, base.font, fontId, face, ascent, descent, lineHeight};
    };

    auto shapeSpan = [&](ResolvedRun const& rr, std::uint32_t byteBegin, std::uint32_t byteEnd,
                         std::vector<Impl::ShapedGlyph>& out) {
      if (byteBegin >= byteEnd) return;
      d->ensureFaceSize(rr.fontId, rr.font.size);
      hb_font_t* hbFont = d->hbFont(rr.fontId);
      if (!hbFont) return;
      hb_buffer_t* buffer = d->reusableShapeBuffer();
      hb_buffer_add_utf8(buffer, text.utf8.data(), static_cast<int>(text.utf8.size()),
                         static_cast<unsigned int>(byteBegin),
                         static_cast<int>(byteEnd - byteBegin));
      hb_buffer_guess_segment_properties(buffer);
      hb_shape(hbFont, buffer, nullptr, 0);
      unsigned int glyphCount = 0;
      hb_glyph_info_t const* infos = hb_buffer_get_glyph_infos(buffer, &glyphCount);
      hb_glyph_position_t const* positions = hb_buffer_get_glyph_positions(buffer, &glyphCount);
      for (unsigned int i = 0; i < glyphCount; ++i) {
        std::uint32_t cluster = infos[i].cluster;
        std::uint32_t nextCluster = byteEnd;
        if (i + 1 < glyphCount) nextCluster = std::max(cluster, infos[i + 1].cluster);
        out.push_back(Impl::ShapedGlyph{rr.fontId, rr.font.size, rr.source.color, rr.ascent, rr.descent,
                                        rr.lineHeight, infos[i].codepoint,
                                        static_cast<float>(positions[i].x_advance) / 64.f,
                                        static_cast<float>(positions[i].x_offset) / 64.f,
                                        -static_cast<float>(positions[i].y_offset) / 64.f,
                                        cluster, nextCluster});
      }
    };

    shaped.reserve(text.utf8.size());
    for (ResolvedRun const& base : resolved) {
      std::vector<Codepoint> cps = decodeUtf8(std::string_view(text.utf8).substr(
          base.source.start, base.source.end - base.source.start));
      std::uint32_t spanBegin = base.source.start;
      std::uint32_t spanEnd = spanBegin;
      ResolvedRun active = base;
      bool haveActive = false;
      for (Codepoint& cp : cps) {
        cp.byteBegin += base.source.start;
        cp.byteEnd += base.source.start;
        if (cp.value == U'\n') {
          if (haveActive && spanBegin < spanEnd) shapeSpan(active, spanBegin, spanEnd, shaped);
          shaped.push_back(Impl::ShapedGlyph{base.fontId, base.font.size, base.source.color, base.ascent,
                                             base.descent, base.lineHeight, 0, 0.f, 0.f, 0.f,
                                             cp.byteBegin, cp.byteEnd});
          haveActive = false;
          spanBegin = cp.byteEnd;
          spanEnd = cp.byteEnd;
          continue;
        }
        ResolvedRun next = resolvedForFallback(base, cp.value);
        if (!haveActive) {
          active = next;
          spanBegin = cp.byteBegin;
          spanEnd = cp.byteEnd;
          haveActive = true;
        } else if (next.fontId != active.fontId) {
          shapeSpan(active, spanBegin, spanEnd, shaped);
          active = next;
          spanBegin = cp.byteBegin;
          spanEnd = cp.byteEnd;
        } else {
          spanEnd = cp.byteEnd;
        }
      }
      if (haveActive && spanBegin < spanEnd) shapeSpan(active, spanBegin, spanEnd, shaped);
    }
    paragraph = shapedParagraph;
    d->cacheShaped(std::move(shapeKey), paragraph);
  }

  std::vector<Impl::ShapedGlyph> const& shaped = paragraph->glyphs;
  result->ownedStorage->glyphArena.reserve(shaped.size());
  result->ownedStorage->positionArena.reserve(shaped.size());

  struct RunBuilder {
    std::uint32_t fontId = 0;
    float fontSize = 0.f;
    Color color{};
    float ascent = 0.f;
    float descent = 0.f;
    std::uint32_t line = 0;
    std::uint32_t begin = 0;
    std::size_t glyphStart = 0;
    std::size_t positionStart = 0;
    bool active = false;
  } builder;

  bool const allowWrap = options.wrapping != TextWrapping::NoWrap && maxWidth > 0.f;
  float x = 0.f;
  float y = paragraph->ascent;
  float lineTop = 0.f;
  float lineAscent = paragraph->ascent;
  float lineDescent = paragraph->descent;
  float lineHeight = paragraph->lineHeight;
  float maxLineWidth = 0.f;
  std::uint32_t lineStartByte = 0;
  std::uint32_t lineIndex = 0;
  std::size_t lineRunStart = 0;
  std::vector<float> lineWidths;

  auto flushRun = [&](std::uint32_t byteEnd) {
    if (!builder.active) return;
    std::size_t const glyphCount = result->ownedStorage->glyphArena.size() - builder.glyphStart;
    if (glyphCount == 0) {
      builder.active = false;
      return;
    }
    TextLayout::PlacedRun placed{};
    placed.run.fontId = builder.fontId;
    placed.run.fontSize = builder.fontSize;
    placed.run.color = builder.color;
    placed.run.glyphIds = std::span<std::uint32_t const>(result->ownedStorage->glyphArena.data() + builder.glyphStart,
                                                         glyphCount);
    placed.run.positions = std::span<Point const>(result->ownedStorage->positionArena.data() + builder.positionStart,
                                                  glyphCount);
    placed.run.ascent = builder.ascent;
    placed.run.descent = builder.descent;
    placed.run.width = x;
    placed.origin = {0.f, y};
    placed.utf8Begin = builder.begin;
    placed.utf8End = byteEnd;
    placed.lineIndex = builder.line;
    result->runs.push_back(placed);
    builder.active = false;
  };

  auto flushLine = [&](std::uint32_t byteEnd) {
    flushRun(byteEnd);
    float const leading = std::max(0.f, lineHeight - lineAscent - lineDescent);
    float const finalBaseline = lineTop + leading * 0.5f + lineAscent;
    float const baselineDelta = finalBaseline - y;
    if (std::fabs(baselineDelta) > 1e-6f) {
      for (std::size_t ri = lineRunStart; ri < result->runs.size(); ++ri) {
        result->runs[ri].origin.y += baselineDelta;
      }
    }
    lineRunStart = result->runs.size();
    result->lines.push_back(TextLayout::LineRange{lineIndex, static_cast<int>(lineStartByte),
                                                  static_cast<int>(byteEnd), 0.f, lineTop,
                                                  lineTop + lineHeight, finalBaseline});
    lineWidths.push_back(x);
    maxLineWidth = std::max(maxLineWidth, x);
    ++lineIndex;
    x = 0.f;
    lineTop += lineHeight;
    lineStartByte = byteEnd;
    lineAscent = paragraph->ascent;
    lineDescent = paragraph->descent;
    lineHeight = paragraph->lineHeight;
    float const nextLeading = std::max(0.f, lineHeight - lineAscent - lineDescent);
    y = lineTop + nextLeading * 0.5f + lineAscent;
  };

  for (Impl::ShapedGlyph const& glyph : shaped) {
    if (options.maxLines > 0 && static_cast<int>(lineIndex) >= options.maxLines) break;
    if (glyph.glyphId == 0 && glyph.advance == 0.f && glyph.byteEnd > glyph.byteBegin &&
        text.utf8[glyph.byteBegin] == '\n') {
      flushLine(glyph.byteBegin);
      lineStartByte = glyph.byteEnd;
      continue;
    }
    if (allowWrap && x > 0.f && x + glyph.advance > maxWidth) {
      flushLine(glyph.byteBegin);
      lineStartByte = glyph.byteBegin;
    }
    lineAscent = std::max(lineAscent, glyph.ascent);
    lineDescent = std::max(lineDescent, glyph.descent);
    lineHeight = std::max(lineHeight, glyph.lineHeight);
    if (!builder.active || builder.fontId != glyph.fontId || builder.fontSize != glyph.fontSize ||
        !(builder.color == glyph.color) || builder.line != lineIndex) {
      flushRun(glyph.byteBegin);
      builder = RunBuilder{glyph.fontId, glyph.fontSize, glyph.color, glyph.ascent, glyph.descent, lineIndex,
                           glyph.byteBegin, result->ownedStorage->glyphArena.size(),
                           result->ownedStorage->positionArena.size(), true};
    }
    result->ownedStorage->glyphArena.push_back(glyph.glyphId);
    result->ownedStorage->positionArena.push_back(Point{x + glyph.offsetX, glyph.offsetY});
    x += glyph.advance;
  }

  flushLine(static_cast<std::uint32_t>(text.utf8.size()));
  for (auto& run : result->runs) {
    if (run.lineIndex < lineWidths.size()) {
      run.run.width = lineWidths[run.lineIndex];
    }
  }
  result->measuredSize = {maxLineWidth, result->lines.empty() ? 0.f : result->lines.back().bottom};
  result->firstBaseline = result->lines.empty() ? 0.f : result->lines.front().baseline;
  result->lastBaseline = result->lines.empty() ? 0.f : result->lines.back().baseline;
  d->cacheLayout(std::move(cacheKey), result);
  return result;
}

std::shared_ptr<TextLayout const> FreeTypeTextSystem::layoutBoxedImpl(AttributedString const& text, Rect const& box,
                                                                      TextLayoutOptions const& options) {
  TextContentHash const boxedKey = makeBoxedCacheKey(text, box, options);
  if (auto it = d->boxedCache.find(boxedKey); it != d->boxedCache.end()) {
    if (!options.suppressCacheStats) {
      ++d->stats.l4_boxLayout.hits;
    }
    d->promoteBoxed(it);
    return it->second.layout;
  }
  if (!options.suppressCacheStats) {
    ++d->stats.l4_boxLayout.misses;
  }

  float const maxWidth = options.wrapping == TextWrapping::NoWrap ? 0.f : box.width;
  std::shared_ptr<TextLayout const> base = layout(text, maxWidth, options);
  if (!base) {
    return nullptr;
  }
  if (options.horizontalAlignment == HorizontalAlignment::Leading &&
      options.verticalAlignment == VerticalAlignment::Top &&
      base->measuredSize.width <= box.width &&
      base->measuredSize.height <= box.height) {
    d->cacheBoxed(boxedKey, base);
    return base;
  }
  auto layoutResult = cloneTextLayout(*base);
  float const contentHeight = layoutResult->measuredSize.height;
  float dy = 0.f;
  switch (options.verticalAlignment) {
  case VerticalAlignment::Top:
    break;
  case VerticalAlignment::Center:
    dy = (box.height - contentHeight) * 0.5f;
    break;
  case VerticalAlignment::Bottom:
    dy = box.height - contentHeight;
    break;
  case VerticalAlignment::FirstBaseline:
    dy = options.firstBaselineOffset - layoutResult->firstBaseline;
    break;
  }

  std::vector<float> boxedLineWidths(layoutResult->lines.size(), 0.f);
  for (auto const& run : layoutResult->runs) {
    if (run.lineIndex < boxedLineWidths.size()) {
      boxedLineWidths[run.lineIndex] = std::max(boxedLineWidths[run.lineIndex], run.run.width);
    }
  }
  auto lineAlignDx = [&](std::uint32_t idx, float fallbackWidth) {
    float const lineWidth = idx < boxedLineWidths.size() ? boxedLineWidths[idx] : fallbackWidth;
    if (options.horizontalAlignment == HorizontalAlignment::Center) {
      return (box.width - lineWidth) * 0.5f;
    }
    if (options.horizontalAlignment == HorizontalAlignment::Trailing) {
      return box.width - lineWidth;
    }
    return 0.f;
  };
  for (auto& run : layoutResult->runs) {
    run.origin.x += lineAlignDx(run.lineIndex, run.run.width);
    run.origin.y += dy;
  }
  for (auto& line : layoutResult->lines) {
    line.lineMinX += lineAlignDx(line.lineIndex, 0.f);
    line.top += dy;
    line.bottom += dy;
    line.baseline += dy;
  }
  layoutResult->measuredSize.width = std::min(layoutResult->measuredSize.width, box.width);
  layoutResult->measuredSize.height = std::min(layoutResult->measuredSize.height, box.height);
  d->cacheBoxed(boxedKey, layoutResult);
  return layoutResult;
}

std::shared_ptr<TextLayout const> FreeTypeTextSystem::layoutBoxedPlainImpl(std::string_view utf8, Font const& font,
                                                                           Color const& color, Rect const& box,
                                                                           TextLayoutOptions const& options) {
  if (utf8.empty()) {
    return layoutBoxedImpl(AttributedString{}, box, options);
  }
  return layoutBoxedImpl(AttributedString::plain(utf8, font, color), box, options);
}

void FreeTypeTextSystem::invalidateAll() {
  d->clearCaches();
}

void FreeTypeTextSystem::invalidateForFontChange(std::span<std::uint32_t const> fontIds) {
  if (!fontIds.empty()) {
    d->clearCaches();
  }
}

TextCacheStats FreeTypeTextSystem::stats() const {
  TextCacheStats stats = d->stats;
  stats.l3_layout.currentBytes = static_cast<std::uint64_t>(d->layoutCache.size());
  stats.l2_5_paragraph.currentBytes = static_cast<std::uint64_t>(d->shapedCache.size());
  stats.l4_boxLayout.currentBytes = static_cast<std::uint64_t>(d->boxedCache.size());
  return stats;
}

Size FreeTypeTextSystem::measure(std::string_view utf8, Font const& font, Color const& color,
                                 float maxWidth, TextLayoutOptions const& options) {
  return layout(utf8, font, color, maxWidth, options)->measuredSize;
}

Size FreeTypeTextSystem::measure(AttributedString const& text, float maxWidth, TextLayoutOptions const& options) {
  return layout(text, maxWidth, options)->measuredSize;
}

std::vector<std::uint8_t> FreeTypeTextSystem::rasterizeGlyph(std::uint32_t fontId, std::uint32_t glyphId,
                                                             float size, std::uint32_t& outWidth,
                                                             std::uint32_t& outHeight, Point& outBearing) {
  FT_Face face = d->face(fontId);
  if (!face) {
    outWidth = outHeight = 0;
    return {};
  }
  d->ensureFaceSize(fontId, size);
  if (FT_Load_Glyph(face, static_cast<FT_UInt>(glyphId), FT_LOAD_RENDER) != 0) {
    outWidth = outHeight = 0;
    return {};
  }
  FT_GlyphSlot slot = face->glyph;
  FT_Bitmap const& bmp = slot->bitmap;
  if (!bmp.buffer || bmp.width == 0 || bmp.rows == 0) {
    outWidth = outHeight = 0;
    outBearing = {};
    return {};
  }
  outWidth = bmp.width;
  outHeight = bmp.rows;
  outBearing = {static_cast<float>(slot->bitmap_left), static_cast<float>(slot->bitmap_top)};
  std::vector<std::uint8_t> out(static_cast<std::size_t>(outWidth) * outHeight, 0u);
  int const pitch = bmp.pitch;
  std::uint8_t const* base =
      pitch >= 0 ? bmp.buffer : (bmp.buffer + static_cast<std::ptrdiff_t>(outHeight - 1u) * (-pitch));
  if (bmp.pixel_mode == FT_PIXEL_MODE_MONO) {
    for (std::uint32_t y = 0; y < outHeight; ++y) {
      std::uint8_t const* row = base + static_cast<std::ptrdiff_t>(y) * pitch;
      std::uint8_t* dst = out.data() + static_cast<std::size_t>(y) * outWidth;
      for (std::uint32_t x = 0; x < outWidth; ++x) {
        dst[x] = (row[x >> 3u] & (0x80u >> (x & 7u))) ? 255u : 0u;
      }
    }
    return out;
  }
  if (bmp.pixel_mode != FT_PIXEL_MODE_GRAY) {
    outWidth = outHeight = 0;
    outBearing = {};
    return {};
  }
  for (std::uint32_t y = 0; y < outHeight; ++y) {
    std::uint8_t const* row = base + static_cast<std::ptrdiff_t>(y) * pitch;
    std::memcpy(out.data() + static_cast<std::size_t>(y) * outWidth, row, outWidth);
  }
  return out;
}

} // namespace lambdaui
