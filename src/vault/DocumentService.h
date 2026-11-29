#pragma once

#include "index/IndexUpdater.h"
#include "index/SnapshotStore.h"
#include "vault/FrontMatter.h"
#include "vault/VaultRepository.h"

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace wikicore::vault {

class DocumentNotFoundError : public std::runtime_error {
 public:
  explicit DocumentNotFoundError(const std::string& path)
      : std::runtime_error("document not found: " + path) {}
};

class DocumentAlreadyExistsError : public std::runtime_error {
 public:
  explicit DocumentAlreadyExistsError(const std::string& path)
      : std::runtime_error("document already exists: " + path) {}
};

class InvalidDocumentMoveError : public std::runtime_error {
 public:
  explicit InvalidDocumentMoveError(const std::string& reason)
      : std::runtime_error(reason) {}
};

// A create or update that would make a document a skill MCP clients are
// never served: its file name gives no valid skill name, or another skill
// document already has that name (then neither would be served).
class SkillNameUnavailableError : public std::runtime_error {
 public:
  explicit SkillNameUnavailableError(const std::string& reason) : std::runtime_error(reason) {}
};

class NotATaskError : public std::runtime_error {
 public:
  explicit NotATaskError(const std::string& path)
      : std::runtime_error("not a task (type is not \"task\"): " + path) {}
};

class InvalidTaskCompletionError : public std::runtime_error {
 public:
  explicit InvalidTaskCompletionError(const std::string& reason)
      : std::runtime_error(reason) {}
};

struct DocumentInput {
  std::string title;
  std::vector<std::string> tags;
  std::string visibility;  // "public" | "private"; anything else -> private
  std::string type;
  // nullopt keeps the existing value on update (empty on create), so the
  // many callers that never edit it cannot erase it by omission.
  std::optional<std::string> description;
  std::string body;
  std::string due;    // ISO8601 date, or empty -- see FrontMatter.h
  std::string recur;  // CalendarQueries' own DSL, or empty
  // Same keep-on-nullopt rule as `description`: a caller that knows
  // nothing about tasks must not reopen one by saving it.
  std::optional<std::string> done;
};

struct DocumentRecord {
  std::string path;
  FrontMatter frontMatter;
  std::string body;
};

// Orchestrates a document write: assemble front matter, serialize, write
// atomically through VaultRepository, then sync the SQLite FTS/tags index
// via IndexUpdater — in that order, so the index is never updated for
// content that failed to actually land on disk. Embedding inference is
// queued in the background after that FTS write (see IndexUpdater::
// upsertOne) so a Save is not held open for ARM-speed model inference.
// Front matter fields not under the
// caller's control (id, created/updated timestamps) are managed here, not
// by the caller.
class DocumentService {
 public:
  DocumentService(VaultRepository& vault, index::IndexUpdater& indexUpdater,
                   index::SnapshotStore& snapshots)
      : vault_(vault), indexUpdater_(indexUpdater), snapshots_(snapshots) {}

  // Throws DocumentAlreadyExistsError if `relativePath` is already
  // occupied, PathTraversalError if it escapes the vault. Assigns a fresh
  // UUID; created == updated == now. A path whose last segment has no
  // `.md` extension gets `.md` appended (and a case-insensitive `.MD`
  // is canonicalized to `.md`) — IndexBuilder/VaultWatcher only walk
  // `.md` files, so creating `notes/foo` without the suffix would
  // otherwise vanish from the index.
  DocumentRecord create(const std::string& relativePath, const DocumentInput& input);

  // Throws DocumentNotFoundError if `relativePath` doesn't exist yet.
  // Preserves the existing id/created timestamp; sets updated = now.
  DocumentRecord update(const std::string& relativePath, const DocumentInput& input);

  // Reads + parses one document (front matter + body). Throws
  // DocumentNotFoundError if it doesn't exist.
  DocumentRecord get(const std::string& relativePath) const;

  // Moves the document (and its co-located `<stem>.assets/` folder, if
  // any) from `oldRelativePath` to `newRelativePath`. Both paths get the
  // same ".md" suffixing as create() (forgotten extension is appended;
  // `.MD` is canonicalized to `.md`). PathGuard on both. After the
  // filesystem move: the index row is re-pathed in place (rowid kept, so
  // snapshots/history survive), inbound `[[wiki-link]]`s in other
  // documents are rewritten to the new path (label preserved), markdown
  // hrefs into the old `.assets/` folder are rewritten, and every
  // rewritten source is reindexed. Front-matter `updated` is not bumped
  // — this is a path change, not an edit.
  //
  // Throws DocumentNotFoundError if the source isn't there,
  // DocumentAlreadyExistsError if the destination is occupied,
  // InvalidDocumentMoveError if either path is empty after trimming
  // (refusing to invent a document named ".md") or when a skill would stop
  // being served (see requireSkillStaysServed), PathTraversalError if
  // either path escapes the vault. Same-path after normalization is a
  // no-op and returns the existing record.
  DocumentRecord rename(const std::string& oldRelativePath,
                        const std::string& newRelativePath);

  // Indexed documents whose body rename(oldRelativePath, newRelativePath)
  // would rewrite, by their current path (the moved document under its old
  // path). Same path normalization as rename(); empty for a same-path move.
  std::vector<std::string> documentsRewrittenByRename(const std::string& oldRelativePath,
                                                      const std::string& newRelativePath) const;

  // Moves the document to .trash/ and removes it from the index. Throws
  // DocumentNotFoundError if it doesn't exist.
  void softDelete(const std::string& relativePath);

  // Marks a `type: task` document done (see index::taskState for what
  // `done` means). One-off: `done` = `occurrence`, else today; a task that
  // is already done is left alone. Recurring: `done` moves forward to
  // `occurrence`, else to the earliest open occurrence; it never moves
  // backwards, and an exhausted series is left alone. A no-op returns the
  // document unchanged without writing. `today` (YYYY-MM-DD) defaults to
  // the server's local date. Saves through update(), so versions and the
  // index stay in step.
  //
  // Throws DocumentNotFoundError, NotATaskError, or
  // InvalidTaskCompletionError when `occurrence` is not YYYY-MM-DD.
  DocumentRecord completeTask(const std::string& relativePath,
                              const std::optional<std::string>& occurrence = std::nullopt,
                              const std::string& today = "");

 private:
  DocumentRecord writeAndIndex(const std::string& relativePath,
                                const DocumentInput& input, FrontMatter fm,
                                std::string_view existingRaw = {});

  // Throws SkillNameUnavailableError when `relativePath` becoming a skill
  // (`newType` is a skill type, `previousType` was not) would not be served.
  void requireNewSkillServed(const std::string& relativePath, const std::string& newType,
                             const std::string& previousType) const;

  // The other skill document whose file name gives `name`, if any.
  std::optional<std::string> skillNamedOtherThan(const std::string& name,
                                                 const std::string& relativePath) const;

  // Throws InvalidDocumentMoveError when moving a skill would leave it or
  // another skill unserved: a file name that gives no valid skill name, or
  // one whose name another skill document already has.
  void requireSkillStaysServed(const std::string& oldPath, const std::string& newPath) const;

  // `existingId`, or a new id when it is empty or indexed for another path
  // (documents.uuid is UNIQUE).
  std::string idToWrite(const std::string& existingId, const std::string& relativePath) const;

  VaultRepository& vault_;
  index::IndexUpdater& indexUpdater_;
  index::SnapshotStore& snapshots_;
};

}  // namespace wikicore::vault
