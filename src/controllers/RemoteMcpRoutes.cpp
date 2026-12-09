#include "controllers/RemoteMcpRoutes.h"

#include "auth/ClientIp.h"
#include "core/McpAttachments.h"
#include "core/McpProtocol.h"
#include "core/McpSkills.h"
#include "core/wikicore.h"
#include "index/CalendarQueries.h"
#include "index/QueryBlocks.h"
#include "util/Base64.h"
#include "util/ContentDisposition.h"
#include "vault/AttachToDocument.h"
#include "vault/McpUploadStaging.h"
#include "vault/SkillDocuments.h"

#include <drogon/HttpResponse.h>
#include <drogon/MultiPart.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string_view>

using namespace drogon;
using namespace wikicore::auth;
using namespace wikicore::index;
using namespace wikicore::vault;

namespace wikicore::controllers {

namespace {

// --- JSON-RPC envelope helpers ---------------------------------------

Json::Value jsonRpcResult(const Json::Value& id, const Json::Value& result) {
  Json::Value body;
  body["jsonrpc"] = "2.0";
  body["id"] = id;
  body["result"] = result;
  return body;
}

Json::Value jsonRpcError(const Json::Value& id, int code, const std::string& message) {
  Json::Value body;
  body["jsonrpc"] = "2.0";
  body["id"] = id;
  Json::Value err;
  err["code"] = code;
  err["message"] = message;
  body["error"] = err;
  return body;
}

Json::Value serverInfoValue() {
  Json::Value serverInfo;
  serverInfo["name"] = "personal-wiki";
  serverInfo["version"] = wikicore::versionNumber();
  return serverInfo;
}

// --- 2026-07-28 (modern) protocol helpers; the rules themselves live in ---
// --- core/McpProtocol.h, shared with the stdio server ------------------

std::optional<std::string> headerValue(const HttpRequestPtr& req, const std::string& name) {
  const std::string& value = req->getHeader(name);
  if (value.empty()) return std::nullopt;
  return value;
}

mcp::RequestMeta readRequestMeta(const Json::Value& params) {
  mcp::RequestMeta meta;
  if (!params.isObject() || !params.isMember("_meta") || !params["_meta"].isObject()) {
    return meta;
  }
  const Json::Value& m = params["_meta"];
  const std::string versionKey(mcp::kMetaProtocolVersion);
  const std::string capabilitiesKey(mcp::kMetaClientCapabilities);
  meta.hasProtocolVersionKey = m.isMember(versionKey);
  if (meta.hasProtocolVersionKey && m[versionKey].isString()) {
    meta.protocolVersion = m[versionKey].asString();
  }
  meta.hasClientCapabilities = m.isMember(capabilitiesKey) && m[capabilitiesKey].isObject();
  return meta;
}

// core/McpSkills builds results as nlohmann::ordered_json for both
// transports; the bridge is a serialize/parse round trip.
nlohmann::ordered_json toNlohmann(const Json::Value& value) {
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "";
  return nlohmann::ordered_json::parse(Json::writeString(writer, value));
}

Json::Value toJsonCpp(const nlohmann::ordered_json& value) {
  const std::string text = value.dump();
  Json::Value out;
  std::string errors;
  const std::unique_ptr<Json::CharReader> reader(Json::CharReaderBuilder().newCharReader());
  if (!reader->parse(text.data(), text.data() + text.size(), &out, &errors)) {
    throw std::runtime_error("internal JSON conversion failed: " + errors);
  }
  return out;
}

Json::Value modernResultMeta() {
  Json::Value meta;
  meta[std::string(mcp::kMetaServerInfo)] = serverInfoValue();
  return meta;
}

Json::Value supportedVersionsValue() {
  Json::Value versions(Json::arrayValue);
  versions.append(std::string(mcp::kModernProtocolVersion));
  return versions;
}

Json::Value protocolErrorBody(const Json::Value& id, const mcp::ProtocolError& err) {
  Json::Value body = jsonRpcError(id, err.code, err.message);
  if (err.code == mcp::kErrorUnsupportedProtocolVersion) {
    body["error"]["data"]["supported"] = supportedVersionsValue();
    body["error"]["data"]["requested"] = err.requestedVersion;
  }
  return body;
}

HttpResponsePtr jsonResponse(const Json::Value& body, HttpStatusCode status) {
  auto resp = HttpResponse::newHttpJsonResponse(body);
  resp->setStatusCode(status);
  return resp;
}

HttpResponsePtr emptyResponse(HttpStatusCode status) {
  auto resp = HttpResponse::newHttpResponse();
  resp->setStatusCode(status);
  return resp;
}

// MCP tool-call result shape: {"content": [{"type":"text","text":"..."}],
// "isError": bool} -- identical to what McpServer.cpp's stdio handlers
// return, just built with jsoncpp instead of cpp-mcp's vendored
// nlohmann::ordered_json (see that file's own comment on why the two
// never mix in one translation unit; this is a SEPARATE translation
// unit, so there's no ODR concern, just a different JSON library by
// convention -- every other controller in this project already uses
// jsoncpp, not nlohmann).
Json::Value toolTextResult(const std::string& text, bool isError = false) {
  Json::Value contentItem;
  contentItem["type"] = "text";
  contentItem["text"] = text;
  Json::Value content(Json::arrayValue);
  content.append(contentItem);
  Json::Value result;
  result["content"] = content;
  result["isError"] = isError;
  return result;
}

// --- tool schemas (tools/list) -- same names/descriptions/params as ---
// --- McpServer.cpp's stdio tools, hand-mirrored in jsoncpp -------------

Json::Value stringParam(const std::string& description) {
  Json::Value p;
  p["type"] = "string";
  p["description"] = description;
  return p;
}
Json::Value numberParam(const std::string& description) {
  Json::Value p;
  p["type"] = "number";
  p["description"] = description;
  return p;
}
Json::Value stringArrayParam(const std::string& description) {
  Json::Value p;
  p["type"] = "array";
  p["description"] = description;
  Json::Value items;
  items["type"] = "string";
  p["items"] = items;
  return p;
}

Json::Value toolSchema(const std::string& name, const std::string& description,
                        const Json::Value& properties, const std::vector<std::string>& required) {
  Json::Value schema;
  schema["properties"] = properties;
  schema["type"] = "object";
  if (!required.empty()) {
    Json::Value req(Json::arrayValue);
    for (const auto& r : required) req.append(r);
    schema["required"] = req;
  }
  Json::Value tool;
  tool["name"] = name;
  tool["description"] = description;
  tool["inputSchema"] = schema;
  return tool;
}

Json::Value buildToolsList(bool writeEnabled, bool skillWriteEnabled) {
  Json::Value tools(Json::arrayValue);

  {
    Json::Value props;
    props["query"] = stringParam("Search text");
    props["tags"] = stringArrayParam("Require all of these tags; each includes its subtags");
    props["type"] = stringParam("Filter by document type");
    props["limit"] = numberParam("Max results (default 20, at most 200)");
    tools.append(toolSchema(
        "search_documents",
        "Full-text search over the wiki's documents (FTS5, ranked). Returns "
        "matching documents with a highlighted snippet.",
        props, {"query"}));
  }
  {
    Json::Value props;
    props["id_or_path"] = stringParam("Document path or id");
    tools.append(toolSchema(
        "get_document",
        "Fetch one document's full markdown body and metadata, by its "
        "vault-relative path or its id (uuid), including its Attachments "
        "(read one with get_attachment).",
        props, {"id_or_path"}));
  }
  {
    Json::Value props(Json::objectValue);
    tools.append(toolSchema("list_tags", "List every tag in use, with document counts; a parent tag's count includes its subtags.",
                             props, {}));
  }
  {
    Json::Value props;
    props["tag"] = stringParam("Filter by tag, including its subtags");
    props["type"] = stringParam("Filter by document type");
    props["folder"] = stringParam("Filter by path prefix, e.g. \"notes/\"");
    props["limit"] = numberParam("Page size (default 50, at most 200)");
    props["offset"] = numberParam("Page offset (default 0)");
    tools.append(toolSchema(
        "list_documents",
        "Browse/list documents (no search text) with optional tag/type/folder "
        "filters and pagination.",
        props, {}));
  }
  {
    Json::Value props;
    props["query"] = stringParam("Query-block body, one key: value per line");
    tools.append(toolSchema(
        "run_query",
        "Execute a wiki ```query fenced block (the live table the human "
        "sees on a page). Pass the block BODY only — the key: value lines "
        "(type, tag, folder, search, sort, order, limit, orphans, broken, "
        "todos, links, tasks), not the surrounding ``` fences. Same whitelisted DSL as "
        "GET /api/query; never raw SQL.",
        props, {"query"}));
  }
  {
    Json::Value props;
    props["start"] = stringParam("Start date, inclusive, YYYY-MM-DD");
    props["end"] = stringParam("End date, inclusive, YYYY-MM-DD");
    props["folder"] = stringParam("Restrict to a path prefix, e.g. \"notes/\"");
    props["tags"] = stringArrayParam("Restrict to documents having all of these tags; each includes its subtags");
    tools.append(toolSchema(
        "get_calendar_events",
        "Calendar events (documents with a due date, same engine as "
        "/calendar and GET /api/calendar) in a date range, inclusive. "
        "Recurring series are already expanded into concrete per-day "
        "occurrences — one row per occurrence, not one per document.",
        props, {"start", "end"}));
  }
  {
    Json::Value props;
    props["path"] = stringParam("Vault-relative path of one document");
    props["folder"] = stringParam("Path prefix, e.g. \"sources/\"");
    props["limit"] = numberParam("Documents per page (default 50, at most 200)");
    props["offset"] = numberParam("Document offset (default 0)");
    tools.append(toolSchema(
        "list_attachments",
        "List attached files (path, MIME type, size) of one document (path), "
        "or of every document under a folder (folder, or neither for the "
        "whole vault). The folder form pages over documents, not files: pass "
        "next_offset as offset to continue.",
        props, {}));
  }
  {
    Json::Value props;
    props["path"] = stringParam("Attachment path, e.g. \"notes/foo.assets/paper.pdf\"");
    props["offset"] = numberParam("Text files: first byte to read (default 0)");
    props["length"] = numberParam("Text files: bytes to read (default 65536, at most 1 MiB)");
    props["dest_path"] = stringParam("Local save path (stdio wiki-mcp only; rejected here)");
    tools.append(toolSchema(
        "get_attachment",
        "Read one attached file by its path (as list_attachments or "
        "get_document's Attachments give it). Text files come back as text, "
        "64 KiB per call by default (offset/length in bytes, at most 1 MiB; "
        "the reply gives the next offset). PNG/JPEG/GIF/WebP images up to "
        "5 MiB come back as an image. For anything else (PDF, archives, "
        "office files) call get_attachment_begin and download the file.",
        props, {"path"}));
  }
  {
    Json::Value props;
    props["path"] = stringParam("Attachment path, e.g. \"notes/foo.assets/paper.pdf\"");
    tools.append(toolSchema(
        "get_attachment_begin",
        "Start a download of one attached file of any size. Returns a "
        "download_id. Then HTTP GET /mcp/downloads/{download_id} on the same "
        "origin as this MCP endpoint (e.g. curl -o file). That request does "
        "not need the Bearer token: the id is single-use and expires in 15 "
        "minutes. The bytes go to the caller's disk, not through the model.",
        props, {"path"}));
  }

  // Absent from the list entirely when write access is off -- not
  // present-and-erroring (same rule as the local stdio server's
  // [mcp].write_access; see McpServer.cpp).
  if (writeEnabled) {
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path, e.g. \"notes/foo.md\" "
                                 "(the .md suffix is optional)");
      props["title"] = stringParam("Document title");
      props["body"] = stringParam("Markdown body");
      props["type"] = stringParam("Document type, e.g. \"note\"");
      props["visibility"] = stringParam("\"public\" or \"private\" (default private)");
      props["tags"] = stringArrayParam("Tags for this document");
      props["due"] = stringParam(
          "Calendar date: YYYY-MM-DD (all-day) or YYYY-MM-DDTHH:MM (24h, timed), or omit for "
          "none");
      props["recur"] =
          stringParam("Recurrence rule for the calendar (see docs/calendar.md), or omit for a "
                      "one-off");
      props["done"] = stringParam(mcp::kDoneParamDescription);
      props["description"] = stringParam(mcp::kDescriptionParamDescription);
      tools.append(toolSchema(
          "create_document",
          "Create a new document in the wiki. Fails if a document already "
          "exists at that path. A path that does not already end in .md has "
          ".md appended.",
          props, {"path"}));
    }
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path of the document to update");
      props["title"] = stringParam("New title (omit to keep current)");
      props["body"] = stringParam("New markdown body (omit to keep current)");
      props["type"] = stringParam("New document type (omit to keep current)");
      props["visibility"] = stringParam("New \"public\"/\"private\" (omit to keep current)");
      props["tags"] = stringArrayParam("New tag list (omit to keep current)");
      props["due"] =
          stringParam("New calendar date: YYYY-MM-DD (all-day) or YYYY-MM-DDTHH:MM (24h, "
                      "timed), or \"\" to clear it (omit to keep current)");
      props["recur"] =
          stringParam("New recurrence rule, or \"\" to clear it (omit to keep current)");
      props["done"] = stringParam(
          "New task completion date (see create_document), or \"\" to reopen the task (omit "
          "to keep current)");
      props["description"] = stringParam(mcp::kDescriptionParamDescription);
      tools.append(toolSchema(
          "update_document",
          "Update an existing document. Any field left out keeps its current "
          "value -- this is a partial update, not a full replace.",
          props, {"path"}));
    }
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path of the task document");
      props["occurrence"] = stringParam(mcp::kCompleteTaskOccurrenceDescription);
      tools.append(toolSchema("complete_task", mcp::kCompleteTaskDescription, props, {"path"}));
    }
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path of the document to move");
      props["new_path"] = stringParam(mcp::kMoveDocumentNewPathDescription);
      std::string description = mcp::kMoveDocumentDescription;
      if (!skillWriteEnabled) description += mcp::kMoveDocumentSkillRefusal;
      tools.append(toolSchema("move_document", description, props, {"path", "new_path"}));
    }
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path of the owning document");
      props["filename"] =
          stringParam("Stored filename including extension (defaults to source basename)");
      props["source_path"] = stringParam(
          "Host filesystem path to copy (stdio wiki-mcp only; rejected here)");
      props["content_base64"] = stringParam("Small file bytes, base64-encoded");
      tools.append(toolSchema(
          "attach_file",
          "Attach a file to an existing document and append a markdown link. "
          "On this HTTP transport, pass content_base64 for small files. "
          "For a larger file (up to 100 MiB) call attach_file_begin, then HTTP "
          "PUT the raw bytes to /mcp/uploads/{upload_id} on the same host "
          "(the id is a capability URL — no Bearer token on that PUT). "
          "source_path is rejected here. The owning document must already "
          "exist.",
          props, {"path"}));
    }
    {
      Json::Value props;
      props["path"] = stringParam("Vault-relative path of the owning document");
      props["filename"] = stringParam("Stored filename including extension");
      tools.append(toolSchema(
          "attach_file_begin",
          "Start a large-file upload to an existing document. Returns an "
          "upload_id. Then PUT the raw file bytes (or POST multipart field "
          "'file') to /mcp/uploads/{upload_id} on the same origin as this "
          "MCP endpoint. That request does not need the Bearer token — "
          "knowing the id is enough. The file is attached and linked when "
          "the PUT completes. Prefer this over content_base64 for anything "
          "bigger than a screenshot.",
          props, {"path", "filename"}));
    }
  }

  Json::Value result;
  result["tools"] = tools;
  return result;
}

