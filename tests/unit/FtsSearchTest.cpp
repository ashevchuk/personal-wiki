#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/IndexUpdater.h"
#ifdef WIKI_ENABLE_SQLITE_VEC
#include "embeddings/EmbeddingProvider.h"
#endif

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
using namespace wikicore::index;

namespace {

class TempDb {
 public:
  TempDb()
      : path_(fs::temp_directory_path() /
              fs::path("wiki-fts-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)) +
                        ".db")) {
    fs::remove(path_);
  }
  ~TempDb() { fs::remove(path_); }
  TempDb(const TempDb&) = delete;
  TempDb& operator=(const TempDb&) = delete;
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

DocumentIndexEntry makeEntry(std::string path, std::string title,
                              std::string visibility, std::string docType,
                              std::vector<std::string> tags, std::string body) {
  DocumentIndexEntry e;
  e.uuid = path;  // unique enough for a test fixture
  e.path = std::move(path);
  e.title = std::move(title);
  e.visibility = std::move(visibility);
  e.docType = std::move(docType);
  e.createdAt = "2026-01-01T00:00:00Z";
  e.updatedAt = "2026-01-01T00:00:00Z";
  e.tags = std::move(tags);
  e.body = std::move(body);
  e.excerpt = e.body.substr(0, 100);
  return e;
}

// Every page of `query`, checking that only the last one can be short and
// that each page reports the same total.
std::vector<std::string> allPages(const FtsSearch& search, SearchQuery query, int pageSize) {
  std::vector<std::string> paths;
  query.limit = pageSize;
  int64_t total = -1;
  do {
    query.offset = static_cast<int>(paths.size());
    int64_t pageTotal = -1;
    const auto page = search.search(query, &pageTotal);
    if (total >= 0) REQUIRE(pageTotal == total);
    total = pageTotal;
    const auto left = total - query.offset;
    REQUIRE(static_cast<int64_t>(page.size()) == std::min<int64_t>(pageSize, left));
    for (const auto& item : page) paths.push_back(item.path);
  } while (static_cast<int64_t>(paths.size()) < total);
  return paths;
}

#ifdef WIKI_ENABLE_SQLITE_VEC
// Every text gets the same vector, so every document is a semantic match.
class SameVectorProvider : public wikicore::embeddings::EmbeddingProvider {
 public:
  std::vector<float> embed(const std::string&) override { return {1.0f, 0.0f, 0.0f, 0.0f}; }
  std::size_t dimensions() const override { return 4; }
  std::string modelIdentifier() const override { return "same-vector"; }
};
#endif

}  // namespace

TEST_CASE("FtsSearch text search excludes private docs unless includePrivate",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  updater.upsertOne(makeEntry("a.md", "Public A", "public", "note", {"x"},
                               "systemd timers are great"));
  updater.upsertOne(makeEntry("b.md", "Private B", "private", "note", {"x"},
                               "systemd migration secret plan"));

  FtsSearch search(database);

  SearchQuery anonQuery;
  anonQuery.text = "systemd";
  anonQuery.includePrivate = false;
  const auto anonResults = search.search(anonQuery);
  REQUIRE(anonResults.size() == 1);
  REQUIRE(anonResults[0].path == "a.md");

  SearchQuery adminQuery = anonQuery;
  adminQuery.includePrivate = true;
  const auto adminResults = search.search(adminQuery);
  REQUIRE(adminResults.size() == 2);
}

TEST_CASE("FtsSearch highlights matches with control-byte markers, not raw "
          "document content unescaped",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "note", {},
                               "the quick brown fox jumps"));

  FtsSearch search(database);
  SearchQuery q;
  q.text = "fox";
  q.includePrivate = true;
  const auto results = search.search(q);
  REQUIRE(results.size() == 1);
  REQUIRE(results[0].snippetIsHighlighted);
  REQUIRE(results[0].snippet.find(FtsSearch::kSnippetMatchStart) != std::string::npos);
  REQUIRE(results[0].snippet.find(FtsSearch::kSnippetMatchEnd) != std::string::npos);
  // Raw literal "<mark>" must NOT appear -- see docs/architecture.md on
  // why the markers are control bytes, not the literal tag text.
  REQUIRE(results[0].snippet.find("<mark>") == std::string::npos);
}

