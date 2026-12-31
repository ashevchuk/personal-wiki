#include "BitmapFont.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace wikitray {

namespace {

constexpr int kAtlasPadding = 4;
constexpr uint8_t kPixelOn = 255;

// Big-endian reads with bounds checks; a truncated or malformed file
// throws instead of reading past the buffer.
class Reader {
 public:
  explicit Reader(const std::vector<uint8_t>& data) : data_(data) {}

  uint8_t u8(size_t at) const {
    check(at, 1);
    return data_[at];
  }
  int8_t i8(size_t at) const { return static_cast<int8_t>(u8(at)); }
  uint16_t u16(size_t at) const {
    check(at, 2);
    return static_cast<uint16_t>(data_[at] << 8 | data_[at + 1]);
  }
  int16_t i16(size_t at) const { return static_cast<int16_t>(u16(at)); }
  uint32_t u32(size_t at) const {
    check(at, 4);
    return static_cast<uint32_t>(data_[at]) << 24 | static_cast<uint32_t>(data_[at + 1]) << 16 |
           static_cast<uint32_t>(data_[at + 2]) << 8 | data_[at + 3];
  }
  void check(size_t at, size_t size) const {
    if (at > data_.size() || size > data_.size() - at) {
      throw std::out_of_range("font data truncated");
    }
  }

 private:
  const std::vector<uint8_t>& data_;
};

struct GlyphMetrics {
  int width = 0;
  int height = 0;
  int bearingX = 0;
  int bearingY = 0;
  int advance = 0;
};

struct GlyphBitmap {
  GlyphMetrics metrics;
  size_t dataOffset = 0;  // bit-aligned rows, most significant bit first
};

size_t findTable(const Reader& in, const char* tag) {
  const uint16_t numTables = in.u16(4);
  for (uint16_t i = 0; i < numTables; ++i) {
    const size_t record = 12 + static_cast<size_t>(i) * 16;
    in.check(record, 16);
    if (in.u8(record) == tag[0] && in.u8(record + 1) == tag[1] && in.u8(record + 2) == tag[2] &&
        in.u8(record + 3) == tag[3]) {
      return in.u32(record + 8);
    }
  }
  throw std::runtime_error(std::string("missing table ") + tag);
}

// Glyph index for a BMP codepoint from the first format 4 cmap subtable,
// or 0 (the missing glyph).
class CharMap {
 public:
  CharMap(const Reader& in, size_t cmap) : in_(in) {
    const uint16_t numTables = in.u16(cmap + 2);
    for (uint16_t i = 0; i < numTables; ++i) {
      const size_t subtable = cmap + in.u32(cmap + 4 + static_cast<size_t>(i) * 8 + 4);
      if (in.u16(subtable) == 4) {
        subtable_ = subtable;
        return;
      }
    }
    throw std::runtime_error("no format 4 cmap");
  }

  uint16_t glyphIndex(int codepoint) const {
    if (codepoint < 0 || codepoint > 0xFFFF) return 0;
    const size_t segCountX2 = in_.u16(subtable_ + 6);
    const size_t endCodes = subtable_ + 14;
    const size_t startCodes = endCodes + segCountX2 + 2;
    const size_t idDeltas = startCodes + segCountX2;
    const size_t idRangeOffsets = idDeltas + segCountX2;
    for (size_t seg = 0; seg < segCountX2; seg += 2) {
      if (in_.u16(endCodes + seg) < codepoint) continue;
      const uint16_t start = in_.u16(startCodes + seg);
      if (start > codepoint) return 0;
      const uint16_t delta = in_.u16(idDeltas + seg);
      const uint16_t rangeOffset = in_.u16(idRangeOffsets + seg);
      if (rangeOffset == 0) return static_cast<uint16_t>(codepoint + delta);
      const uint16_t glyph =
          in_.u16(idRangeOffsets + seg + rangeOffset + 2 * static_cast<size_t>(codepoint - start));
      return glyph == 0 ? 0 : static_cast<uint16_t>(glyph + delta);
    }
    return 0;
  }

 private:
  const Reader& in_;
  size_t subtable_ = 0;
};

// The first five bytes of both smallGlyphMetrics and bigGlyphMetrics:
// height, width, horizontal bearings and advance.
GlyphMetrics readMetrics(const Reader& in, size_t at) {
  return {in.u8(at + 1), in.u8(at), in.i8(at + 2), in.i8(at + 3), in.u8(at + 4)};
}

// One strike of EBLC/EBDT: index subtable formats 1 and 2 with bit-aligned
// image formats 2 and 5, the layout of 1-bit fonts such as Terminus (TTF).
class Strike {
 public:
  Strike(const Reader& in, size_t eblc, size_t ebdt, int ppem) : in_(in), ebdt_(ebdt) {
    const uint32_t numSizes = in.u32(eblc + 4);
    for (uint32_t i = 0; i < numSizes; ++i) {
      const size_t size = eblc + 8 + static_cast<size_t>(i) * 48;
      if (in.u8(size + 45) == ppem && in.u8(size + 46) == 1) {
        subtableArray_ = eblc + in.u32(size);
        subtableCount_ = in.u32(size + 8);
        ascender_ = in.i8(size + 16);
        return;
      }
    }
    throw std::runtime_error("no 1-bit strike at the requested size");
  }

