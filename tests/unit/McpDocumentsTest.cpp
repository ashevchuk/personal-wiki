#include "core/McpDocuments.h"
#include "index/Database.h"
#include "index/GraphQueries.h"
#include "index/IndexUpdater.h"
#include "index/SnapshotStore.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>

namespace fs = std::filesystem;
using namespace wikicore;

namespace {

class Env {
 public:
  Env()
      : root_(fs::temp_directory_path() /
              fs::path("wiki-mcp-documents-test-" +
                       std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    fs::remove_all(root_);
    fs::create_directories(root_ / "vault");
    db_.emplace(root_ / "index.db");
    db_->migrate();
    indexUpdater_.emplace(*db_);
    snapshots_.emplace(*db_);
    vault_.emplace(root_ / "vault");
    docs_.emplace(*vault_, *indexUpdater_, *snapshots_);
    attachments_.emplace(*vault_);
    graph_.emplace(*db_);
  }
  ~Env() { fs::remove_all(root_); }
  Env(const Env&) = delete;
  Env& operator=(const Env&) = delete;

  vault::DocumentRecord createDoc(const std::string& path, const std::string& body,
                                  const std::string& visibility = "public",
                                  std::vector<std::string> tags = {}) {
    vault::DocumentInput input;
    input.title = path;
    input.body = body;
    input.visibility = visibility;
    input.tags = std::move(tags);
    return docs_->create(path, input);
  }
  void attach(const std::string& doc, const std::string& name) {
    attachments_->store(doc, name, "x");
  }
  std::optional<vault::DocumentRecord> find(const std::string& idOrPath) {
    return mcp::findDocument(*docs_, *indexUpdater_, idOrPath);
  }
  std::optional<std::string> text(const std::string& idOrPath, bool includePrivate) {
    return mcp::getDocumentText(*docs_, *attachments_, *indexUpdater_, *graph_, idOrPath,
                                includePrivate);
  }

 private:
  fs::path root_;
  std::optional<index::Database> db_;
  std::optional<index::IndexUpdater> indexUpdater_;
  std::optional<index::SnapshotStore> snapshots_;
  std::optional<vault::VaultRepository> vault_;
  std::optional<vault::DocumentService> docs_;
  std::optional<vault::AttachmentService> attachments_;
  std::optional<index::GraphQueries> graph_;
};

}  // namespace

TEST_CASE("findDocument resolves a vault path or a document uuid", "[McpDocuments]") {
  Env env;
  const auto created = env.createDoc("notes/a.md", "A\n");

  const auto byPath = env.find("notes/a.md");
  REQUIRE(byPath);
  REQUIRE(byPath->path == "notes/a.md");

  const auto byId = env.find(created.frontMatter.id);
  REQUIRE(byId);
  REQUIRE(byId->path == "notes/a.md");
}

TEST_CASE("findDocument returns nullopt for a missing document or a path outside the vault",
          "[McpDocuments]") {
  Env env;
  env.createDoc("notes/a.md", "A\n");

  REQUIRE_FALSE(env.find("notes/missing.md"));
  REQUIRE_FALSE(env.find("00000000-0000-4000-8000-000000000000"));
  REQUIRE_FALSE(env.find("../outside.md"));
}

TEST_CASE("linkLines lists outgoing links and backlinks comma-separated", "[McpDocuments]") {
  REQUIRE(mcp::linkLines({{"a.md", "b.md"}, {"c.md"}}) == "Links: a.md, b.md\nBacklinks: c.md\n");
  REQUIRE(mcp::linkLines({}) == "Links: \nBacklinks: \n");
}

TEST_CASE("getDocumentText renders metadata, neighbors, attachments and body",
          "[McpDocuments]") {
  Env env;
  const auto hub = env.createDoc("notes/hub.md", "See [[notes/leaf]].\n", "public",
                                 {"alpha", "beta"});
  env.createDoc("notes/leaf.md", "Leaf.\n");
  env.createDoc("notes/fan.md", "Back to [[notes/hub]].\n");
  env.attach("notes/hub.md", "note.txt");

  const auto text = env.text("notes/hub.md", false);
  REQUIRE(text);
  const std::string expectedHead =
      "Path: notes/hub.md\n"
      "Title: notes/hub.md\n"
      "Tags: alpha, beta\n"
      "Visibility: public\n"
      "Type: \n"
      "Updated: " + hub.frontMatter.updated + "\n"
      "Links: notes/leaf.md\n"
      "Backlinks: notes/fan.md\n"
      "Attachments: notes/hub.assets/note.txt";
  REQUIRE(text->rfind(expectedHead, 0) == 0);
  const std::string expectedTail = "\n---\n\nSee [[notes/leaf]].\n";
  REQUIRE(text->size() >= expectedTail.size());
  REQUIRE(text->substr(text->size() - expectedTail.size()) == expectedTail);

  REQUIRE(env.text(hub.frontMatter.id, false) == text);
}

TEST_CASE("getDocumentText reads a private document like a missing one unless allowed",
          "[McpDocuments]") {
  Env env;
  env.createDoc("notes/secret.md", "S\n", "private");

  REQUIRE_FALSE(env.text("notes/secret.md", false));
  REQUIRE_FALSE(env.text("notes/missing.md", true));
  const auto allowed = env.text("notes/secret.md", true);
  REQUIRE(allowed);
  REQUIRE(allowed->find("Visibility: private\n") != std::string::npos);
}
