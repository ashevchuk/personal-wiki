#include "util/MarkdownProse.h"

#include <cctype>

namespace wikicore::util {

namespace {

using Kind = MarkdownSegment::Kind;

bool isBlank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view withoutNewline(std::string_view line) {
  if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
  return line;
}

size_t runLength(std::string_view s, size_t pos, char c) {
  size_t end = pos;
  while (end < s.size() && s[end] == c) ++end;
  return end - pos;
}

struct FenceOpen {
  char ch = 0;
  size_t length = 0;
  std::string_view info;
};

std::optional<FenceOpen> fenceOpener(std::string_view line) {
  line = withoutNewline(line);
  size_t i = 0;
  while (i < line.size() && isBlank(line[i])) ++i;
  if (i >= line.size() || (line[i] != '`' && line[i] != '~')) return std::nullopt;
  const char ch = line[i];
  const size_t length = runLength(line, i, ch);
  if (length < 3) return std::nullopt;
  std::string_view rest = line.substr(i + length);
  if (ch == '`' && rest.find('`') != std::string_view::npos) return std::nullopt;
  size_t infoStart = 0;
  while (infoStart < rest.size() && isBlank(rest[infoStart])) ++infoStart;
  size_t infoEnd = infoStart;
  while (infoEnd < rest.size() && !isBlank(rest[infoEnd])) ++infoEnd;
  return FenceOpen{ch, length, rest.substr(infoStart, infoEnd - infoStart)};
}

bool closesFence(std::string_view line, const FenceOpen& open) {
  line = withoutNewline(line);
  size_t i = 0;
  while (i < line.size() && isBlank(line[i])) ++i;
  const size_t length = runLength(line, i, open.ch);
  if (length < open.length) return false;
  for (size_t j = i + length; j < line.size(); ++j) {
    if (!isBlank(line[j])) return false;
  }
  return true;
}

// True when the line starting at `pos` holds only whitespace.
bool blankLineAt(std::string_view s, size_t pos) {
  while (pos < s.size() && s[pos] != '\n') {
    if (!isBlank(s[pos])) return false;
    ++pos;
  }
  return true;
}

// Splits one prose run into prose and inline code spans.
void appendProseRun(std::string_view run, std::vector<MarkdownSegment>& out) {
  size_t segStart = 0;
  size_t i = 0;
  while (i < run.size()) {
    if (run[i] != '`') {
      ++i;
      continue;
    }
    const size_t open = runLength(run, i, '`');
    size_t backslashes = 0;
    while (backslashes < i && run[i - 1 - backslashes] == '\\') ++backslashes;
    if (backslashes % 2 == 1) {
      i += open;
      continue;
    }
    size_t j = i + open;
    std::optional<size_t> closeAt;
    while (j < run.size()) {
      if (run[j] == '\n' && blankLineAt(run, j + 1)) break;
      if (run[j] != '`') {
        ++j;
        continue;
      }
      const size_t close = runLength(run, j, '`');
      if (close == open) {
        closeAt = j;
        break;
      }
      j += close;
    }
    if (!closeAt) {
      i += open;
      continue;
    }
    if (i > segStart) out.push_back({Kind::kProse, run.substr(segStart, i - segStart), {}});
    const size_t end = *closeAt + open;
    out.push_back({Kind::kInlineCode, run.substr(i, end - i), {}});
    segStart = i = end;
  }
  if (segStart < run.size()) out.push_back({Kind::kProse, run.substr(segStart), {}});
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::optional<std::string> percentDecode(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') {
      out += s[i];
      continue;
    }
    if (i + 2 >= s.size()) return std::nullopt;
    const int hi = hexValue(s[i + 1]);
    const int lo = hexValue(s[i + 2]);
    if (hi < 0 || lo < 0) return std::nullopt;
    out += static_cast<char>(hi * 16 + lo);
    i += 2;
  }
  return out;
}

bool isUnreserved(unsigned char c) {
  return std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '!' || c == '~' ||
         c == '*' || c == '\'' || c == '/';
}

// Same set the editor's encodeVaultPath + parenthesis escaping produces.
std::string percentEncodePath(std::string_view s) {
  constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (isUnreserved(c)) {
      out += ch;
    } else {
      out += '%';
      out += kHex[c >> 4];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

bool breaksBareDestination(std::string_view s) {
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (c <= 0x20 || c == 0x7F || c == '(' || c == ')' || c == '<' || c == '>') return true;
  }
  return false;
}

struct Destination {
  size_t begin = 0;  // within the chunk, excluding angle brackets
  size_t end = 0;
  bool angle = false;
};

std::optional<Destination> parseDestination(std::string_view s, size_t pos) {
  while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
  if (pos >= s.size()) return std::nullopt;
  if (s[pos] == '<') {
    for (size_t i = pos + 1; i < s.size(); ++i) {
      if (s[i] == '\n' || s[i] == '<') return std::nullopt;
      if (s[i] == '\\') {
        ++i;
        continue;
      }
      if (s[i] == '>') return Destination{pos + 1, i, true};
    }
    return std::nullopt;
  }
  int depth = 0;
  size_t i = pos;
  for (; i < s.size(); ++i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c <= 0x20 || c == 0x7F) break;
    if (c == '\\' && i + 1 < s.size()) {
      ++i;
      continue;
    }
    if (c == '(') ++depth;
    if (c == ')') {
      if (depth == 0) break;
      --depth;
    }
  }
  if (i == pos) return std::nullopt;
  return Destination{pos, i, false};
}

std::optional<std::string> rewriteDestination(
    std::string_view dest, bool angle,
    const std::function<std::optional<std::string>(const std::string&)>& mapPath) {
  const size_t suffixAt = dest.find_first_of("#?");
  const std::string_view path = dest.substr(0, suffixAt);
  const std::string_view suffix =
      suffixAt == std::string_view::npos ? std::string_view() : dest.substr(suffixAt);
  const bool wasEncoded = path.find('%') != std::string_view::npos;
  const auto decoded = wasEncoded ? percentDecode(path) : std::optional<std::string>(path);
  if (!decoded) return std::nullopt;
  const auto mapped = mapPath(*decoded);
  if (!mapped || *mapped == *decoded) return std::nullopt;
  const bool encode = wasEncoded || (angle ? mapped->find_first_of("<>\n") != std::string::npos
                                           : breaksBareDestination(*mapped));
  return (encode ? percentEncodePath(*mapped) : *mapped) + std::string(suffix);
}

// Start of a `[label]:` reference definition's destination on the line at
// `lineStart`, or nullopt.
std::optional<size_t> referenceDestinationStart(std::string_view s, size_t lineStart) {
  size_t i = lineStart;
  size_t indent = 0;
  while (i < s.size() && s[i] == ' ' && indent < 4) {
    ++i;
    ++indent;
  }
  if (indent > 3 || i >= s.size() || s[i] != '[') return std::nullopt;
  if (i + 1 < s.size() && s[i + 1] == '^') return std::nullopt;  // footnote
  for (size_t j = i + 1; j < s.size() && s[j] != '\n'; ++j) {
    if (s[j] == '\\') {
      ++j;
      continue;
    }
    if (s[j] == '[') return std::nullopt;
    if (s[j] == ']') {
      if (j == i + 1 || j + 1 >= s.size() || s[j + 1] != ':') return std::nullopt;
      return j + 2;
    }
  }
  return std::nullopt;
}

std::string rewriteDestinationsInProse(
    std::string_view s, bool startsAtLineStart,
    const std::function<std::optional<std::string>(const std::string&)>& mapPath) {
  std::string out;
  size_t copied = 0;
  const auto tryAt = [&](size_t destStart) -> size_t {
    const auto dest = parseDestination(s, destStart);
    if (!dest) return destStart;
    const auto replacement =
        rewriteDestination(s.substr(dest->begin, dest->end - dest->begin), dest->angle, mapPath);
    if (replacement) {
      out.append(s.substr(copied, dest->begin - copied));
      out += *replacement;
      copied = dest->end;
    }
    return dest->end;
  };

  size_t i = 0;
  while (i < s.size()) {
    if ((i == 0 && startsAtLineStart) || (i > 0 && s[i - 1] == '\n')) {
      if (const auto refStart = referenceDestinationStart(s, i)) {
        i = tryAt(*refStart);
        continue;
      }
    }
    if (s[i] == ']' && i + 1 < s.size() && s[i + 1] == '(') {
      i = tryAt(i + 2);
      continue;
    }
    ++i;
  }
  out.append(s.substr(copied));
  return out;
}

}  // namespace