// --- tool execution -- mirrors McpServer.cpp's handler logic, just ----
// --- against Json::Value/jsoncpp instead of ::mcp::json ---------------

// Remote MCP is always effectively includePrivate=true (scoped by the
// bearer token / IP allowlist instead of the local-stdio-vs-anonymous-
// web-visitor distinction the rest of the app uses) -- there's no
// separate "public remote scope" concept the way [mcp].scope offers for
// stdio; an admin who doesn't want remote callers seeing private
// documents should not enable remote MCP for a vault containing any, the
// same way they wouldn't hand out the bearer token to someone they don't
// trust with full read access.
constexpr bool kIncludePrivate = true;

Json::Value searchResultToJson(const SearchResultItem& item) {
  Json::Value j;
  j["path"] = item.path;
  j["title"] = item.title;
  j["visibility"] = item.visibility;
  j["type"] = item.docType;
  Json::Value tags(Json::arrayValue);
  for (const auto& t : item.tags) tags.append(t);
  j["tags"] = tags;
  j["updated"] = item.updatedAt;
  // Same swap McpServer.cpp does: FTS5 snippet() match markers (control
  // bytes, see FtsSearch.h) become markdown bold for a text-reading
  // client, not raw control bytes and not HTML <mark> (there's no HTML
  // render step on this path to escape-then-substitute through).
  if (item.snippetIsHighlighted) {
    std::string out;
    out.reserve(item.snippet.size());
    for (char c : item.snippet) {
      if (c == FtsSearch::kSnippetMatchStart || c == FtsSearch::kSnippetMatchEnd) {
        out += "**";
      } else {
        out += c;
      }
    }
    j["snippet"] = out;
  } else {
    j["snippet"] = item.snippet;
  }
  return j;
}

