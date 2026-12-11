// wiki-server — HTTP entrypoint (Drogon).

#include "auth/AdminAccount.h"
#include "auth/AuthFilter.h"
#include "auth/AuthServices.h"
#include "auth/CsrfFilter.h"
#include "auth/PasswordHasher.h"
#include "auth/McpDownloadTickets.h"
#include "auth/McpRemoteConfig.h"
#include "auth/RateLimiter.h"
#include "auth/SessionStore.h"
#include "config/AppConfig.h"
#include "controllers/AdminRoutes.h"
#include "controllers/AgentRoutes.h"
#include "controllers/AuthRoutes.h"
#include "controllers/DocumentRoutes.h"
#include "controllers/FolderRoutes.h"
#include "controllers/NavRoutes.h"
#include "controllers/PageRoutes.h"
#include "controllers/QueryRoutes.h"
#include "controllers/GraphRoutes.h"
#include "controllers/CalendarRoutes.h"
#include "controllers/SearchRoutes.h"
#include "controllers/RemoteAgentRoutes.h"
#include "controllers/RemoteMcpRoutes.h"
#include "controllers/VersionRoutes.h"
#include "core/wikicore.h"
#include "embeddings/EmbeddingProviderFactory.h"
#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/IndexBuilder.h"
#include "index/IndexUpdater.h"
#include "index/NavQueries.h"
#include "index/QueryBlocks.h"
#include "index/GraphQueries.h"
#include "index/CalendarQueries.h"
#include "index/AgentChatStore.h"
#include "index/McpAuditLog.h"
#include "index/SnapshotStore.h"
#include "index/VaultWatcher.h"
#include "llm/AgentRuntime.h"
#include "llm/CloudChatClient.h"
#include "server/CertWatcher.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"
#include "vault/FolderService.h"
#include "vault/McpUploadStaging.h"
#include "vault/SkillCatalog.h"
#include "vault/VaultRepository.h"

#include <drogon/drogon.h>
#include <termios.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace {

// Reads a line from stdin with terminal echo disabled — standard practice
// for CLI password prompts, avoiding a shoulder-surfed/scrollback-logged
// plaintext password.
std::string readPasswordFromTerminal(const std::string& prompt) {
  std::cout << prompt << std::flush;

  termios oldTermios{};
  const bool isTty = ::isatty(STDIN_FILENO);
  if (isTty) {
    tcgetattr(STDIN_FILENO, &oldTermios);
    termios noEcho = oldTermios;
    noEcho.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &noEcho);
  }

  std::string password;
  std::getline(std::cin, password);

  if (isTty) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldTermios);
    std::cout << std::endl;
  }
  return password;
}

// `wiki-server --create-admin`: writes/overwrites the single admin row and
// exits, without starting the HTTP server. Run this once after a fresh
// install (or to reset a forgotten password), then start the server
// normally.
int runCreateAdmin(wikicore::index::Database& db) {
  std::cout << "Username: " << std::flush;
  std::string username;
  std::getline(std::cin, username);
  if (username.empty()) {
    std::cerr << "username must not be empty\n";
    return 1;
  }

  const std::string password = readPasswordFromTerminal("Password: ");
  const std::string confirm = readPasswordFromTerminal("Confirm password: ");
  if (password != confirm) {
    std::cerr << "passwords did not match\n";
    return 1;
  }
  if (const std::string problem = wikicore::auth::newPasswordProblem(password);
      !problem.empty()) {
    std::cerr << problem << "\n";
    return 1;
  }

  const std::string encodedHash = wikicore::auth::PasswordHasher::hash(password);
  wikicore::auth::AdminAccount(db).createOrReplace(username, encodedHash);
  std::cout << "Admin account '" << username << "' created/updated.\n";
  return 0;
}

// `wiki-server --reindex`: full vault rescan without starting the HTTP
// server — recovery path for a deleted/corrupted index db, or documents
// added/edited outside the app (external editor, git pull, ...).
int runReindex(const wikicore::config::AppConfig& cfg, wikicore::index::Database& db,
               wikicore::embeddings::EmbeddingProvider* embeddingProvider) {
  std::filesystem::create_directories(cfg.vaultPath);
  wikicore::vault::VaultRepository vault(cfg.vaultPath);
  wikicore::index::IndexUpdater indexUpdater(db, embeddingProvider,
                                              cfg.embeddingsMinContentWords);
  wikicore::index::IndexBuilder builder(vault, indexUpdater);

  try {
    const wikicore::index::RescanStats stats = builder.fullRescan();
    std::cout << "Reindexed " << stats.documentsIndexed << " document(s), removed "
              << stats.staleRowsRemoved << " stale row(s).\n";
  } catch (const std::exception& e) {
    std::cerr << "Reindex failed: " << e.what() << "\n";
    return 1;
  }
  return 0;
}

}  // namespace

