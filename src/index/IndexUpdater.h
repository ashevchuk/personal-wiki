#pragma once

#include "embeddings/EmbeddingProvider.h"
#include "index/Database.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef WIKI_ENABLE_SQLITE_VEC
#include <atomic>
#include <condition_variable>
#include <thread>
#include <unordered_map>
#endif

namespace wikicore::index {

struct DocumentIndexEntry {
  std::string uuid;
  std::string path;  // vault-relative, unique
  std::string title;
  std::string docType;
  std::string visibility;  // "public" | "private"
  std::string createdAt;
  std::string updatedAt;
  std::string dueAt;  // ISO8601 date, or "" -- see FrontMatter.h's `due`
  std::string recur;  // CalendarQueries' own DSL, or "" -- see FrontMatter.h
  std::string doneAt;  // FrontMatter.h's `done`, or ""
  int64_t fileMtime = 0;
  int64_t fileSize = 0;
  std::string excerpt;
  std::vector<std::string> tags;
  std::string body;  // fed into documents_fts, not stored as its own column
};

// upsertOne was given a uuid that the index already holds for another path
// (documents.uuid is UNIQUE). Checked inside upsertOne's write transaction,
// so it also catches a row another connection wrote after the caller's own
// check; the caller picks another id and retries.
class UuidTakenError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Keeps the SQLite index in sync with one document at a time, as it's
// saved/deleted through the Web UI (DocumentService calls this after every
// write). This is deliberately NOT the full-vault rescan (that's
// IndexBuilder) — it only ever touches the one row it's told about.
class IndexUpdater {
 public:
  // provider: optional (nullptr = no embedding computed on write — matches
  // embeddings.provider="none", or a build without WIKI_ENABLE_SQLITE_VEC;
  // see docs/embeddings.md). Not owned — must outlive this IndexUpdater
  // (main.cpp constructs and owns both). A failed embed() call (network
  // error for the cloud provider, model issue for local) is caught and
  // swallowed inside upsertOne() rather than failing the whole document
  // save — see that method's own comment for why this is a deliberate,
  // documented best-effort step and not the "silent helper failure" shape
  // that's normally a bug: FTS5/tags (committed just before this runs)
  // remain the authoritative, always-succeeding search path, and a
  // missed embedding self-heals on the next `--reindex` once it's wired
  // up there.
  // minEmbeddingWords: a document whose title+body combined has FEWER
  // words than this never gets a real embed() call at all — see
  // upsertOne()'s own comment for why. Irrelevant when provider is
  // nullptr.
  explicit IndexUpdater(Database& db, embeddings::EmbeddingProvider* provider = nullptr,
                         int minEmbeddingWords = 6)
      : db_(db), provider_(provider), minEmbeddingWords_(minEmbeddingWords) {}
  ~IndexUpdater();
  IndexUpdater(const IndexUpdater&) = delete;
  IndexUpdater& operator=(const IndexUpdater&) = delete;

  // Swaps the embedding provider after construction — used by wiki-mcp
  // (mcp/McpServer.cpp) to lazily construct a real provider only on the
  // FIRST actual create_document/update_document call, rather than at
  // process startup: unlike wiki-server, wiki-mcp is spawned fresh per
  // MCP session and is documented project-wide as staying
  // fast-starting/dependency-light (see CLAUDE.md's two-binary-layout
  // entry), so a read-only session (the common case — search_documents/
  // get_document/list_tags/list_documents never touch this) shouldn't
  // pay for loading a local model or validating a cloud API key at all.
  // Not used by wiki-server, which already knows its provider (or lack
  // of one) up front and passes it straight to the constructor.
  void setProvider(embeddings::EmbeddingProvider* provider) { provider_ = provider; }

  // Inserts the row for entry.path if new, or updates it in place if the
  // path is already indexed (path is UNIQUE). Replaces the document's tag
  // set and FTS entry to match `entry` exactly. Returns the row's
  // rowid_id. The documents/FTS/tags write is a single transaction and
  // has finished before this returns. Embedding inference (multi-vector
  // chunks, slow on ARM) is queued on a background worker so a Web UI
  // Save is not held open for N×1.3–2.6s (long enough to trip nginx's
  // own 504 Gateway Time-out if run inline on a long-document save).
  // Call flushEmbeddings() only when the caller actually needs vectors
  // to exist before continuing (`--reindex`, tests).
  int64_t upsertOne(const DocumentIndexEntry& entry);

  // Blocks until every queued background embedding job has finished
  // (success or recorded failure). No-op when embeddings aren't compiled
  // in, or nothing is pending. IndexBuilder::fullRescan() calls this so
  // `--reindex` / POST /api/admin/reindex still mean "embeddings are
  // done"; ordinary document saves do not.
#ifdef WIKI_ENABLE_SQLITE_VEC
  void flushEmbeddings();
  // Shutdown: drops every queued embedding job, ignores new ones, and
  // makes flushEmbeddings() return at once. A job already running stops
  // at its next chunk boundary; finished chunks stay in
  // embedding_chunk_progress for the next start to resume from.
  void abandonPendingEmbeddings();
#else
  void flushEmbeddings() {}
  void abandonPendingEmbeddings() {}
#endif

  // Removes the row at `path` (tags/attachments/FTS entry cascade via the
  // schema's ON DELETE CASCADE / explicit FTS cleanup below). No-op if the
  // path isn't indexed.
  void removeOne(const std::string& path);

