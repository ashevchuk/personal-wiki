#include "util/WikiLinks.h"

#include <catch2/catch_test_macros.hpp>

using namespace wikicore::util;

TEST_CASE("extractWikiLinkTargets normalizes target paths", "[WikiLinks]") {
  const auto targets = extractWikiLinkTargets(
      "See [[notes/foo]] and [[notes/bar.md]] and [[/notes/baz]].");
  REQUIRE(targets.size() == 3);
  REQUIRE(targets[0] == "notes/foo.md");   // .md appended
  REQUIRE(targets[1] == "notes/bar.md");   // already had it, untouched
  REQUIRE(targets[2] == "notes/baz.md");   // leading '/' stripped, .md appended
}

TEST_CASE("extractWikiLinkTargets ignores the label half of [[target|label]]",
          "[WikiLinks]") {
  const auto targets = extractWikiLinkTargets("[[notes/foo|Friendly Name]]");
  REQUIRE(targets.size() == 1);
  REQUIRE(targets[0] == "notes/foo.md");
}

TEST_CASE("extractWikiLinkTargets de-duplicates repeated links", "[WikiLinks]") {
  const auto targets =
      extractWikiLinkTargets("[[notes/foo]] mentioned twice: [[notes/foo]]");
  REQUIRE(targets.size() == 1);
}

TEST_CASE("extractWikiLinkTargets on plain text with no links returns empty",
          "[WikiLinks]") {
  REQUIRE(extractWikiLinkTargets("Just a normal [markdown](link) here.").empty());
}

TEST_CASE("extractWikiLinkTargets does not hang or throw on an unterminated [[",
          "[WikiLinks]") {
  REQUIRE_NOTHROW(extractWikiLinkTargets("Oops, forgot to close this [[notes/foo"));
  REQUIRE(extractWikiLinkTargets("Oops, forgot to close this [[notes/foo").empty());
}

TEST_CASE("rewriteWikiLinksToMarkdownLinks produces plain CommonMark links",
          "[WikiLinks]") {
  const std::string out = rewriteWikiLinksToMarkdownLinks("See [[notes/foo]].");
  REQUIRE(out == "See [notes/foo](d/notes/foo.md).");
}

// Document VIEWS are a route at /d/{path}, not the vault-relative path
// itself; the two are easy to conflate since both look like
// "notes/foo.md". The href must resolve against shell.html's
// <base href="{basePath}/">, so it needs the "d/" prefix. Asserts
// "starts with d/", not equality against one fixed string, so it stays
// meaningful even if normalizeTarget's own output shape changes later.
TEST_CASE("rewriteWikiLinksToMarkdownLinks hrefs are d/-prefixed, not the bare "
          "vault-relative path",
          "[WikiLinks]") {
  const std::string out = rewriteWikiLinksToMarkdownLinks("[[notes/foo]]");
  const size_t hrefStart = out.find('(');
  REQUIRE(hrefStart != std::string::npos);
  REQUIRE(out.compare(hrefStart + 1, 2, "d/") == 0);
}

TEST_CASE("rewriteWikiLinksToMarkdownLinks honors a custom |label", "[WikiLinks]") {
  const std::string out =
      rewriteWikiLinksToMarkdownLinks("[[notes/foo|Friendly Name]]");
  REQUIRE(out == "[Friendly Name](d/notes/foo.md)");
}

TEST_CASE("rewriteWikiLinksToMarkdownLinks passes non-wiki-link text through untouched",
          "[WikiLinks]") {
  const std::string body = "# Title\n\nA normal [markdown](link) and *emphasis*.";
  REQUIRE(rewriteWikiLinksToMarkdownLinks(body) == body);
}

TEST_CASE("rewriteWikiLinksToMarkdownLinks leaves an unterminated [[ verbatim",
          "[WikiLinks]") {
  const std::string body = "Oops, forgot to close this [[notes/foo";
  REQUIRE(rewriteWikiLinksToMarkdownLinks(body) == body);
}

TEST_CASE("rewriteWikiLinksToMarkdownLinks handles multiple links in one document",
          "[WikiLinks]") {
  const std::string out = rewriteWikiLinksToMarkdownLinks(
      "Start [[a/one]] middle [[b/two|Two]] end.");
  REQUIRE(out == "Start [a/one](d/a/one.md) middle [Two](d/b/two.md) end.");
}

