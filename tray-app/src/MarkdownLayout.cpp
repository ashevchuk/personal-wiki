#include "MarkdownLayout.h"

#include <algorithm>
#include <cctype>
#include <numeric>
#include <utility>

namespace wikitray {

namespace {

using Cells = std::vector<Cell>;
using Range = std::pair<size_t, size_t>;

constexpr int kTabWidth = 4;
constexpr int kMaxListIndent = 8;
constexpr int kMinTableColumnWidth = 4;
const std::string kColumnSeparator = " │ ";
const std::string kHeaderSeparator = "─┼─";

size_t utf8Length(unsigned char lead) {
  if (lead < 0x80) return 1;
  if ((lead >> 5) == 0x6) return 2;
  if ((lead >> 4) == 0xE) return 3;
  if ((lead >> 3) == 0x1E) return 4;
  return 1;
}

bool isSpace(char c) { return c == ' ' || c == '\t'; }

// Finds `pattern` starting in [from, end), or npos.
size_t findIn(const std::string& text, const std::string& pattern, size_t from, size_t end) {
  const size_t pos = text.find(pattern, from);
  return pos != std::string::npos && pos + pattern.size() <= end ? pos : std::string::npos;
}

void appendSource(const GlyphFilter& keep, Cells& out, const std::string& text, size_t begin, size_t end,
                  CellStyle style) {
  for (size_t i = begin; i < end;) {
    if (text[i] == '\t') {
      for (int k = 0; k < kTabWidth; ++k) out.push_back({" ", static_cast<int>(i), style});
      ++i;
      continue;
    }
    const size_t n = std::min(utf8Length(static_cast<unsigned char>(text[i])), end - i);
    std::string glyph = text.substr(i, n);
    if (!keep || keep(glyph)) out.push_back({std::move(glyph), static_cast<int>(i), style});
    i += n;
  }
}

Cells decoration(const std::string& text) {
  Cells out;
  for (size_t i = 0; i < text.size();) {
    const size_t n = utf8Length(static_cast<unsigned char>(text[i]));
    out.push_back({text.substr(i, n), Cell::kNoSource, CellStyle::Decoration});
    i += n;
  }
  return out;
}

Cells repeated(const std::string& glyph, int count) {
  Cells out;
  for (int i = 0; i < count; ++i) out.push_back({glyph, Cell::kNoSource, CellStyle::Decoration});
  return out;
}

void append(Cells& to, const Cells& from) { to.insert(to.end(), from.begin(), from.end()); }

Cells parseInline(const GlyphFilter& keep, const std::string& text, size_t begin, size_t end, CellStyle base) {
  Cells out;
  bool bold = false;
  const auto style = [&] { return bold ? CellStyle::Bold : base; };
  size_t i = begin;
  while (i < end) {
    const char c = text[i];
    if (c == '\\' && i + 1 < end && std::ispunct(static_cast<unsigned char>(text[i + 1]))) {
      appendSource(keep, out, text, i + 1, i + 2, style());
      i += 2;
      continue;
    }
    if (c == '`') {
      size_t run = 0;
      while (i + run < end && text[i + run] == '`') ++run;
      const std::string fence(run, '`');
      size_t close = findIn(text, fence, i + run, end);
      // A longer backtick run is not this span's closing fence.
      while (close != std::string::npos && close + run < end && text[close + run] == '`') {
        size_t next = close;
        while (next < end && text[next] == '`') ++next;
        close = findIn(text, fence, next, end);
      }
      if (close == std::string::npos) {
        appendSource(keep, out, text, i, i + run, style());
        i += run;
        continue;
      }
      size_t codeBegin = i + run;
      size_t codeEnd = close;
      if (codeEnd - codeBegin >= 2 && text[codeBegin] == ' ' && text[codeEnd - 1] == ' ') {
        ++codeBegin;
        --codeEnd;
      }
      appendSource(keep, out, text, codeBegin, codeEnd, CellStyle::Code);
      i = close + run;
      continue;
    }
    if (text.compare(i, 2, "**") == 0 && i + 2 <= end) {
      if (bold) {
        bold = false;
        i += 2;
        continue;
      }
      if (i + 2 < end && !isSpace(text[i + 2]) &&
          findIn(text, "**", i + 2, end) != std::string::npos) {
        bold = true;
        i += 2;
        continue;
      }
      appendSource(keep, out, text, i, i + 2, style());
      i += 2;
      continue;
    }
    if (c == '*' && i + 1 < end && !isSpace(text[i + 1])) {
      const size_t close = findIn(text, "*", i + 1, end);
      if (close != std::string::npos && !isSpace(text[close - 1])) {
        append(out, parseInline(keep, text, i + 1, close, style()));
        i = close + 1;
        continue;
      }
    }
    if (c == '[') {
      const size_t labelEnd = findIn(text, "](", i + 1, end);
      const size_t urlEnd =
          labelEnd == std::string::npos ? labelEnd : findIn(text, ")", labelEnd + 2, end);
      if (urlEnd != std::string::npos) {
        appendSource(keep, out, text, i + 1, labelEnd, CellStyle::Link);
        i = urlEnd + 1;
        continue;
      }
    }
    const size_t n = std::min(utf8Length(static_cast<unsigned char>(c)), end - i);
    appendSource(keep, out, text, i, i + n, style());
    i += n;
  }
  return out;
}

// Word-wraps `content` into lines at most `width` cells wide, each starting
// with `firstPrefix` (first line) or `restPrefix` (continuations). Code is
// broken at the exact width and keeps its spaces.
void wrapInto(std::vector<TextLine>& out, const Cells& content, int width,
              const Cells& firstPrefix, const Cells& restPrefix, bool codeBlock = false) {
  if (content.empty()) {
    out.push_back({firstPrefix, codeBlock});
    return;
  }
  size_t pos = 0;
  if (!codeBlock) {
    while (pos < content.size() && content[pos].glyph == " ") ++pos;
  }
  bool first = true;
  while (pos < content.size()) {
    const Cells& prefix = first ? firstPrefix : restPrefix;
    const size_t avail = static_cast<size_t>(std::max(1, width - static_cast<int>(prefix.size())));
    const size_t remaining = content.size() - pos;
    size_t take = std::min(remaining, avail);
    if (remaining > avail && !codeBlock) {
      for (size_t k = pos + avail; k > pos; --k) {
        if (content[k].glyph == " ") {
          take = k - pos;
          break;
        }
      }
    }
    TextLine line{prefix, codeBlock};
    line.cells.insert(line.cells.end(), content.begin() + static_cast<std::ptrdiff_t>(pos),
                      content.begin() + static_cast<std::ptrdiff_t>(pos + take));
    out.push_back(std::move(line));
    pos += take;
    if (!codeBlock) {
      while (pos < content.size() && content[pos].glyph == " ") ++pos;
    }
    first = false;
  }
}

bool isRule(const std::string& text, size_t begin, size_t end) {
  const char mark = text[begin];
  if (mark != '-' && mark != '*' && mark != '_') return false;
  int count = 0;
  for (size_t i = begin; i < end; ++i) {
    if (text[i] == mark) {
      ++count;
    } else if (!isSpace(text[i])) {
      return false;
    }
  }
  return count >= 3;
}

Range trimmed(const std::string& text, size_t begin, size_t end) {
  while (begin < end && isSpace(text[begin])) ++begin;
  while (end > begin && isSpace(text[end - 1])) --end;
  return {begin, end};
}

// Splits one `| a | b |` row into its cells' source ranges; a pipe inside a
// code span or escaped with a backslash does not split.
std::vector<Range> splitTableRow(const std::string& text, size_t begin, size_t end) {
  std::vector<Range> cells;
  size_t cellBegin = begin + 1;  // past the leading pipe
  bool inCode = false;
  for (size_t i = cellBegin; i < end; ++i) {
    if (text[i] == '\\') {
      ++i;
    } else if (text[i] == '`') {
      inCode = !inCode;
    } else if (text[i] == '|' && !inCode) {
      cells.push_back(trimmed(text, cellBegin, i));
      cellBegin = i + 1;
    }
  }
  const Range last = trimmed(text, cellBegin, end);
  if (last.first < last.second) cells.push_back(last);
  return cells;
}

bool isSeparatorRow(const std::string& text, const std::vector<Range>& cells) {
  if (cells.empty()) return false;
  for (const auto& [b, e] : cells) {
    size_t i = b;
    if (i < e && text[i] == ':') ++i;
    size_t dashes = 0;
    while (i < e && text[i] == '-') {
      ++dashes;
      ++i;
    }
    if (i < e && text[i] == ':') ++i;
    if (dashes == 0 || i != e) return false;
  }
  return true;
}

// Shrinks the widest columns first until the row fits in `avail` cells.
std::vector<int> fitColumns(const std::vector<int>& natural, int avail) {
  std::vector<int> widths = natural;
  if (std::accumulate(natural.begin(), natural.end(), 0) <= avail) return widths;
  std::vector<size_t> order(natural.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return natural[a] < natural[b]; });
  int budget = avail;
  for (size_t k = 0; k < order.size(); ++k) {
    const int left = static_cast<int>(order.size() - k);
    const int fair = budget / left;
    if (natural[order[k]] <= fair) {
      budget -= natural[order[k]];
      continue;
    }
    for (size_t r = k; r < order.size(); ++r) {
      const int extra = static_cast<int>(r - k) < budget % left ? 1 : 0;
      widths[order[r]] = fair + extra;
    }
    break;
  }
  return widths;
}

void layoutTable(std::vector<TextLine>& out, const std::vector<Cells>& rowsFlat,
                 const std::vector<std::vector<Cells>>& rows, size_t headerRows, int columns) {
  size_t n = 0;
  for (const auto& row : rows) n = std::max(n, row.size());
  if (n == 0) return;

  const int separatorWidth = static_cast<int>(decoration(kColumnSeparator).size());
  const int avail = columns - separatorWidth * static_cast<int>(n - 1);
  if (avail < kMinTableColumnWidth * static_cast<int>(n)) {
    for (const auto& flat : rowsFlat) wrapInto(out, flat, columns, {}, {});
    return;
  }

  std::vector<int> natural(n, 1);
  for (const auto& row : rows) {
    for (size_t i = 0; i < row.size(); ++i) {
      natural[i] = std::max(natural[i], static_cast<int>(row[i].size()));
    }
  }
  const std::vector<int> widths = fitColumns(natural, avail);

  for (size_t r = 0; r < rows.size(); ++r) {
    std::vector<std::vector<TextLine>> wrapped(n);
    size_t height = 0;
    for (size_t i = 0; i < n; ++i) {
      wrapInto(wrapped[i], i < rows[r].size() ? rows[r][i] : Cells{}, widths[i], {}, {});
      height = std::max(height, wrapped[i].size());
    }
    for (size_t k = 0; k < height; ++k) {
      TextLine line;
      for (size_t i = 0; i < n; ++i) {
        if (i > 0) append(line.cells, decoration(kColumnSeparator));
        const Cells part = k < wrapped[i].size() ? wrapped[i][k].cells : Cells{};
        append(line.cells, part);
        if (i + 1 < n) {
          append(line.cells, repeated(" ", widths[i] - static_cast<int>(part.size())));
        }
      }
      out.push_back(std::move(line));
    }
    if (r + 1 == headerRows) {
      TextLine line;
      for (size_t i = 0; i < n; ++i) {
        if (i > 0) append(line.cells, decoration(kHeaderSeparator));
        append(line.cells, repeated("─", widths[i]));
      }
      out.push_back(std::move(line));
    }
  }
}

std::vector<Range> splitLines(const std::string& text) {
  std::vector<Range> lines;
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find('\n', begin);
    if (end == std::string::npos) end = text.size();
    size_t contentEnd = end;
    if (contentEnd > begin && text[contentEnd - 1] == '\r') --contentEnd;
    lines.push_back({begin, contentEnd});
    begin = end + 1;
  }
  return lines;
}

