#include "index/VaultWatcher.h"

#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace wikicore::index {

namespace {

constexpr auto kDebounce = std::chrono::milliseconds(300);
constexpr int kPollTimeoutMs = 100;
// One directory's worth of events, generously sized (name + header) —
// re-read in a loop if a single read() doesn't drain everything pending.
constexpr size_t kEventBufSize = 64 * (sizeof(struct inotify_event) + NAME_MAX + 1);

bool isDotEntry(const fs::path& p) {
  const std::string name = p.filename().string();
  return !name.empty() && name[0] == '.';
}

constexpr uint32_t kWatchMask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM |
                                IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB;

// EACCES if `file` exists but can't be read, else 0.
int readPermissionError(const fs::path& file) {
  return access(file.c_str(), R_OK) != 0 && errno == EACCES ? EACCES : 0;
}

bool isAtOrBelow(const fs::path& path, const fs::path& ancestor) {
  return path == ancestor || path.native().starts_with(ancestor.native() + "/");
}

}  // namespace

VaultWatcher::VaultWatcher(fs::path vaultRoot, ChangeCallback onChange,
                            OverflowCallback onOverflow, WarningCallback onWarning)
    : root_(fs::canonical(std::move(vaultRoot))),
      onChange_(std::move(onChange)),
      onOverflow_(std::move(onOverflow)),
      onWarning_(std::move(onWarning)) {}

VaultWatcher::~VaultWatcher() { stop(); }

void VaultWatcher::start() {
  if (running_.exchange(true)) return;  // already running

  inotifyFd_ = inotify_init1(IN_NONBLOCK);
  if (inotifyFd_ < 0) {
    running_ = false;
    throw std::runtime_error(std::string("inotify_init1 failed: ") + std::strerror(errno));
  }
  wakeupFd_ = eventfd(0, EFD_NONBLOCK);
  if (wakeupFd_ < 0) {
    close(inotifyFd_);
    inotifyFd_ = -1;
    running_ = false;
    throw std::runtime_error(std::string("eventfd failed: ") + std::strerror(errno));
  }

  readyPromise_ = std::promise<void>();  // discard any prior (already-consumed) one
  std::future<void> ready = readyPromise_.get_future();

  thread_ = std::thread([this] { run(); });

  ready.wait();  // see the doc comment on start() for why this matters
}

void VaultWatcher::stop() {
  if (!running_.exchange(false)) return;  // wasn't running
  if (wakeupFd_ >= 0) {
    const uint64_t one = 1;
    // Best-effort wakeup: if this write fails, the poll() timeout (100ms)
    // still bounds how long stop() waits below.
    if (write(wakeupFd_, &one, sizeof(one)) < 0) { /* see comment above */
    }
  }
  if (thread_.joinable()) thread_.join();
  if (inotifyFd_ >= 0) { close(inotifyFd_); inotifyFd_ = -1; }
  if (wakeupFd_ >= 0) { close(wakeupFd_); wakeupFd_ = -1; }
  watchDirByDescriptor_.clear();
  pending_.clear();
  inaccessible_.clear();
}

void VaultWatcher::addWatchRecursive(const fs::path& dir, bool reportExisting) {
  const int wd = inotify_add_watch(inotifyFd_, dir.c_str(), kWatchMask);
  if (wd < 0) {
    // A directory can legitimately vanish between being listed by the
    // caller and us getting here (race with an external delete) --
    // that's not a program error, just skip it.
    const int error = errno;
    if (error == ENOENT || error == ENOTDIR || error == ELOOP) {
      inaccessible_.erase(dir);
    } else {
      noteInaccessible(dir, /*isDirectory=*/true, error);
    }
    return;
  }
  watchDirByDescriptor_[wd] = dir;

  std::error_code ec;
  fs::directory_iterator it(dir, ec);
  if (ec) {
    noteInaccessible(dir, /*isDirectory=*/true, ec.value());
    return;
  }
  inaccessible_.erase(dir);
  // Only the overloads that don't throw: an exception here would end the
  // process. A link whose target can't be accessed is enough to cause one.
  for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const fs::path path = it->path();
    if (isDotEntry(path)) continue;

    std::error_code typeError;
    if (it->is_directory(typeError)) {
      addWatchRecursive(path, reportExisting);
    } else if (path.extension() == ".md") {
      if (reportExisting) {
        markPending(path);
      } else if (const int error = readPermissionError(path)) {
        noteInaccessible(path, /*isDirectory=*/false, error);
      }
    }
  }
}