TEST_CASE("FtsSearch browse mode (empty text) lists by tag/type filters "
          "without requiring a MATCH query",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "recipe", {"food"}, "pasta"));
  updater.upsertOne(makeEntry("b.md", "B", "public", "note", {"linux"}, "systemd"));

  FtsSearch search(database);
  SearchQuery q;
  q.includePrivate = true;
  q.docType = "recipe";
  const auto results = search.search(q);
  REQUIRE(results.size() == 1);
  REQUIRE(results[0].path == "a.md");
  REQUIRE_FALSE(results[0].snippetIsHighlighted);
}

TEST_CASE("FtsSearch tag filter narrows results", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "note", {"food", "quick"},
                               "pasta recipe"));
  updater.upsertOne(makeEntry("b.md", "B", "public", "note", {"linux"},
                               "pasta is not mentioned here but systemd is"));

  FtsSearch search(database);
  SearchQuery q;
  q.text = "pasta";
  q.includePrivate = true;
  q.tag = "food";
  const auto results = search.search(q);
  REQUIRE(results.size() == 1);
  REQUIRE(results[0].path == "a.md");
}

TEST_CASE("FtsSearch docTypes filter uses OR semantics (a doc has one type)",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "recipe", {}, "pasta"));
  updater.upsertOne(makeEntry("b.md", "B", "public", "note", {}, "systemd"));
  updater.upsertOne(makeEntry("c.md", "C", "public", "log", {}, "diary entry"));

  FtsSearch search(database);
  SearchQuery q;
  q.includePrivate = true;
  q.docTypes = {"recipe", "note"};
  const auto results = search.search(q);
  REQUIRE(results.size() == 2);
  for (const auto& r : results) REQUIRE(r.path != "c.md");
}

TEST_CASE("FtsSearch tags (plural) filter uses AND semantics", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(
      makeEntry("a.md", "A", "public", "note", {"food", "quick"}, "pasta"));
  updater.upsertOne(makeEntry("b.md", "B", "public", "note", {"food"}, "soup"));

  FtsSearch search(database);
  SearchQuery q;
  q.includePrivate = true;
  q.tags = {"food", "quick"};
  const auto results = search.search(q);
  REQUIRE(results.size() == 1);
  REQUIRE(results[0].path == "a.md");
}

TEST_CASE("FtsSearch tag filters include subtags", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("parent.md", "P", "public", "note", {"lang"}, "pasta"));
  updater.upsertOne(makeEntry("child.md", "C", "public", "note", {"lang/cpp"}, "pasta"));
  updater.upsertOne(makeEntry("deep.md", "D", "public", "note", {"lang/cpp/stl"}, "pasta"));
  updater.upsertOne(makeEntry("similar.md", "S", "public", "note", {"language"}, "pasta"));
  updater.upsertOne(makeEntry("nested.md", "N", "public", "note", {"my/lang"}, "pasta"));
  updater.upsertOne(makeEntry("case.md", "U", "public", "note", {"Lang/cpp"}, "pasta"));

  FtsSearch search(database);
  auto pathsFor = [&](const SearchQuery& q) {
    int64_t total = 0;
    std::vector<std::string> paths;
    for (const auto& r : search.search(q, &total)) paths.push_back(r.path);
    REQUIRE(total == static_cast<int64_t>(paths.size()));
    std::sort(paths.begin(), paths.end());
    return paths;
  };

  for (const char* text : {"", "pasta"}) {
    SearchQuery single;
    single.text = text;
    single.tag = "lang";
    REQUIRE(pathsFor(single) == std::vector<std::string>{"child.md", "deep.md", "parent.md"});

    SearchQuery plural;
    plural.text = text;
    plural.tags = {"lang", "lang/cpp"};
    REQUIRE(pathsFor(plural) == std::vector<std::string>{"child.md", "deep.md"});
  }
}

