#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/IndexUpdater.h"
#include "index/QueryBlocks.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

namespace fs = std::filesystem;
using namespace wikicore::index;

namespace {

class TempDb {
 public:
  TempDb()
      : path_(fs::temp_directory_path() /
              fs::path("wiki-query-test-" +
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

DocumentIndexEntry makeEntry(std::string path, std::string visibility,
                              std::vector<std::string> tags, std::string docType = "",
                              std::string updatedAt = "2026-01-01T00:00:00Z",
                              std::string body = "") {
  DocumentIndexEntry e;
  e.uuid = path;
  e.path = std::move(path);
  e.title = e.path;
  e.visibility = std::move(visibility);
  e.createdAt = "2026-01-01T00:00:00Z";
  e.updatedAt = std::move(updatedAt);
  e.tags = std::move(tags);
  e.docType = std::move(docType);
  e.body = body;
  e.excerpt = body.substr(0, 100);
  return e;
}

bool hasPath(const std::vector<QueryResultRow>& rows, const std::string& path) {
  for (const auto& r : rows) {
    if (r.path == path) return true;
  }
  return false;
}

}  // namespace

TEST_CASE("QueryBlocks: empty query lists all visible documents, visibility-gated",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}));
  updater.upsertOne(makeEntry("b.md", "private", {}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto anon = qb.parseAndRun("", false);
  REQUIRE(anon.ok);
  REQUIRE(anon.rows.size() == 1);
  REQUIRE(anon.rows[0].path == "a.md");

  auto admin = qb.parseAndRun("", true);
  REQUIRE(admin.ok);
  REQUIRE(admin.rows.size() == 2);
}

TEST_CASE("QueryBlocks: tag filter requires ALL listed tags (AND, not OR)",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("both.md", "public", {"cpp", "cheatsheet"}));
  updater.upsertOne(makeEntry("cpp-only.md", "public", {"cpp"}));
  updater.upsertOne(makeEntry("cheatsheet-only.md", "public", {"cheatsheet"}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("tag: cpp, cheatsheet", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "both.md");
}

TEST_CASE("QueryBlocks: tag filter includes subtags and still ANDs the listed tags",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("both.md", "public", {"lang/cpp", "cheatsheet"}));
  updater.upsertOne(makeEntry("parent.md", "public", {"lang"}));
  updater.upsertOne(makeEntry("similar.md", "public", {"language", "cheatsheet"}));
  updater.upsertOne(makeEntry("two-subtags.md", "public", {"lang/cpp", "lang/python"}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto paths = [&](const char* raw) {
    const auto result = qb.parseAndRun(raw, true);
    REQUIRE(result.ok);
    std::vector<std::string> out;
    for (const auto& row : result.rows) out.push_back(row.path);
    return out;
  };
  REQUIRE(paths("tag: lang\nsort: path") ==
          std::vector<std::string>{"both.md", "parent.md", "two-subtags.md"});
  REQUIRE(paths("tag: lang, cheatsheet") == std::vector<std::string>{"both.md"});
}

TEST_CASE("QueryBlocks: sloppy whitespace around keys/values/commas is tolerated",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("both.md", "public", {"cpp", "cheatsheet"}, "note"));
  updater.upsertOne(makeEntry("cpp-only.md", "public", {"cpp"}, "note"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  // Leading/trailing blank lines, indentation, tabs, extra spaces around
  // ':' and ',', and CRLF line endings -- none of this is special syntax,
  // it's just sloppy formatting a human (or a pasted-from-Windows editor)
  // would produce, and every layer of the parser trims it away.
  const std::string raw =
      "\r\n"
      "   \n"
      "  tag  :  cpp ,   cheatsheet  \r\n"
      "\tTYPE:   note\t\r\n"
      "  \r\n";
  auto result = qb.parseAndRun(raw, true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "both.md");
}

TEST_CASE("QueryBlocks: type filter matches exactly, excludes everything else",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}, "recipe"));
  updater.upsertOne(makeEntry("b.md", "public", {}, "note"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("type: recipe", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "a.md");
}

TEST_CASE("QueryBlocks: folder filter is a path PREFIX match, not substring",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("recipes/dinner/borscht.md", "public", {}));
  updater.upsertOne(makeEntry("recipes/breakfast/pancakes.md", "public", {}));
  updater.upsertOne(makeEntry("notes/recipes-are-not-here.md", "public", {}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("folder: recipes/", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 2);
  REQUIRE(!hasPath(result.rows, "notes/recipes-are-not-here.md"));
}

TEST_CASE("QueryBlocks: a folder value containing LIKE wildcard characters "
          "is matched literally, not as a wildcard",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a%b/doc.md", "public", {}));
  updater.upsertOne(makeEntry("axxb/doc.md", "public", {}));  // would match if % were a wildcard

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("folder: a%b/", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "a%b/doc.md");
}

TEST_CASE("QueryBlocks: sort/order with explicit values", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("z.md", "public", {}, "", "2026-03-01T00:00:00Z"));
  updater.upsertOne(makeEntry("a.md", "public", {}, "", "2026-01-01T00:00:00Z"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto byUpdatedDesc = qb.parseAndRun("sort: updated", true);  // default desc
  REQUIRE(byUpdatedDesc.ok);
  REQUIRE(byUpdatedDesc.rows.size() == 2);
  REQUIRE(byUpdatedDesc.rows[0].path == "z.md");

  auto byUpdatedAsc = qb.parseAndRun("sort: updated\norder: asc", true);
  REQUIRE(byUpdatedAsc.ok);
  REQUIRE(byUpdatedAsc.rows[0].path == "a.md");

  auto byTitleDefault = qb.parseAndRun("sort: title", true);  // default asc
  REQUIRE(byTitleDefault.ok);
  REQUIRE(byTitleDefault.rows[0].path == "a.md");
}

TEST_CASE("QueryBlocks: limit clamps result count and rejects out-of-range values",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  for (int i = 0; i < 5; ++i) {
    updater.upsertOne(makeEntry("doc" + std::to_string(i) + ".md", "public", {}));
  }

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto limited = qb.parseAndRun("limit: 2", true);
  REQUIRE(limited.ok);
  REQUIRE(limited.rows.size() == 2);

  REQUIRE_FALSE(qb.parseAndRun("limit: 0", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("limit: 101", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("limit: not-a-number", true).ok);
}

TEST_CASE("QueryBlocks: orphans finds documents with zero VISIBLE incoming "
          "backlinks, gated the same fail-safe-private way as NavQueries::backlinks",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  auto withBody = [](DocumentIndexEntry e, std::string body) {
    e.body = std::move(body);
    return e;
  };
  updater.upsertOne(makeEntry("linked.md", "public", {}));
  updater.upsertOne(makeEntry("orphan.md", "public", {}));
  // "linked.md" only has a PRIVATE linker -- an anon caller can't see
  // that link, so it must still count as orphaned for them, while an
  // admin (who CAN see the private linker) must not see it as orphaned.
  updater.upsertOne(
      withBody(makeEntry("secret-linker.md", "private", {}), "[[linked]]"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto anonOrphans = qb.parseAndRun("orphans: true", false);
  REQUIRE(anonOrphans.ok);
  REQUIRE(hasPath(anonOrphans.rows, "orphan.md"));
  REQUIRE(hasPath(anonOrphans.rows, "linked.md"));  // private link invisible to anon

  auto adminOrphans = qb.parseAndRun("orphans: true", true);
  REQUIRE(adminOrphans.ok);
  REQUIRE(hasPath(adminOrphans.rows, "orphan.md"));
  REQUIRE(!hasPath(adminOrphans.rows, "linked.md"));  // admin sees the private link
}

TEST_CASE("QueryBlocks: broken finds documents linking to a document the caller can't see",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  updater.upsertOne(makeEntry("target.md", "public", {}));
  updater.upsertOne(makeEntry("secret.md", "private", {}));
  updater.upsertOne(makeEntry("trashed.md", "public", {}));
  updater.upsertOne(
      makeEntry("to-missing.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[target]] [[nowhere]]"));
  updater.upsertOne(makeEntry("to-existing.md", "public", {}, "", "2026-01-01T00:00:00Z",
                               "[[target]] [[target.md|label]]"));
  updater.upsertOne(
      makeEntry("to-private.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[secret]]"));
  updater.upsertOne(
      makeEntry("to-trashed.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[trashed]]"));
  updater.upsertOne(
      makeEntry("in-code.md", "public", {}, "", "2026-01-01T00:00:00Z", "`[[nowhere]]`"));
  updater.removeOne("trashed.md");

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  auto anon = qb.parseAndRun("broken: true", false);
  REQUIRE(anon.ok);
  REQUIRE(hasPath(anon.rows, "to-missing.md"));
  REQUIRE(hasPath(anon.rows, "to-trashed.md"));
  REQUIRE(hasPath(anon.rows, "to-private.md"));  // private target looks missing to anon
  REQUIRE_FALSE(hasPath(anon.rows, "to-existing.md"));
  REQUIRE_FALSE(hasPath(anon.rows, "in-code.md"));
  REQUIRE(anon.rows.size() == 3);

  auto admin = qb.parseAndRun("broken: true", true);
  REQUIRE(admin.ok);
  REQUIRE(hasPath(admin.rows, "to-missing.md"));
  REQUIRE(hasPath(admin.rows, "to-trashed.md"));
  REQUIRE_FALSE(hasPath(admin.rows, "to-private.md"));
  REQUIRE(admin.rows.size() == 2);

  auto off = qb.parseAndRun("broken: false", true);
  REQUIRE(off.ok);
  REQUIRE(hasPath(off.rows, "to-existing.md"));

  // A missing target that gets created stops counting.
  updater.upsertOne(makeEntry("nowhere.md", "public", {}));
  REQUIRE_FALSE(hasPath(qb.parseAndRun("broken: true", true).rows, "to-missing.md"));
}

TEST_CASE("QueryBlocks: broken combines with orphans and folder", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  updater.upsertOne(
      makeEntry("a/lonely.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[missing]]"));
  updater.upsertOne(
      makeEntry("a/linked.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[missing]]"));
  updater.upsertOne(
      makeEntry("b/other.md", "public", {}, "", "2026-01-01T00:00:00Z", "[[a/linked]] [[gone]]"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  auto both = qb.parseAndRun("broken: true\norphans: true\nfolder: a/", true);
  REQUIRE(both.ok);
  REQUIRE(both.rows.size() == 1);
  REQUIRE(both.rows[0].path == "a/lonely.md");
}

TEST_CASE("QueryBlocks: broken rejects bad values and other row shapes", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("broken: yes", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("broken: true\nsearch: x", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("broken: true\ntodos: open", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("broken: true\nlinks: true", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("broken: true\ntasks: open", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("broken: true\nbroken: false", true).ok);
}

TEST_CASE("QueryBlocks: todos lists GFM task-list items, one row per checkbox, "
          "gated by the OWNING document's visibility",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}, "note", "2026-01-01T00:00:00Z",
                               "- [ ] open in a\n- [x] done in a\n"));
  updater.upsertOne(makeEntry("b.md", "private", {}, "note", "2026-01-01T00:00:00Z",
                               "- [ ] open in b (private)\n"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  auto anonOpen = qb.parseAndRun("todos: open", false);
  REQUIRE(anonOpen.ok);
  REQUIRE(anonOpen.rows.size() == 1);  // b.md's item stays invisible to anon
  REQUIRE(anonOpen.rows[0].path == "a.md");
  REQUIRE(anonOpen.rows[0].title == "[ ] open in a");

  auto adminOpen = qb.parseAndRun("todos: open", true);
  REQUIRE(adminOpen.ok);
  REQUIRE(adminOpen.rows.size() == 2);

  auto adminDone = qb.parseAndRun("todos: done", true);
  REQUIRE(adminDone.ok);
  REQUIRE(adminDone.rows.size() == 1);
  REQUIRE(adminDone.rows[0].title == "[x] done in a");

  auto adminAll = qb.parseAndRun("todos: all", true);
  REQUIRE(adminAll.ok);
  REQUIRE(adminAll.rows.size() == 3);
}

TEST_CASE("QueryBlocks: todos can't combine with sort/order/orphans", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("todos: open\nsort: title", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("todos: open\norder: asc", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("todos: open\norphans: true", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("todos: not-a-real-state", true).ok);
}

TEST_CASE("QueryBlocks: links lists embedded external links, one row per link, "
          "gated by the OWNING document's visibility",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry(
      "cpp-tutorials.md", "public", {}, "note", "2026-01-01T00:00:00Z",
      "- [cppreference](https://cppreference.com) -- the classic\n"
      "- [Learn C++](https://learncpp.com) -- beginner friendly\n"));
  updater.upsertOne(makeEntry("secret-list.md", "private", {}, "note",
                               "2026-01-01T00:00:00Z",
                               "- [hidden](https://example.com/hidden)\n"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  auto anon = qb.parseAndRun("links: true", false);
  REQUIRE(anon.ok);
  REQUIRE(anon.rows.size() == 2);  // secret-list.md's link stays invisible to anon
  REQUIRE(anon.rows[0].path == "https://cppreference.com");
  REQUIRE(anon.rows[0].title == "cppreference");

  auto admin = qb.parseAndRun("links: true", true);
  REQUIRE(admin.ok);
  REQUIRE(admin.rows.size() == 3);
}

TEST_CASE("QueryBlocks: links can't combine with sort/order/orphans/todos/search",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("links: true\nsort: title", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("links: true\norder: asc", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("links: true\norphans: true", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("links: true\ntodos: open", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("links: true\nsearch: foo", true).ok);
}

TEST_CASE("QueryBlocks: an unknown key is a parse error, not a silently "
          "unfiltered or empty result",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("tags: cpp", true);  // typo: "tags" not "tag"
  REQUIRE_FALSE(result.ok);
  REQUIRE(result.error.find("unknown key") != std::string::npos);
}

TEST_CASE("QueryBlocks: a duplicate key is a parse error, not last-write-wins",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("type: a\ntype: b", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("tag: a\ntag: b", true).ok);
}

TEST_CASE("QueryBlocks: an invalid sort/order value is a parse error",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("sort: nonsense", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("order: sideways", true).ok);
}

TEST_CASE("QueryBlocks: a tag value that looks like a SQL injection attempt "
          "is treated as a literal, inert tag name",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {"real-tag"}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  // A tag name this weird can never legitimately exist -- proves the
  // value only ever reaches SQLite as a bound parameter (an exact,
  // literal match attempt), never concatenated into the query text
  // itself, which would either syntax-error or actually drop something.
  auto result = qb.parseAndRun("tag: x'; DROP TABLE documents; --", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.empty());

  // The documents table must still exist and work normally afterward.
  auto sane = qb.parseAndRun("", true);
  REQUIRE(sane.ok);
  REQUIRE(sane.rows.size() == 1);
}

TEST_CASE("QueryBlocks: search delegates to FtsSearch and finds by body text",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}, "note", "2026-01-01T00:00:00Z",
                               "systemd timers are a great replacement for cron"));
  updater.upsertOne(makeEntry("b.md", "public", {}, "note", "2026-01-01T00:00:00Z",
                               "borscht recipe with beets"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("search: systemd", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "a.md");
}

TEST_CASE("QueryBlocks: search respects fail-safe-private visibility gating",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("public.md", "public", {}, "note", "2026-01-01T00:00:00Z",
                               "systemd public notes"));
  updater.upsertOne(makeEntry("private.md", "private", {}, "note", "2026-01-01T00:00:00Z",
                               "systemd private notes"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto anon = qb.parseAndRun("search: systemd", false);
  REQUIRE(anon.ok);
  REQUIRE(anon.rows.size() == 1);
  REQUIRE(anon.rows[0].path == "public.md");

  auto admin = qb.parseAndRun("search: systemd", true);
  REQUIRE(admin.ok);
  REQUIRE(admin.rows.size() == 2);
}

TEST_CASE("QueryBlocks: search combines with tag/type/folder as AND filters",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("recipes/borscht.md", "public", {"soup"}, "recipe",
                               "2026-01-01T00:00:00Z", "beet soup recipe"));
  updater.upsertOne(makeEntry("recipes/other.md", "public", {}, "recipe",
                               "2026-01-01T00:00:00Z", "beet salad recipe"));
  updater.upsertOne(makeEntry("notes/beets.md", "public", {"soup"}, "note",
                               "2026-01-01T00:00:00Z", "growing beets in the garden"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto result = qb.parseAndRun("search: beet\ntag: soup\ntype: recipe\nfolder: recipes/", true);
  REQUIRE(result.ok);
  REQUIRE(result.rows.size() == 1);
  REQUIRE(result.rows[0].path == "recipes/borscht.md");
}

TEST_CASE("QueryBlocks: search combined with sort, order, or orphans is a "
          "parse error, not one silently winning over the other",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  auto withSort = qb.parseAndRun("search: beet\nsort: title", true);
  REQUIRE_FALSE(withSort.ok);
  REQUIRE(withSort.error.find("search") != std::string::npos);

  auto withOrder = qb.parseAndRun("search: beet\norder: asc", true);
  REQUIRE_FALSE(withOrder.ok);

  auto withOrphans = qb.parseAndRun("search: beet\norphans: true", true);
  REQUIRE_FALSE(withOrphans.ok);
}

TEST_CASE("QueryBlocks: search needs a non-empty value", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE_FALSE(qb.parseAndRun("search:", true).ok);
}

TEST_CASE("QueryBlocks: header and columns are presentation-only keys", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", {}));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);

  auto defaults = qb.parseAndRun("", true);
  REQUIRE(defaults.ok);
  REQUIRE(defaults.header);
  REQUIRE(defaults.columns == std::vector<std::string>{"title", "tags", "updated"});

  auto custom = qb.parseAndRun("header: false\ncolumns: Updated, title", true);
  REQUIRE(custom.ok);
  REQUIRE_FALSE(custom.header);
  REQUIRE(custom.columns == std::vector<std::string>{"updated", "title"});
  REQUIRE(custom.rows.size() == 1);

  auto withTodos = qb.parseAndRun("todos: open\nheader: false", true);
  REQUIRE(withTodos.ok);
  REQUIRE_FALSE(withTodos.header);

  REQUIRE_FALSE(qb.parseAndRun("header: maybe", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("columns:", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("columns: title, author", true).ok);
  REQUIRE_FALSE(qb.parseAndRun("columns: title, title", true).ok);
}

namespace {

DocumentIndexEntry makeTask(std::string path, std::string visibility, std::string due,
                            std::string recur, std::string done,
                            std::vector<std::string> tags = {}) {
  DocumentIndexEntry e = makeEntry(std::move(path), std::move(visibility), std::move(tags), "task");
  e.dueAt = std::move(due);
  e.recur = std::move(recur);
  e.doneAt = std::move(done);
  return e;
}

std::vector<std::string> pathsOf(const QueryBlockResult& r) {
  std::vector<std::string> out;
  for (const auto& row : r.rows) out.push_back(row.path);
  return out;
}

}  // namespace

TEST_CASE("QueryBlocks: tasks filters by status and orders overdue, open, undated, done",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeTask("late.md", "public", "2026-11-20", "", ""));
  updater.upsertOne(makeTask("later-late.md", "public", "2026-11-25", "", ""));
  updater.upsertOne(makeTask("soon.md", "public", "2026-12-01", "", ""));
  updater.upsertOne(makeTask("undated.md", "public", "", "", ""));
  updater.upsertOne(makeTask("rent.md", "public", "2026-01-05", "monthly", "2026-09-05"));
  updater.upsertOne(makeTask("old-done.md", "public", "2026-10-01", "", "2026-10-01"));
  updater.upsertOne(makeTask("new-done.md", "public", "2026-11-01", "", "2026-11-02"));
  updater.upsertOne(makeEntry("event.md", "public", {}, "note"));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  const std::string today = "2026-11-28";

  const auto all = qb.parseAndRun("tasks: all", true, today);
  REQUIRE(all.ok);
  REQUIRE(pathsOf(all) == std::vector<std::string>{"rent.md", "late.md", "later-late.md",
                                                   "soon.md", "undated.md", "new-done.md",
                                                   "old-done.md"});
  REQUIRE(all.columns == std::vector<std::string>{"title", "due", "status", "tags"});
  REQUIRE(all.rows[0].due == "2026-10-05");
  REQUIRE(all.rows[0].status == "overdue");
  REQUIRE(all.rows[0].missed == 2);
  REQUIRE(all.rows[5].due == "2026-11-02");
  REQUIRE(all.rows[5].status == "done");

  REQUIRE(pathsOf(qb.parseAndRun("tasks: overdue", true, today)) ==
          std::vector<std::string>{"rent.md", "late.md", "later-late.md"});
  REQUIRE(pathsOf(qb.parseAndRun("tasks: open", true, today)) ==
          std::vector<std::string>{"rent.md", "late.md", "later-late.md", "soon.md",
                                   "undated.md"});
  REQUIRE(pathsOf(qb.parseAndRun("tasks: done", true, today)) ==
          std::vector<std::string>{"new-done.md", "old-done.md"});
  REQUIRE(qb.parseAndRun("tasks: open\nlimit: 2", true, today).rows.size() == 2);
}

TEST_CASE("QueryBlocks: tasks is visibility-gated and filters by tag and folder",
          "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeTask("home/a.md", "public", "2026-12-01", "", "", {"bills"}));
  updater.upsertOne(makeTask("home/secret.md", "private", "2026-12-01", "", "", {"bills"}));
  updater.upsertOne(makeTask("work/b.md", "public", "2026-12-01", "", ""));

  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  REQUIRE(pathsOf(qb.parseAndRun("tasks: all", false, "2026-11-28")) ==
          std::vector<std::string>{"home/a.md", "work/b.md"});
  REQUIRE(pathsOf(qb.parseAndRun("tasks: all\nfolder: home/", true, "2026-11-28")) ==
          std::vector<std::string>{"home/a.md", "home/secret.md"});
  REQUIRE(pathsOf(qb.parseAndRun("tasks: all\ntag: bills", false, "2026-11-28")) ==
          std::vector<std::string>{"home/a.md"});
}

TEST_CASE("QueryBlocks: tasks rejects bad values and conflicting keys", "[QueryBlocks]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  FtsSearch fts(database);
  QueryBlocks qb(database, fts);
  for (const char* raw :
       {"tasks: later", "tasks: open\ntype: task", "tasks: open\nsort: title",
        "tasks: open\norder: asc", "tasks: open\norphans: true", "tasks: open\nsearch: x",
        "tasks: open\ntodos: open", "tasks: open\nlinks: true"}) {
    CAPTURE(raw);
    REQUIRE_FALSE(qb.parseAndRun(raw, true).ok);
  }
  const auto custom = qb.parseAndRun("tasks: open\ncolumns: title, status", true);
  REQUIRE(custom.ok);
  REQUIRE(custom.columns == std::vector<std::string>{"title", "status"});
}