  // Updates `documents.path` in place for the row currently at `oldPath`
  // so it becomes `newPath`. Preserves `rowid_id` (and therefore
  // document_snapshots / embeddings keyed off it) — unlike removeOne +
  // insert, which would mint a new row and drop history. No-op if
  // `oldPath` isn't indexed. Does not touch FTS or document_links: the
  // caller (DocumentService::rename) rewrites bodies and upserts
  // afterward. Must not be used when `newPath` is already occupied
  // (UNIQUE on documents.path); the caller checks the vault first.
  void repathOne(const std::string& oldPath, const std::string& newPath);

  // Gives the row at `path` a fresh, non-persisted stand-in uuid so its old
  // one can be indexed for another path, keeping the row (and its history)
  // until `path` itself is re-indexed. No-op if the path isn't indexed.
  void releaseUuid(const std::string& path);

  // Every currently-indexed document path — used by IndexBuilder's stale
  // sweep to find rows whose file no longer exists on disk.
  std::vector<std::string> allIndexedPaths() const;

  // Resolves a document's uuid to its current vault-relative path — used
  // by the MCP get_document tool's "id_or_path" parameter. nullopt if
  // unknown (including: not indexed yet, e.g. a document created directly
  // on disk before any rescan).
  std::optional<std::string> findPathByUuid(const std::string& uuid) const;

  // The `documents.rowid_id` for `path`, or nullopt if it isn't indexed.
  // Public wrapper around the same lookup upsertOne already does
  // internally — used by DocumentService (to snapshot the pre-edit
  // state against the right row) and VersionRoutes (to resolve a
  // document's history without duplicating this query).
  std::optional<int64_t> rowIdForPath(const std::string& path) const;

 private:
  Database& db_;
  embeddings::EmbeddingProvider* provider_ = nullptr;
  int minEmbeddingWords_ = 6;

#ifdef WIKI_ENABLE_SQLITE_VEC
  // One worker thread per IndexUpdater, lazy-started on the first job.
  // pendingByRowId_ coalesces waiting jobs by document (latest body
  // wins). Identical (rowId, hash) is also claimed process-wide so a
  // second Save of the same text — or VaultWatcher's inotify of the
  // same write — does not start a second embed of the same bytes.
  struct EmbedJob {
    int64_t rowId = 0;
    std::string title;
    std::string body;
    std::string contentHash;
  };
  void enqueueEmbedJob(EmbedJob job);
  void dropQueuedEmbedJob(int64_t rowId);
  void ensureEmbedWorkerStartedLocked();
  void embedWorkerLoop();
  void runEmbedJob(const EmbedJob& job);
  void stopAndJoinEmbedWorker();

  std::mutex queueMutex_;
  std::condition_variable queueCv_;
  std::unordered_map<int64_t, EmbedJob> pendingByRowId_;
  bool stopWorker_ = false;
  std::atomic<bool> abandoned_{false};
  bool embedInFlight_ = false;
  bool workerStarted_ = false;
  std::thread embedWorker_;
#endif

  // Guards EVERY BEGIN IMMEDIATE...COMMIT/ROLLBACK sequence this class
  // (and its embedding step) runs against `db_` — documents/tags/FTS in
  // upsertOne/removeOne/repathOne, AND EmbeddingIndexer::ensureTable/upsertOne/
  // recordEmbeddingSuccess/recordEmbeddingFailure's own transactions.
  // `db_` is a single sqlite3* connection shared by reference across
  // every Drogon request-handling thread (see main.cpp — the SAME
  // reasoning that already gave VaultWatcher its own separate connection,
  // documented right there: "two threads racing a BEGIN on the SAME
  // connection handle is a 'cannot start a transaction within a
  // transaction' error, not a safely-serialized one"). SQLite's own
  // serialized threading mode makes each INDIVIDUAL C API call thread-
  // safe, but does NOT make a multi-statement application-level
  // transaction atomic against another thread's calls interleaving on
  // that same connection between BEGIN and COMMIT —
  // tests/integration/stress_concurrency.py's same-document-path check
  // reproduces this under concurrent writes as a 500
  // ({"error":"statement failed: not an error"} — SQLite's error text at
  // the point our code reads it, already stomped by another thread's
  // subsequent call on the shared connection).
  //
  // An EARLIER version of this class used a SEPARATE embeddingMutex_ for
  // the embedding step's own transactions, reasoning that provider_->
  // embed() (slow — a network call for the cloud provider, real
  // inference for local) shouldn't hold the SAME lock other threads'
  // document/FTS saves need. That reasoning about embed() itself was
  // right (see upsertOne()'s own comment — it still runs fully unlocked),
  // but having TWO INDEPENDENT mutexes each individually guard their own
  // BEGIN/COMMIT against the SAME underlying connection was a real,
  // separate bug: neither mutex has any idea about the other, so a
  // thread doing a document/FTS transaction (holding only mutex_) and
  // another thread doing EmbeddingIndexer::ensureTable()'s own BEGIN
  // (holding only the old embeddingMutex_) could still race a BEGIN on
  // this same connection from two threads at once — reproduced live by
  // tests/integration/stress_embeddings_concurrency.py as the exact same
  // "cannot start a transaction within a transaction" error, just via a
  // different pair of call sites than the one the comment above already
  // documents. Fixed by consolidating onto this ONE mutex_ for every
  // BEGIN/COMMIT sequence, embedding-related or not — only embed() ITSELF
  // stays outside it. read-only queries (allIndexedPaths, rowIdForPath,
  // findPathByUuid) stay unguarded: each is a single prepare/step/destroy,
  // not a multi-statement transaction, so there's no BEGIN/COMMIT window
  // for another thread to land inside.
  std::mutex mutex_;
};

}  // namespace wikicore::index
