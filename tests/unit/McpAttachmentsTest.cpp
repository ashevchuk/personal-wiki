#include "core/McpAttachments.h"
#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/IndexUpdater.h"
#include "index/SnapshotStore.h"
#include "util/Base64.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using namespace wikicore;

namespace {

class Env {
 public:
  Env()
      : root_(fs::temp_directory_path() /
              fs::path("wiki-mcp-attachments-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    fs::remove_all(root_);
    fs::create_directories(root_ / "vault");
    fs::create_directories(root_ / "out");
    db_.emplace(root_ / "index.db");
    db_->migrate();
    indexUpdater_.emplace(*db_);
    snapshots_.emplace(*db_);
    vault_.emplace(root_ / "vault");
    docs_.emplace(*vault_, *indexUpdater_, *snapshots_);
    attachments_.emplace(*vault_);
    search_.emplace(*db_);
  }
  ~Env() { fs::remove_all(root_); }
  Env(const Env&) = delete;
  Env& operator=(const Env&) = delete;

  void createDoc(const std::string& path, const std::string& visibility) {
    vault::DocumentInput input;
    input.title = path;
    input.body = "body\n";
    input.visibility = visibility;
    docs_->create(path, input);
  }
  std::string attach(const std::string& doc, const std::string& name, const std::string& bytes) {
    return attachments_->store(doc, name, bytes).relativePath;
  }
  std::optional<mcp::ReadableAttachment> find(const std::string& path, bool includePrivate) {
    return mcp::findReadableAttachment(*vault_, *docs_, *attachments_, path, includePrivate);
  }
  mcp::AttachmentPage list(const std::string& folder, int limit, int offset, bool includePrivate) {
    return mcp::listAttachmentsInFolder(*search_, *attachments_, folder, limit, offset,
                                        includePrivate);
  }
  fs::path out(const std::string& name) const { return root_ / "out" / name; }
  fs::path vaultRoot() const { return root_ / "vault"; }

 private:
  fs::path root_;
  std::optional<index::Database> db_;
  std::optional<index::IndexUpdater> indexUpdater_;
  std::optional<index::SnapshotStore> snapshots_;
  std::optional<vault::VaultRepository> vault_;
  std::optional<vault::DocumentService> docs_;
  std::optional<vault::AttachmentService> attachments_;
  std::optional<index::FtsSearch> search_;
};

std::string readFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

constexpr std::string_view kHint = "HINT";

}  // namespace

TEST_CASE("findReadableAttachment follows the owning document's visibility",
          "[McpAttachments]") {
  Env env;
  env.createDoc("notes/pub.md", "public");
  env.createDoc("notes/priv.md", "private");
  const std::string pub = env.attach("notes/pub.md", "a.txt", "public text");
  const std::string priv = env.attach("notes/priv.md", "b.txt", "private text");

  const auto found = env.find(pub, false);
  REQUIRE(found.has_value());
  REQUIRE(found->documentPath == "notes/pub.md");
  REQUIRE(found->info.mimeType == "text/plain");
  REQUIRE(found->info.size == 11);

  REQUIRE_FALSE(env.find(priv, false).has_value());
  REQUIRE(env.find(priv, true).has_value());
}

TEST_CASE("findReadableAttachment refuses anything that is not a visible attachment file",
          "[McpAttachments]") {
  Env env;
  env.createDoc("notes/pub.md", "public");
  env.attach("notes/pub.md", "a.txt", "x");
  fs::create_directories(env.vaultRoot() / "notes/orphan.assets");
  std::ofstream(env.vaultRoot() / "notes/orphan.assets/c.txt") << "no owner";
  fs::create_directories(env.vaultRoot() / ".trash/old.assets");
  std::ofstream(env.vaultRoot() / ".trash/old.md") << "---\nvisibility: public\n---\n";
  std::ofstream(env.vaultRoot() / ".trash/old.assets/d.txt") << "trashed";

  for (const std::string path :
       {"notes/pub.md", "notes/pub.assets/missing.txt", "notes/pub.assets",
        "notes/orphan.assets/c.txt", ".trash/old.assets/d.txt", "../x.assets/a.txt",
        "notes/../notes/pub.assets/a.txt", "/etc/passwd", ""}) {
    INFO(path);
    REQUIRE_FALSE(env.find(path, true).has_value());
  }
}

TEST_CASE("readAttachmentForModel returns a text file as a ranged UTF-8 slice",
          "[McpAttachments]") {
  Env env;
  env.createDoc("notes/a.md", "public");
  // "é" is two bytes (0xC3 0xA9) at offsets 1-2.
  const std::string path = env.attach("notes/a.md", "t.md", "a\xC3\xA9 tail");
  const auto att = env.find(path, true);
  REQUIRE(att.has_value());

  const auto whole = mcp::readAttachmentForModel(*att, std::nullopt, std::nullopt, kHint);
  REQUIRE_FALSE(whole.imageBase64.has_value());
  REQUIRE(whole.text.find("Bytes: 0-8 of 8\n") != std::string::npos);
  REQUIRE(whole.text.size() >= 8);
  REQUIRE(whole.text.substr(whole.text.size() - 8) == "a\xC3\xA9 tail");

  // A slice ending inside "é" drops the half character and points at it.
  const auto head = mcp::readAttachmentForModel(*att, 0, 2, kHint);
  REQUIRE(head.text.find("Bytes: 0-1 of 8 (pass offset 1 for the next part)") !=
          std::string::npos);
  REQUIRE(head.text.substr(head.text.size() - 2) == "\na");

  // A slice starting inside "é" skips forward to the next character.
  const auto tail = mcp::readAttachmentForModel(*att, 2, 100, kHint);
  REQUIRE(tail.text.find("Bytes: 3-8 of 8\n") != std::string::npos);
  REQUIRE(tail.text.substr(tail.text.size() - 5) == " tail");

  REQUIRE_THROWS_AS(mcp::readAttachmentForModel(*att, 9, std::nullopt, kHint),
                    mcp::AttachmentToolError);
}

TEST_CASE("readAttachmentForModel inlines small images and describes binaries",
          "[McpAttachments]") {
  Env env;
  env.createDoc("notes/a.md", "public");
  const std::string png = env.attach("notes/a.md", "p.png", "\x89PNG-bytes");
  const std::string pdf = env.attach("notes/a.md", "p.pdf", "%PDF-1.7 bytes");
  const std::string badText = env.attach("notes/a.md", "bad.txt", std::string("ok\xFF\xFE", 4));

  const auto image = mcp::readAttachmentForModel(*env.find(png, true), std::nullopt,
                                                 std::nullopt, kHint);
  REQUIRE(image.imageBase64.has_value());
  REQUIRE(*image.imageBase64 == util::encodeBase64("\x89PNG-bytes"));
  REQUIRE(image.imageMimeType == "image/png");
  REQUIRE_THROWS_AS(mcp::readAttachmentForModel(*env.find(png, true), 0, std::nullopt, kHint),
                    mcp::AttachmentToolError);

  const auto binary = mcp::readAttachmentForModel(*env.find(pdf, true), std::nullopt,
                                                  std::nullopt, kHint);
  REQUIRE_FALSE(binary.imageBase64.has_value());
  REQUIRE(binary.text.find("MIME: application/pdf") != std::string::npos);
  REQUIRE(binary.text.find("HINT") != std::string::npos);
  REQUIRE(binary.text.find("%PDF") == std::string::npos);

  const auto invalid = mcp::readAttachmentForModel(*env.find(badText, true), std::nullopt,
                                                   std::nullopt, kHint);
  REQUIRE(invalid.text.find("Not valid UTF-8 text. HINT") != std::string::npos);
}

TEST_CASE("copyAttachmentToNewFile copies bytes and never replaces a file", "[McpAttachments]") {
  Env env;
  env.createDoc("notes/a.md", "public");
  const std::string bytes("%PDF\0binary", 11);
  const auto att = env.find(env.attach("notes/a.md", "p.pdf", bytes), true);
  REQUIRE(att.has_value());

  const fs::path dest = env.out("copy.pdf");
  mcp::copyAttachmentToNewFile(*att, dest.string());
  REQUIRE(readFile(dest) == bytes);

  const fs::path existing = env.out("existing.txt");
  std::ofstream(existing) << "keep me";
  REQUIRE_THROWS_AS(mcp::copyAttachmentToNewFile(*att, existing.string()),
                    mcp::AttachmentToolError);
  REQUIRE(readFile(existing) == "keep me");

  const fs::path target = env.out("target.txt");
  std::ofstream(target) << "target";
  const fs::path link = env.out("link.txt");
  fs::create_symlink(target, link);
  REQUIRE_THROWS_AS(mcp::copyAttachmentToNewFile(*att, link.string()), mcp::AttachmentToolError);
  REQUIRE(readFile(target) == "target");

  REQUIRE_THROWS_AS(mcp::copyAttachmentToNewFile(*att, "relative/copy.pdf"),
                    mcp::AttachmentToolError);
  REQUIRE_THROWS_AS(mcp::copyAttachmentToNewFile(*att, env.out("no/such/dir.pdf").string()),
                    mcp::AttachmentToolError);
}

TEST_CASE("listAttachmentsInFolder pages over visible documents", "[McpAttachments]") {
  Env env;
  env.createDoc("sources/a.md", "public");
  env.createDoc("sources/b.md", "private");
  env.createDoc("sources/c.md", "public");
  env.createDoc("notes/d.md", "public");
  env.attach("sources/a.md", "a.pdf", "a");
  env.attach("sources/b.md", "b.pdf", "b");
  env.attach("notes/d.md", "d.pdf", "d");

  const auto publicOnly = env.list("sources/", 50, 0, false);
  REQUIRE(publicOnly.documentsScanned == 2);
  REQUIRE(publicOnly.attachments.size() == 1);
  REQUIRE(publicOnly.attachments[0].documentPath == "sources/a.md");
  REQUIRE(publicOnly.attachments[0].info.relativePath == "sources/a.assets/a.pdf");
  REQUIRE_FALSE(publicOnly.nextOffset.has_value());

  const auto all = env.list("", 50, 0, true);
  REQUIRE(all.documentsScanned == 4);
  REQUIRE(all.attachments.size() == 3);

  const auto firstPage = env.list("", 2, 0, true);
  REQUIRE(firstPage.documentsScanned == 2);
  REQUIRE(firstPage.nextOffset == 2);
}

TEST_CASE("attachmentsLine lists path, type and size", "[McpAttachments]") {
  REQUIRE(mcp::attachmentsLine({}) == "Attachments: \n");
  REQUIRE(mcp::attachmentsLine({{"n/a.assets/x.pdf", "application/pdf", 3},
                                {"n/a.assets/y.png", "image/png", 4}}) ==
          "Attachments: n/a.assets/x.pdf (application/pdf, 3 bytes), "
          "n/a.assets/y.png (image/png, 4 bytes)\n");
}

TEST_CASE("listAttachmentsOf is empty for an assets folder that leads out of the vault",
          "[McpAttachments]") {
  Env env;
  env.createDoc("notes/a.md", "public");
  std::ofstream(env.out("outside.txt")) << "outside";
  fs::create_directory_symlink(env.out(""), env.vaultRoot() / "notes/a.assets");

  vault::VaultRepository repo(env.vaultRoot());
  vault::AttachmentService attachments(repo);
  REQUIRE_THROWS_AS(attachments.listForDocument("notes/a.md"), vault::PathTraversalError);
  REQUIRE(mcp::listAttachmentsOf(attachments, "notes/a.md").empty());
  REQUIRE_FALSE(env.find("notes/a.assets/outside.txt", true).has_value());
}