// Recognizes a bullet or numbered list marker at `start`; returns the
// position after the marker's trailing space, or npos.
size_t listContentStart(const std::string& text, size_t start, size_t end) {
  if ((text[start] == '-' || text[start] == '*' || text[start] == '+') && start + 1 < end &&
      text[start + 1] == ' ') {
    return start + 2;
  }
  size_t i = start;
  while (i < end && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
  if (i > start && i + 1 < end && (text[i] == '.' || text[i] == ')') && text[i + 1] == ' ') {
    return i + 2;
  }
  return std::string::npos;
}

}  // namespace

std::vector<TextLine> layoutMarkdown(const std::string& text, int columns,
                                     const GlyphFilter& keep) {
  std::vector<TextLine> out;
  const std::vector<Range> lines = splitLines(text);
  bool inCode = false;
  for (size_t li = 0; li < lines.size(); ++li) {
    const auto [begin, end] = lines[li];
    size_t start = begin;
    while (start < end && isSpace(text[start])) ++start;

    if (text.compare(start, 3, "```") == 0 || text.compare(start, 3, "~~~") == 0) {
      inCode = !inCode;
      continue;
    }
    if (inCode) {
      Cells code;
      appendSource(keep, code, text, begin, end, CellStyle::Code);
      wrapInto(out, code, columns, {}, {}, true);
      continue;
    }
    if (start == end) {
      out.push_back({});
      continue;
    }

    size_t hashes = 0;
    while (start + hashes < end && text[start + hashes] == '#') ++hashes;
    if (hashes >= 1 && hashes <= 6 && (start + hashes == end || text[start + hashes] == ' ')) {
      const Range title = trimmed(text, start + hashes, end);
      wrapInto(out, parseInline(keep, text, title.first, title.second, CellStyle::Bold), columns, {}, {});
      continue;
    }

    if (isRule(text, start, end)) {
      out.push_back({repeated("─", columns)});
      continue;
    }

    if (text[start] == '|') {
      std::vector<std::vector<Cells>> rows;
      std::vector<Cells> rowsFlat;
      size_t headerRows = 0;
      size_t lj = li;
      for (; lj < lines.size(); ++lj) {
        const Range row = trimmed(text, lines[lj].first, lines[lj].second);
        if (row.first == row.second || text[row.first] != '|') break;
        const std::vector<Range> cellRanges = splitTableRow(text, row.first, row.second);
        if (isSeparatorRow(text, cellRanges)) {
          if (headerRows == 0) headerRows = rows.size();
          continue;
        }
        std::vector<Cells> cells;
        Cells flat;
        for (const auto& [cb, ce] : cellRanges) {
          cells.push_back(parseInline(keep, text, cb, ce, CellStyle::Plain));
          if (!flat.empty()) append(flat, decoration(kColumnSeparator));
          append(flat, cells.back());
        }
        rows.push_back(std::move(cells));
        rowsFlat.push_back(std::move(flat));
      }
      layoutTable(out, rowsFlat, rows, headerRows, columns);
      li = lj - 1;
      continue;
    }

    if (text[start] == '>') {
      size_t content = start + 1;
      if (content < end && text[content] == ' ') ++content;
      const Cells prefix = decoration("│ ");
      wrapInto(out, parseInline(keep, text, content, end, CellStyle::Plain), columns, prefix, prefix);
      continue;
    }

    const size_t itemStart = listContentStart(text, start, end);
    if (itemStart != std::string::npos) {
      const int indent = std::min(static_cast<int>(start - begin), kMaxListIndent);
      Cells marker = repeated(" ", indent);
      if (itemStart - start == 2 && !std::isdigit(static_cast<unsigned char>(text[start]))) {
        append(marker, decoration("• "));
      } else {
        appendSource(keep, marker, text, start, itemStart, CellStyle::Decoration);
      }
      const Cells hanging = repeated(" ", static_cast<int>(marker.size()));
      wrapInto(out, parseInline(keep, text, itemStart, end, CellStyle::Plain), columns, marker, hanging);
      continue;
    }

    wrapInto(out, parseInline(keep, text, start, end, CellStyle::Plain), columns, {}, {});
  }
  return out;
}

std::vector<TextLine> layoutPlain(const std::string& text, int columns,
                                  const GlyphFilter& keep) {
  std::vector<TextLine> out;
  for (const auto& [begin, end] : splitLines(text)) {
    Cells cells;
    appendSource(keep, cells, text, begin, end, CellStyle::Plain);
    wrapInto(out, cells, columns, {}, {});
  }
  return out;
}

}  // namespace wikitray