void VaultWatcher::noteInaccessible(const fs::path& path, bool isDirectory, int error) {
  if (!inaccessible_.emplace(path, isDirectory).second || !onWarning_) return;
  std::string message = std::string(isDirectory ? "can't watch folder " : "can't read ") +
                        path.lexically_relative(root_).generic_string() + ": " +
                        std::strerror(error);
  if (error == ENOSPC) {
    message += " (the inotify watch limit, fs.inotify.max_user_watches, is reached): raise it "
               "and restart, or changes there are only found by a restart or a reindex";
  } else {
    message += " — retrying when its permissions or owner change";
  }
  onWarning_(message);
}

void VaultWatcher::retryInaccessible(const fs::path& changed) {
  // A copy: the retries below change inaccessible_.
  std::vector<std::pair<fs::path, bool>> retries;
  for (const auto& entry : inaccessible_) {
    if (isAtOrBelow(entry.first, changed)) retries.push_back(entry);
  }
  for (const auto& [path, isDirectory] : retries) {
    if (isDirectory) {
      addWatchRecursive(path, /*reportExisting=*/true);
    } else {
      markPending(path);
    }
  }
}

void VaultWatcher::markPending(const fs::path& file) {
  // The throwing fs::relative() would end the process here.
  std::error_code ec;
  const fs::path relative = fs::relative(file, root_, ec);
  if (ec) {
    noteInaccessible(file, /*isDirectory=*/false, ec.value());
    return;
  }
  pending_[relative.generic_string()] = std::chrono::steady_clock::now();
}

void VaultWatcher::run() {
  addWatchRecursive(root_, /*reportExisting=*/false);
  readyPromise_.set_value();

  std::vector<char> buf(kEventBufSize);

  while (running_.load()) {
    struct pollfd fds[2];
    fds[0].fd = inotifyFd_;
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    fds[1].fd = wakeupFd_;
    fds[1].events = POLLIN;
    fds[1].revents = 0;

    const int rc = poll(fds, 2, kPollTimeoutMs);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;  // something's genuinely wrong with the fd; stop rather than spin
    }

    if (fds[1].revents & POLLIN) break;  // stop() signaled us

    if (fds[0].revents & POLLIN) {
      for (;;) {
        const ssize_t len = read(inotifyFd_, buf.data(), buf.size());
        if (len <= 0) break;  // EAGAIN (nothing more queued) or error -- stop draining

        size_t offset = 0;
        while (offset < static_cast<size_t>(len)) {
          const auto* ev = reinterpret_cast<const struct inotify_event*>(&buf[offset]);
          offset += sizeof(struct inotify_event) + ev->len;

          if (ev->mask & IN_Q_OVERFLOW) {
            if (onOverflow_) onOverflow_();
            continue;
          }
          if (ev->len == 0) continue;  // no name -- not a directory-entry event we care about

          const auto dirIt = watchDirByDescriptor_.find(ev->wd);
          if (dirIt == watchDirByDescriptor_.end()) continue;  // stale/removed watch
          const fs::path entryPath = dirIt->second / ev->name;

          if (ev->mask & IN_ATTRIB) {
            retryInaccessible(entryPath);
            continue;
          }

          if (ev->mask & IN_ISDIR) {
            if (ev->mask & (IN_CREATE | IN_MOVED_TO)) {
              if (!isDotEntry(entryPath)) addWatchRecursive(entryPath, /*reportExisting=*/true);
            }
            // A watched directory being removed needs no action here: the
            // kernel auto-deletes its watch, and any files that were
            // inside it already generated their own IN_DELETE events
            // (rmdir requires an empty directory).
            continue;
          }

          if (entryPath.extension() == ".md" && !isDotEntry(entryPath)) {
            markPending(entryPath);
          }
        }
      }
    }

    const auto now = std::chrono::steady_clock::now();
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (now - it->second >= kDebounce) {
        // Checked on both sides of the callback: permissions can change
        // between its read and a single check.
        const fs::path file = root_ / it->first;
        int error = readPermissionError(file);
        onChange_(it->first);
        if (error == 0) error = readPermissionError(file);
        if (error != 0) {
          noteInaccessible(file, /*isDirectory=*/false, error);
        } else {
          inaccessible_.erase(file);
        }
        it = pending_.erase(it);
      } else {
        ++it;
      }
    }
  }
}

}  // namespace wikicore::index
