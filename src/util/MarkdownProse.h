#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wikicore::util {

// Splits markdown into prose and code so link handling (wiki-link
// extraction and rendering, link rewriting on a move) never touches a code
// sample. Code is a fenced block (``` or ~~~, at any indentation so fences
// inside list items count; an unclosed fence runs to the end) or an inline
// code span (a backtick run closed by a run of the same length within the
// paragraph). Indented code blocks are prose here: telling them from list
// continuation lines needs a full CommonMark parse.
struct MarkdownSegment {
  enum class Kind { kProse, kFence, kInlineCode };
  Kind kind = Kind::kProse;
  std::string_view text;
  std::string_view fenceInfo;  // first word of a fence's info string
};

std::vector<MarkdownSegment> splitMarkdownSegments(std::string_view markdown);

// `markdown` with every prose segment replaced by fn(segment); code verbatim.
std::string mapMarkdownProse(std::string_view markdown,
                             const std::function<std::string(std::string_view)>& fn);

// Rewrites link destinations in prose: inline links and images `[x](dest)`
// / `[x](<dest> "title")` and reference definitions `[id]: dest`.
// `mapPath` receives the destination's path, percent-decoded and without a
// `#fragment` or `?query`, and returns the new decoded path or nullopt to
// leave it. The fragment/query is kept, and the new path is written
// percent-encoded when the old one was or when it needs encoding to stay a
// valid destination (space, parentheses, control characters).
std::string rewriteLinkDestinations(
    std::string_view markdown,
    const std::function<std::optional<std::string>(const std::string&)>& mapPath);

}  // namespace wikicore::util
