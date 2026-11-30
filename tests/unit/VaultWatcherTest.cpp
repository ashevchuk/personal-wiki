#include "index/VaultWatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using wikicore::index::VaultWatcher;

namespace {

class TempVaultDir {
 public:
  TempVaultDir()
      : root_(fs::temp_directory_path() /
              fs::path("wiki-watcher-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    fs::remove_all(root_);
    fs::create_directories(root_);
  }
  ~TempVaultDir() { fs::remove_all(root_); }
  TempVaultDir(const TempVaultDir&) = delete;
  TempVaultDir& operator=(const TempVaultDir&) = delete;
  const fs::path& root() const { return root_; }

 private:
  fs::path root_;
};

// Thread-safe log of callback invocations, with a wait-for-condition
// helper — avoids flaky fixed sleeps by polling with a generous overall
// timeout instead.
class CallbackLog {
 public:
  void record(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(path);
    cv_.notify_all();
  }

  // Waits (up to `timeoutMs`) until at least `count` events for `path`
  // have been recorded. Returns the final count.
  size_t waitForCount(const std::string& path, size_t count, int timeoutMs = 3000) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
      return countLocked(path) >= count;
    });
    return countLocked(path);
  }

  size_t count(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return countLocked(path);
  }

 private:
  size_t countLocked(const std::string& path) const {
    return static_cast<size_t>(std::count(events_.begin(), events_.end(), path));
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<std::string> events_;
};

void setMode(const fs::path& path, mode_t mode) { REQUIRE(::chmod(path.c_str(), mode) == 0); }

void writeFile(const fs::path& path) {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << "text";
}

// Longer than the debounce, so any callback that was due has run.
void waitPastDebounce() { std::this_thread::sleep_for(std::chrono::milliseconds(800)); }

// Makes everything under the vault accessible again, so a failed check
// doesn't leave a folder that TempVaultDir can't delete.
class RestoreAccess {
 public:
  explicit RestoreAccess(std::vector<fs::path> paths) : paths_(std::move(paths)) {}
  ~RestoreAccess() {
    for (const auto& p : paths_) ::chmod(p.c_str(), 0700);
  }
  RestoreAccess(const RestoreAccess&) = delete;
  RestoreAccess& operator=(const RestoreAccess&) = delete;

 private:
  std::vector<fs::path> paths_;
};

}  // namespace

