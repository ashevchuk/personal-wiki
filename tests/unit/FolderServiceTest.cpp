#include "index/Database.h"
#include "index/IndexBuilder.h"
#include "index/IndexUpdater.h"
#include "index/NavQueries.h"
#include "index/SnapshotStore.h"
#include "vault/DocumentService.h"
#include "vault/FolderService.h"

#include "vault/PathGuard.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <vector>

namespace fs = std::filesystem;
using namespace wikicore;

namespace {

// RAII temp vault + index db per test, mirroring DocumentServiceTest's
// TempEnv.
class TempEnv {
 public:
  TempEnv()
      : root_(fs::temp_directory_path() /
              fs::path("wiki-foldersvc-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    fs::remove_all(root_);
    fs::create_directories(root_ / "vault");
  }
  ~TempEnv() { fs::remove_all(root_); }

  TempEnv(const TempEnv&) = delete;
  TempEnv& operator=(const TempEnv&) = delete;

  fs::path vaultRoot() const { return root_ / "vault"; }
  fs::path dbPath() const { return root_ / "index.db"; }

 private:
  fs::path root_;
};

}  // namespace

TEST_CASE("FolderService move relocates a whole subtree and reindexes every "
          "document under it at its new path",
          "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  vault::DocumentInput input;
  input.title = "Deep note";
  input.tags = {"x"};
  input.visibility = "public";
  input.body = "body";
  const auto created = docSvc.create("notes/sub/deep.md", input);
  fs::create_directories(env.vaultRoot() / "notes/sub/deep.assets");
  std::ofstream(env.vaultRoot() / "notes/sub/deep.assets/img.png") << "fake";

  const int64_t reindexed = folderSvc.move("notes", "archive/notes");
  REQUIRE(reindexed == 1);

  // The whole subtree, including the nested .assets folder, actually
  // moved on disk.
  REQUIRE_FALSE(fs::exists(env.vaultRoot() / "notes"));
  REQUIRE(fs::exists(env.vaultRoot() / "archive/notes/sub/deep.md"));
  REQUIRE(fs::exists(env.vaultRoot() / "archive/notes/sub/deep.assets/img.png"));

  // The index reflects the NEW path, front matter (id/title/tags)
  // untouched, and the OLD path is gone — not a stale duplicate.
  const auto atNewPath = docSvc.get("archive/notes/sub/deep.md");
  REQUIRE(atNewPath.frontMatter.id == created.frontMatter.id);
  REQUIRE(atNewPath.frontMatter.title == "Deep note");
  REQUIRE(atNewPath.frontMatter.tags == std::vector<std::string>{"x"});
  REQUIRE(indexUpdater.findPathByUuid(created.frontMatter.id) ==
          std::optional<std::string>("archive/notes/sub/deep.md"));

  const auto indexedPaths = indexUpdater.allIndexedPaths();
  REQUIRE(std::find(indexedPaths.begin(), indexedPaths.end(), "notes/sub/deep.md") ==
          indexedPaths.end());
}

TEST_CASE("FolderService move rewrites inbound wiki-links and asset hrefs "
          "and keeps the index rowid (history) intact",
          "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);
  index::NavQueries nav(db);

  vault::DocumentInput deep;
  deep.title = "Deep";
  deep.visibility = "public";
  deep.body = "Self [[notes/cpp/deep]] and ![img](assets/notes/cpp/deep.assets/img.png)\n"
              "and sibling [[notes/cpp/sibling]].\n";
  docSvc.create("notes/cpp/deep.md", deep);
  fs::create_directories(env.vaultRoot() / "notes/cpp/deep.assets");
  std::ofstream(env.vaultRoot() / "notes/cpp/deep.assets/img.png") << "fake";

  vault::DocumentInput sibling;
  sibling.title = "Sibling";
  sibling.visibility = "public";
  sibling.body = "Back to [[notes/cpp/deep.md|Deep]].\n";
  docSvc.create("notes/cpp/sibling.md", sibling);

  vault::DocumentInput outsider;
  outsider.title = "Outsider";
  outsider.visibility = "public";
  outsider.body = "See [[notes/cpp/deep]] and ![x](assets/notes/cpp/deep.assets/img.png).\n";
  docSvc.create("notes/other.md", outsider);

  vault::DocumentInput decoy;
  decoy.title = "Decoy";
  decoy.visibility = "public";
  decoy.body = "Not this folder: [[notes/cpp-extra/x]] and [[notes/cpp]].\n";
  docSvc.create("notes/decoy.md", decoy);

  const auto rowBefore = indexUpdater.rowIdForPath("notes/cpp/deep.md");
  REQUIRE(rowBefore.has_value());
  snapshots.record(*rowBefore, "pre-folder-move snapshot");

  const int64_t reindexed = folderSvc.move("notes/cpp", "archive/cxx");
  REQUIRE(reindexed == 2);

  REQUIRE(fs::exists(env.vaultRoot() / "archive/cxx/deep.md"));
  REQUIRE(fs::exists(env.vaultRoot() / "archive/cxx/deep.assets/img.png"));
  REQUIRE_FALSE(fs::exists(env.vaultRoot() / "notes/cpp"));

  REQUIRE(indexUpdater.rowIdForPath("archive/cxx/deep.md") == rowBefore);
  REQUIRE(snapshots.list(*rowBefore).size() == 1);

  const auto movedDeep = docSvc.get("archive/cxx/deep.md");
  REQUIRE(movedDeep.body.find("[[archive/cxx/deep]]") != std::string::npos);
  REQUIRE(movedDeep.body.find("[[archive/cxx/sibling]]") != std::string::npos);
  REQUIRE(movedDeep.body.find("assets/archive/cxx/deep.assets/img.png") !=
          std::string::npos);
  REQUIRE(movedDeep.body.find("notes/cpp/") == std::string::npos);

  const auto movedSibling = docSvc.get("archive/cxx/sibling.md");
  REQUIRE(movedSibling.body.find("[[archive/cxx/deep.md|Deep]]") != std::string::npos);

  const auto outsiderAfter = docSvc.get("notes/other.md");
  REQUIRE(outsiderAfter.body.find("[[archive/cxx/deep]]") != std::string::npos);
  REQUIRE(outsiderAfter.body.find("assets/archive/cxx/deep.assets/img.png") !=
          std::string::npos);
  REQUIRE(outsiderAfter.body.find("notes/cpp/") == std::string::npos);

  const auto decoyAfter = docSvc.get("notes/decoy.md");
  REQUIRE(decoyAfter.body == "Not this folder: [[notes/cpp-extra/x]] and [[notes/cpp]].\n");

  const auto backlinks = nav.backlinks("archive/cxx/deep.md", true);
  bool foundOutsider = false;
  bool foundSibling = false;
  for (const auto& b : backlinks) {
    if (b.path == "notes/other.md") foundOutsider = true;
    if (b.path == "archive/cxx/sibling.md") foundSibling = true;
    REQUIRE(b.path != "notes/cpp/deep.md");
  }
  REQUIRE(foundOutsider);
  REQUIRE(foundSibling);
  REQUIRE(nav.backlinks("notes/cpp/deep.md", true).empty());
}

TEST_CASE("FolderService move rejects missing source, occupied destination, "
          "moving into itself, and empty paths",
          "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  REQUIRE_THROWS_AS(folderSvc.move("does-not-exist", "elsewhere"),
                     vault::FolderNotFoundError);

