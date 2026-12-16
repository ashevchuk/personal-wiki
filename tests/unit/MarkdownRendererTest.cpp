#include "util/MarkdownRenderer.h"

#include <catch2/catch_test_macros.hpp>

using namespace wikicore::util;

TEST_CASE("renderMarkdownToHtml: ordinary markdown renders as expected", "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("# Title\n\nSome **bold** text.");
  REQUIRE(html.find("<h1>Title</h1>") != std::string::npos);
  REQUIRE(html.find("<strong>bold</strong>") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a recognized YouTube embed becomes a real iframe",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("![youtube](https://youtu.be/ofPgFuP7W3E)");
  REQUIRE(html.find("<iframe") != std::string::npos);
  REQUIRE(html.find("src=\"https://www.youtube.com/embed/ofPgFuP7W3E\"") != std::string::npos);
  REQUIRE(html.find("class=\"youtube-embed\"") != std::string::npos);
  // The intermediate marker must never leak into the final output.
  REQUIRE(html.find("youtube-embed:") == std::string::npos);
  REQUIRE(html.find("<img") == std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: an unrecognized URL stays a plain, unembedded <img>",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("![youtube](https://example.com/x.png)");
  REQUIRE(html.find("<iframe") == std::string::npos);
  REQUIRE(html.find("<img src=\"https://example.com/x.png\"") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: hand-typed HTML that mimics the internal marker is "
          "escaped, never turned into a real iframe",
          "[MarkdownRenderer]") {
  // A document body literally containing what LOOKS like the marker
  // shape this renderer produces internally -- must never be trusted as
  // if it came from rewriteYouTubeEmbeds. MD_FLAG_NOHTMLSPANS is what
  // actually guarantees this (see MarkdownRenderer.cpp's own comment);
  // this test exists so a future change to that flag would be caught
  // here, not discovered as a live XSS.
  const std::string html =
      renderMarkdownToHtml("<img src=\"youtube-embed:AAAAAAAAAAA\" alt=\"\">");
  REQUIRE(html.find("<iframe") == std::string::npos);
  REQUIRE(html.find("&lt;img") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a normal image (not the youtube sentinel) renders as "
          "a plain <img>",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("![a cat](https://example.com/cat.png)");
  REQUIRE(html.find("<iframe") == std::string::npos);
  REQUIRE(html.find("<img src=\"https://example.com/cat.png\" alt=\"a cat\">") !=
          std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a ```mermaid fenced block becomes pre.mermaid, "
          "not a plain code block",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("```mermaid\ngraph TD;\n  A-->B;\n```");
  REQUIRE(html.find("<pre class=\"mermaid\">") != std::string::npos);
  // The intermediate md4c shape must never leak into the final output --
  // same discipline as the YouTube marker test above.
  REQUIRE(html.find("<code class=\"language-mermaid\">") == std::string::npos);
  // Diagram source is preserved verbatim (still HTML-escaped, as md4c
  // left it -- the browser decodes entities via .textContent before
  // mermaid.js ever parses this).
  REQUIRE(html.find("graph TD;") != std::string::npos);
  REQUIRE(html.find("A--&gt;B;") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: an ordinary fenced code block is untouched",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("```cpp\nint main() {}\n```");
  REQUIRE(html.find("<pre><code class=\"language-cpp\">") != std::string::npos);
  REQUIRE(html.find("pre class=\"mermaid\"") == std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a fence info string that only STARTS WITH "
          "\"mermaid\" is not mistaken for an exact match",
          "[MarkdownRenderer]") {
  // Guards the exact-match discipline substituteMermaidBlocks documents:
  // a language name that happens to share a prefix with "mermaid" must
  // degrade to an ordinary code block, not a guessed diagram.
  const std::string html = renderMarkdownToHtml("```mermaidjs\nnot a diagram\n```");
  REQUIRE(html.find("pre class=\"mermaid\"") == std::string::npos);
  REQUIRE(html.find("<code class=\"language-mermaidjs\">") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a ```query fenced block becomes pre.query, "
          "raw DSL text preserved for the client to send to /api/query",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("```query\ntag: cpp\nlimit: 5\n```");
  REQUIRE(html.find("<pre class=\"query\">") != std::string::npos);
  REQUIRE(html.find("<code class=\"language-query\">") == std::string::npos);
  REQUIRE(html.find("tag: cpp") != std::string::npos);
  REQUIRE(html.find("limit: 5") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a ```circuit fenced block becomes a view-only "
          "circuitjs1 iframe with the circuit XML in a data attribute",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("```circuit\n<cir f=\"1\">\n</cir>\n```");
  REQUIRE(html.find("<iframe class=\"circuit-embed\"") != std::string::npos);
  REQUIRE(html.find("src=\"js/circuitjs1/circuitjs.html?") != std::string::npos);
  REQUIRE(html.find("hideSidebar=true") != std::string::npos);
  REQUIRE(html.find("hideMenu=true") != std::string::npos);
  REQUIRE(html.find("hideInfoBox=true") != std::string::npos);
  REQUIRE(html.find("editable=false") != std::string::npos);
  REQUIRE(html.find("running=true") != std::string::npos);
  // The URL itself never carries a cct param -- static/js/circuit-embed.js
  // loads the circuit via CircuitJS1.importCircuit() instead (see
  // substituteCircuitBlocks' own comment on why: circuitjs1's own
  // query-string decoder never decodes '=' or '/', both of which this
  // XML format's attribute syntax needs).
  REQUIRE(html.find("cct=") == std::string::npos);
  // The circuit XML lands in data-circuit-xml, still HTML-escaped exactly
  // as md4c left it -- valid for an HTML attribute as-is, same reasoning
  // as substituteMermaidBlocks/substituteQueryBlocks copying their own
  // content through untouched.
  REQUIRE(html.find("data-circuit-xml=\"&lt;cir f=&quot;1&quot;&gt;") != std::string::npos);
  REQUIRE(html.find("<cir") == std::string::npos);
  // The intermediate md4c shape must never leak into the final output --
  // same discipline as the mermaid/query tests above.
  REQUIRE(html.find("<code class=\"language-circuit\">") == std::string::npos);
  REQUIRE(html.find("<pre><code") == std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: a ```circuit block containing characters md4c "
          "HTML-escapes lands in data-circuit-xml still escaped",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("```circuit\n<r x=\"1 & 2\"/>\n```");
  REQUIRE(html.find("data-circuit-xml=\"&lt;r x=&quot;1 &amp; 2&quot;/&gt;") !=
          std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: links with a script-capable scheme lose their href",
          "[MarkdownRenderer]") {
  const char* const payloads[] = {
      "[x](javascript:alert(1))",
      "[x](JaVaScRiPt:alert(1))",
      "<javascript:alert(1)>",
      "[x](data:text/html,<script>alert(1)</script>)",
      "[x](vbscript:msgbox)",
      "[x](javascript&colon;alert(1))",
      "[x](javascript&#58;alert(1))",
      "[x](&#106;avascript:alert(1))",
      "[x](<java\tscript:alert(1)>)",
      "[x](<\x01javascript:alert(1)>)",
      "[x](file:///etc/passwd)",
      "[x]( javascript:alert(1))",
      "[x](javascript:alert(1) \"title\")",
      "[x]: javascript:alert(1)\n\n[x]",
  };
  for (const char* payload : payloads) {
    INFO(payload);
    const std::string html = renderMarkdownToHtml(payload);
    INFO(html);
    REQUIRE(html.find("href=") == std::string::npos);
  }
}

TEST_CASE("renderMarkdownToHtml: a rejected link keeps its text", "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("[click me](javascript:alert(1))");
  REQUIRE(html.find("<a>click me</a>") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: ordinary links keep their href", "[MarkdownRenderer]") {
  const std::pair<const char*, const char*> cases[] = {
      {"[x](https://example.com/a?b=1&c=2#d)", "href=\"https://example.com/a?b=1&amp;c=2#d\""},
      {"[x](http://example.com)", "href=\"http://example.com\""},
      {"[x](HTTPS://EXAMPLE.COM)", "href=\"HTTPS://EXAMPLE.COM\""},
      {"[x](mailto:a@example.com)", "href=\"mailto:a@example.com\""},
      {"[x](tel:+123456)", "href=\"tel:+123456\""},
      {"[x](d/notes/foo.md)", "href=\"d/notes/foo.md\""},
      {"[x](assets/notes/foo.assets/a.pdf)", "href=\"assets/notes/foo.assets/a.pdf\""},
      {"[x](#section)", "href=\"#section\""},
      {"[x](/absolute/path)", "href=\"/absolute/path\""},
      {"[x](notes/a:b.md)", "href=\"notes/a:b.md\""},
      {"[x](?q=a:b)", "href=\"?q=a:b\""},
      {"https://example.com/auto", "href=\"https://example.com/auto\""},
      {"www.example.com", "href=\"http://www.example.com\""},
      {"someone@example.com", "href=\"mailto:someone@example.com\""},
  };
  for (const auto& [markdown, expected] : cases) {
    INFO(markdown);
    const std::string html = renderMarkdownToHtml(markdown);
    INFO(html);
    REQUIRE(html.find(expected) != std::string::npos);
  }
}

TEST_CASE("renderMarkdownToHtml: dollar-delimited text is not math",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml("Ohm: $R = U/I$ and $$x$$.");
  REQUIRE(html.find("math-") == std::string::npos);
  REQUIRE(html.find("$R = U/I$ and $$x$$") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: ```latex and ```math fences become display math",
          "[MarkdownRenderer]") {
  const std::string html =
      renderMarkdownToHtml("```latex\n\\rho = 2\\pi a R\n```\n\n```math\na<b\n```\n\n```tex\nx\n```");
  REQUIRE(html.find("<div class=\"math-display\">\\rho = 2\\pi a R\n</div>") != std::string::npos);
  REQUIRE(html.find("<div class=\"math-display\">a&lt;b\n</div>") != std::string::npos);
  REQUIRE(html.find("<pre><code class=\"language-tex\">") != std::string::npos);
}

TEST_CASE("renderMarkdownToHtml: adjacent fenced blocks of every substituted kind",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml(
      "```query\na\"&\n```\n"
      "```mermaid\n<b>\n```\n"
      "```latex\nc\n```\n"
      "```circuit\nr 1 \"2\"\n```\n"
      "```math\ne\n```\n"
      "```mermaid\n```\n");
  REQUIRE(html ==
          "<pre class=\"query\">a&quot;&amp;\n</pre>\n"
          "<pre class=\"mermaid\">&lt;b&gt;\n</pre>\n"
          "<div class=\"math-display\">c\n</div>\n"
          "<iframe class=\"circuit-embed\" tabindex=\"-1\" "
          "src=\"js/circuitjs1/circuitjs.html?hideSidebar=true&amp;hideMenu=true"
          "&amp;hideInfoBox=true&amp;editable=false&amp;running=true\" "
          "data-circuit-xml=\"r 1 &quot;2&quot;\n\" loading=\"lazy\"></iframe>\n"
          "<div class=\"math-display\">e\n</div>\n"
          "<pre class=\"mermaid\"></pre>\n");
}

TEST_CASE("renderMarkdownToHtml: the fence's first info word picks the substitution",
          "[MarkdownRenderer]") {
  const std::string html = renderMarkdownToHtml(
      "```mermaid live\nx\n```\n\n```Query\ny\n```\n\n"
      "```text\n<pre><code class=\"language-mermaid\">z</code></pre>\n```\n\n"
      "```mathx\nw\n```\n");
  REQUIRE(html.find("<pre class=\"mermaid\">x\n</pre>") != std::string::npos);
  REQUIRE(html.find("<pre><code class=\"language-mathx\">w\n</code></pre>") !=
          std::string::npos);
  REQUIRE(html.find("<pre class=\"query\">") == std::string::npos);
  REQUIRE(html.find("<pre><code class=\"language-Query\">y\n</code></pre>") !=
          std::string::npos);
  REQUIRE(html.find("&lt;pre&gt;&lt;code class=&quot;language-mermaid&quot;&gt;z") !=
          std::string::npos);
}
