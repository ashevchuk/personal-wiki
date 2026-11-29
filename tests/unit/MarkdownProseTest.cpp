#include "util/MarkdownProse.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace wikicore::util;
using Kind = MarkdownSegment::Kind;

namespace {

std::string codeOf(std::string_view markdown) {
  std::string out;
  for (const auto& seg : splitMarkdownSegments(markdown)) {
    if (seg.kind != Kind::kProse) out += "<" + std::string(seg.text) + ">";
  }
  return out;
}

std::string proseOf(std::string_view markdown) {
  std::string out;
  for (const auto& seg : splitMarkdownSegments(markdown)) {
    if (seg.kind == Kind::kProse) out += seg.text;
  }
  return out;
}

std::string upper(std::string_view markdown) {
  return mapMarkdownProse(markdown, [](std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
  });
}

}  // namespace

TEST_CASE("splitMarkdownSegments finds fenced blocks", "[MarkdownProse]") {
  REQUIRE(codeOf("a\n```\nx\n```\nb\n") == "<```\nx\n```\n>");
  REQUIRE(codeOf("a\n~~~~ query\nx\n~~~~\n") == "<~~~~ query\nx\n~~~~\n>");
  REQUIRE(codeOf("- item\n    ```\n    x\n    ```\n") == "<    ```\n    x\n    ```\n>");
  // Closed only by a run at least as long, of the same character.
  REQUIRE(codeOf("````\n```\n~~~~\n````\nafter\n") == "<````\n```\n~~~~\n````\n>");
  // Unclosed: runs to the end.
  REQUIRE(codeOf("a\n```\nx\ny") == "<```\nx\ny>");
  // A backtick in the info string means it is not a fence.
  REQUIRE(codeOf("``` a`b\n").empty());
  REQUIRE(splitMarkdownSegments("```query x\nfolder: a\n```\n")[0].fenceInfo == "query");
  REQUIRE(proseOf("a\n```\nx\n```\nb\n") == "a\nb\n");
}

TEST_CASE("splitMarkdownSegments finds inline code spans", "[MarkdownProse]") {
  REQUIRE(codeOf("a `[[x]]` b") == "<`[[x]]`>");
  REQUIRE(codeOf("a ``x ` y`` b") == "<``x ` y``>");
  REQUIRE(codeOf("a `x\ny` b") == "<`x\ny`>");
  REQUIRE(codeOf("a `x\n\ny` b").empty());  // a blank line ends the paragraph
  REQUIRE(codeOf("a \\`x` b").empty());        // escaped opener
  REQUIRE(codeOf("unclosed ` tick").empty());
  REQUIRE(proseOf("a `x` b") == "a  b");
}

TEST_CASE("mapMarkdownProse leaves code untouched", "[MarkdownProse]") {
  REQUIRE(upper("a `b` c\n```\nd\n```\ne") == "A `b` C\n```\nd\n```\nE");
}

TEST_CASE("rewriteLinkDestinations rewrites inline links, images and definitions",
          "[MarkdownProse]") {
  const auto map = [](const std::string& path) -> std::optional<std::string> {
    if (path == "old/a.png") return "new dir/a.png";
    if (path == "d/old/doc") return "d/new/doc";
    return std::nullopt;
  };
  REQUIRE(rewriteLinkDestinations("![x](old/a.png)", map) == "![x](new%20dir/a.png)");
  REQUIRE(rewriteLinkDestinations("[x](<old/a.png> \"t\")", map) == "[x](<new dir/a.png> \"t\")");
  REQUIRE(rewriteLinkDestinations("[x](d/old/doc#part \"title\")", map) ==
          "[x](d/new/doc#part \"title\")");
  REQUIRE(rewriteLinkDestinations("[x](d/old/doc?v=1)", map) == "[x](d/new/doc?v=1)");
  REQUIRE(rewriteLinkDestinations("[x](d/%6Fld/doc)", map) == "[x](d/new/doc)");
  REQUIRE(rewriteLinkDestinations("[id]: old/a.png \"t\"\n", map) == "[id]: new%20dir/a.png \"t\"\n");
  REQUIRE(rewriteLinkDestinations("   [id]:old/a.png\n", map) == "   [id]:new%20dir/a.png\n");
  REQUIRE(rewriteLinkDestinations("[^1]: old/a.png\n", map) == "[^1]: old/a.png\n");
  REQUIRE(rewriteLinkDestinations("`[x](old/a.png)`\n```\n[x](old/a.png)\n```\n", map) ==
          "`[x](old/a.png)`\n```\n[x](old/a.png)\n```\n");
  REQUIRE(rewriteLinkDestinations("[x](old/a.png)[y](other)(old/a.png)", map) ==
          "[x](new%20dir/a.png)[y](other)(old/a.png)");
  REQUIRE(rewriteLinkDestinations("[x](d/old/doc(1))", map) == "[x](d/old/doc(1))");
  REQUIRE(rewriteLinkDestinations("[x](%zz)", map) == "[x](%zz)");
}

TEST_CASE("rewriteLinkDestinations encodes when the result needs it", "[MarkdownProse]") {
  const auto map = [](const std::string&) -> std::optional<std::string> {
    return std::string("a (b)/\xC3\xA9.png");
  };
  REQUIRE(rewriteLinkDestinations("[x](y)", map) == "[x](a%20%28b%29/%C3%A9.png)");
  const auto plain = [](const std::string&) -> std::optional<std::string> {
    return std::string("a/b.png");
  };
  REQUIRE(rewriteLinkDestinations("[x](y%20z)", plain) == "[x](a/b.png)");
}
