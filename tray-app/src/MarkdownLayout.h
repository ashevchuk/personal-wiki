#pragma once

#include <functional>
#include <string>
#include <vector>

namespace wikitray {

enum class CellStyle { Plain, Bold, Code, Link, Decoration };

// One character position in a monospaced grid. `source` is the byte offset
// of the character in the original text, or kNoSource for layout decoration
// (bullets, table borders, padding), so a selection can be mapped back to
// the exact source markdown it covers.
struct Cell {
  static constexpr int kNoSource = -1;
  std::string glyph;  // one UTF-8 encoded codepoint
  int source = kNoSource;
  CellStyle style = CellStyle::Plain;
};

// Decides whether one UTF-8 encoded codepoint of the source is laid out;
// characters the display font cannot draw are left out instead of showing
// as a fallback glyph.
using GlyphFilter = std::function<bool(const std::string& glyph)>;

struct TextLine {
  std::vector<Cell> cells;
  bool codeBlock = false;
};

// Lays out markdown for a monospaced grid `columns` cells wide: headings,
// emphasis, inline and fenced code, links, lists, block quotes, rules and
// pipe tables. Each source line stays its own line, wrapped at word
// boundaries.
std::vector<TextLine> layoutMarkdown(const std::string& text, int columns,
                                     const GlyphFilter& keep = {});

// The same grid without markdown interpretation.
std::vector<TextLine> layoutPlain(const std::string& text, int columns,
                                  const GlyphFilter& keep = {});

}  // namespace wikitray