Json::Value handleSearchDocuments(FtsSearch& search, const Json::Value& args) {
  if (!args.isMember("query") || !args["query"].isString() || args["query"].asString().empty()) {
    return toolTextResult("missing or empty 'query'", true);
  }
  SearchQuery q;
  q.text = args["query"].asString();
  q.includePrivate = kIncludePrivate;
  q.limit = mcp::clampToolLimit(args.get("limit", 20).asInt64(), 20);
  if (args.isMember("type") && args["type"].isString()) q.docType = args["type"].asString();
  if (args.isMember("tags") && args["tags"].isArray()) {
    for (const auto& t : args["tags"]) {
      if (t.isString()) q.tags.push_back(t.asString());
    }
  }
  Json::Value arr(Json::arrayValue);
  for (const auto& item : search.search(q)) arr.append(searchResultToJson(item));
  Json::Value out;
  out["results"] = arr;
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return toolTextResult(Json::writeString(writer, arr));
}

Json::Value handleGetDocument(DocumentService& documents, AttachmentService& attachments,
                               IndexUpdater& indexUpdater, GraphQueries& graph,
                               const Json::Value& args) {
  if (!args.isMember("id_or_path") || !args["id_or_path"].isString()) {
    return toolTextResult("missing 'id_or_path'", true);
  }
  const std::string idOrPath = args["id_or_path"].asString();

  auto tryGet = [&](const std::string& path) -> std::optional<DocumentRecord> {
    try {
      return documents.get(path);
    } catch (const DocumentNotFoundError&) {
      return std::nullopt;
    } catch (const PathTraversalError&) {
      return std::nullopt;
    }
  };

  auto record = tryGet(idOrPath);
  if (!record) {
    if (const auto resolvedPath = indexUpdater.findPathByUuid(idOrPath)) {
      record = tryGet(*resolvedPath);
    }
  }
  if (!record || (record->frontMatter.visibility != "public" && !kIncludePrivate)) {
    return toolTextResult("document not found: " + idOrPath, true);
  }

  std::string out;
  out += "Path: " + record->path + "\n";
  out += "Title: " + record->frontMatter.title + "\n";
  out += "Tags: ";
  for (size_t i = 0; i < record->frontMatter.tags.size(); ++i) {
    if (i) out += ", ";
    out += record->frontMatter.tags[i];
  }
  out += "\n";
  out += "Visibility: " + record->frontMatter.visibility + "\n";
  out += "Type: " + record->frontMatter.type + "\n";
  out += "Updated: " + record->frontMatter.updated + "\n";
  const FrontMatter& fm = record->frontMatter;
  out += scheduleSummary(fm.type, fm.due, fm.recur, fm.done, localTodayIso());

  // Same one-hop-both-directions shape as the stdio transport's
  // get_document (McpServer.cpp) -- kept in sync by hand, see this file's
  // own header comment on why this is a separate implementation.
  if (const auto links = graph.directLinks(record->path, kIncludePrivate)) {
    out += "Links: ";
    for (size_t i = 0; i < links->outgoing.size(); ++i) {
      if (i) out += ", ";
      out += links->outgoing[i];
    }
    out += "\n";
    out += "Backlinks: ";
    for (size_t i = 0; i < links->incoming.size(); ++i) {
      if (i) out += ", ";
      out += links->incoming[i];
    }
    out += "\n";
  }
  out += mcp::attachmentsLine(mcp::listAttachmentsOf(attachments, record->path));

  out += "\n---\n\n";
  out += record->body;
  return toolTextResult(out);
}

Json::Value handleListTags(NavQueries& nav) {
  Json::Value arr(Json::arrayValue);
  for (const auto& t : nav.tagCounts(kIncludePrivate)) {
    Json::Value item;
    item["tag"] = t.tag;
    item["count"] = static_cast<Json::Int64>(t.count);
    arr.append(item);
  }
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return toolTextResult(Json::writeString(writer, arr));
}

Json::Value handleListDocuments(FtsSearch& search, const Json::Value& args) {
  SearchQuery q;
  q.includePrivate = kIncludePrivate;
  q.limit = mcp::clampToolLimit(args.get("limit", 50).asInt64(), 50);
  q.offset = mcp::clampToolOffset(args.get("offset", 0).asInt64());
  if (args.isMember("tag") && args["tag"].isString()) q.tag = args["tag"].asString();
  if (args.isMember("type") && args["type"].isString()) q.docType = args["type"].asString();
  if (args.isMember("folder") && args["folder"].isString()) {
    q.folderPrefix = args["folder"].asString();
  }
  Json::Value arr(Json::arrayValue);
  for (const auto& item : search.search(q)) {
    Json::Value j;
    j["path"] = item.path;
    j["title"] = item.title;
    j["visibility"] = item.visibility;
    j["type"] = item.docType;
    Json::Value tags(Json::arrayValue);
    for (const auto& t : item.tags) tags.append(t);
    j["tags"] = tags;
    j["updated"] = item.updatedAt;
    j["excerpt"] = item.snippet;
    arr.append(j);
  }
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return toolTextResult(Json::writeString(writer, arr));
}

// Same whitelisted DSL as GET /api/query, the stdio server's run_query
// (McpServer.cpp), and the Draft/Chat agent's run_query_block
// (AgentRuntime.cpp) -- one implementation, QueryBlocks::parseAndRun,
// exposed identically everywhere instead of reimplemented per transport.
Json::Value handleRunQuery(QueryBlocks& queryBlocks, const Json::Value& args) {
  if (!args.isMember("query") || !args["query"].isString()) {
    return toolTextResult("missing 'query'", true);
  }
  const auto result = queryBlocks.parseAndRun(args["query"].asString(), kIncludePrivate);
  if (!result.ok) {
    // A parse error (typo'd key) must surface as an actual tool error,
    // never as "ran fine, zero rows" -- same rule QueryBlocks.h documents.
    return toolTextResult(result.error, true);
  }
  Json::Value arr(Json::arrayValue);
  for (const auto& row : result.rows) {
    Json::Value j;
    j["path"] = row.path;
    j["title"] = row.title;
    j["visibility"] = row.visibility;
    j["updatedAt"] = row.updatedAt;
    j["tags"] = row.tagsFlat;
    if (!row.status.empty()) {
      j["due"] = row.due;
      j["status"] = row.status;
      j["missed"] = row.missed;
    }
    arr.append(j);
  }
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return toolTextResult(Json::writeString(writer, arr));
}

