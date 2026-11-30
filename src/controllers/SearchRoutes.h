#pragma once

#include "index/FtsSearch.h"

#include <drogon/HttpAppFramework.h>

namespace wikicore::controllers {

// GET /api/search?q=&tag=&type=&offset= — up to 50 matching documents,
// visibility-gated by the caller's auth state:
// {results, offset, total, hasMore}. `total` counts all pages and only
// documents the caller may see. No HTML here — see
// docs/architecture.md's frontend section; static/js/pages/search.js
// renders the results (including the snippet's <mark> highlighting,
// mirroring the same escape-then-substitute order this file's own
// `renderSnippet` uses server-side — see the `snippet`/
// `snippetIsHighlighted` fields below).
//
// GET /search itself (the page a human navigates to) is handled by
// PageRoutes.cpp, not here — it just serves the static SPA shell.
void registerSearchRoutes(drogon::HttpAppFramework& app, wikicore::index::FtsSearch& search);

}  // namespace wikicore::controllers