// The logger always writes warnings, whatever the level, so "error" is the
// same as "warn".
static void applyLogLevel(const std::string& level) {
  static const std::map<std::string, trantor::Logger::LogLevel> kLevels = {
      {"trace", trantor::Logger::kTrace}, {"debug", trantor::Logger::kDebug},
      {"info", trantor::Logger::kInfo},   {"warn", trantor::Logger::kWarn},
      {"error", trantor::Logger::kError},
  };
  const auto it = kLevels.find(level);
  if (it != kLevels.end()) {
    trantor::Logger::setLogLevel(it->second);
    return;
  }
  trantor::Logger::setLogLevel(trantor::Logger::kInfo);
  LOG_WARN << "unknown [log] level \"" << level
           << "\", using \"info\" (trace, debug, info, warn or error)";
}

static int runWikiServer(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--version") {
    std::cout << wikicore::versionString() << "\n";
    return 0;
  }

  LOG_INFO << "starting, " << wikicore::versionString();

  const std::string configPath =
      std::filesystem::exists("config.toml") ? "config.toml" : "config.example.toml";
  const wikicore::config::AppConfig cfg = wikicore::config::AppConfig::load(configPath);
  applyLogLevel(cfg.logLevel);

  wikicore::index::Database db(cfg.dbPath);
  // migrate + integrity_check; a torn file from an SBC power-loss is
  // quarantined and rebuilt, copying the admin account / remote-MCP
  // token across when those pages are still readable so nobody has to
  // run --create-admin just because the index cache was damaged.
  const wikicore::index::RecoverResult recovered = db.ensureUsable();
  if (recovered.rebuilt) {
    LOG_WARN << "index db was corrupt (" << (recovered.notes.empty() ? "unknown" : recovered.notes.front())
             << "); quarantined to " << recovered.quarantined.string()
             << "; admin restored=" << (recovered.adminRestored ? "yes" : "no")
             << " mcp restored=" << (recovered.mcpRestored ? "yes" : "no");
    for (std::size_t i = 1; i < recovered.notes.size(); ++i) {
      LOG_WARN << recovered.notes[i];
    }
    if (!recovered.adminRestored) {
      LOG_WARN << "admin account could not be recovered from the damaged db; "
                  "run wiki-server --create-admin";
    }
  }

  if (argc > 1 && std::string(argv[1]) == "--create-admin") {
    return runCreateAdmin(db);
  }

  // Constructed once, after --create-admin's early return (that path has
  // no reason to pay for loading a local model or validating a cloud API
  // key just to set a password) but before --reindex (which, like the
  // normal server run below, DOES need it — --reindex is exactly the
  // recovery path that should recompute embeddings for every document,
  // not skip them). A misconfigured embeddings.provider fails the whole
  // startup here with a clear error rather than silently running with
  // search quietly missing its semantic half — see
  // EmbeddingProviderFactory's own "fail loudly" contract,
  // docs/embeddings.md.
  std::unique_ptr<wikicore::embeddings::EmbeddingProvider> embeddingProvider;
  try {
    embeddingProvider = wikicore::embeddings::createEmbeddingProvider(cfg);
  } catch (const std::exception& e) {
    LOG_ERROR << "failed to initialize embeddings.provider = \"" << cfg.embeddingsProvider
              << "\": " << e.what();
    return 1;
  }

  // createEmbeddingProvider() always returns a real, non-null
  // NullEmbeddingProvider for provider="none" rather than nullptr — "none"
  // is meant to stay a valid, always-buildable choice on its own (see
  // NullEmbeddingProvider.h). But every consumer below (IndexUpdater,
  // FtsSearch) treats a raw nullptr as ITS OWN "no provider configured"
  // signal (see their own header comments) — handing them a live
  // NullEmbeddingProvider* instead would make every document save actually
  // attempt embed() (which always throws by design), silently poisoning
  // document_embedding_state with a permanent failure row for every
  // document on any WIKI_ENABLE_SQLITE_VEC build left at its default
  // provider="none", not just the ones that genuinely failed. Bridge the
  // two conventions exactly once, here — every call site below uses this,
  // never embeddingProvider.get() directly.
  wikicore::embeddings::EmbeddingProvider* activeEmbeddingProvider =
      embeddingProvider->modelIdentifier() == "none" ? nullptr : embeddingProvider.get();

  if (argc > 1 && std::string(argv[1]) == "--reindex") {
    return runReindex(cfg, db, activeEmbeddingProvider);
  }

  std::filesystem::create_directories(cfg.vaultPath);

  wikicore::auth::AdminAccount admin(db);
  wikicore::auth::SessionStore sessions(db);
  wikicore::auth::RateLimiter rateLimiter;
  wikicore::auth::AuthServices::init(sessions, rateLimiter, admin);

  // Remote MCP transport settings (McpRemoteConfig.h) + its OWN,
  // separate RateLimiter instance -- deliberately not sharing state with
  // /login's limiter above. A flood of bad bearer-token attempts and a
  // flood of bad passwords are different attackers hitting different
  // surfaces; conflating them would let one drain the other's lockout
  // budget for no reason.
  wikicore::auth::McpRemoteConfig remoteMcpConfig(db);
  wikicore::auth::RateLimiter remoteMcpRateLimiter;

  if (!admin.find()) {
    LOG_WARN << "no admin account configured yet — run "
                "'wiki-server --create-admin' to set one up";
  }

  wikicore::vault::VaultRepository vault(cfg.vaultPath);
  wikicore::index::IndexUpdater indexUpdater(db, activeEmbeddingProvider,
                                              cfg.embeddingsMinContentWords);
  wikicore::index::SnapshotStore snapshotStore(db);
  wikicore::vault::DocumentService documentService(vault, indexUpdater, snapshotStore);
  // config.toml's [attachments] table REPLACES the built-in defaults
  // entirely when present (see AppConfig::attachmentMimeTypes' comment);
  // empty (the common case — nothing in config.toml) falls back to
  // AttachmentService's own defaults rather than main.cpp duplicating
  // that list a second time.
  wikicore::vault::AttachmentService attachmentService(
      vault,
      cfg.attachmentMimeTypes.empty() ? wikicore::vault::AttachmentService::defaultMimeTypes()
                                       : cfg.attachmentMimeTypes,
      cfg.attachmentInlineSafeExtensions.empty()
          ? wikicore::vault::AttachmentService::defaultInlineSafeExtensions()
          : cfg.attachmentInlineSafeExtensions);
  wikicore::vault::McpUploadStaging mcpUploadStaging(vault);
  wikicore::auth::McpDownloadTickets mcpDownloadTickets;
  wikicore::index::IndexBuilder indexBuilder(vault, indexUpdater);
  wikicore::vault::FolderService folderService(vault, indexUpdater, indexBuilder);
  wikicore::index::FtsSearch ftsSearch(db, activeEmbeddingProvider, cfg.embeddingsMaxDistance,
                                        cfg.embeddingsSemanticTopK);
  wikicore::index::NavQueries navQueries(db);
  wikicore::index::QueryBlocks queryBlocks(db, ftsSearch);
  wikicore::index::GraphQueries graphQueries(db);
  const wikicore::vault::SkillCatalog skillCatalog(db, documentService, attachmentService, vault);
  wikicore::index::CalendarQueries calendarQueries(db);
  // Read-only from wiki-server's side — write_access is a wiki-mcp-only
  // concept (see McpServer.cpp); this exists here purely to back the
  // admin-facing GET /api/admin/mcp-audit-log route, reading rows a
  // SEPARATE wiki-mcp process wrote through its own connection to the
  // same db file (WAL mode, same coordination VaultWatcher's own
  // separate connection already relies on).
  wikicore::index::McpAuditLog mcpAuditLog(db);
  wikicore::index::AgentChatStore agentChatStore(db);

  // Draft agent: wiki-server is the OpenAI-style HTTP *client*.
  // Claude/OpenAI never speak MCP — tools in the chat request are
  // executed here against FtsSearch/DocumentService. provider="none"
  // (default) skips construction; a misconfigured "cloud" fails startup
  // the same way embeddings.provider does, rather than serving a Draft
  // button that 500s on first use.
  std::unique_ptr<wikicore::llm::CloudChatClient> chatClient;
  // A SECOND, independent client for POST /mcp/agent (RemoteAgentRoutes.cpp)
  // — same [llm] config, but never the same instance as chatClient above:
  // CloudChatClient::complete()'s cancel bookkeeping (activeClient_/
  // stopRequested_) is per-instance, shared mutable state that two
  // unrelated callers (the in-app Draft/Chat agent vs. a remote bearer-
  // token caller) driving concurrently would race on.
  std::unique_ptr<wikicore::llm::CloudChatClient> remoteAgentChatClient;
  if (cfg.llmProvider.empty() || cfg.llmProvider == "none") {
    // leave both null — AgentRuntime::enabled() is false, and
    // registerRemoteAgentRoutes() answers 503 instead of running the loop
  } else if (cfg.llmProvider == "cloud") {
    try {
      auto chatOptions = [&](const std::string& logPrefix) {
        wikicore::llm::CloudChatOptions options;
        options.apiKeyEnv = cfg.llmApiKeyEnv;
        options.apiBase = cfg.llmApiBase;
        options.model = cfg.llmModel;
        options.api = cfg.llmApi;
        options.reasoningEffort = cfg.llmReasoningEffort;
        options.userAgent = cfg.llmUserAgent;
        options.log = [logPrefix](wikicore::llm::ChatLogLevel level, const std::string& message) {
          if (level == wikicore::llm::ChatLogLevel::Warning) {
            LOG_WARN << logPrefix << message;
          } else {
            LOG_INFO << logPrefix << message;
          }
        };
        return options;
      };
      chatClient = std::make_unique<wikicore::llm::CloudChatClient>(chatOptions(""));
      remoteAgentChatClient =
          std::make_unique<wikicore::llm::CloudChatClient>(chatOptions("/mcp/agent: "));
    } catch (const std::exception& e) {
      LOG_ERROR << "failed to initialize llm.provider = \"cloud\": " << e.what();
      return 1;
    }
  } else {
    LOG_ERROR << "unknown llm.provider value: \"" << cfg.llmProvider
              << "\" (expected \"none\" or \"cloud\")";
    return 1;
  }
  wikicore::llm::AgentRuntime agentRuntime(ftsSearch, documentService, navQueries,
                                            indexUpdater, &mcpAuditLog, chatClient.get(),
                                            cfg.llmSystemPrompt, cfg.llmChatSystemPrompt,
                                            &agentChatStore, &queryBlocks, &snapshotStore,
                                            &calendarQueries, &graphQueries);

  // The db is a disposable cache, never assumed correct on faith — rescan
  // unconditionally at every startup so the index reflects whatever's
  // actually on disk (including edits made outside the app since the last
  // run). Cheap at personal-wiki scale for FTS/tags alone; `--reindex` /
  // POST /api/admin/reindex exist for re-running this without a restart
  // (both stay fully SYNCHRONOUS — a caller that explicitly asked to
  // reindex wants to know when it's actually done, unlike this one-time
  // startup pass).
  //
  // Runs in the BACKGROUND, not blocking app().run() below, specifically
  // because of the embedding step: content-hash skip-if-unchanged
  // (docs/embeddings.md) already makes a normal restart with no real
  // changes fast (measured: 20 unchanged documents, 3.1s cold vs 0.2s
  // warm, zero embed() calls on the warm path) — but the FIRST-ever
  // enable of embeddings on an existing vault, a model swap (clears
  // every document's tracked state), or a bulk import while the server
  // was down all still mean every document's embedding is genuinely
  // due, and that's real per-document model inference with nothing to
  // skip. On the actual ARM production target that's measured in tens
  // of seconds, not milliseconds — blocking every route registration
  // and the HTTP listener behind it turns a routine embeddings rollout
  // into a real nginx 502 window for anyone hitting the site meanwhile.
  // Safe to run concurrently with HTTP request handlers already sharing
  // `indexUpdater`/`db`: IndexUpdater::mutex_ (see that member's own
  // comment on why a formerly-separate embedding mutex was a real,
  // found-live bug) already serializes every BEGIN/COMMIT this class
  // runs against this connection, regardless of which thread calls it —
  // a document saved over HTTP while this rescan is still mid-vault
  // just gets indexed immediately by that save, same as VaultWatcher's
  // existing incremental behavior; the rescan either confirms the same
  // row again when it gets there or never touches it if the file didn't
  // exist yet when the rescan started walking the vault. FTS/search
  // results are correspondingly incremental during this window — visibly
  // filling in as the rescan progresses — rather than the site being
  // entirely unreachable until it finishes, which is strictly better,
  // not a new kind of incompleteness.
  // Shared with AdminRoutes.cpp's GET /api/admin/reindex-status (below) and
  // reused for the synchronous --reindex/POST /api/admin/reindex paths too
  // — one tracker answers "is a rescan running right now, and how far did
  // it get" regardless of which of the three ways triggered it. See
  // RescanProgress.h's own comment on why this needs no mutex.
  wikicore::index::RescanProgress rescanProgress;
  std::thread startupRescanThread([&indexBuilder, &rescanProgress] {
    // An exception escaping this thread would std::terminate the server.
    try {
      const wikicore::index::RescanStats stats = indexBuilder.fullRescan(&rescanProgress);
      LOG_INFO << "startup reindex: " << stats.documentsIndexed << " document(s), "
               << stats.staleRowsRemoved << " stale row(s) removed";
    } catch (const std::exception& e) {
      LOG_ERROR << "startup reindex failed: " << e.what()
                << " — serving the existing index; run a reindex to bring it up to date";
    }
  });

  // VaultWatcher runs on its own background thread and gets its OWN
  // sqlite3 connection to the same db file, rather than sharing `db` with
  // Drogon's request-handling threads: IndexUpdater's upsertOne/removeOne
  // each wrap a BEGIN IMMEDIATE...COMMIT, and two threads racing a
  // BEGIN on the SAME connection handle is a "cannot start a transaction
  // within a transaction" error, not a safely-serialized one — a single
  // sqlite3* handle being thread-safe (WAL mode, busy_timeout already set
  // in Database::Database) means concurrent *connections* to the same
  // file coordinate correctly; it does not mean one connection tolerates
  // concurrent callers each assuming they own its transaction state.
  wikicore::index::Database watcherDb(cfg.dbPath);
  // Same embeddingProvider instance as the main indexUpdater above —
  // this IndexUpdater's own mutex_ member coordinates its EmbeddingIndexer
  // calls (same one guarding its document/FTS transactions — see that
  // member's own comment for why a separate embedding mutex is wrong)
  // against ITS OWN connection (watcherDb), the identical
  // pattern already relied on for documents/FTS: distinct
  // sqlite3* connections to the same WAL-mode file coordinate correctly
  // at the file level (see the comment block above); a mutex only ever
  // needed to guard multiple callers sharing ONE connection, which this
  // one has to itself. Without this, a document changed by an external
  // editor/git pull would stay findable via FTS but never gain a
  // semantic embedding until the next --reindex.
  wikicore::index::IndexUpdater watcherIndexUpdater(watcherDb, activeEmbeddingProvider,
                                                     cfg.embeddingsMinContentWords);
  wikicore::index::IndexBuilder watcherIndexBuilder(vault, watcherIndexUpdater);
  wikicore::index::VaultWatcher vaultWatcher(
      cfg.vaultPath,
      // An exception escaping these callbacks would end the watcher thread
      // and with it the whole process (std::terminate).
      [&watcherIndexBuilder, &watcherIndexUpdater](const std::string& relativePath) {
        try {
          if (!watcherIndexBuilder.reindexOneFile(relativePath)) {
            watcherIndexUpdater.removeOne(relativePath);
          }
        } catch (const std::exception& e) {
          LOG_ERROR << "failed to update the index for " << relativePath << ": " << e.what()
                    << " — it catches up on the file's next change, a restart, or a reindex";
        }
      },
      [&watcherIndexBuilder]() {
        LOG_WARN << "inotify event queue overflowed — falling back to a full rescan";
        try {
          watcherIndexBuilder.fullRescan();
        } catch (const std::exception& e) {
          LOG_ERROR << "full rescan after inotify overflow failed: " << e.what()
                    << " — run a reindex to bring the index up to date";
        }
      },
      [](const std::string& message) { LOG_WARN << "vault watcher: " << message; });
  vaultWatcher.start();

  // Mirrors vaultWatcher just above: a stack-local object, started
  // before app().run() is reached, stopped implicitly by its destructor
  // during main()'s stack unwind after run() returns. Only constructed
  // when standalone TLS is actually enabled.
  std::optional<wikicore::server::CertWatcher> certWatcher;
  if (cfg.tls.enabled) {
    // Fail loudly at startup rather than handing addListener a cert that
    // won't load, or later crashing the event loop on the first reload
    // attempt (see CertWatcher.h's own comment on why that path is
    // unrecoverable once reloadSSLFiles() is actually called).
    if (!wikicore::server::CertWatcher::filesLookValid(cfg.tls.certFile, cfg.tls.keyFile)) {
      throw std::runtime_error(
          "tls.enabled = true but cert_file/key_file failed to load/parse as "
          "valid PEM — refusing to start");
    }
    certWatcher.emplace(cfg.tls.certFile, cfg.tls.keyFile, [] {
      LOG_INFO << "cert/key re-validated — reloading TLS listener(s)";
      drogon::app().reloadSSLFiles();
    });
    certWatcher->start();
  }

  // Force these classes' DrObject<T> static registrar to actually
  // instantiate. It's a namespace-scope static (DrObject<T>::alloc_) whose
  // constructor registers the class by name in DrClassMap — but being a
  // static data member of a class *template*, the compiler only emits it
  // if something ODR-uses it. Nothing else in this program ever
  // constructs or names AuthFilter/CsrfFilter directly (they're only ever
  // referenced by string in registerHandler's constraints below), so
  // without these lines the linker drops them silently and every route
  // that lists them fails at startup with "middleware ... not found" (a
  // log line, not a build error). See drogonframework/drogon#1268 and
  // docs/architecture.md.
  (void)wikicore::auth::AuthFilter::classTypeName();
  (void)wikicore::auth::CsrfFilter::classTypeName();

  // static/ is the ONLY thing served as static files — never the project
  // root, which would also expose config.toml/source/etc. over HTTP.
  drogon::app().setDocumentRoot("static");
  // Applies to every route, authenticated or not: the body is received
  // and spooled to disk before any handler or filter runs, so this is the
  // only bound an anonymous caller is held to. It is also the effective
  // attachment size limit over HTTP. A reverse proxy in front still needs
  // its own client_max_body_size raised to match (nginx defaults to 1m).
  drogon::app().setClientMaxBodySize(static_cast<size_t>(100) * 1024u * 1024u);

  // Don't advertise the exact framework+version in every response —
  // `Server: drogon/1.9.13` by default, no reason to hand a would-be
  // attacker a free CVE-lookup hint for zero benefit to a real client.
  drogon::app().enableServerHeader(false);

  // Defense-in-depth response headers on EVERY response, including
  // static files (registerPreSendingAdvice, not PostHandlingAdvice,
  // specifically because Drogon's own docs note static responses only
  // go through the former) — md4c's MD_FLAG_NOHTMLBLOCKS/SPANS is the
  // PRIMARY defense against any markdown-body-originated script
  // injection (see docs/architecture.md), these are the backstop for
  // if that primary defense is ever found to have a gap, not a
  // replacement for it.
  //
  // CSP is real but deliberately not maximally strict: shell.html has
  // TWO inline <script> blocks (the base_path/theme config injection
  // PageRoutes.cpp writes, and the anti-FOUC theme-bootstrap script
  // right after it) that a nonce/hash-based script-src would need to
  // track through every PageRoutes.cpp edit — 'unsafe-inline' on
  // script-src is a known, accepted relaxation here, not an oversight.
  // worker-src 'self' is spelled out (rather than relying on the CSP3
  // fallback through script-src) because graph-layout.js runs as a
  // dedicated Worker; a missing worker-src on a pickier engine would
  // silently fall back to main-thread layout, not a loud CSP error.
  // Everything else stays strict: no remote script/object loading, no
  // framing of this app by anyone, YouTube embeds (the one legitimate
  // cross-origin iframe this app ever renders) are the only external
  // frame-src exception, images stay open to any https:/data: URL since
  // markdown bodies can legitimately link to any external image.
  // frame-src also needs 'self': ```circuit fenced blocks
  // (util/MarkdownRenderer.cpp's substituteCircuitBlocks) render as a
  // SAME-origin iframe into the vendored static/js/circuitjs1/ app.
  // Without it, the browser silently refuses to even issue the request
  // for that iframe's own src (no network entry at all, not a
  // 403/404 — CSP blocks a disallowed frame before any request is
  // dispatched), rendering as Chrome's generic broken-frame icon with
  // zero console error pointing at CSP as the cause.
  //
  // style-src/font-src need no external allowlist at all: all frontend
  // fonts, including green.css's 'Ubuntu Sans Mono' (the shipped default
  // theme), are vendored locally (static/fonts/ubuntu-sans-mono/, see
  // its own VENDORED.md) — same reasoning as every other frontend bundle
  // in this app (Toast UI Editor, mermaid, Prism, circuitjs1): zero
  // network access beyond vcpkg, and no visitor IP handed to a third
  // party on page load.
  static const std::string kCsp =
      "default-src 'self'; "
      "script-src 'self' 'unsafe-inline'; "
      "worker-src 'self'; "
      "style-src 'self' 'unsafe-inline'; "
      "font-src 'self'; "
      "img-src 'self' https: data:; "
      "frame-src 'self' https://www.youtube.com; "
      "object-src 'none'; "
      "base-uri 'self'; "
      "form-action 'self'; "
      "frame-ancestors 'none'";
  // frame-ancestors is enforced by the response being framed, not the
  // page doing the framing -- registerPreSendingAdvice is global, so
  // without this exception the vendored circuitjs1 app (static/js/
  // circuitjs1/, served under this same CSP like every other response)
  // would carry `frame-ancestors 'none'` on itself and refuse to be
  // framed by this app's own document-view iframe, even with frame-src
  // 'self' already allowing the embed from the parent's side. Found live
  // once the circuit-embed iframe tried to actually load inside the real
  // app (a plain static server with no CSP at all never exposed this,
  // see static/js/circuitjs1/VENDORED.md): `frame-ancestors 'self'`
  // instead of 'none' for exactly this one static subtree, nothing else.
  static const std::string kCspCircuitEmbed =
      "default-src 'self'; "
      "script-src 'self' 'unsafe-inline'; "
      "worker-src 'self'; "
      "style-src 'self' 'unsafe-inline'; "
      "font-src 'self'; "
      "img-src 'self' data:; "
      "object-src 'none'; "
      "base-uri 'self'; "
      "form-action 'self'; "
      "frame-ancestors 'self'";
  drogon::app().registerPreSendingAdvice(
      [](const drogon::HttpRequestPtr& req, const drogon::HttpResponsePtr& resp) {
        const bool isCircuitEmbed = req->path().rfind("/js/circuitjs1/", 0) == 0;
        resp->addHeader("Content-Security-Policy",
                         isCircuitEmbed ? kCspCircuitEmbed : kCsp);
        resp->addHeader("X-Content-Type-Options", "nosniff");
        // Redundant with frame-ancestors above in any modern browser, but
        // X-Frame-Options is what the handful of older clients that don't
        // parse CSP's frame-ancestors still honor -- costs nothing to set
        // both, and needs the identical same-origin relaxation for the
        // same reason as kCspCircuitEmbed above.
        resp->addHeader("X-Frame-Options", isCircuitEmbed ? "SAMEORIGIN" : "DENY");
        resp->addHeader("Referrer-Policy", "strict-origin-when-cross-origin");
        // Behind nginx this would be the proxy's job; in standalone TLS
        // mode (cfg.tls.enabled) there's no proxy left to add it, so the
        // app adds it itself whenever the connection is actually secure
        // — correct automatically regardless of how TLS got there.
        if (req->isOnSecureConnection()) {
          resp->addHeader("Strict-Transport-Security",
                           "max-age=31536000; includeSubDomains");
        }
      });

  // registerPageRoutes() also builds and caches the rendered shell body
  // (base_path injection included, see PageRoutes.cpp) that BOTH its own
  // routes AND the setDefaultHandler right below reuse via shellResponse()
  // — called here, ahead of setDefaultHandler, so that cache is populated
  // before anything could possibly request it.
  wikicore::controllers::registerPageRoutes(drogon::app(), cfg);

  // A path that matches NEITHER a registered route NOR a real static
  // file (e.g. a typo'd URL, or a malformed [[wiki-link]] href) must not
  // fall through to Drogon's own bare default 404 page: that stock error
  // page's BODY names "drogon/1.9.13" too, not just the Server header
  // enableServerHeader(false) above suppresses. Serving the exact same shell body
  // every registered page route gets (shellResponse(), NOT a fresh
  // newFileResponse() — this is the one case base_path injection actually
  // matters for, see AppConfig.h), with a real 404 STATUS CODE preserved
  // (so curl/search engines/anything automated still sees a genuine 404,
  // only the HTML body differs), means router.js's own client-side
  // fallback renders instead — the exact same "nothing here" experience as
  // any other not-found case in this app, and nothing Drogon-specific ever
  // reaches the client.
  drogon::app().setDefaultHandler(
      [](const drogon::HttpRequestPtr&,
         std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto resp = wikicore::controllers::shellResponse();
        resp->setStatusCode(drogon::k404NotFound);
        callback(resp);
      });

  // Drogon buffers large multipart request bodies to disk under its own
  // upload path (default: "./uploads" relative to CWD) BEFORE any handler
  // sees them — independent of AttachmentService's own storage. Left at
  // its default, this collides with the deployed systemd unit's hardening
  // (`ProtectSystem=strict` + `ReadWritePaths=/opt/wiki/vault_data` only):
  // a spray of "Read-only file system" errors at startup, harmless for
  // small JSON requests but fatal for actual file uploads (see
  // docs/sbc-deployment.md). Point it at a dot-prefixed directory INSIDE the vault (like
  // `.trash`), so it's covered by the SAME ReadWritePaths=/opt/wiki/vault_data
  // entry the systemd unit already grants, and IndexBuilder's existing
  // "skip .git/.trash/anything-dot entirely" rule (see IndexBuilder.cpp)
  // keeps these transient buffer files from ever being seen as documents
  // by fullRescan or VaultWatcher. MUST be absolute: Drogon resolves a
  // relative setUploadPath() against its document root ("static/"), not
  // the process CWD — a relative path here silently lands under
  // static/./vault_data/... instead, which still hits
  // ProtectSystem=strict on a real deployment.
  {
    const auto uploadPath =
        std::filesystem::absolute(std::filesystem::path(cfg.vaultPath) / ".uploads-tmp");
    std::filesystem::create_directories(uploadPath);
    drogon::app().setUploadPath(uploadPath.string());
  }

  drogon::app().registerHandler(
      "/healthz",
      [](const drogon::HttpRequestPtr&,
         std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto resp = drogon::HttpResponse::newHttpResponse();
        resp->setBody("ok\n");
        resp->setContentTypeCode(drogon::CT_TEXT_PLAIN);
        callback(resp);
      },
      {drogon::Get});

  wikicore::controllers::registerAuthRoutes(drogon::app(), agentRuntime.enabled(),
                                                  /*trustProxyHeaders=*/!cfg.tls.enabled);
  wikicore::controllers::registerDocumentRoutes(drogon::app(), vault, documentService,
                                                 attachmentService, navQueries);
  wikicore::controllers::registerSearchRoutes(drogon::app(), ftsSearch);
  wikicore::controllers::registerNavRoutes(drogon::app(), navQueries);
  wikicore::controllers::registerQueryRoutes(drogon::app(), queryBlocks);
  wikicore::controllers::registerGraphRoutes(drogon::app(), graphQueries, ftsSearch,
                                              vault);
  wikicore::controllers::registerCalendarRoutes(drogon::app(), calendarQueries);
  wikicore::controllers::registerAdminRoutes(drogon::app(), vault, indexBuilder, mcpAuditLog,
                                              remoteMcpConfig, cfg.vaultPath, db,
                                              embeddingProvider.get(), rescanProgress,
                                              skillCatalog);
  wikicore::controllers::registerFolderRoutes(drogon::app(), folderService);
  wikicore::controllers::registerVersionRoutes(drogon::app(), indexUpdater, snapshotStore,
                                                documentService);
  wikicore::controllers::registerRemoteMcpRoutes(drogon::app(), remoteMcpConfig,
                                                  remoteMcpRateLimiter, ftsSearch, navQueries,
                                                  indexUpdater, documentService, attachmentService,
                                                  vault, mcpUploadStaging, mcpDownloadTickets,
                                                  mcpAuditLog, queryBlocks,
                                                  calendarQueries, graphQueries, skillCatalog,
                                                  /*trustProxyHeaders=*/!cfg.tls.enabled);
  wikicore::controllers::registerRemoteAgentRoutes(
      drogon::app(), remoteMcpConfig, remoteMcpRateLimiter, remoteAgentChatClient.get(),
      documentService, ftsSearch, navQueries, calendarQueries, indexUpdater, mcpAuditLog,
      cfg.llmRemoteAgentSystemPrompt, /*trustProxyHeaders=*/!cfg.tls.enabled);
  wikicore::controllers::registerAgentRoutes(drogon::app(), agentRuntime);

  if (cfg.tls.enabled) {
    drogon::app()
        .addListener(cfg.listenAddr, cfg.port, /*useSSL=*/true, cfg.tls.certFile,
                     cfg.tls.keyFile)
        .setThreadNum(static_cast<size_t>(cfg.threads))
        .run();
  } else {
    drogon::app()
        .addListener(cfg.listenAddr, cfg.port)
        .setThreadNum(static_cast<size_t>(cfg.threads))
        .run();
  }

  // app().run() blocks until a real shutdown (SIGINT/SIGTERM) and returns
  // only then — join the background startup rescan here rather than
  // detaching it, so a still-running rescan (a huge vault, or a slow
  // embedding pass) finishes cleanly instead of racing process teardown
  // against indexBuilder/indexUpdater/db being destroyed out from under
  // it. In the overwhelmingly common case this is already finished long
  // before shutdown and join() returns immediately.
  // Pending embeddings are not worth delaying shutdown for: on a slow
  // CPU one long document takes tens of minutes, far past systemd's stop
  // timeout. Finished chunks are kept, and the next startup rescan
  // re-queues whatever is left.
  indexUpdater.abandonPendingEmbeddings();
  watcherIndexUpdater.abandonPendingEmbeddings();
  if (startupRescanThread.joinable()) startupRescanThread.join();

  return 0;
}

int main(int argc, char** argv) {
  // Without a terminal, stdout is block-buffered, and the logger flushes it
  // only on errors: warnings wouldn't reach the journal until much later.
  std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);

  // Startup opens the config, database and vault before any other error
  // reporting exists; an exception there would otherwise abort the process.
  try {
    return runWikiServer(argc, argv);
  } catch (const std::exception& e) {
    std::cerr << "wiki-server: " << e.what() << "\n";
    return 1;
  }
}