// Same engine as /calendar and GET /api/calendar (CalendarQueries.cpp) --
// recurring series already expanded into concrete per-day occurrences.
Json::Value handleGetCalendarEvents(CalendarQueries& calendarQueries, const Json::Value& args) {
  if (!args.isMember("start") || !args["start"].isString() || !args.isMember("end") ||
      !args["end"].isString()) {
    return toolTextResult("missing 'start' or 'end'", true);
  }
  const std::string folder =
      args.isMember("folder") && args["folder"].isString() ? args["folder"].asString() : "";
  std::vector<std::string> tags;
  if (args.isMember("tags") && args["tags"].isArray()) {
    for (const auto& t : args["tags"]) {
      if (t.isString()) tags.push_back(t.asString());
    }
  }
  const auto events = calendarQueries.eventsBetween(args["start"].asString(),
                                                     args["end"].asString(), kIncludePrivate,
                                                     folder, tags);
  Json::Value arr(Json::arrayValue);
  for (const auto& ev : events) {
    Json::Value j;
    j["path"] = ev.path;
    j["title"] = ev.title;
    j["visibility"] = ev.visibility;
    j["date"] = ev.date;
    j["time"] = ev.time;
    j["kind"] = ev.kind;
    j["status"] = ev.status;
    arr.append(j);
  }
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return toolTextResult(Json::writeString(writer, arr));
}

