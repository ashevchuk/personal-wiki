#pragma once

namespace wikicore::index {

// True when document `d` carries the bound tag or any of its subtags:
// "lang" matches "lang" and "lang/cpp", not "language". Binds one
// parameter; to require several tags, AND one clause per tag.
// instr(), not LIKE: LIKE ignores ASCII case and has wildcards.
inline constexpr const char* kTagFilterClause =
    "EXISTS (SELECT 1 FROM document_tags dt2 JOIN tags t2 ON t2.id = dt2.tag_id "
    "WHERE dt2.document_rowid = d.rowid_id AND instr(t2.name || '/', ? || '/') = 1)";

}  // namespace wikicore::index