TEST_CASE("VaultWatcher reports a newly-created .md file", "[VaultWatcher]") {
  TempVaultDir dir;
  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  std::ofstream(dir.root() / "new.md") << "hello";

  REQUIRE(log.waitForCount("new.md", 1) >= 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher coalesces rapid successive writes to one callback",
          "[VaultWatcher]") {
  TempVaultDir dir;
  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  // Several writes within the ~300ms debounce window should collapse.
  for (int i = 0; i < 5; ++i) {
    std::ofstream(dir.root() / "burst.md") << "v" << i;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  // Wait long enough for the debounce to fire, then confirm it only fired
  // once despite 5 writes.
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  REQUIRE(log.count("burst.md") == 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher reports a file created inside a brand-new subdirectory",
          "[VaultWatcher]") {
  TempVaultDir dir;
  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  fs::create_directories(dir.root() / "notes");
  std::ofstream(dir.root() / "notes" / "sub.md") << "hi";

  REQUIRE(log.waitForCount("notes/sub.md", 1) >= 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher ignores dotdirs like .git/.trash", "[VaultWatcher]") {
  TempVaultDir dir;
  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  fs::create_directories(dir.root() / ".git");
  std::ofstream(dir.root() / ".git" / "ignored.md") << "should not be seen";
  // A real (non-dot) file too, so we have a positive signal that the
  // watcher is alive and would have reported the dotdir file if it were
  // going to.
  std::ofstream(dir.root() / "real.md") << "seen";

  REQUIRE(log.waitForCount("real.md", 1) >= 1);
  REQUIRE(log.count(".git/ignored.md") == 0);
  watcher.stop();
}

TEST_CASE("VaultWatcher reports a deleted file (caller checks existence "
          "to decide upsert vs remove)",
          "[VaultWatcher]") {
  TempVaultDir dir;
  const fs::path filePath = dir.root() / "gone.md";
  std::ofstream(filePath) << "will be deleted";

  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();
  // Let the initial watch setup settle before deleting, so this event is
  // unambiguously the delete, not a startup artifact.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  fs::remove(filePath);

  REQUIRE(log.waitForCount("gone.md", 1) >= 1);
  REQUIRE_FALSE(fs::exists(filePath));
  watcher.stop();
}

TEST_CASE("VaultWatcher stop() is idempotent and start()/stop() can be "
          "called safely without a leaked thread",
          "[VaultWatcher]") {
  TempVaultDir dir;
  VaultWatcher watcher(
      dir.root(), [](const std::string&) {}, [] {});
  watcher.start();
  watcher.stop();
  watcher.stop();  // must not hang or throw
  SUCCEED();
}

TEST_CASE("VaultWatcher picks up a new folder once it becomes readable", "[VaultWatcher]") {
  if (::geteuid() == 0) SKIP("root ignores file permissions");
  TempVaultDir dir;
  const fs::path folder = dir.root() / "notes";
  RestoreAccess restore({folder});
  CallbackLog log;
  CallbackLog warnings;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {},
      [&](const std::string&) { warnings.record("warning"); });
  watcher.start();

  REQUIRE(::mkdir(folder.c_str(), 0) == 0);
  CHECK(warnings.waitForCount("warning", 1) == 1);
  // Writable but still not readable: the retry fails without a new warning.
  setMode(folder, 0300);
  writeFile(folder / "doc.md");
  writeFile(folder / "sub" / "nested.md");
  waitPastDebounce();
  CHECK(log.count("notes/doc.md") == 0);
  CHECK(warnings.count("warning") == 1);

  setMode(folder, 0755);
  REQUIRE(log.waitForCount("notes/doc.md", 1) == 1);
  REQUIRE(log.waitForCount("notes/sub/nested.md", 1) == 1);

  writeFile(folder / "sub" / "later.md");
  REQUIRE(log.waitForCount("notes/sub/later.md", 1) == 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher picks up what is inside a folder that becomes searchable",
          "[VaultWatcher]") {
  if (::geteuid() == 0) SKIP("root ignores file permissions");
  TempVaultDir dir;
  const fs::path folder = dir.root() / "notes";
  RestoreAccess restore({folder});
  writeFile(folder / "doc.md");
  writeFile(folder / "sub" / "nested.md");
  // Readable, so it can be listed and watched, but nothing in it can be opened.
  setMode(folder, 0600);

  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  setMode(folder, 0755);
  REQUIRE(log.waitForCount("notes/doc.md", 1) == 1);
  REQUIRE(log.waitForCount("notes/sub/nested.md", 1) == 1);

  writeFile(folder / "sub" / "later.md");
  REQUIRE(log.waitForCount("notes/sub/later.md", 1) == 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher reports an unreadable document again once it becomes readable",
          "[VaultWatcher]") {
  if (::geteuid() == 0) SKIP("root ignores file permissions");
  TempVaultDir dir;
  writeFile(dir.root() / "old.md");
  setMode(dir.root() / "old.md", 0);

  CallbackLog log;
  CallbackLog warnings;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {},
      [&](const std::string&) { warnings.record("warning"); });
  watcher.start();
  CHECK(warnings.waitForCount("warning", 1) == 1);

  const fs::path created = dir.root() / "new.md";
  const mode_t oldMask = ::umask(0777);
  std::ofstream(created) << "text";
  ::umask(oldMask);
  REQUIRE(log.waitForCount("new.md", 1) == 1);
  CHECK(warnings.waitForCount("warning", 2) == 2);

  setMode(dir.root() / "old.md", 0644);
  setMode(created, 0644);
  REQUIRE(log.waitForCount("old.md", 1) == 1);
  REQUIRE(log.waitForCount("new.md", 2) == 2);

  // Readable now, so further permission changes mean nothing.
  setMode(created, 0600);
  waitPastDebounce();
  REQUIRE(log.count("new.md") == 2);
  watcher.stop();
}

TEST_CASE("VaultWatcher ignores permission changes on what it can already read",
          "[VaultWatcher]") {
  TempVaultDir dir;
  writeFile(dir.root() / "a.md");
  writeFile(dir.root() / "notes" / "b.md");

  CallbackLog log;
  CallbackLog warnings;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {},
      [&](const std::string&) { warnings.record("warning"); });
  watcher.start();

  setMode(dir.root() / "a.md", 0600);
  setMode(dir.root() / "notes", 0700);
  setMode(dir.root() / "notes" / "b.md", 0600);
  writeFile(dir.root() / "real.md");
  REQUIRE(log.waitForCount("real.md", 1) == 1);
  waitPastDebounce();
  REQUIRE(log.count("a.md") == 0);
  REQUIRE(log.count("notes/b.md") == 0);
  REQUIRE(warnings.count("warning") == 0);
  watcher.stop();
}

TEST_CASE("VaultWatcher survives a link whose target can't be accessed", "[VaultWatcher]") {
  if (::geteuid() == 0) SKIP("root ignores file permissions");
  TempVaultDir dir;
  TempVaultDir outside;
  writeFile(outside.root() / "target" / "x.md");
  fs::create_directory_symlink(outside.root() / "target", dir.root() / "link");
  RestoreAccess restore({outside.root()});
  setMode(outside.root(), 0);

  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();
  writeFile(dir.root() / "real.md");
  REQUIRE(log.waitForCount("real.md", 1) == 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher survives a change in a folder that became inaccessible",
          "[VaultWatcher]") {
  if (::geteuid() == 0) SKIP("root ignores file permissions");
  TempVaultDir dir;
  const fs::path folder = dir.root() / "notes";
  RestoreAccess restore({folder});
  writeFile(folder / "doc.md");

  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  std::ofstream open(folder / "doc.md");
  setMode(folder, 0);
  open << "changed through a file that was already open";
  open.close();
  writeFile(dir.root() / "real.md");
  REQUIRE(log.waitForCount("real.md", 1) == 1);

  setMode(folder, 0755);
  REQUIRE(log.waitForCount("notes/doc.md", 1) >= 1);
  watcher.stop();
}

TEST_CASE("VaultWatcher reports a document reached through a link by its real path",
          "[VaultWatcher]") {
  TempVaultDir dir;
  fs::create_directories(dir.root() / "notes");
  CallbackLog log;
  VaultWatcher watcher(
      dir.root(), [&](const std::string& p) { log.record(p); }, [] {});
  watcher.start();

  writeFile(dir.root() / "notes" / "doc.md");
  REQUIRE(log.waitForCount("notes/doc.md", 1) >= 1);
  const size_t before = log.count("notes/doc.md");
  // A renamed-in folder is scanned for documents, links included.
  TempVaultDir outside;
  fs::create_directories(outside.root() / "in");
  fs::create_directory_symlink(dir.root() / "notes", outside.root() / "in" / "link");
  fs::rename(outside.root() / "in", dir.root() / "in");
  REQUIRE(log.waitForCount("notes/doc.md", before + 1) == before + 1);
  REQUIRE(log.count("in/link/doc.md") == 0);
  watcher.stop();
}