  vault::DocumentInput input;
  input.body = "x";
  docSvc.create("a/one.md", input);
  docSvc.create("b/two.md", input);
  REQUIRE_THROWS_AS(folderSvc.move("a", "b"), vault::FolderAlreadyExistsError);

  REQUIRE_THROWS_AS(folderSvc.move("a", "a/nested"), vault::InvalidFolderMoveError);
  REQUIRE_THROWS_AS(folderSvc.move("a", "a"), vault::InvalidFolderMoveError);
  REQUIRE_THROWS_AS(folderSvc.move("", "somewhere"), vault::InvalidFolderMoveError);
}

TEST_CASE("FolderService remove requires an existing, empty directory",
          "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  REQUIRE_THROWS_AS(folderSvc.remove("nope"), vault::FolderNotFoundError);

  fs::create_directories(env.vaultRoot() / "empty-one");
  REQUIRE(folderSvc.isEmpty("empty-one"));
  folderSvc.remove("empty-one");
  REQUIRE_FALSE(fs::exists(env.vaultRoot() / "empty-one"));

  vault::DocumentInput input;
  input.body = "x";
  docSvc.create("occupied/doc.md", input);
  REQUIRE_FALSE(folderSvc.isEmpty("occupied"));
  REQUIRE_THROWS_AS(folderSvc.remove("occupied"), vault::FolderNotEmptyError);
  REQUIRE(fs::exists(env.vaultRoot() / "occupied/doc.md"));

  // Leftover non-document files (the browse UI never lists these) must
  // not block delete.
  fs::create_directories(env.vaultRoot() / "probe");
  std::ofstream(env.vaultRoot() / "probe/leftover.tap") << "tape";
  std::ofstream(env.vaultRoot() / "probe/extra.txt") << "x";
  REQUIRE(folderSvc.isEmpty("probe"));
  folderSvc.remove("probe");
  REQUIRE_FALSE(fs::exists(env.vaultRoot() / "probe"));
}