TEST_CASE("rewriteWikiLinkTargets preserves author .md convention and |label",
          "[WikiLinks]") {
  REQUIRE(rewriteWikiLinkTargets("See [[notes/foo]] please.", "notes/foo.md",
                                 "notes/bar.md") == "See [[notes/bar]] please.");
  REQUIRE(rewriteWikiLinkTargets("See [[notes/foo.md]] please.", "notes/foo.md",
                                 "notes/bar.md") == "See [[notes/bar.md]] please.");
  REQUIRE(rewriteWikiLinkTargets("[[notes/foo|Friendly]]", "notes/foo.md",
                                 "archive/foo.md") == "[[archive/foo|Friendly]]");
  REQUIRE(rewriteWikiLinkTargets("[[/notes/foo]]", "notes/foo.md",
                                 "notes/bar.md") == "[[/notes/bar]]");
}

TEST_CASE("rewriteWikiLinkTargets leaves unrelated targets untouched",
          "[WikiLinks]") {
  const std::string body = "[[notes/food]] and [[notes/foo-bar]] and [[notes/foo]].";
  REQUIRE(rewriteWikiLinkTargets(body, "notes/foo.md", "notes/bar.md") ==
          "[[notes/food]] and [[notes/foo-bar]] and [[notes/bar]].");
}

TEST_CASE("rewriteWikiLinkTargets is a no-op when paths are equal", "[WikiLinks]") {
  const std::string body = "[[notes/foo]]";
  REQUIRE(rewriteWikiLinkTargets(body, "notes/foo.md", "notes/foo.md") == body);
}

TEST_CASE("rewriteWikiLinkTargetPrefix rewrites children of the folder, not "
          "a same-named .md or a sibling prefix",
          "[WikiLinks]") {
  REQUIRE(rewriteWikiLinkTargetPrefix("See [[notes/cpp/foo]] and [[notes/cpp/bar.md|B]].",
                                      "notes/cpp", "notes/cxx") ==
          "See [[notes/cxx/foo]] and [[notes/cxx/bar.md|B]].");
  // [[notes/cpp]] normalizes to notes/cpp.md — a document, not a child of
  // the notes/cpp/ folder.
  REQUIRE(rewriteWikiLinkTargetPrefix("[[notes/cpp]] and [[notes/cpp-extra/x]]",
                                      "notes/cpp/", "archive/cpp/") ==
          "[[notes/cpp]] and [[notes/cpp-extra/x]]");
  REQUIRE(rewriteWikiLinkTargetPrefix("[[notes/foo]]", "notes", "archive/notes") ==
          "[[archive/notes/foo]]");
}

TEST_CASE("wiki-links inside code are not links", "[WikiLinks]") {
  const std::string md =
      "Real [[notes/a]].\n```\n[[notes/b]]\n```\nInline `[[notes/c]]` too.\n";
  REQUIRE(extractWikiLinkTargets(md) == std::vector<std::string>{"notes/a.md"});
  REQUIRE(rewriteWikiLinksToMarkdownLinks(md) ==
          "Real [notes/a](d/notes/a.md).\n```\n[[notes/b]]\n```\nInline `[[notes/c]]` too.\n");
  const std::string moved = rewriteWikiLinkTargets(
      "[[notes/a]] `[[notes/a]]`\n~~~\n[[notes/a]]\n~~~\n", "notes/a.md", "x/a.md");
  REQUIRE(moved == "[[x/a]] `[[notes/a]]`\n~~~\n[[notes/a]]\n~~~\n");
}

TEST_CASE("normalizeWikiLinkTarget and wikiLinkTargetForRename", "[WikiLinks]") {
  REQUIRE(normalizeWikiLinkTarget(" /notes/a ") == "notes/a.md");
  REQUIRE(normalizeWikiLinkTarget("notes/a.md") == "notes/a.md");
  REQUIRE(wikiLinkTargetForRename("notes/a", "x/b.md") == "x/b");
  REQUIRE(wikiLinkTargetForRename("notes/a.md", "x/b.md") == "x/b.md");
  REQUIRE(wikiLinkTargetForRename("/notes/a", "x/b.md") == "/x/b");
}
