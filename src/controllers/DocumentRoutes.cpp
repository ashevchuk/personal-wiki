#include "controllers/DocumentRoutes.h"

#include "auth/RequireAdmin.h"
#include "index/CalendarQueries.h"
#include "util/MarkdownRenderer.h"
#include "util/WikiLinks.h"
#include "vault/FrontMatter.h"
#include "vault/PathGuard.h"

#include <drogon/HttpResponse.h>
#include <drogon/MultiPart.h>

#include <cctype>
#include <filesystem>
#include <optional>

using namespace drogon;
using namespace wikicore::auth;
using namespace wikicore::index;
using namespace wikicore::vault;

namespace wikicore::controllers {

namespace {

HttpResponsePtr notFound() {
  auto resp = HttpResponse::newHttpResponse();
  resp->setStatusCode(k404NotFound);
  resp->setContentTypeCode(CT_TEXT_PLAIN);
  resp->setBody("not found\n");
  return resp;
}

HttpResponsePtr jsonError(HttpStatusCode status, const std::string& message) {
  Json::Value body;
  body["error"] = message;
  auto resp = HttpResponse::newHttpJsonResponse(body);
  resp->setStatusCode(status);
  return resp;
}

HttpResponsePtr jsonOk(const std::string& path) {
  Json::Value body;
  body["path"] = path;
  return HttpResponse::newHttpJsonResponse(body);
}

Json::Value tagsToJson(const std::vector<std::string>& tags) {
  Json::Value arr(Json::arrayValue);
  for (const auto& t : tags) arr.append(t);
  return arr;
}

Json::Value backlinksToJson(const std::vector<DocSummary>& docs) {
  Json::Value arr(Json::arrayValue);
  for (const auto& d : docs) {
    Json::Value item;
    item["path"] = d.path;
    item["title"] = d.title;
    item["visibility"] = d.visibility;
    arr.append(item);
  }
  return arr;
}

// "notes/foo.assets/diagram.png" -> "notes/foo.md" (the owning document),
// or nullopt if `assetPath` isn't shaped like a co-located attachment path
// at all.
std::optional<std::string> owningDocumentFor(const std::string& assetPath) {
  const std::filesystem::path p(assetPath);
  const std::filesystem::path dir = p.parent_path();
  const std::string dirName = dir.filename().string();
  constexpr std::string_view kSuffix = ".assets";
  if (dirName.size() <= kSuffix.size() ||
      dirName.compare(dirName.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) {
    return std::nullopt;
  }
  const std::string stem = dirName.substr(0, dirName.size() - kSuffix.size());
  return (dir.parent_path() / (stem + ".md")).generic_string();
}

// Builds a DocumentInput from a parsed JSON request body. Throws
// std::invalid_argument (caught by the caller) on missing/malformed
// required fields.
// Drogon's own attachment-name parameter writes the name raw and unquoted,
// which is undefined for non-ASCII bytes. RFC 6266: a quoted ASCII fallback
// plus the RFC 5987 UTF-8 form, which every current browser prefers.
std::string contentDispositionAttachment(const std::string& filename) {
  std::string asciiFallback;
  std::string encoded;
  constexpr char kHex[] = "0123456789ABCDEF";
  for (const char ch : filename) {
    const auto c = static_cast<unsigned char>(ch);
    const bool unreserved = std::isalnum(c) || c == '.' || c == '-' || c == '_';
    asciiFallback += unreserved ? ch : '_';
    if (unreserved) {
      encoded += ch;
    } else {
      encoded += '%';
      encoded += kHex[c >> 4];
      encoded += kHex[c & 0x0F];
    }
  }
  return "attachment; filename=\"" + asciiFallback + "\"; filename*=UTF-8''" + encoded;
}

DocumentInput parseDocumentInput(const Json::Value& json) {
  DocumentInput input;
  input.title = json.get("title", "").asString();
  input.type = json.get("type", "").asString();
  input.visibility = json.get("visibility", "private").asString();
  input.body = json.get("body", "").asString();
  input.due = json.get("due", "").asString();
  input.recur = json.get("recur", "").asString();
  // Absent keeps the stored value on update (see DocumentInput).
  if (json.isMember("description") && json["description"].isString()) {
    input.description = json["description"].asString();
  }
  if (json.isMember("done") && json["done"].isString()) {
    input.done = json["done"].asString();
  }
  if (json.isMember("tags") && json["tags"].isArray()) {
    for (const auto& tag : json["tags"]) {
      if (tag.isString()) input.tags.push_back(tag.asString());
    }
  }
  return input;
}

}  // namespace

void registerDocumentRoutes(HttpAppFramework& app, VaultRepository& vault,
                             DocumentService& documentService,
                             AttachmentService& attachmentService,
                             NavQueries& nav) {
  // --- GET /api/documents/{path...}/raw — literal file bytes -------------
  // Registered BEFORE the general "GET /api/documents/{path...}" handler
  // right below on purpose: Drogon's registerHandlerViaRegex matches
  // regex handlers in REGISTRATION order, first match wins, and the
  // general handler's own "(.*)" is greedy enough to swallow a trailing
  // "/raw" as part of its own docPath capture — registered first, it
  // would shadow this one for every single request, the more specific
  // route never actually reachable. Found live exactly that way: this
  // route existed, compiled, had its own tests written against it in
  // spirit, and returned 404 for literally every request, always,
  // because the general handler always matched it first. Caught adding
  // the document view page's own "Download" button (static/js/pages/
  // view.js), the first real caller this route ever had.
  //
  // Same read/visibility-gating as the general handler below, minus the
  // JSON/HTML render — the exact front-matter + body as stored on disk,
  // for anything that wants the source (was in the original plan's route
  // sketch as GET /api/documents/{id}/raw; built here keyed by path like
  // every other /api/documents/* route, not a separate id-based lookup).
  app.registerHandlerViaRegex(
      "^/api/documents/(.*)/raw$",
      [&vault](const HttpRequestPtr& req,
               std::function<void(const HttpResponsePtr&)>&& callback,
               const std::string& docPath) {
        std::string raw;
        try {
          requireDocumentPath(docPath);
          raw = vault.readRaw(docPath);
        } catch (const PathTraversalError&) {
          callback(notFound());
          return;
        } catch (const std::filesystem::filesystem_error&) {
          callback(notFound());
          return;
        }

        const ParsedDocument parsed = parseFrontMatter(raw);
        if (parsed.frontMatter.visibility != "public" && !isAuthenticated(req)) {
          callback(notFound());
          return;
        }

        auto resp = HttpResponse::newHttpResponse();
        resp->setContentTypeCode(CT_TEXT_PLAIN);
        resp->setBody(raw);
        callback(resp);
      },
      {Get, "wikicore::auth::AuthFilter"});

  // --- POST /api/documents/{path...}/complete — mark a task done ----------
  // Registered before the general "^/api/documents/(.*)$" handlers for the
  // same first-match-wins reason as /raw above. A document path always
  // ends in ".md", so no document's own path can end in "/complete".
  // Body is optional: {"occurrence": "YYYY-MM-DD"} closes a recurring task
  // through that date (see DocumentService::completeTask).
  app.registerHandlerViaRegex(
      "^/api/documents/(.*)/complete$",
      [&documentService](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& docPath) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        std::optional<std::string> occurrence;
        if (const auto json = req->getJsonObject()) {
          if (json->isMember("occurrence")) {
            if (!(*json)["occurrence"].isString()) {
              callback(jsonError(k400BadRequest, "occurrence must be a YYYY-MM-DD string"));
              return;
            }
            occurrence = (*json)["occurrence"].asString();
          }
        }
        try {
          const DocumentRecord rec = documentService.completeTask(docPath, occurrence);
          Json::Value body;
          body["path"] = rec.path;
          body["done"] = rec.frontMatter.done;
          callback(HttpResponse::newHttpJsonResponse(body));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const DocumentNotFoundError&) {
          callback(jsonError(k404NotFound, "document not found"));
        } catch (const NotATaskError&) {
          callback(jsonError(k400BadRequest, "not a task (type is not \"task\")"));
        } catch (const InvalidTaskCompletionError& e) {
          callback(jsonError(k400BadRequest, e.what()));
        } catch (const std::filesystem::filesystem_error&) {
          // See the POST /api/documents handler below for why this can't
          // fall through to the generic catch (path-disclosure risk).
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Post, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- GET /api/documents/{path...} — read --------------------------------
  // Backs BOTH the document view page and the edit page (client-side —
  // see static/js/pages/view.js and edit.js): the edit page treats a 404
  // here as "this is a new, not-yet-saved document" rather than an error.
  // Same fail-safe-private visibility gating /d/{path...} always had:
  // 404, not 403, for a private document to an anonymous caller.
  // `?content=html` returns only renderedHtml, `?content=markdown` only
  // body (and skips rendering); without it the response carries both.
  app.registerHandlerViaRegex(
      "^/api/documents/(.*)$",
      [&vault, &nav](const HttpRequestPtr& req,
               std::function<void(const HttpResponsePtr&)>&& callback,
               const std::string& docPath) {
        // Checked before the document is looked up, so the answer to a bad
        // value never depends on whether a private document exists.
        const std::string content = req->getParameter("content");
        if (!content.empty() && content != "html" && content != "markdown") {
          callback(jsonError(k400BadRequest, "'content' must be 'html' or 'markdown'"));
          return;
        }
        const bool includeMarkdown = content != "html";
        const bool includeHtml = content != "markdown";

        std::string raw;
        try {
          requireDocumentPath(docPath);
          raw = vault.readRaw(docPath);
        } catch (const PathTraversalError&) {
          callback(notFound());
          return;
        } catch (const std::filesystem::filesystem_error&) {
          callback(notFound());
          return;
        }

        const ParsedDocument parsed = parseFrontMatter(raw);
        const bool authenticated = isAuthenticated(req);
        if (parsed.frontMatter.visibility != "public" && !authenticated) {
          callback(notFound());
          return;
        }

        const FrontMatter& fm = parsed.frontMatter;
        Json::Value body;
        body["path"] = docPath;
        body["title"] = fm.title;
        body["tags"] = tagsToJson(fm.tags);
        body["type"] = fm.type;
        body["description"] = fm.description;
        body["visibility"] = fm.visibility;
        body["due"] = fm.due;
        body["recur"] = fm.recur;
        body["done"] = fm.done;
        // Computed here, not in the page script, so the badge and the Done
        // button use the same engine as the calendar and `tasks:` queries.
        if (fm.type == kTaskType) {
          const TaskState state = taskState(fm.due, fm.recur, fm.done, localTodayIso());
          Json::Value task;
          task["status"] = toString(state.status);
          task["nextOpenDate"] = state.nextOpenDate;
          task["missed"] = state.missed;
          task["recurring"] = state.recurring;
          task["summary"] = describeTaskState(state);
          body["task"] = task;
        }
        if (includeMarkdown) body["body"] = parsed.body;
        // [[wiki-links]] rewritten to plain markdown links BEFORE md4c
        // ever sees the body — md4c has no idea this syntax exists (see
        // util::rewriteWikiLinksToMarkdownLinks's own doc comment).
        if (includeHtml) {
          body["renderedHtml"] =
              util::renderMarkdownToHtml(util::rewriteWikiLinksToMarkdownLinks(parsed.body));
        }
        body["created"] = fm.created;
        body["updated"] = fm.updated;
        // Same fail-safe-private gating as the document itself: a
        // private document's own outgoing link never appears here to an
        // anonymous caller.
        body["backlinks"] = backlinksToJson(nav.backlinks(docPath, authenticated));
        callback(HttpResponse::newHttpJsonResponse(body));
      },
      {Get, "wikicore::auth::AuthFilter"});

  // --- POST /api/documents — create --------------------------------------
  app.registerHandler(
      "/api/documents",
      [&documentService](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        auto json = req->getJsonObject();
        if (!json || !json->isMember("path") || !(*json)["path"].isString() ||
            (*json)["path"].asString().empty()) {
          callback(jsonError(k400BadRequest, "missing or invalid 'path'"));
          return;
        }
        const std::string path = (*json)["path"].asString();
        try {
          const DocumentInput input = parseDocumentInput(*json);
          const DocumentRecord rec = documentService.create(path, input);
          auto resp = jsonOk(rec.path);
          resp->setStatusCode(k201Created);
          callback(resp);
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const DocumentAlreadyExistsError&) {
          callback(jsonError(k409Conflict, "a document already exists at that path"));
        } catch (const std::filesystem::filesystem_error&) {
          // A syntactically-fine path PathGuard let through (it only
          // checks traversal/absoluteness/symlinks/NUL, not per-segment
          // length) that the filesystem itself then rejects — e.g. a
          // single path segment over NAME_MAX. Same "invalid path" shape
          // as PathTraversalError, deliberately NOT the generic
          // std::exception catch below: filesystem_error::what() embeds
          // the full absolute on-disk vault path, which must never reach
          // a client — see the read-route handler above, which already
          // folds this same exception into a clean response instead of
          // leaking it (there: 404; here: 400, since unlike a read this
          // is the caller's own malformed input, not a lookup miss).
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Post, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- POST /api/documents/parse-import — decode an uploaded .md file ----
  // Exact path for the same reason as /move below. Stateless: nothing is
  // read from or written to the vault, the caller's own text is parsed with
  // the same yaml-cpp reader the vault uses, so the edit page's Upload
  // button has no YAML parser of its own to drift from it.
  app.registerHandler(
      "/api/documents/parse-import",
      [](const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        auto json = req->getJsonObject();
        if (!json || !json->isMember("content") || !(*json)["content"].isString()) {
          callback(jsonError(k400BadRequest, "expected {content} string"));
          return;
        }
        const std::string content = (*json)["content"].asString();
        constexpr size_t kMaxImportBytes = 16u * 1024u * 1024u;
        if (content.size() > kMaxImportBytes) {
          callback(jsonError(k413RequestEntityTooLarge, "file too large"));
          return;
        }

        const ImportedDocument imported = parseForImport(content);
        Json::Value fields(Json::objectValue);
        const auto& f = imported.fields;
        if (f.title) fields["title"] = *f.title;
        if (f.type) fields["type"] = *f.type;
        if (f.description) fields["description"] = *f.description;
        if (f.visibility) fields["visibility"] = *f.visibility;
        if (f.due) fields["due"] = *f.due;
        if (f.recur) fields["recur"] = *f.recur;
        if (f.done) fields["done"] = *f.done;
        if (f.tags) fields["tags"] = tagsToJson(*f.tags);
        Json::Value out;
        out["fields"] = fields;
        out["body"] = imported.body;
        callback(HttpResponse::newHttpJsonResponse(out));
      },
      {Post, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- POST /api/documents/move — rename/move ----------------------------
  // Exact path, not a regex: PUT/GET `^/api/documents/(.*)$` would
  // otherwise treat "move" as a document path. Same {oldPath, newPath}
  // JSON shape as POST /api/folders/move.
  app.registerHandler(
      "/api/documents/move",
      [&documentService](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        auto json = req->getJsonObject();
        if (!json || !json->isMember("oldPath") || !json->isMember("newPath") ||
            !(*json)["oldPath"].isString() || !(*json)["newPath"].isString()) {
          callback(jsonError(k400BadRequest, "expected {oldPath, newPath} strings"));
          return;
        }
        const std::string oldPath = (*json)["oldPath"].asString();
        const std::string newPath = (*json)["newPath"].asString();
        try {
          const DocumentRecord rec = documentService.rename(oldPath, newPath);
          Json::Value body;
          body["oldPath"] = oldPath;
          body["newPath"] = rec.path;
          callback(HttpResponse::newHttpJsonResponse(body));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const InvalidDocumentMoveError& e) {
          callback(jsonError(k400BadRequest, e.what()));
        } catch (const DocumentNotFoundError&) {
          callback(jsonError(k404NotFound, "document not found"));
        } catch (const DocumentAlreadyExistsError&) {
          callback(jsonError(k409Conflict, "a document already exists at that path"));
        } catch (const std::filesystem::filesystem_error&) {
          // renameDocument's filesystem_error embeds both absolute vault
          // paths — same "must never reach a client" as FolderRoutes and
          // the POST /api/documents handler above.
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Post, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- PUT /api/documents/{path...} — update -----------------------------
  app.registerHandlerViaRegex(
      "^/api/documents/(.*)$",
      [&documentService](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& docPath) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        auto json = req->getJsonObject();
        if (!json) {
          callback(jsonError(k400BadRequest, "expected a JSON body"));
          return;
        }
        try {
          const DocumentInput input = parseDocumentInput(*json);
          const DocumentRecord rec = documentService.update(docPath, input);
          callback(jsonOk(rec.path));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const DocumentNotFoundError&) {
          callback(jsonError(k404NotFound, "document not found"));
        } catch (const std::filesystem::filesystem_error&) {
          // See the POST /api/documents handler above for why this can't
          // fall through to the generic catch below (path-disclosure risk).
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Put, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- DELETE /api/documents/{path...} — soft-delete ---------------------
  app.registerHandlerViaRegex(
      "^/api/documents/(.*)$",
      [&documentService](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& docPath) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        try {
          documentService.softDelete(docPath);
          callback(jsonOk(docPath));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const DocumentNotFoundError&) {
          callback(jsonError(k404NotFound, "document not found"));
        } catch (const std::filesystem::filesystem_error&) {
          // See the POST /api/documents handler above for why this can't
          // fall through to the generic catch below (path-disclosure risk).
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Delete, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- GET /api/attachments/{path...} — list the owning document's files -
  app.registerHandlerViaRegex(
      "^/api/attachments/(.*)$",
      [&vault, &attachmentService](
          const HttpRequestPtr& req,
          std::function<void(const HttpResponsePtr&)>&& callback,
          const std::string& docPath) {
        std::string raw;
        try {
          requireDocumentPath(docPath);
          raw = vault.readRaw(docPath);
        } catch (const PathTraversalError&) {
          callback(notFound());
          return;
        } catch (const std::filesystem::filesystem_error&) {
          callback(notFound());
          return;
        }
        const ParsedDocument parsed = parseFrontMatter(raw);
        if (parsed.frontMatter.visibility != "public" && !isAuthenticated(req)) {
          callback(notFound());
          return;
        }

        try {
          Json::Value files(Json::arrayValue);
          for (const auto& info : attachmentService.listForDocument(docPath)) {
            Json::Value item;
            item["path"] = info.relativePath;
            item["mimeType"] = info.mimeType;
            item["size"] = static_cast<Json::UInt64>(info.size);
            files.append(item);
          }
          Json::Value body;
          body["files"] = files;
          callback(HttpResponse::newHttpJsonResponse(body));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::filesystem::filesystem_error&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Get, "wikicore::auth::AuthFilter"});

  // --- POST /api/attachments/{path...} — upload --------------------------
  app.registerHandlerViaRegex(
      "^/api/attachments/(.*)$",
      [&vault, &attachmentService](
          const HttpRequestPtr& req,
          std::function<void(const HttpResponsePtr&)>&& callback,
          const std::string& docPath) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        if (!vault.exists(docPath)) {
          callback(jsonError(k404NotFound, "owning document not found"));
          return;
        }

        MultiPartParser parser;
        if (parser.parse(req) != 0 || parser.getFiles().size() != 1) {
          callback(jsonError(k400BadRequest, "expected exactly one uploaded file"));
          return;
        }
        const auto& file = parser.getFiles()[0];

        try {
          const AttachmentInfo info = attachmentService.store(
              docPath, file.getFileName(), file.fileContent());
          Json::Value body;
          body["path"] = info.relativePath;
          body["mimeType"] = info.mimeType;
          body["size"] = static_cast<Json::UInt64>(info.size);
          auto resp = HttpResponse::newHttpJsonResponse(body);
          resp->setStatusCode(k201Created);
          callback(resp);
        } catch (const AttachmentRejectedError& e) {
          callback(jsonError(k400BadRequest, e.what()));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::filesystem::filesystem_error&) {
          // See the POST /api/documents handler above for why this can't
          // fall through to the generic catch below (path-disclosure risk).
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Post, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- DELETE /api/attachments/{path...} — remove one uploaded file ------
  // Capture is the vault-relative ASSET path (notes/foo.assets/x.png),
  // not the owning document — the same shape GET /assets/ uses. Refuses
  // anything that isn't under a co-located .assets/ folder (so this
  // cannot be pointed at a markdown document).
  app.registerHandlerViaRegex(
      "^/api/attachments/(.*)$",
      [&attachmentService](const HttpRequestPtr& req,
                            std::function<void(const HttpResponsePtr&)>&& callback,
                            const std::string& assetPath) {
        if (auto rejection = requireAdminApi(req)) {
          callback(*rejection);
          return;
        }
        try {
          if (!attachmentService.remove(assetPath)) {
            callback(jsonError(k404NotFound, "not found"));
            return;
          }
          callback(jsonOk(assetPath));
        } catch (const AttachmentRejectedError& e) {
          callback(jsonError(k400BadRequest, e.what()));
        } catch (const PathTraversalError&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::filesystem::filesystem_error&) {
          callback(jsonError(k400BadRequest, "invalid path"));
        } catch (const std::exception& e) {
          callback(jsonError(k500InternalServerError, e.what()));
        }
      },
      {Delete, "wikicore::auth::AuthFilter", "wikicore::auth::CsrfFilter"});

  // --- GET /assets/{path...} — serve an attachment, gated through its ---
  // --- owning document's visibility --------------------------------------
  app.registerHandlerViaRegex(
      "^/assets/(.*)$",
      [&vault, &attachmentService](const HttpRequestPtr& req,
               std::function<void(const HttpResponsePtr&)>&& callback,
               const std::string& assetPath) {
        const auto ownerPath = owningDocumentFor(assetPath);
        if (!ownerPath) {
          callback(notFound());
          return;
        }

        std::string ownerRaw;
        try {
          requireVisiblePath(assetPath);
          ownerRaw = vault.readRaw(*ownerPath);
        } catch (const PathTraversalError&) {
          callback(notFound());
          return;
        } catch (const std::filesystem::filesystem_error&) {
          callback(notFound());
          return;
        }
        const ParsedDocument ownerParsed = parseFrontMatter(ownerRaw);
        if (ownerParsed.frontMatter.visibility != "public" && !isAuthenticated(req)) {
          callback(notFound());
          return;
        }

        std::filesystem::path fullPath;
        try {
          fullPath = vault.pathGuard().resolve(assetPath);
        } catch (const PathTraversalError&) {
          callback(notFound());
          return;
        }
        if (!std::filesystem::exists(fullPath) || std::filesystem::is_directory(fullPath)) {
          callback(notFound());
          return;
        }

        // Any file type can be uploaded (see AttachmentService — no
        // extension allowlist/blocklist there anymore); this is the
        // actual safety boundary instead: force a download prompt
        // (Content-Disposition: attachment) for anything NOT on a small
        // curated "safe to render inline" list, so a browser navigating
        // straight to this URL can't execute an uploaded .html/.svg/etc
        // as same-origin content. Doesn't restrict what can be
        // uploaded OR downloaded — only whether it's allowed to render
        // inline vs. save-as.
        std::string ext = fullPath.extension().string();
        if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
        const std::string mimeType = attachmentService.mimeTypeForExtension(ext);
        auto resp = HttpResponse::newFileResponse(fullPath.string(), "", CT_CUSTOM, mimeType);
        if (!attachmentService.isSafeToRenderInline(ext)) {
          resp->addHeader("Content-Disposition",
                          contentDispositionAttachment(fullPath.filename().string()));
        }
        callback(resp);
      },
      {Get, "wikicore::auth::AuthFilter"});
}

}  // namespace wikicore::controllers