TEST_CASE("FolderService refuses paths with a dot-prefixed segment", "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  fs::create_directories(env.vaultRoot() / ".trash/old");
  fs::create_directories(env.vaultRoot() / "notes");

  REQUIRE_THROWS_AS(folderSvc.remove("."), vault::PathTraversalError);
  REQUIRE_THROWS_AS(folderSvc.remove(".trash"), vault::PathTraversalError);
  REQUIRE_THROWS_AS(folderSvc.isEmpty(".trash/old"), vault::PathTraversalError);
  REQUIRE_THROWS_AS(folderSvc.move(".trash/old", "restored"), vault::PathTraversalError);
  REQUIRE_THROWS_AS(folderSvc.move("notes", ".trash/notes"), vault::PathTraversalError);
  REQUIRE(fs::exists(env.vaultRoot() / ".trash/old"));
  REQUIRE(fs::exists(env.vaultRoot() / "notes"));
}

TEST_CASE("FolderService move rewrites only the body of a linker", "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  vault::DocumentInput input;
  input.title = "Deep";
  input.body = "deep";
  docSvc.create("notes/cpp/deep.md", input);
  input.title = "Outsider";
  input.body = "see [[notes/cpp/deep]]";
  const auto outsider = docSvc.create("other.md", input);

  const std::string frontMatter = "---\n# written by hand\nid: " + outsider.frontMatter.id +
                                  "\ntitle: Outsider\naliases: [one]\n---\n";
  std::ofstream(env.vaultRoot() / "other.md") << frontMatter << "see [[notes/cpp/deep]]\n";
  indexBuilder.reindexOneFile("other.md");

  folderSvc.move("notes/cpp", "archive/cpp");

  std::ifstream in(env.vaultRoot() / "other.md", std::ios::binary);
  REQUIRE(std::string(std::istreambuf_iterator<char>(in), {}) ==
          frontMatter + "see [[archive/cpp/deep]]\n");
}

TEST_CASE("FolderService move rewrites every link form and query folders, not code",
          "[FolderService]") {
  TempEnv env;
  index::Database db(env.dbPath());
  db.migrate();
  index::IndexUpdater indexUpdater(db);
  index::SnapshotStore snapshots(db);
  vault::VaultRepository repo(env.vaultRoot());
  index::IndexBuilder indexBuilder(repo, indexUpdater);
  vault::DocumentService docSvc(repo, indexUpdater, snapshots);
  vault::FolderService folderSvc(repo, indexUpdater, indexBuilder);

  const auto create = [&](const std::string& path, const std::string& body) {
    vault::DocumentInput input;
    input.title = path;
    input.body = body;
    docSvc.create(path, input);
  };
  create("notes/a.md", "x\n");
  create("notes2/b.md", "decoy\n");
  create("index.md",
         "[[notes/a]] [d](d/notes/a) [d2](/d/notes/a.md) ![i](assets/notes/a.assets/i.png) "
         "[v](notes/a.assets/f.pdf) [n2](d/notes2/b)\n"
         "`[[notes/a]]`\n```\n[[notes/a]] [d](d/notes/a)\nfolder: notes/\n```\n"
         "```query\nfolder: notes/\n```\n"
         "```query\ntag: x\n  Folder :  notes\n```\n"
         "```query\nfolder: notes/sub/\nlimit: 5\n```\n"
         "```query\nfolder: notes2/\n```\n");

  folderSvc.move("notes", "archive/notes");

  REQUIRE(docSvc.get("index.md").body ==
          "[[archive/notes/a]] [d](d/archive/notes/a) [d2](/d/archive/notes/a.md) "
          "![i](assets/archive/notes/a.assets/i.png) [v](archive/notes/a.assets/f.pdf) "
          "[n2](d/notes2/b)\n"
          "`[[notes/a]]`\n```\n[[notes/a]] [d](d/notes/a)\nfolder: notes/\n```\n"
          "```query\nfolder: archive/notes/\n```\n"
          "```query\ntag: x\n  Folder :  archive/notes\n```\n"
          "```query\nfolder: archive/notes/sub/\nlimit: 5\n```\n"
          "```query\nfolder: notes2/\n```\n");
}
