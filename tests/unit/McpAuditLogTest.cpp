#include "index/Database.h"
#include "index/McpAuditLog.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace wikicore::index;

namespace {

class TempDb {
 public:
  TempDb()
      : path_(fs::temp_directory_path() /
              fs::path("wiki-audit-test-" +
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

}  // namespace

TEST_CASE("McpAuditLog::listRecent is newest first and keeps failed "
          "attempts, not just successful ones",
          "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  log.record("create_document", "notes/a.md", true, "created");
  log.record("create_document", "notes/a.md", false, "a document already exists at that path");
  log.record("update_document", "notes/b.md", true, "updated");

  const auto entries = log.listRecent(10);
  REQUIRE(entries.size() == 3);
  // Newest first.
  REQUIRE(entries[0].toolName == "update_document");
  REQUIRE(entries[0].success);
  REQUIRE(entries[1].toolName == "create_document");
  REQUIRE_FALSE(entries[1].success);
  REQUIRE(entries[1].detail == "a document already exists at that path");
  REQUIRE(entries[2].success);
}

TEST_CASE("McpAuditLog::listRecent respects the limit", "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  for (int i = 0; i < 5; ++i) {
    log.record("create_document", "notes/" + std::to_string(i) + ".md", true, "created");
  }

  REQUIRE(log.listRecent(2).size() == 2);
  REQUIRE(log.listRecent(100).size() == 5);
}

TEST_CASE("McpAuditLog::record prunes down to kMaxRows, keeping the newest",
          "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  const int total = static_cast<int>(McpAuditLog::kMaxRows) + 50;
  for (int i = 0; i < total; ++i) {
    log.record("create_document", "notes/" + std::to_string(i) + ".md", true, "created");
  }

  const auto entries = log.listRecent(static_cast<int>(McpAuditLog::kMaxRows) + 100);
  REQUIRE(entries.size() == static_cast<size_t>(McpAuditLog::kMaxRows));
  // Newest first -- the very last one written is still there...
  REQUIRE(entries.front().path == "notes/" + std::to_string(total - 1) + ".md");
  // ...and the oldest 50 (beyond the cap) were pruned away, not just
  // excluded from this particular listRecent call.
  REQUIRE(entries.back().path == "notes/50.md");
}

TEST_CASE("McpAuditLog::listRecent applies the limit to each source separately",
          "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  log.record("chat:get_document", "notes/chat.md", true, "");
  log.record("compose:propose_draft", "notes/draft.md", true, "");
  const std::vector<std::string> mcpTools = {"create_document", "remote:update_document",
                                             "remote-agent:create_document", "admin:reembed"};
  for (const auto& tool : mcpTools) log.record(tool, "notes/mcp.md", true, "");

  const auto entries = log.listRecent(3);
  std::vector<std::string> tools;
  for (const auto& e : entries) tools.push_back(e.toolName);
  REQUIRE(tools == std::vector<std::string>{"admin:reembed", "remote-agent:create_document",
                                            "remote:update_document", "compose:propose_draft",
                                            "chat:get_document"});
}

TEST_CASE("McpAuditLog::record prunes each source separately", "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  const int limit = static_cast<int>(McpAuditLog::kMaxRows);
  const std::string busy = GENERATE("remote:create_document", "chat:get_document",
                                    "compose:get_document");
  const std::vector<std::string> sources = {"remote:update_document", "chat:list_tags",
                                            "compose:list_tags"};
  for (const auto& tool : sources) log.record(tool, "notes/oldest.md", true, "");
  for (int i = 0; i < limit; ++i) log.record(busy, "notes/busy.md", true, "");

  const auto entries = log.listRecent(limit + 100);
  // The busy source's own oldest row is gone; the other two sources keep theirs.
  REQUIRE(entries.size() == static_cast<size_t>(limit) + 2);
  const std::string busyPrefix = busy.substr(0, busy.find(':'));
  for (const auto& tool : sources) {
    const bool kept = std::any_of(entries.begin(), entries.end(),
                                  [&](const auto& e) { return e.toolName == tool; });
    INFO("busy=" << busy << " tool=" << tool);
    REQUIRE(kept == (tool.substr(0, tool.find(':')) != busyPrefix));
  }
}

TEST_CASE("McpAuditLog::listBefore pages through one source to its oldest row",
          "[McpAuditLog]") {
  TempDb db;
  Database database(db.path());
  database.migrate();

  McpAuditLog log(database);
  for (int i = 0; i < 5; ++i) {
    log.record("chat:get_document", "notes/" + std::to_string(i) + ".md", true, "");
    log.record("remote:create_document", "notes/mcp.md", true, "");
  }
  log.record("compose:propose_draft", "notes/draft.md", true, "");

  REQUIRE(log.countBySource() ==
          std::map<std::string, int64_t>{{"chat", 5}, {"compose", 1}, {"mcp", 5}});

  std::vector<std::string> paths;
  for (const auto& e : log.listRecent(2)) {
    if (e.source == "chat") paths.push_back(e.path);
  }
  REQUIRE(paths == std::vector<std::string>{"notes/4.md", "notes/3.md"});

  int64_t oldestId = 0;
  for (const auto& e : log.listRecent(2)) {
    if (e.source == "chat") oldestId = e.id;
  }
  // A row recorded between two pages must not shift the next one.
  log.record("chat:get_document", "notes/new.md", true, "");
  for (auto page = log.listBefore("chat", oldestId, 2); !page.empty();
       page = log.listBefore("chat", oldestId, 2)) {
    for (const auto& e : page) {
      REQUIRE(e.source == "chat");
      paths.push_back(e.path);
    }
    oldestId = page.back().id;
  }
  REQUIRE(paths == std::vector<std::string>{"notes/4.md", "notes/3.md", "notes/2.md",
                                            "notes/1.md", "notes/0.md"});
}