// `source` is "remote:" -- prefixed distinctly from the stdio server's
// plain "create_document"/"update_document"/"attach_file" tool_name values in the SAME
// mcp_audit_log table, so an admin reviewing it can tell local-stdio and
// remote-HTTP writes apart at a glance without a schema change (a
// `source` column would need its own migration; this needs none).
Json::Value handleCreateDocument(DocumentService& documents, McpAuditLog& auditLog,
                                  const Json::Value& args, const std::string& tokenLabel,
                                  bool skillWrite) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  const std::string path = args["path"].asString();

  DocumentInput input;
  input.title = args.get("title", "").asString();
  input.body = args.get("body", "").asString();
  input.type = args.get("type", "").asString();
  input.due = args.get("due", "").asString();
  input.recur = args.get("recur", "").asString();
  if (args.isMember("done")) input.done = args["done"].asString();
  if (args.isMember("description")) input.description = args["description"].asString();
  input.visibility = args.get("visibility", "private").asString();
  if (args.isMember("tags") && args["tags"].isArray()) {
    for (const auto& t : args["tags"]) {
      if (t.isString()) input.tags.push_back(t.asString());
    }
  }

  try {
    if (!skillWrite) rejectSkillType(input.type);
    const auto rec = documents.create(path, input);
    auditLog.record("remote:create_document", path, true, "created", tokenLabel);
    return toolTextResult("Created " + rec.path);
  } catch (const DocumentAlreadyExistsError&) {
    auditLog.record("remote:create_document", path, false,
                     "a document already exists at that path", tokenLabel);
    return toolTextResult("a document already exists at that path", true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:create_document", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::filesystem::filesystem_error& e) {
    // The audit log keeps the full detail (it's admin-only, DB-stored,
    // recorded for exactly this kind of forensic value) -- but the value
    // handed back to the calling MCP client over the open-internet remote
    // transport must not carry the absolute on-disk vault path embedded in
    // filesystem_error::what(). Same "internal path never reaches the
    // caller" rule as every route in DocumentRoutes.cpp/FolderRoutes.cpp/
    // VersionRoutes.cpp, arguably higher stakes here: this IS the public
    // HTTP surface (docs/mcp.md's "Remote (HTTP) transport").
    auditLog.record("remote:create_document", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::exception& e) {
    auditLog.record("remote:create_document", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

Json::Value handleUpdateDocument(DocumentService& documents, McpAuditLog& auditLog,
                                  const Json::Value& args, const std::string& tokenLabel,
                                  bool skillWrite) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  const std::string path = args["path"].asString();

  try {
    const DocumentRecord existing = documents.get(path);
    if (!skillWrite) rejectSkillType(existing.frontMatter.type);

    DocumentInput input;
    input.title = args.get("title", existing.frontMatter.title).asString();
    input.body = args.get("body", existing.body).asString();
    input.type = args.get("type", existing.frontMatter.type).asString();
    input.due = args.get("due", existing.frontMatter.due).asString();
    input.recur = args.get("recur", existing.frontMatter.recur).asString();
    input.done = args.get("done", existing.frontMatter.done).asString();
    input.visibility = args.get("visibility", existing.frontMatter.visibility).asString();
    if (args.isMember("description")) input.description = args["description"].asString();
    input.tags = existing.frontMatter.tags;
    if (args.isMember("tags") && args["tags"].isArray()) {
      input.tags.clear();
      for (const auto& t : args["tags"]) {
        if (t.isString()) input.tags.push_back(t.asString());
      }
    }

    if (!skillWrite) rejectSkillType(input.type);
    const auto rec = documents.update(path, input);
    auditLog.record("remote:update_document", path, true, "updated", tokenLabel);
    return toolTextResult("Updated " + rec.path);
  } catch (const DocumentNotFoundError&) {
    auditLog.record("remote:update_document", path, false, "document not found", tokenLabel);
    return toolTextResult("document not found: " + path, true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:update_document", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::filesystem::filesystem_error& e) {
    // See handleCreateDocument's identical catch above for why this can't
    // fall through to the generic e.what() catch below.
    auditLog.record("remote:update_document", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const Json::Exception&) {
    auditLog.record("remote:update_document", path, false, "invalid arguments", tokenLabel);
    return toolTextResult(std::string(mcp::kInvalidToolArguments), true);
  } catch (const std::exception& e) {
    auditLog.record("remote:update_document", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

// Same operation as the web UI's Done button and the stdio complete_task
// (DocumentService::completeTask).
Json::Value handleCompleteTask(DocumentService& documents, McpAuditLog& auditLog,
                                const Json::Value& args, const std::string& tokenLabel) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  const std::string path = args["path"].asString();
  std::optional<std::string> occurrence;
  if (args.isMember("occurrence")) occurrence = args["occurrence"].asString();

  try {
    const std::string doneBefore = documents.get(path).frontMatter.done;
    const auto rec = documents.completeTask(path, occurrence);
    const FrontMatter& fm = rec.frontMatter;
    const std::string state =
        describeTaskState(taskState(fm.due, fm.recur, fm.done, localTodayIso()));
    if (fm.done == doneBefore) {
      auditLog.record("remote:complete_task", rec.path, true, "unchanged", tokenLabel);
      return toolTextResult("Nothing to close in " + rec.path + " (" + state + ")");
    }
    auditLog.record("remote:complete_task", rec.path, true, "done: " + fm.done, tokenLabel);
    return toolTextResult("Closed " + rec.path + " through " + fm.done + " (now " + state + ")");
  } catch (const DocumentNotFoundError&) {
    auditLog.record("remote:complete_task", path, false, "document not found", tokenLabel);
    return toolTextResult("document not found: " + path, true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:complete_task", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const NotATaskError&) {
    auditLog.record("remote:complete_task", path, false, "not a task", tokenLabel);
    return toolTextResult("not a task: only a document with type \"task\" can be completed",
                          true);
  } catch (const InvalidTaskCompletionError& e) {
    auditLog.record("remote:complete_task", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  } catch (const std::filesystem::filesystem_error& e) {
    // See handleCreateDocument's identical catch for why this can't fall
    // through to the generic e.what() catch below.
    auditLog.record("remote:complete_task", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::exception& e) {
    auditLog.record("remote:complete_task", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

// Same operation as the web UI's move and the stdio move_document
// (DocumentService::rename), refused when it would rewrite a skill unless
// skill writes are on.
Json::Value handleMoveDocument(DocumentService& documents, McpAuditLog& auditLog,
                               const Json::Value& args, const std::string& tokenLabel,
                               bool skillWrite) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  const std::string path = args["path"].asString();
  if (!args.isMember("new_path") || !args["new_path"].isString() ||
      args["new_path"].asString().empty()) {
    auditLog.record("remote:move_document", path, false, "missing new_path", tokenLabel);
    return toolTextResult("missing 'new_path'", true);
  }
  const std::string newPath = args["new_path"].asString();
  try {
    const auto rewritten = skillWrite ? documents.documentsRewrittenByRename(path, newPath)
                                      : rewritesForModelFacingMove(documents, path, newPath);
    const auto moved = documents.rename(path, newPath);
    const auto linkers = std::count_if(rewritten.begin(), rewritten.end(),
                                       [&](const std::string& p) { return p != path; });
    auditLog.record("remote:move_document", path, true, moved.path, tokenLabel);
    std::string message = "Moved " + path + " to " + moved.path + "; rewrote links in " +
                          std::to_string(linkers) + " other document(s)";
    if (const auto change = skillNameChange(moved.frontMatter.type, path, moved.path)) {
      message += "; " + describeSkillNameChange(*change);
    }
    return toolTextResult(message);
  } catch (const DocumentNotFoundError&) {
    auditLog.record("remote:move_document", path, false, "document not found", tokenLabel);
    return toolTextResult("document not found: " + path, true);
  } catch (const DocumentAlreadyExistsError& e) {
    auditLog.record("remote:move_document", path, false, "destination exists", tokenLabel);
    return toolTextResult(e.what(), true);
  } catch (const SkillDocumentReadOnlyError& e) {
    auditLog.record("remote:move_document", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  } catch (const InvalidDocumentMoveError& e) {
    auditLog.record("remote:move_document", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:move_document", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::filesystem::filesystem_error& e) {
    auditLog.record("remote:move_document", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::exception& e) {
    auditLog.record("remote:move_document", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

// content_base64 is the in-memory path for small files. Large files on
// this HTTP transport cannot use source_path (that would read arbitrary
// files off the wiki host) — call attach_file_begin, then PUT the raw
// bytes to /mcp/uploads/{id}. Stdio wiki-mcp still uses source_path.
constexpr size_t kMaxEncodedAttachmentBytes = 36ull * 1024 * 1024;

Json::Value handleAttachFile(DocumentService& documents, AttachmentService& attachments,
                              McpAuditLog& auditLog, const Json::Value& args,
                              const std::string& tokenLabel, bool skillWrite) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  const std::string path = args["path"].asString();
  const bool hasSource = args.isMember("source_path") && args["source_path"].isString() &&
                          !args["source_path"].asString().empty();
  const bool hasB64 = args.isMember("content_base64") && args["content_base64"].isString();
  if (hasSource) {
    auditLog.record("remote:attach_file", path, false,
                     "source_path is not available on remote MCP", tokenLabel);
    return toolTextResult(
        "source_path is only available on local stdio wiki-mcp; copying a "
        "path on this HTTP server would read arbitrary host files. For a "
        "small file pass content_base64; for a large file call "
        "attach_file_begin, then PUT the bytes to /mcp/uploads/{upload_id}.",
        true);
  }
  if (!hasB64) {
    return toolTextResult("missing 'content_base64'", true);
  }
  std::string filename = args.get("filename", "").asString();
  if (filename.empty()) {
    return toolTextResult("missing 'filename'", true);
  }
  const std::string raw = args["content_base64"].asString();
  if (raw.size() > kMaxEncodedAttachmentBytes) {
    auditLog.record("remote:attach_file", path, false,
                     "content_base64 is too large; use attach_file_begin", tokenLabel);
    return toolTextResult(
        "content_base64 is too large for this JSON transport; call "
        "attach_file_begin and PUT the raw bytes to /mcp/uploads/{upload_id}",
        true);
  }
  const auto decoded = wikicore::util::decodeBase64(wikicore::util::stripDataUrlPrefix(raw));
  if (!decoded) {
    auditLog.record("remote:attach_file", path, false, "invalid base64", tokenLabel);
    return toolTextResult("invalid base64", true);
  }

  try {
    const auto owner = documents.get(path);
    if (!skillWrite) rejectSkillType(owner.frontMatter.type);
    const auto attached =
        attachFileAndLink(documents, attachments, path, filename, *decoded);
    auditLog.record("remote:attach_file", path, true, attached.info.relativePath, tokenLabel);
    return toolTextResult("Attached " + attached.info.relativePath + " (" +
                          std::to_string(attached.info.size) + " bytes, " +
                          attached.info.mimeType + ")\nInserted markdown: " +
                          attached.markdownLink);
  } catch (const DocumentNotFoundError&) {
    auditLog.record("remote:attach_file", path, false, "document not found", tokenLabel);
    return toolTextResult("document not found: " + path, true);
  } catch (const AttachmentRejectedError& e) {
    auditLog.record("remote:attach_file", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:attach_file", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::filesystem::filesystem_error& e) {
    auditLog.record("remote:attach_file", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::exception& e) {
    auditLog.record("remote:attach_file", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

Json::Value handleAttachFileBegin(DocumentService& documents, McpUploadStaging& staging,
                                   McpAuditLog& auditLog, const Json::Value& args,
                                   const std::string& tokenLabel, bool skillWrite) {
  if (!args.isMember("path") || !args["path"].isString() || args["path"].asString().empty()) {
    return toolTextResult("missing 'path'", true);
  }
  if (!args.isMember("filename") || !args["filename"].isString() ||
      args["filename"].asString().empty()) {
    return toolTextResult("missing 'filename'", true);
  }
  const std::string path = args["path"].asString();
  const std::string filename = args["filename"].asString();
  try {
    const auto owner = documents.get(path);  // must exist, same as attach_file
    if (!skillWrite) rejectSkillType(owner.frontMatter.type);
    const std::string id = staging.begin(path, filename, tokenLabel);
    auditLog.record("remote:attach_file_begin", path, true, id, tokenLabel);
    std::string msg;
    msg += "upload_id: ";
    msg += id;
    msg += "\nPUT the raw file bytes to /mcp/uploads/";
    msg += id;
    msg += " (same host and URL prefix as this MCP endpoint; "
           "if MCP is at https://example/wiki/mcp, PUT "
           "https://example/wiki/mcp/uploads/";
    msg += id;
    msg += "). No Authorization header on that PUT — the upload_id is the "
           "capability secret. Multipart POST with field name 'file' also "
           "works. The document is updated with a markdown link when the "
           "upload completes. Ticket expires in 1 hour.";
    return toolTextResult(msg);
  } catch (const DocumentNotFoundError&) {
    auditLog.record("remote:attach_file_begin", path, false, "document not found", tokenLabel);
    return toolTextResult("document not found: " + path, true);
  } catch (const PathTraversalError&) {
    auditLog.record("remote:attach_file_begin", path, false, "path traversal rejected", tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::filesystem::filesystem_error& e) {
    auditLog.record("remote:attach_file_begin", path, false, e.what(), tokenLabel);
    return toolTextResult("invalid path", true);
  } catch (const std::exception& e) {
    auditLog.record("remote:attach_file_begin", path, false, e.what(), tokenLabel);
    return toolTextResult(e.what(), true);
  }
}

// Present-but-wrong-type optional arguments get the shared wrong-type error,
// the same as a jsoncpp type mismatch does in callTool.
struct InvalidArguments {};

std::optional<long long> optionalNumberArg(const Json::Value& args, const char* key) {
  if (!args.isMember(key)) return std::nullopt;
  if (!args[key].isNumeric()) throw InvalidArguments{};
  return args[key].asInt64();
}

std::optional<std::string> optionalStringArg(const Json::Value& args, const char* key) {
  if (!args.isMember(key)) return std::nullopt;
  if (!args[key].isString()) throw InvalidArguments{};
  return args[key].asString();
}

Json::Value attachmentToJson(const std::string& documentPath, const AttachmentInfo& info) {
  Json::Value j;
  j["document"] = documentPath;
  j["path"] = info.relativePath;
  j["mimeType"] = info.mimeType;
  j["size"] = static_cast<Json::Int64>(info.size);
  return j;
}

std::string prettyJson(const Json::Value& value) {
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "  ";
  return Json::writeString(writer, value);
}

Json::Value handleListAttachments(FtsSearch& search, DocumentService& documents,
                                  AttachmentService& attachments, const Json::Value& args) {
  const auto path = optionalStringArg(args, "path");
  const auto folder = optionalStringArg(args, "folder");
  if (path && folder) return toolTextResult("pass either path or folder, not both", true);

  Json::Value out;
  Json::Value arr(Json::arrayValue);
  if (path) {
    std::optional<DocumentRecord> doc;
    try {
      doc = documents.get(*path);
    } catch (const DocumentNotFoundError&) {
    } catch (const PathTraversalError&) {
    }
    if (!doc || (doc->frontMatter.visibility != "public" && !kIncludePrivate)) {
      return toolTextResult("document not found: " + *path, true);
    }
    for (const auto& info : mcp::listAttachmentsOf(attachments, doc->path)) {
      arr.append(attachmentToJson(doc->path, info));
    }
    out["attachments"] = arr;
    return toolTextResult(prettyJson(out));
  }

  const int limit = mcp::clampToolLimit(optionalNumberArg(args, "limit").value_or(50), 50);
  const int offset = mcp::clampToolOffset(optionalNumberArg(args, "offset").value_or(0));
  const mcp::AttachmentPage page = mcp::listAttachmentsInFolder(
      search, attachments, folder.value_or(""), limit, offset, kIncludePrivate);
  for (const auto& a : page.attachments) arr.append(attachmentToJson(a.documentPath, a.info));
  out["attachments"] = arr;
  out["documents_scanned"] = page.documentsScanned;
  if (page.nextOffset) out["next_offset"] = *page.nextOffset;
  return toolTextResult(prettyJson(out));
}

constexpr std::string_view kRemoteBinaryHint =
    "Binary content is not returned inline: call get_attachment_begin with this path, then GET "
    "/mcp/downloads/{download_id} to save the file.";

Json::Value handleGetAttachment(const VaultRepository& vault, DocumentService& documents,
                                AttachmentService& attachments, const Json::Value& args) {
  const auto path = optionalStringArg(args, "path");
  if (!path || path->empty()) return toolTextResult("missing 'path'", true);
  const auto offset = optionalNumberArg(args, "offset");
  const auto length = optionalNumberArg(args, "length");
  if (optionalStringArg(args, "dest_path")) {
    return toolTextResult(
        "dest_path is only available on local stdio wiki-mcp; writing a path on this HTTP "
        "server would write files on the wiki host. Call get_attachment_begin, then GET "
        "/mcp/downloads/{download_id}.",
        true);
  }

  const auto attachment =
      mcp::findReadableAttachment(vault, documents, attachments, *path, kIncludePrivate);
  if (!attachment) return toolTextResult("attachment not found: " + *path, true);
  try {
    const mcp::AttachmentContent content =
        mcp::readAttachmentForModel(*attachment, offset, length, kRemoteBinaryHint);
    Json::Value result = toolTextResult(content.text);
    if (content.imageBase64) {
      Json::Value image;
      image["type"] = "image";
      image["data"] = *content.imageBase64;
      image["mimeType"] = content.imageMimeType;
      result["content"].append(image);
    }
    return result;
  } catch (const mcp::AttachmentToolError& e) {
    return toolTextResult(e.what(), true);
  } catch (const std::filesystem::filesystem_error&) {
    return toolTextResult("attachment could not be read", true);
  } catch (const std::exception& e) {
    return toolTextResult(e.what(), true);
  }
}

Json::Value handleGetAttachmentBegin(const VaultRepository& vault, DocumentService& documents,
                                     AttachmentService& attachments, McpDownloadTickets& tickets,
                                     const Json::Value& args) {
  const auto path = optionalStringArg(args, "path");
  if (!path || path->empty()) return toolTextResult("missing 'path'", true);
  const auto attachment =
      mcp::findReadableAttachment(vault, documents, attachments, *path, kIncludePrivate);
  if (!attachment) return toolTextResult("attachment not found: " + *path, true);

  const std::string id = tickets.issue(attachment->info.relativePath);
  return toolTextResult(
      "download_id: " + id + "\nGET /mcp/downloads/" + id +
      " (same host and URL prefix as this MCP endpoint; if MCP is at "
      "https://example/wiki/mcp, GET https://example/wiki/mcp/downloads/" + id +
      "). No Authorization header on that GET: the download_id is the capability secret. "
      "Single use, expires in 15 minutes.\nFile: " + attachment->info.relativePath + " (" +
      std::to_string(attachment->info.size) + " bytes, " + attachment->info.mimeType + ")");
}

}  // namespace

void registerRemoteMcpRoutes(HttpAppFramework& app, McpRemoteConfig& remoteConfig,
                              RateLimiter& rateLimiter, FtsSearch& search, NavQueries& nav,
                              IndexUpdater& indexUpdater, DocumentService& documents,
                              AttachmentService& attachments, const VaultRepository& vault,
                              McpUploadStaging& mcpUploads, McpDownloadTickets& mcpDownloads,
                              McpAuditLog& auditLog, QueryBlocks& queryBlocks,
                              CalendarQueries& calendarQueries, GraphQueries& graph,
                              const SkillCatalog& skills, bool trustProxyHeaders) {
  app.registerHandler(
      "/mcp",
      [&remoteConfig, &rateLimiter, &search, &nav, &indexUpdater, &documents, &attachments,
       &vault, &mcpUploads, &mcpDownloads, &auditLog, &queryBlocks, &calendarQueries, &graph,
       &skills, trustProxyHeaders](const HttpRequestPtr& req,
                   std::function<void(const HttpResponsePtr&)>&& callback) {
        // Feature off -> plain 404, indistinguishable from "this route
        // never existed" (see this file's own header comment on why:
        // no hint to an anonymous prober about whether a token would
        // even help).
        const RemoteMcpSettings settings = remoteConfig.get();
        if (!settings.enabled) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k404NotFound);
          callback(resp);
          return;
        }

        const std::string ip = clientIp(req, trustProxyHeaders);

        // Rate limit BEFORE spending any work on token verification --
        // blunts brute-force token guessing the same way /login's own
        // limiter blunts password guessing (AuthRoutes.cpp).
        if (!rateLimiter.allow(ip)) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k429TooManyRequests);
          callback(resp);
          return;
        }

        // IP allowlist before the token: an address outside it gets 403
        // whether or not its token is valid, so the status code cannot be
        // used to confirm a stolen token from elsewhere, and such a
        // request never touches the token's last_used_at.
        if (!remoteConfig.isIpAllowed(ip)) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k403Forbidden);
          callback(resp);
          return;
        }

        const std::string authHeader = req->getHeader("Authorization");
        constexpr std::string_view kBearerPrefix = "Bearer ";
        const bool hasBearer = authHeader.size() > kBearerPrefix.size() &&
                                authHeader.compare(0, kBearerPrefix.size(), kBearerPrefix) == 0;
        const std::string token = hasBearer ? authHeader.substr(kBearerPrefix.size()) : "";
        const auto tokenMatch = hasBearer ? remoteConfig.verifyToken(token)
                                           : McpRemoteConfig::TokenMatch{};
        if (!tokenMatch.matched) {
          rateLimiter.recordFailure(ip);
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k401Unauthorized);
          callback(resp);
          return;
        }
        rateLimiter.recordSuccess(ip);

        auto json = req->getJsonObject();
        if (!json || !json->isObject() || !json->isMember("method")) {
          callback(HttpResponse::newHttpJsonResponse(
              jsonRpcError(Json::Value(), -32700, "Parse error")));
          return;
        }
        const Json::Value& request = *json;
        const bool isNotification = !request.isMember("id");
        const Json::Value id = isNotification ? Json::Value() : request["id"];
        if (!request["method"].isString()) {
          callback(HttpResponse::newHttpJsonResponse(
              jsonRpcError(id, -32600, "Invalid Request: 'method' must be a string")));
          return;
        }
        const std::string method = request["method"].asString();
        Json::Value params = request.get("params", Json::Value(Json::objectValue));
        if (params.isNull()) params = Json::Value(Json::objectValue);
        if (!params.isObject()) {
          callback(HttpResponse::newHttpJsonResponse(
              jsonRpcError(id, -32602, "Invalid params: 'params' must be an object")));
          return;
        }

        // nullopt = no such tool (a protocol error, not a tool error).
        const auto callTool = [&](const std::string& toolName,
                                  const Json::Value& args) -> std::optional<Json::Value> {
          Json::Value result;
          // jsoncpp throws on a type mismatch (asInt() of an object, isMember()
          // of a string). Wrong-type input is a tool error the model can
          // correct, not a server failure.
          try {
            if (toolName == "search_documents") {
              result = handleSearchDocuments(search, args);
            } else if (toolName == "get_document") {
              result = handleGetDocument(documents, attachments, indexUpdater, graph, args);
            } else if (toolName == "list_tags") {
              result = handleListTags(nav);
            } else if (toolName == "list_documents") {
              result = handleListDocuments(search, args);
            } else if (toolName == "run_query") {
              result = handleRunQuery(queryBlocks, args);
            } else if (toolName == "get_calendar_events") {
              result = handleGetCalendarEvents(calendarQueries, args);
            } else if (toolName == "list_attachments") {
              result = handleListAttachments(search, documents, attachments, args);
            } else if (toolName == "get_attachment") {
              result = handleGetAttachment(vault, documents, attachments, args);
            } else if (toolName == "get_attachment_begin") {
              result = handleGetAttachmentBegin(vault, documents, attachments, mcpDownloads, args);
            } else if (toolName == "create_document") {
              // Enforced HERE too, not just by omitting it from
              // tools/list -- a client that calls a tool by name it was
              // never advertised must still be refused, the same
              // "listing something as protected proves nothing on its
              // own" discipline as every filter/route check elsewhere in
              // this app.
              result = settings.writeEnabled
                           ? handleCreateDocument(documents, auditLog, args, tokenMatch.label,
                                                  settings.skillWriteEnabled)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else if (toolName == "update_document") {
              result = settings.writeEnabled
                           ? handleUpdateDocument(documents, auditLog, args, tokenMatch.label,
                                                  settings.skillWriteEnabled)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else if (toolName == "complete_task") {
              result = settings.writeEnabled
                           ? handleCompleteTask(documents, auditLog, args, tokenMatch.label)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else if (toolName == "move_document") {
              result = settings.writeEnabled
                           ? handleMoveDocument(documents, auditLog, args, tokenMatch.label,
                                                settings.skillWriteEnabled)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else if (toolName == "attach_file") {
              result = settings.writeEnabled
                           ? handleAttachFile(documents, attachments, auditLog, args,
                                               tokenMatch.label, settings.skillWriteEnabled)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else if (toolName == "attach_file_begin") {
              result = settings.writeEnabled
                           ? handleAttachFileBegin(documents, mcpUploads, auditLog, args,
                                                    tokenMatch.label, settings.skillWriteEnabled)
                           : toolTextResult("write access is disabled for remote MCP", true);
            } else {
              return std::nullopt;
            }
          } catch (const Json::Exception&) {
            const bool isWriteTool = toolName == "create_document" ||
                                     toolName == "update_document" ||
                                     toolName == "complete_task" ||
                                     toolName == "move_document" ||
                                     toolName == "attach_file" ||
                                     toolName == "attach_file_begin";
            if (isWriteTool) {
              const std::string path = args.isObject() && args["path"].isString()
                                           ? args["path"].asString()
                                           : std::string();
              auditLog.record("remote:" + toolName, path, false, "invalid arguments",
                               tokenMatch.label);
            }
            return toolTextResult(std::string(mcp::kInvalidToolArguments), true);
          } catch (const InvalidArguments&) {
            return toolTextResult(std::string(mcp::kInvalidToolArguments), true);
          }
          return result;
        };

        const auto protocolVersionHeader = headerValue(req, "mcp-protocol-version");
        const mcp::RequestMeta meta = readRequestMeta(params);
        if (method != "initialize" && mcp::isModernRequest(meta, protocolVersionHeader)) {
          // Bearer auth already keeps a DNS-rebinding page out; the Origin
          // check is what 2026-07-28 additionally mandates for this transport.
          const std::string& origin = req->getHeader("origin");
          if (!origin.empty() && !mcp::originMatchesHost(origin, req->getHeader("host"))) {
            callback(emptyResponse(k403Forbidden));
            return;
          }
          if (isNotification) {
            callback(emptyResponse(k202Accepted));
            return;
          }
          if (const auto err = mcp::checkRequiredMeta(meta)) {
            callback(jsonResponse(protocolErrorBody(id, *err), k400BadRequest));
            return;
          }
          const std::string nameField = method == "resources/read" ? "uri" : "name";
          std::optional<std::string> bodyName;
          if (params.isMember(nameField) && params[nameField].isString()) {
            bodyName = params[nameField].asString();
          }
          const mcp::ModernHttpHeaders headers{protocolVersionHeader,
                                               headerValue(req, "mcp-method"),
                                               headerValue(req, "mcp-name")};
          if (const auto err = mcp::checkModernHttpHeaders(headers, *meta.protocolVersion, method,
                                                           bodyName)) {
            callback(jsonResponse(protocolErrorBody(id, *err), k400BadRequest));
            return;
          }
          if (const auto err = mcp::checkProtocolVersion(*meta.protocolVersion)) {
            callback(jsonResponse(protocolErrorBody(id, *err), k400BadRequest));
            return;
          }

          if (method == "server/discover") {
            Json::Value result;
            result["resultType"] = "complete";
            result["supportedVersions"] = supportedVersionsValue();
            result["capabilities"] = toJsonCpp(mcp::modernServerCapabilities());
            result["_meta"] = modernResultMeta();
            result["ttlMs"] = static_cast<Json::Int64>(mcp::kDiscoverTtlMs);
            result["cacheScope"] = "public";
            callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, result)));
            return;
          }
          if (method == "tools/list") {
            Json::Value result = buildToolsList(settings.writeEnabled, settings.skillWriteEnabled);
            result["resultType"] = "complete";
            result["_meta"] = modernResultMeta();
            result["ttlMs"] = static_cast<Json::Int64>(mcp::kToolsListTtlMs);
            result["cacheScope"] = "public";
            callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, result)));
            return;
          }
          if (method == "tools/call") {
            if (!bodyName) {
              callback(HttpResponse::newHttpJsonResponse(
                  jsonRpcError(id, mcp::kErrorInvalidParams, "missing 'name'")));
              return;
            }
            auto result =
                callTool(*bodyName, params.get("arguments", Json::Value(Json::objectValue)));
            if (!result) {
              callback(HttpResponse::newHttpJsonResponse(
                  jsonRpcError(id, mcp::kErrorInvalidParams, "Tool not found: " + *bodyName)));
              return;
            }
            (*result)["resultType"] = "complete";
            (*result)["_meta"] = modernResultMeta();
            callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, *result)));
            return;
          }
          if (mcp::isSkillsMethod(method)) {
            const mcp::MethodOutcome outcome =
                mcp::handleSkillsMethod(method, toNlohmann(params), skills, kIncludePrivate);
            if (outcome.error) {
              callback(HttpResponse::newHttpJsonResponse(protocolErrorBody(id, *outcome.error)));
              return;
            }
            Json::Value result = toJsonCpp(outcome.result);
            result["_meta"] = modernResultMeta();
            callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, result)));
            return;
          }
          callback(jsonResponse(
              jsonRpcError(id, mcp::kErrorMethodNotFound, "Method not found: " + method),
              k404NotFound));
          return;
        }

        if (method == "notifications/initialized") {
          // A notification gets no response body at all (JSON-RPC 2.0) --
          // 202 Accepted, empty, matching the Streamable HTTP transport's
          // documented behavior for a request with nothing to reply to.
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k202Accepted);
          callback(resp);
          return;
        }

        if (method == "initialize") {
          Json::Value result;
          result["protocolVersion"] = std::string(mcp::kLegacyProtocolVersion);
          Json::Value capabilities;
          capabilities["tools"] = Json::Value(Json::objectValue);
          result["capabilities"] = capabilities;
          result["serverInfo"] = serverInfoValue();
          callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, result)));
          return;
        }

        if (method == "tools/list") {
          callback(HttpResponse::newHttpJsonResponse(
              jsonRpcResult(id, buildToolsList(settings.writeEnabled, settings.skillWriteEnabled))));
          return;
        }

        if (method == "tools/call") {
          if (!params.isMember("name") || !params["name"].isString()) {
            callback(HttpResponse::newHttpJsonResponse(
                jsonRpcError(id, -32602, "missing 'name'")));
            return;
          }
          const std::string toolName = params["name"].asString();
          const Json::Value args = params.get("arguments", Json::Value(Json::objectValue));

          const auto result = callTool(toolName, args);
          if (!result) {
            callback(HttpResponse::newHttpJsonResponse(
                jsonRpcError(id, -32602, "Tool not found: " + toolName)));
            return;
          }
          callback(HttpResponse::newHttpJsonResponse(jsonRpcResult(id, *result)));
          return;
        }

        callback(HttpResponse::newHttpJsonResponse(
            jsonRpcError(id, -32601, "Method not found: " + method)));
      },
      {Post});

  // PUT/POST /mcp/uploads/{uuid} — the follow-up to attach_file_begin.
  // Knowing the UUID is the capability (no Bearer). Same enabled / IP
  // allowlist / writeEnabled gates as POST /mcp; the token stays off this
  // path so an agent can `curl -T file.pdf` without pasting it.
  app.registerHandlerViaRegex(
      "^/mcp/uploads/([0-9a-fA-F-]{36})$",
      [&remoteConfig, &rateLimiter, &documents, &attachments, &mcpUploads, &auditLog,
       trustProxyHeaders](
          const HttpRequestPtr& req,
          std::function<void(const HttpResponsePtr&)>&& callback,
          const std::string& uploadId) {
        const RemoteMcpSettings settings = remoteConfig.get();
        if (!settings.enabled) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k404NotFound);
          callback(resp);
          return;
        }

        const std::string ip = clientIp(req, trustProxyHeaders);
        if (!rateLimiter.allow(ip)) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k429TooManyRequests);
          callback(resp);
          return;
        }

        if (!remoteConfig.isIpAllowed(ip)) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k403Forbidden);
          callback(resp);
          return;
        }

        if (!settings.writeEnabled) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k403Forbidden);
          callback(resp);
          return;
        }

        const auto ticket = mcpUploads.get(uploadId);
        if (!ticket) {
          auto resp = HttpResponse::newHttpResponse();
          resp->setStatusCode(k404NotFound);
          callback(resp);
          return;
        }

        std::string_view bytes;
        std::string filename = ticket->filename;
        std::string ct = req->getHeader("content-type");
        for (char& c : ct) {
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        // Declared out here because `bytes` may point into its parsed files.
        MultiPartParser parser;
        if (req->contentType() == CT_MULTIPART_FORM_DATA ||
            ct.find("multipart/form-data") != std::string::npos) {
          if (parser.parse(req) != 0 || parser.getFiles().empty()) {
            Json::Value err;
            err["error"] = "expected exactly one uploaded file";
            auto resp = HttpResponse::newHttpJsonResponse(err);
            resp->setStatusCode(k400BadRequest);
            callback(resp);
            return;
          }
          const auto& file = parser.getFiles()[0];
          bytes = file.fileContent();
          if (!file.getFileName().empty()) filename = file.getFileName();
        } else {
          bytes = req->body();
        }
        if (bytes.empty()) {
          Json::Value err;
          err["error"] = "empty upload";
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k400BadRequest);
          callback(resp);
          return;
        }

        try {
          // Re-checked here: the document may have become a skill after
          // attach_file_begin issued the ticket.
          const auto owner = documents.get(ticket->documentPath);
          if (!(settings.writeEnabled && settings.skillWriteEnabled)) {
            rejectSkillType(owner.frontMatter.type);
          }
          const auto attached = attachFileAndLink(documents, attachments,
                                                   ticket->documentPath, filename, bytes);
          mcpUploads.remove(uploadId);
          auditLog.record("remote:attach_file", ticket->documentPath, true,
                           attached.info.relativePath, ticket->tokenLabel);
          Json::Value body;
          body["path"] = attached.info.relativePath;
          body["mimeType"] = attached.info.mimeType;
          body["size"] = static_cast<Json::UInt64>(attached.info.size);
          body["markdownLink"] = attached.markdownLink;
          auto resp = HttpResponse::newHttpJsonResponse(body);
          resp->setStatusCode(k201Created);
          callback(resp);
        } catch (const DocumentNotFoundError&) {
          auditLog.record("remote:attach_file", ticket->documentPath, false,
                           "document not found", ticket->tokenLabel);
          Json::Value err;
          err["error"] = "owning document not found";
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k404NotFound);
          callback(resp);
        } catch (const SkillDocumentReadOnlyError& e) {
          auditLog.record("remote:attach_file", ticket->documentPath, false, e.what(),
                           ticket->tokenLabel);
          Json::Value err;
          err["error"] = e.what();
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k403Forbidden);
          callback(resp);
        } catch (const AttachmentRejectedError& e) {
          auditLog.record("remote:attach_file", ticket->documentPath, false, e.what(), ticket->tokenLabel);
          Json::Value err;
          err["error"] = e.what();
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k400BadRequest);
          callback(resp);
        } catch (const PathTraversalError&) {
          auditLog.record("remote:attach_file", ticket->documentPath, false,
                           "path traversal rejected", ticket->tokenLabel);
          Json::Value err;
          err["error"] = "invalid path";
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k400BadRequest);
          callback(resp);
        } catch (const std::filesystem::filesystem_error& e) {
          auditLog.record("remote:attach_file", ticket->documentPath, false, e.what(), ticket->tokenLabel);
          Json::Value err;
          err["error"] = "invalid path";
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k400BadRequest);
          callback(resp);
        } catch (const std::exception& e) {
          auditLog.record("remote:attach_file", ticket->documentPath, false, e.what(), ticket->tokenLabel);
          Json::Value err;
          err["error"] = e.what();
          auto resp = HttpResponse::newHttpJsonResponse(err);
          resp->setStatusCode(k500InternalServerError);
          callback(resp);
        }
      },
      {Put, Post});

  // GET /mcp/downloads/{uuid} — the follow-up to get_attachment_begin. The
  // single-use id is the capability (no Bearer); same enabled / IP
  // allowlist gates as POST /mcp. The attachment is resolved again here: it
  // may have been deleted since the ticket was issued.
  app.registerHandlerViaRegex(
      "^/mcp/downloads/([0-9a-fA-F-]{36})$",
      [&remoteConfig, &rateLimiter, &vault, &documents, &attachments, &mcpDownloads,
       trustProxyHeaders](const HttpRequestPtr& req,
                          std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& downloadId) {
        const RemoteMcpSettings settings = remoteConfig.get();
        if (!settings.enabled) {
          callback(emptyResponse(k404NotFound));
          return;
        }
        const std::string ip = clientIp(req, trustProxyHeaders);
        if (!rateLimiter.allow(ip)) {
          callback(emptyResponse(k429TooManyRequests));
          return;
        }
        if (!remoteConfig.isIpAllowed(ip)) {
          callback(emptyResponse(k403Forbidden));
          return;
        }

        const auto assetPath = mcpDownloads.redeem(downloadId);
        const auto attachment =
            assetPath ? mcp::findReadableAttachment(vault, documents, attachments, *assetPath,
                                                    kIncludePrivate)
                      : std::nullopt;
        if (!attachment) {
          callback(emptyResponse(k404NotFound));
          return;
        }
        auto resp = HttpResponse::newFileResponse(attachment->fullPath.string(), "", CT_CUSTOM,
                                                  "application/octet-stream");
        resp->addHeader("Content-Disposition",
                        util::contentDispositionAttachment(
                            attachment->fullPath.filename().string()));
        callback(resp);
      },
      {Get});
}

}  // namespace wikicore::controllers