TEST_CASE("FtsSearch tag filter treats wildcard characters literally", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("literal.md", "L", "public", "note", {"a_b%/x"}, "pasta"));
  updater.upsertOne(makeEntry("other.md", "O", "public", "note", {"aXbY/x"}, "pasta"));

  FtsSearch search(database);
  SearchQuery q;
  q.tag = "a_b%";
  const auto results = search.search(q);
  REQUIRE(results.size() == 1);
  REQUIRE(results[0].path == "literal.md");
}

// Regression test for a real, live-observed report: searching "time"
// found a document containing the literal word "time" but missed one
// that only ever said "Timer"/"Timers" — porter stemming doesn't reduce
// the "-er" agent-noun suffix, so "time" and "timer" are different
// stems and an exact (non-prefix) MATCH correctly, if unhelpfully, told
// them apart. Prefix matching (FtsSearch.cpp's buildMatchExpression)
// fixes this: "time*" matches any indexed term starting with "time",
// which includes the stored stem "timer" (itself what both "Timer" and
// "Timers" stem to).
TEST_CASE("FtsSearch prefix-matches a short query against a longer stem",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("timer.md", "Systemd Timers", "public", "note", {},
                               "A systemd timer unit replaces cron."));
  updater.upsertOne(makeEntry("literal.md", "Cooking", "public", "recipe", {},
                               "Add vegetables in order of cook time."));
  updater.upsertOne(makeEntry("unrelated.md", "Unrelated", "public", "note", {},
                               "Nothing about clocks here."));

  FtsSearch search(database);
  SearchQuery q;
  q.text = "time";
  q.includePrivate = true;
  const auto results = search.search(q);
  REQUIRE(results.size() == 2);
  bool foundTimer = false, foundLiteral = false;
  for (const auto& r : results) {
    if (r.path == "timer.md") foundTimer = true;
    if (r.path == "literal.md") foundLiteral = true;
  }
  REQUIRE(foundTimer);
  REQUIRE(foundLiteral);
}

// A query word that collides with FTS5's own query-language syntax used
// to go straight into MATCH unescaped — a bare "AND"/"OR"/"NOT", a
// leading '-', or an unmatched '"' could throw a MATCH syntax error
// back at the caller instead of just... searching for that word.
TEST_CASE("FtsSearch treats FTS5-syntax-colliding words as literal text, "
          "not query operators",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "note", {},
                               "Bonnie and Clyde were partners in crime."));

  FtsSearch search(database);

  SearchQuery qAnd;
  qAnd.text = "and";
  qAnd.includePrivate = true;
  // Must not throw (a raw "AND" handed to FTS5 as an operator with
  // nothing around it is a MATCH syntax error) and must actually find
  // the literal word.
  const auto andResults = search.search(qAnd);
  REQUIRE(andResults.size() == 1);

  SearchQuery qQuote;
  qQuote.text = "crim\"e";  // embedded literal double-quote
  qQuote.includePrivate = true;
  REQUIRE_NOTHROW(search.search(qQuote));
}

TEST_CASE("FtsSearch matchingPaths is FTS MATCH over body, visibility-gated, "
          "empty query returns nothing",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("pub.md", "Public Title", "public", "note", {},
                               "uniquebodytoken lives only in this public body"));
  updater.upsertOne(makeEntry("priv.md", "Private Title", "private", "note", {},
                               "uniquebodytoken also lives in this private body"));
  updater.upsertOne(makeEntry("other.md", "Other", "public", "note", {},
                               "unrelated prose"));

  FtsSearch search(database);

  REQUIRE(search.matchingPaths("", false).empty());
  REQUIRE(search.matchingPaths("   ", true).empty());

  const auto anon = search.matchingPaths("uniquebodytoken", false);
  REQUIRE(anon.size() == 1);
  REQUIRE(anon[0] == "pub.md");

  const auto admin = search.matchingPaths("uniquebodytoken", true);
  REQUIRE(admin.size() == 2);
  REQUIRE(admin[0] == "priv.md");  // ORDER BY path
  REQUIRE(admin[1] == "pub.md");

  // Title column is in the same FTS index as body.
  const auto byTitle = search.matchingPaths("Public", true);
  REQUIRE(byTitle.size() == 1);
  REQUIRE(byTitle[0] == "pub.md");
}