  int ascender() const { return ascender_; }

  std::optional<GlyphBitmap> glyph(uint16_t glyphIndex) const {
    for (uint32_t i = 0; i < subtableCount_; ++i) {
      const size_t entry = subtableArray_ + static_cast<size_t>(i) * 8;
      const uint16_t first = in_.u16(entry);
      const uint16_t last = in_.u16(entry + 2);
      if (glyphIndex < first || glyphIndex > last) continue;
      const size_t header = subtableArray_ + in_.u32(entry + 4);
      const uint16_t indexFormat = in_.u16(header);
      const uint16_t imageFormat = in_.u16(header + 2);
      const size_t imageData = ebdt_ + in_.u32(header + 4);
      const size_t n = glyphIndex - first;
      if (indexFormat == 1 && imageFormat == 2) {
        const uint32_t offset = in_.u32(header + 8 + n * 4);
        if (in_.u32(header + 8 + (n + 1) * 4) == offset) return std::nullopt;
        return GlyphBitmap{readMetrics(in_, imageData + offset), imageData + offset + 5};
      }
      if (indexFormat == 2 && imageFormat == 5) {
        const uint32_t imageSize = in_.u32(header + 8);
        return GlyphBitmap{readMetrics(in_, header + 12), imageData + n * imageSize};
      }
      throw std::runtime_error("unsupported bitmap format");
    }
    return std::nullopt;
  }

 private:
  const Reader& in_;
  size_t ebdt_;
  size_t subtableArray_ = 0;
  uint32_t subtableCount_ = 0;
  int ascender_ = 0;
};

Image glyphImage(const Reader& in, const GlyphBitmap& bitmap) {
  const int width = std::max(1, bitmap.metrics.width);
  const int height = std::max(1, bitmap.metrics.height);
  auto* pixels = static_cast<uint8_t*>(MemAlloc(static_cast<unsigned int>(width * height)));
  std::memset(pixels, 0, static_cast<size_t>(width * height));
  for (int y = 0; y < bitmap.metrics.height; ++y) {
    for (int x = 0; x < bitmap.metrics.width; ++x) {
      const size_t bit = static_cast<size_t>(y) * bitmap.metrics.width + x;
      if (in.u8(bitmap.dataOffset + bit / 8) & (0x80 >> (bit % 8))) {
        pixels[y * width + x] = kPixelOn;
      }
    }
  }
  return {pixels, width, height, 1, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE};
}

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot open " + path);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

Font loadBitmapStrikeFont(const std::string& path, int ppem, const std::vector<int>& codepoints) {
  Font font{};
  std::vector<GlyphInfo> glyphs;
  try {
    const std::vector<uint8_t> data = readFile(path);
    const Reader in(data);
    const CharMap charMap(in, findTable(in, "cmap"));
    const Strike strike(in, findTable(in, "EBLC"), findTable(in, "EBDT"), ppem);
    for (const int codepoint : codepoints) {
      const uint16_t glyphIndex = charMap.glyphIndex(codepoint);
      if (glyphIndex == 0) continue;
      const std::optional<GlyphBitmap> bitmap = strike.glyph(glyphIndex);
      if (!bitmap) continue;
      const GlyphMetrics& m = bitmap->metrics;
      glyphs.push_back({codepoint, m.bearingX, strike.ascender() - m.bearingY, m.advance,
                        glyphImage(in, *bitmap)});
    }
  } catch (const std::exception& e) {
    TraceLog(LOG_WARNING, "FONT: %s: %s", path.c_str(), e.what());
    for (GlyphInfo& glyph : glyphs) UnloadImage(glyph.image);
    return font;
  }
  if (glyphs.empty()) return font;

  font.baseSize = ppem;
  font.glyphCount = static_cast<int>(glyphs.size());
  font.glyphPadding = kAtlasPadding;
  font.glyphs = static_cast<GlyphInfo*>(MemAlloc(static_cast<unsigned int>(glyphs.size() * sizeof(GlyphInfo))));
  std::memcpy(font.glyphs, glyphs.data(), glyphs.size() * sizeof(GlyphInfo));
  Image atlas = GenImageFontAtlas(font.glyphs, &font.recs, font.glyphCount, ppem, kAtlasPadding, 0);
  font.texture = LoadTextureFromImage(atlas);
  UnloadImage(atlas);
  return font;
}

}  // namespace wikitray
