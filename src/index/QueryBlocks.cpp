#include "index/QueryBlocks.h"

#include "index/CalendarQueries.h"
#include "index/Statement.h"
#include "index/TagFilter.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <sstream>

namespace wikicore::index {

namespace {

std::string trim(const std::string& s) {
  size_t start = s.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) return "";
  size_t end = s.find_last_not_of(" \t\r\n");
  return s.substr(start, end - start + 1);
}

std::string toLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                  [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::vector<std::string> splitComma(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string part;
  while (std::getline(ss, part, ',')) {
    std::string trimmed = trim(part);
    if (!trimmed.empty()) out.push_back(trimmed);
  }
  return out;
}

// Escapes a value that will be used as a LIKE prefix ('folder:') so a
// stray '%'/'_' the admin happens to type in a folder name is matched
// LITERALLY, not as a SQL wildcard -- not a security boundary here
// (only the admin, who already controls every document's content, can
// author a query block at all), but cheap and correct regardless, same
// discipline this codebase applies everywhere else.
std::string escapeLikePattern(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '%' || c == '_' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

// Shared by the `todos:` branch and the plain-documents branch below --
// both filter which DOCUMENTS are in scope by tag the exact same way,
// only the surrounding SELECT/FROM differ.
void appendTagFilter(std::vector<std::string>& whereClauses,
                      std::vector<std::function<void(Statement&, int)>>& binders,
                      const std::vector<std::string>& tags) {
  for (const auto& tag : tags) {
    whereClauses.push_back(kTagFilterClause);
    binders.push_back([tag](Statement& s, int idx) { s.bind(idx, tag); });
  }
}

}  // namespace

QueryBlockResult QueryBlocks::runTasks(const std::string& filter,
                                      const std::vector<std::string>& tags,
                                      const std::string& folder, int limit, bool includePrivate,
                                      const std::string& today, bool showHeader,
                                      const std::vector<std::string>& columns) const {
  std::vector<std::string> whereClauses = {"(? = 1 OR d.visibility = 'public')", "d.doc_type = ?"};
  std::vector<std::function<void(Statement&, int)>> binders = {
      [includePrivate](Statement& s, int idx) {
        s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
      },
      [](Statement& s, int idx) { s.bind(idx, std::string(kTaskType)); }};
  if (!folder.empty()) {
    whereClauses.push_back("d.path LIKE ? ESCAPE '\\'");
    std::string pattern = escapeLikePattern(folder) + "%";
    binders.push_back([pattern](Statement& s, int idx) { s.bind(idx, pattern); });
  }
  appendTagFilter(whereClauses, binders, tags);

  std::string sql =
      "SELECT d.path, d.title, d.visibility, d.updated_at, "
      "COALESCE((SELECT GROUP_CONCAT(t2.name, ', ') FROM document_tags dt2 "
      "JOIN tags t2 ON t2.id = dt2.tag_id WHERE dt2.document_rowid = d.rowid_id), ''), "
      "d.due_at, d.recur, d.done_at "
      "FROM documents d WHERE ";
  for (size_t i = 0; i < whereClauses.size(); ++i) {
    if (i) sql += " AND ";
    sql += whereClauses[i];
  }
  sql += ";";

  Statement stmt(db_.handle(), sql);
  for (size_t i = 0; i < binders.size(); ++i) {
    binders[i](stmt, static_cast<int>(i) + 1);
  }

  std::vector<QueryResultRow> rows;
  while (stmt.step()) {
    const TaskState state =
        taskState(stmt.columnText(5), stmt.columnText(6), stmt.columnText(7), today);
    const bool isDone = state.status == TaskStatus::kDone;
    if ((filter == "open" && isDone) || (filter == "done" && !isDone) ||
        (filter == "overdue" && state.status != TaskStatus::kOverdue)) {
      continue;
    }
    QueryResultRow row{stmt.columnText(0), stmt.columnText(1), stmt.columnText(2),
                       stmt.columnText(3), stmt.columnText(4)};
    row.due = isDone ? stmt.columnText(7).substr(0, 10) : state.nextOpenDate;
    row.status = toString(state.status);
    row.missed = state.missed;
    rows.push_back(std::move(row));
  }

  // Overdue by date, then open by date with undated last, then done with
  // the most recently closed first; path breaks ties.
  auto rank = [](const QueryResultRow& r) {
    if (r.status == "overdue") return 0;
    if (r.status == "open") return r.due.empty() ? 2 : 1;
    return 3;
  };
  std::sort(rows.begin(), rows.end(), [&](const QueryResultRow& a, const QueryResultRow& b) {
    if (rank(a) != rank(b)) return rank(a) < rank(b);
    if (a.due != b.due) return rank(a) == 3 ? a.due > b.due : a.due < b.due;
    return a.path < b.path;
  });
  if (rows.size() > static_cast<size_t>(limit)) rows.resize(static_cast<size_t>(limit));

  QueryBlockResult result;
  result.ok = true;
  result.header = showHeader;
  result.columns = columns;
  result.rows = std::move(rows);
  return result;
}

// ---------------------------------------------------------------------
// Grammar (one `key: value` pair per line, blank lines ignored):
//
//   tag: name[, name...]   -- AND semantics across multiple names;
//                              documents must carry every listed tag
//                              or one of its subtags.
//                              Repeating the `tag:` key on a second line
//                              is a parse error (ambiguous -- would this
//                              replace or extend the first line's list?
//                              rather than guess, refuse).
//   type: name             -- exact match against a document's own
//                              front-matter `type`.
//   folder: path/prefix    -- documents whose path starts with this
//                              (a trailing '/' is NOT implied -- write
//                              "recipes/" explicitly to scope a folder,
//                              matching how folder paths are stored).
//   orphans: true           -- only documents with ZERO visible incoming
//                              [[wiki-link]] backlinks (visibility-gated
//                              the same way as everything else -- a
//                              private document's own outgoing link
//                              never counts for an anonymous caller).
//   broken: true            -- only documents with at least one
//                              [[wiki-link]] whose target is not a
//                              document visible to this caller (missing,
//                              in the trash, or private to an anonymous
//                              caller). Combines with orphans.
//   sort: title|updated|created|path   (default: title)
//   order: asc|desc                    (default: desc for updated/
//                                        created, asc for title/path)
//   limit: 1-100                       (default: 20)
//   search: free text                 -- delegates to the SAME FtsSearch
//                              engine /api/search uses (BM25 + hybrid
//                              semantic ranking via RRF, when embeddings
//                              are configured -- see docs/embeddings.md).
//                              tag/type/folder/limit still apply as
//                              filters on top; results come back
//                              relevance-ranked, so `sort`/`order` and
//                              `orphans` (no defined meaning against a
//                              relevance ranking / no backlink concept in
//                              FtsSearch at all) are parse errors when
//                              combined with `search` -- explicit refusal
//                              rather than silently ignoring one or the
//                              other.
//   todos: open|done|all      -- GFM task-list lines (`- [ ] text` /
//                              `- [x] text`) across every visible
//                              document, not the documents themselves --
//                              one row per checkbox, not per document.
//                              tag/type/folder/limit still apply as
//                              filters on which DOCUMENT an item belongs
//                              to; sort/order/orphans have no meaning
//                              here (items are always ordered by document
//                              path, then position in it) and are parse
//                              errors when combined, same discipline as
//                              `search` above.
//   links: true                -- external `[label](https://...)` links
//                              embedded in a document's own body (an
//                              `![alt](url)` IMAGE is not a link and never
//                              matches), one row per link, not per
//                              document. tag/type/folder/limit still
//                              filter which document a link belongs to;
//                              sort/order/orphans are parse errors here,
//                              same as `todos` above -- and `todos`/
//                              `links`/`search` are mutually exclusive
//                              with EACH OTHER too (three different,
//                              non-per-document row shapes; combining any
//                              two is a parse error, never one silently
//                              winning).
//
//   tasks: open|overdue|done|all -- `type: task` documents, one row per
//                              task, with its date and status (see
//                              CalendarQueries' taskState). `open`
//                              includes overdue. Always ordered overdue
//                              first, then open by date (undated last),
//                              then done, most recently closed first.
//                              tag/folder/limit filter as usual; type is
//                              implied, and type/sort/order/orphans/
//                              search/todos/links are parse errors with
//                              it. Default columns: title, due, status,
//                              tags.
//
//   header: true|false         -- presentation only: hide the table's header
//                              row (default: true).
//   columns: title, tags, updated, due, status -- presentation only: which
//                              columns to show, in this order (default:
//                              title, tags, updated; due/status are empty
//                              outside `tasks:`).
//                              Neither of these two touches the SQL or the
//                              row set, so they combine with every key.
//
// EVERY key above maps to ONE fixed, hardcoded SQL fragment already
// written into this file -- there is no code path where any part of a
// query block's TEXT is concatenated into SQL. Values only ever reach
// the database as bound parameters (tag names, type, folder prefix,
// limit) or are looked up against a small in-code whitelist map and
// substituted for the corresponding LITERAL, hardcoded column/direction
// string (sort/order) -- never the caller's own spelling. An
// unrecognized key, a duplicate key, or a value outside its own
// whitelist is a PARSE ERROR (QueryBlockResult::ok = false), not a query
// that silently does something else or returns an empty "no matches" --
// see QueryBlocks.h's own comment on why that distinction matters.
QueryBlockResult QueryBlocks::parseAndRun(const std::string& raw, bool includePrivate,
                                          const std::string& todayIn) const {
  std::vector<std::string> tags;
  std::string type;
  std::string folder;
  std::string sortColumn = "d.title";
  bool sortExplicit = false;
  std::string sortKey = "title";
  std::string orderDir;  // resolved after the loop, once sortKey is known
  bool orderExplicit = false;
  int limit = 20;
  bool orphansOnly = false;
  bool brokenOnly = false;
  std::string searchText;
  std::string todosFilter;  // "" (unused), "open", "done", or "all"
  bool linksOnly = false;
  std::string tasksFilter;  // "" (unused), "open", "overdue", "done", or "all"
  bool showHeader = true;
  std::vector<std::string> columns = {"title", "tags", "updated"};
  bool columnsExplicit = false;

  std::set<std::string> seenKeys;

  std::stringstream lines(raw);
  std::string line;
  while (std::getline(lines, line)) {
    const std::string trimmed = trim(line);
    if (trimmed.empty()) continue;

    const size_t colon = trimmed.find(':');
    if (colon == std::string::npos) {
      return {false, "invalid line (expected 'key: value'): " + trimmed, {}};
    }
    const std::string key = toLower(trim(trimmed.substr(0, colon)));
    const std::string value = trim(trimmed.substr(colon + 1));

    if (key != "tag" && seenKeys.count(key)) {
      return {false, "duplicate key: " + key, {}};
    }
    seenKeys.insert(key);

    if (key == "tag") {
      if (!tags.empty()) {
        return {false, "duplicate key: tag (list every tag on one line, comma-separated)", {}};
      }
      tags = splitComma(value);
      if (tags.empty()) return {false, "tag: needs at least one name", {}};
    } else if (key == "type") {
      if (value.empty()) return {false, "type: needs a value", {}};
      type = value;
    } else if (key == "folder") {
      if (value.empty()) return {false, "folder: needs a value", {}};
      folder = value;
    } else if (key == "orphans") {
      const std::string v = toLower(value);
      if (v != "true" && v != "false") return {false, "orphans: must be 'true' or 'false'", {}};
      orphansOnly = (v == "true");
    } else if (key == "broken") {
      const std::string v = toLower(value);
      if (v != "true" && v != "false") return {false, "broken: must be 'true' or 'false'", {}};
      brokenOnly = (v == "true");
    } else if (key == "sort") {
      const std::string v = toLower(value);
      sortExplicit = true;
      sortKey = v;
      if (v == "title") {
        sortColumn = "d.title";
      } else if (v == "updated") {
        sortColumn = "d.updated_at";
      } else if (v == "created") {
        sortColumn = "d.created_at";
      } else if (v == "path") {
        sortColumn = "d.path";
      } else {
        return {false, "sort: must be one of title, updated, created, path", {}};
      }
    } else if (key == "order") {
      const std::string v = toLower(value);
      orderExplicit = true;
      if (v == "asc") {
        orderDir = "ASC";
      } else if (v == "desc") {
        orderDir = "DESC";
      } else {
        return {false, "order: must be 'asc' or 'desc'", {}};
      }
    } else if (key == "search") {
      if (value.empty()) return {false, "search: needs a value", {}};
      searchText = value;
    } else if (key == "todos") {
      const std::string v = toLower(value);
      if (v != "open" && v != "done" && v != "all") {
        return {false, "todos: must be one of open, done, all", {}};
      }
      todosFilter = v;
    } else if (key == "links") {
      const std::string v = toLower(value);
      if (v != "true" && v != "false") return {false, "links: must be 'true' or 'false'", {}};
      linksOnly = (v == "true");
    } else if (key == "tasks") {
      const std::string v = toLower(value);
      if (v != "open" && v != "overdue" && v != "done" && v != "all") {
        return {false, "tasks: must be one of open, overdue, done, all", {}};
      }
      tasksFilter = v;
    } else if (key == "header") {
      const std::string v = toLower(value);
      if (v != "true" && v != "false") return {false, "header: must be 'true' or 'false'", {}};
      showHeader = (v == "true");
    } else if (key == "columns") {
      std::vector<std::string> parsed = splitComma(toLower(value));
      if (parsed.empty()) return {false, "columns: needs at least one name", {}};
      for (size_t i = 0; i < parsed.size(); ++i) {
        if (parsed[i] != "title" && parsed[i] != "tags" && parsed[i] != "updated" &&
            parsed[i] != "due" && parsed[i] != "status") {
          return {false, "columns: must be a list of title, tags, updated, due, status", {}};
        }
        for (size_t j = 0; j < i; ++j) {
          if (parsed[j] == parsed[i]) return {false, "columns: duplicate column: " + parsed[i], {}};
        }
      }
      columns = std::move(parsed);
      columnsExplicit = true;
    } else if (key == "limit") {
      try {
        size_t consumed = 0;
        int parsed = std::stoi(value, &consumed);
        if (consumed != value.size()) throw std::invalid_argument("trailing garbage");
        if (parsed < 1 || parsed > 100) {
          return {false, "limit: must be between 1 and 100", {}};
        }
        limit = parsed;
      } catch (const std::exception&) {
        return {false, "limit: must be a whole number between 1 and 100", {}};
      }
    } else {
      return {false,
              "unknown key: " + key +
                  " (expected one of: tag, type, folder, orphans, broken, sort, order, limit, search, "
                  "todos, links, tasks, header, columns)",
              {}};
    }
  }

  if (!tasksFilter.empty()) {
    if (!type.empty()) return {false, "tasks: implies type: task -- remove type", {}};
    if (sortExplicit || orderExplicit) {
      return {false, "tasks: results are always ordered by status and date -- sort/order can't be combined with tasks", {}};
    }
    if (orphansOnly) return {false, "tasks: can't be combined with orphans", {}};
    if (brokenOnly) return {false, "tasks: can't be combined with broken", {}};
    if (!searchText.empty()) return {false, "tasks: can't be combined with search", {}};
    if (!todosFilter.empty()) return {false, "tasks: can't be combined with todos (different row shape)", {}};
    if (linksOnly) return {false, "tasks: can't be combined with links (different row shape)", {}};
    if (!columnsExplicit) columns = {"title", "due", "status", "tags"};
    return runTasks(tasksFilter, tags, folder, limit, includePrivate,
                    todayIn.empty() ? localTodayIso() : todayIn, showHeader, columns);
  }

  if (!searchText.empty()) {
    // Explicit refusal, not "one silently wins" -- a relevance-ranked
    // result set has no defined position for "sort by title" to slot
    // into, and FtsSearch has no concept of backlinks/orphans at all
    // (that's purely a document_links thing QueryBlocks itself owns).
    // Silently ignoring sort/order/orphans here would be exactly the
    // "helper's real behavior diverges from what the caller asked for,
    // with no signal" failure this whole file's error-over-silence
    // discipline exists to avoid.
    if (sortExplicit || orderExplicit) {
      return {false, "search: results are always relevance-ranked -- sort/order can't be combined with search", {}};
    }
    if (orphansOnly) {
      return {false, "search: can't be combined with orphans (no relevance concept for a pure backlink filter)", {}};
    }
    if (brokenOnly) {
      return {false, "search: can't be combined with broken (no relevance concept for a pure link filter)", {}};
    }
    if (!todosFilter.empty()) {
      return {false, "search: can't be combined with todos (different row shape, per-checkbox not per-document)", {}};
    }
    if (linksOnly) {
      return {false, "search: can't be combined with links (different row shape, per-link not per-document)", {}};
    }

    SearchQuery sq;
    sq.text = searchText;
    sq.tags = tags;
    if (!type.empty()) sq.docTypes.push_back(type);
    if (!folder.empty()) sq.folderPrefix = folder;
    sq.includePrivate = includePrivate;
    sq.limit = limit;

    const auto items = ftsSearch_.search(sq);
    QueryBlockResult result;
    result.ok = true;
    result.header = showHeader;
    result.columns = columns;
    result.rows.reserve(items.size());
    for (const auto& item : items) {
      std::string tagsFlat;
      for (size_t i = 0; i < item.tags.size(); ++i) {
        if (i) tagsFlat += ", ";
        tagsFlat += item.tags[i];
      }
      result.rows.push_back(
          QueryResultRow{item.path, item.title, item.visibility, item.updatedAt, tagsFlat});
    }
    return result;
  }

  if (!todosFilter.empty()) {
    // Same explicit-refusal discipline as `search:` just above: a
    // per-item result has no defined position for "sort by document
    // title" (items are already ordered by document path then their own
    // position in it, not user-choosable), and orphans is a pure
    // document-to-document backlink concept with nothing to say about a
    // checkbox line inside one.
    if (sortExplicit || orderExplicit) {
      return {false,
              "todos: results are always ordered by document, then position in it -- "
              "sort/order can't be combined with todos",
              {}};
    }
    if (orphansOnly) {
      return {false, "todos: can't be combined with orphans", {}};
    }
    if (brokenOnly) {
      return {false, "todos: can't be combined with broken", {}};
    }
    if (linksOnly) {
      return {false, "todos: can't be combined with links (different row shape)", {}};
    }

    std::vector<std::string> whereClauses = {"(? = 1 OR d.visibility = 'public')"};
    std::vector<std::function<void(Statement&, int)>> binders = {
        [includePrivate](Statement& s, int idx) {
          s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
        }};

    if (!type.empty()) {
      whereClauses.push_back("d.doc_type = ?");
      binders.push_back([type](Statement& s, int idx) { s.bind(idx, type); });
    }
    if (!folder.empty()) {
      whereClauses.push_back("d.path LIKE ? ESCAPE '\\'");
      std::string pattern = escapeLikePattern(folder) + "%";
      binders.push_back([pattern](Statement& s, int idx) { s.bind(idx, pattern); });
    }
    appendTagFilter(whereClauses, binders, tags);

    if (todosFilter == "open") {
      whereClauses.push_back("ti.checked = 0");
    } else if (todosFilter == "done") {
      whereClauses.push_back("ti.checked = 1");
    }
    // "all" -- no extra clause, both states match.

    // The item's own checkbox state is folded straight into the text
    // shown as this row's "title" ("[ ] Buy milk" / "[x] Buy milk") --
    // the exact same GFM syntax the author typed, rather than inventing
    // a separate status column in the JSON response. QueryResultRow's
    // shape (path/title/visibility/updatedAt/tagsFlat) stays completely
    // unchanged, so the SAME frontend table renderer (query-block.js) and
    // the SAME editor live-preview wiring (query-editor-preview.js)
    // handle a todos: result with zero code of their own -- "title" here
    // just happens to be the item's text instead of the document's.
    std::string sql =
        "SELECT d.path, "
        "('[' || CASE WHEN ti.checked = 1 THEN 'x' ELSE ' ' END || '] ' || ti.text), "
        "d.visibility, d.updated_at, '' "
        "FROM todo_items ti JOIN documents d ON d.rowid_id = ti.document_rowid WHERE ";
    for (size_t i = 0; i < whereClauses.size(); ++i) {
      if (i) sql += " AND ";
      sql += whereClauses[i];
    }
    sql += " ORDER BY d.path ASC, ti.line_no ASC LIMIT ?;";
    binders.push_back(
        [limit](Statement& s, int idx) { s.bind(idx, static_cast<int64_t>(limit)); });

    Statement stmt(db_.handle(), sql);
    for (size_t i = 0; i < binders.size(); ++i) {
      binders[i](stmt, static_cast<int>(i) + 1);
    }

    QueryBlockResult result;
    result.ok = true;
    result.header = showHeader;
    result.columns = columns;
    while (stmt.step()) {
      result.rows.push_back(QueryResultRow{stmt.columnText(0), stmt.columnText(1),
                                            stmt.columnText(2), stmt.columnText(3),
                                            stmt.columnText(4)});
    }
    return result;
  }

  if (linksOnly) {
    // Same reasoning as the todos: branch just above, mirrored for
    // link_items instead: a per-item result has no defined position for
    // "sort by document title", and orphans is a document-to-document
    // backlink concept with nothing to say about a link embedded in one.
    if (sortExplicit || orderExplicit) {
      return {false,
              "links: results are always ordered by document, then position in it -- "
              "sort/order can't be combined with links",
              {}};
    }
    if (orphansOnly) {
      return {false, "links: can't be combined with orphans", {}};
    }
    if (brokenOnly) {
      return {false, "links: can't be combined with broken", {}};
    }

    std::vector<std::string> whereClauses = {"(? = 1 OR d.visibility = 'public')"};
    std::vector<std::function<void(Statement&, int)>> binders = {
        [includePrivate](Statement& s, int idx) {
          s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
        }};

    if (!type.empty()) {
      whereClauses.push_back("d.doc_type = ?");
      binders.push_back([type](Statement& s, int idx) { s.bind(idx, type); });
    }
    if (!folder.empty()) {
      whereClauses.push_back("d.path LIKE ? ESCAPE '\\'");
      std::string pattern = escapeLikePattern(folder) + "%";
      binders.push_back([pattern](Statement& s, int idx) { s.bind(idx, pattern); });
    }
    appendTagFilter(whereClauses, binders, tags);

    // The row's "path" is the external URL itself, not the owning
    // document's vault path -- see LinkItems.h's own comment: the whole
    // point of this key is a clickable list of external sites, so the
    // useful click target is the site, not the note that happened to
    // mention it. query-block.js's renderer special-cases an
    // http(s)-looking "path" to link there directly instead of building
    // an internal /d/{path} href -- see that file's own comment. "title"
    // is the link's own label text, exactly what the author wrote inside
    // "[...]"; visibility/updatedAt still come from the OWNING document,
    // so the same fail-safe-private gate applies to an embedded link the
    // same way it applies to the document that contains it.
    std::string sql =
        "SELECT li.url, li.label, d.visibility, d.updated_at, '' "
        "FROM link_items li JOIN documents d ON d.rowid_id = li.document_rowid WHERE ";
    for (size_t i = 0; i < whereClauses.size(); ++i) {
      if (i) sql += " AND ";
      sql += whereClauses[i];
    }
    sql += " ORDER BY d.path ASC, li.line_no ASC LIMIT ?;";
    binders.push_back(
        [limit](Statement& s, int idx) { s.bind(idx, static_cast<int64_t>(limit)); });

    Statement stmt(db_.handle(), sql);
    for (size_t i = 0; i < binders.size(); ++i) {
      binders[i](stmt, static_cast<int>(i) + 1);
    }

    QueryBlockResult result;
    result.ok = true;
    result.header = showHeader;
    result.columns = columns;
    while (stmt.step()) {
      result.rows.push_back(QueryResultRow{stmt.columnText(0), stmt.columnText(1),
                                            stmt.columnText(2), stmt.columnText(3),
                                            stmt.columnText(4)});
    }
    return result;
  }

  if (!orderExplicit) {
    // Recently-updated/created first by default (the common "what's
    // new" use case); alphabetical stays ascending by default (the
    // common "browse a list" use case) -- see the grammar comment above.
    orderDir = (sortKey == "updated" || sortKey == "created") ? "DESC" : "ASC";
  }

  std::vector<std::string> whereClauses = {"(? = 1 OR d.visibility = 'public')"};
  std::vector<std::function<void(Statement&, int)>> binders = {
      [includePrivate](Statement& s, int idx) {
        s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
      }};

  if (!type.empty()) {
    whereClauses.push_back("d.doc_type = ?");
    binders.push_back([type](Statement& s, int idx) { s.bind(idx, type); });
  }

  if (!folder.empty()) {
    whereClauses.push_back("d.path LIKE ? ESCAPE '\\'");
    std::string pattern = escapeLikePattern(folder) + "%";
    binders.push_back([pattern](Statement& s, int idx) { s.bind(idx, pattern); });
  }

  appendTagFilter(whereClauses, binders, tags);

  if (orphansOnly) {
    // A NOT EXISTS subquery, not a LEFT JOIN + IS NULL -- deliberately.
    // A LEFT JOIN here would need an explicitly NUMBERED placeholder
    // (?N) in the FROM clause, ahead of this WHERE clause's own plain
    // "?" placeholders in the final SQL text -- a real trap: SQLite
    // assigns a plain "?" the next number after the LARGEST number
    // already seen IN TEXT-PARSE ORDER, not in this function's
    // construction order -- a numbered "?N" appearing earlier in the
    // text (the JOIN, here) would silently shift every later anonymous
    // "?" (the WHERE clauses below) to the WRONG bind position, binding
    // e.g. `type` to a slot meant for `folder`.
    // Keeping every parameterized condition inside WHERE, in the same
    // order its binder is pushed, sidesteps the whole class of bug --
    // text order and construction order are then the same order by
    // construction, not by careful bookkeeping.
    //
    // A document counts as having a visible backlink only if the
    // LINKING document is itself visible to this caller -- the exact
    // same fail-safe-private direction NavQueries::backlinks already
    // applies (a private document's own outgoing link never counts for
    // an anonymous caller, not even to make a target look "not
    // orphaned").
    whereClauses.push_back(
        "NOT EXISTS (SELECT 1 FROM document_links dl "
        "JOIN documents src ON src.rowid_id = dl.source_rowid "
        "WHERE dl.target_path = d.path AND (? = 1 OR src.visibility = 'public'))");
    binders.push_back([includePrivate](Statement& s, int idx) {
      s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
    });
  }

  if (brokenOnly) {
    // A target the caller can't see counts as missing, so an anonymous
    // caller can't tell a private document from a nonexistent one.
    whereClauses.push_back(
        "EXISTS (SELECT 1 FROM document_links dl WHERE dl.source_rowid = d.rowid_id "
        "AND NOT EXISTS (SELECT 1 FROM documents t WHERE t.path = dl.target_path "
        "AND (? = 1 OR t.visibility = 'public')))");
    binders.push_back([includePrivate](Statement& s, int idx) {
      s.bind(idx, static_cast<int64_t>(includePrivate ? 1 : 0));
    });
  }

  std::string sql =
      "SELECT d.path, d.title, d.visibility, d.updated_at, "
      "COALESCE((SELECT GROUP_CONCAT(t2.name, ', ') FROM document_tags dt2 "
      "JOIN tags t2 ON t2.id = dt2.tag_id WHERE dt2.document_rowid = d.rowid_id), '') "
      "AS tags_flat "
      "FROM documents d WHERE ";
  for (size_t i = 0; i < whereClauses.size(); ++i) {
    if (i) sql += " AND ";
    sql += whereClauses[i];
  }
  sql += " ORDER BY " + sortColumn + " " + orderDir + ", d.path ASC LIMIT ?;";
  binders.push_back([limit](Statement& s, int idx) { s.bind(idx, static_cast<int64_t>(limit)); });

  Statement stmt(db_.handle(), sql);
  for (size_t i = 0; i < binders.size(); ++i) {
    binders[i](stmt, static_cast<int>(i) + 1);
  }

  QueryBlockResult result;
  result.ok = true;
  result.header = showHeader;
  result.columns = columns;
  while (stmt.step()) {
    result.rows.push_back(QueryResultRow{
        stmt.columnText(0), stmt.columnText(1), stmt.columnText(2),
        stmt.columnText(3), stmt.columnText(4)});
  }
  return result;
}

}  // namespace wikicore::index