TEST_CASE("FtsSearch pages keep a fixed order when documents tie", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  for (const std::string name : {"e", "b", "g", "a", "f", "c", "d"}) {
    updater.upsertOne(makeEntry(name + ".md", "Same", "public", "note", {}, "same body"));
  }
  const std::vector<std::string> byPath = {"a.md", "b.md", "c.md", "d.md",
                                           "e.md", "f.md", "g.md"};

  FtsSearch search(database);
  REQUIRE(allPages(search, SearchQuery{}, 3) == byPath);
  SearchQuery text;
  text.text = "same";
  REQUIRE(allPages(search, text, 3) == byPath);
}

TEST_CASE("FtsSearch total counts only what the query may return", "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "A", "public", "note", {"x"}, "apple"));
  updater.upsertOne(makeEntry("b.md", "B", "public", "recipe", {"x"}, "apple"));
  updater.upsertOne(makeEntry("c.md", "C", "public", "note", {}, "banana"));
  updater.upsertOne(makeEntry("secret.md", "S", "private", "note", {"x"}, "apple"));

  FtsSearch search(database);
  const auto total = [&](SearchQuery q) {
    int64_t result = -1;
    search.search(q, &result);
    return result;
  };
  for (const bool admin : {false, true}) {
    INFO("admin=" << admin);
    SearchQuery q;
    q.includePrivate = admin;
    REQUIRE(total(q) == (admin ? 4 : 3));
    q.text = "apple";
    REQUIRE(total(q) == (admin ? 3 : 2));
    q.tags = {"x"};
    q.docTypes = {"note"};
    REQUIRE(total(q) == (admin ? 2 : 1));
    q.offset = 100;
    REQUIRE(total(q) == (admin ? 2 : 1));
    q.text = "nothing";
    REQUIRE(total(q) == 0);
  }
}

#ifdef WIKI_ENABLE_SQLITE_VEC
TEST_CASE("FtsSearch hybrid pages and total skip documents the query may not return",
          "[FtsSearch]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  SameVectorProvider provider;
  IndexUpdater updater(database, &provider);
  // IndexUpdater doesn't embed very short documents.
  std::string filler;
  for (int i = 0; i < 50; ++i) filler += " filler";
  // Semantic matches only: they don't contain the search word.
  updater.upsertOne(makeEntry("secret.md", "S", "private", "note", {"x"}, "banana" + filler));
  updater.upsertOne(makeEntry("untagged.md", "U", "public", "note", {}, "banana" + filler));
  updater.upsertOne(makeEntry("tagged.md", "T", "public", "note", {"x"}, "banana" + filler));
  for (const std::string name : {"c", "a", "b"}) {
    updater.upsertOne(makeEntry(name + ".md", "Same", "public", "note", {"x"}, "apple" + filler));
  }
  updater.flushEmbeddings();

  FtsSearch search(database, &provider, 0.5, 100);
  const auto sorted = [](std::vector<std::string> paths) {
    std::sort(paths.begin(), paths.end());
    return paths;
  };
  SearchQuery q;
  q.text = "apple";
  for (const int pageSize : {1, 2, 50}) {
    INFO("pageSize=" << pageSize);
    q.includePrivate = false;
    q.tags = {};
    REQUIRE(sorted(allPages(search, q, pageSize)) ==
            std::vector<std::string>{"a.md", "b.md", "c.md", "tagged.md", "untagged.md"});
    q.tags = {"x"};
    REQUIRE(sorted(allPages(search, q, pageSize)) ==
            std::vector<std::string>{"a.md", "b.md", "c.md", "tagged.md"});
    q.includePrivate = true;
    REQUIRE(sorted(allPages(search, q, pageSize)) ==
            std::vector<std::string>{"a.md", "b.md", "c.md", "secret.md", "tagged.md"});
  }
}
#endif