std::vector<MarkdownSegment> splitMarkdownSegments(std::string_view markdown) {
  std::vector<MarkdownSegment> out;
  size_t proseStart = 0;
  size_t pos = 0;
  while (pos < markdown.size()) {
    const size_t lineEnd = markdown.find('\n', pos);
    const size_t next = lineEnd == std::string_view::npos ? markdown.size() : lineEnd + 1;
    const auto open = fenceOpener(markdown.substr(pos, next - pos));
    if (!open) {
      pos = next;
      continue;
    }
    if (pos > proseStart) appendProseRun(markdown.substr(proseStart, pos - proseStart), out);
    size_t end = markdown.size();
    for (size_t line = next; line < markdown.size();) {
      const size_t e = markdown.find('\n', line);
      const size_t lineNext = e == std::string_view::npos ? markdown.size() : e + 1;
      if (closesFence(markdown.substr(line, lineNext - line), *open)) {
        end = lineNext;
        break;
      }
      line = lineNext;
    }
    out.push_back({Kind::kFence, markdown.substr(pos, end - pos), open->info});
    pos = proseStart = end;
  }
  if (proseStart < markdown.size()) appendProseRun(markdown.substr(proseStart), out);
  return out;
}

std::string mapMarkdownProse(std::string_view markdown,
                             const std::function<std::string(std::string_view)>& fn) {
  std::string out;
  out.reserve(markdown.size());
  for (const auto& seg : splitMarkdownSegments(markdown)) {
    if (seg.kind == Kind::kProse) {
      out += fn(seg.text);
    } else {
      out.append(seg.text);
    }
  }
  return out;
}

std::string rewriteLinkDestinations(
    std::string_view markdown,
    const std::function<std::optional<std::string>(const std::string&)>& mapPath) {
  std::string out;
  out.reserve(markdown.size());
  for (const auto& seg : splitMarkdownSegments(markdown)) {
    if (seg.kind != Kind::kProse) {
      out.append(seg.text);
      continue;
    }
    const size_t offset = static_cast<size_t>(seg.text.data() - markdown.data());
    const bool atLineStart = offset == 0 || markdown[offset - 1] == '\n';
    out += rewriteDestinationsInProse(seg.text, atLineStart, mapPath);
  }
  return out;
}

}  // namespace wikicore::util
