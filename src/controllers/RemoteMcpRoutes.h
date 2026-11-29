#pragma once

#include "auth/McpDownloadTickets.h"
#include "auth/McpRemoteConfig.h"
#include "auth/RateLimiter.h"
#include "index/CalendarQueries.h"
#include "index/FtsSearch.h"
#include "index/GraphQueries.h"
#include "index/IndexUpdater.h"
#include "index/McpAuditLog.h"
#include "index/NavQueries.h"
#include "index/QueryBlocks.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"
#include "vault/McpUploadStaging.h"
#include "vault/SkillCatalog.h"
#include "vault/VaultRepository.h"

#include <drogon/HttpAppFramework.h>

namespace wikicore::controllers {

// POST /mcp — the remote (public, HTTP) MCP transport, admin-toggleable
// at runtime via McpRemoteConfig (Web UI: AdminRoutes.cpp's
// /api/admin/mcp-remote-config routes + the Account page).
//
// Deliberately hand-built here rather than using the vendored cpp-mcp
// library's own HTTP+SSE server (::mcp::server::start()) — confirmed by
// reading mcp_server.cpp directly that its set_auth_handler() is set but
// NEVER INVOKED anywhere in the request path, i.e. an unpatched dead-code
// auth hook. Building on it and trusting that hook for a PUBLIC endpoint
// would ship something that looks token-protected and isn't. This
// implementation reuses only the underlying wikicore services
// (FtsSearch/NavQueries/DocumentService/IndexUpdater), gated by this
// app's own real, tested Drogon-level session-adjacent machinery
// (McpRemoteConfig + a dedicated RateLimiter), independent of the stdio
// server in McpServer.cpp (which stays untouched — a different, already-
// working transport for a different, already-trusted context).
//
// A single stateless request/response endpoint (MCP's "Streamable HTTP"
// transport, minus its optional Mcp-Session-Id — every tool here is a
// fast, synchronous call with nothing to carry across requests, so there
// is no session state worth tracking). POST /mcp is independently
// authenticated: bearer token (Authorization: Bearer <token>) AND, if
// any allowlist entries are configured, the caller's IP (auth::clientIp,
// gated by `trustProxyHeaders` below — true unless standalone TLS
// ([tls].enabled) is on, in which case there's by definition no reverse
// proxy in front and clientIp() always falls back to the raw TCP peer;
// see auth/ClientIp.h). PUT/POST /mcp/uploads/{uuid} is the follow-up
// to attach_file_begin for large files: no Bearer (the UUID is the
// capability secret), still gated by enabled + IP allowlist +
// writeEnabled, so an agent can `curl -T` without pasting the token.
// GET /mcp/downloads/{uuid} is the follow-up to get_attachment_begin: a
// one-shot ticket (McpDownloadTickets), no Bearer, gated by enabled + IP
// allowlist, always served as a download.
// When the feature is off
// (McpRemoteConfig::get().enabled == false, the default), every request
// gets a plain 404 — indistinguishable from the route never having
// existed, not a "this exists but needs a token" hint to an
// unauthenticated prober.
void registerRemoteMcpRoutes(drogon::HttpAppFramework& app,
                              wikicore::auth::McpRemoteConfig& remoteConfig,
                              wikicore::auth::RateLimiter& rateLimiter,
                              wikicore::index::FtsSearch& search,
                              wikicore::index::NavQueries& nav,
                              wikicore::index::IndexUpdater& indexUpdater,
                              wikicore::vault::DocumentService& documents,
                              wikicore::vault::AttachmentService& attachments,
                              const wikicore::vault::VaultRepository& vault,
                              wikicore::vault::McpUploadStaging& mcpUploads,
                              wikicore::auth::McpDownloadTickets& mcpDownloads,
                              wikicore::index::McpAuditLog& auditLog,
                              wikicore::index::QueryBlocks& queryBlocks,
                              wikicore::index::CalendarQueries& calendarQueries,
                              wikicore::index::GraphQueries& graph,
                              const wikicore::vault::SkillCatalog& skills,
                              bool trustProxyHeaders);

}  // namespace wikicore::controllers
