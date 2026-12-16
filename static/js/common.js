// Shared helpers for every page script (router.js, static/js/pages/*.js,
// nav.js, folder.js, document.js) — a plain global namespace, no bundler/
// module system (this project has no build step by design, see
// CLAUDE.md: every JS file here is loaded as a plain <script>). MUST
// load before any script that uses it.
window.WikiCommon = (function () {
  "use strict";

  // Set by the inline bootstrap script at the top of shell.html's <head>
  // — it infers this deployment's mount prefix (e.g. "/wiki", or "" for
  // an on-root deployment) from location.pathname, before this file (or
  // anything else) even loads. See that script's comment for the full
  // reasoning; this just reuses its result.
  function basePath() {
    return window.__WIKI_BASE_PATH__ || "";
  }

  function getCookie(name) {
    var match = document.cookie.match(
      new RegExp("(?:^|; )" + name.replace(/([.$?*|{}()[\]\\/+^])/g, "\\$1") + "=([^;]*)")
    );
    return match ? decodeURIComponent(match[1]) : "";
  }

  // Encodes each path segment individually so legitimate '/' separators
  // survive while everything else in a segment gets properly escaped.
  function encodeVaultPath(path) {
    return path.split("/").map(encodeURIComponent).join("/");
  }

  function el(tag, attrs) {
    var e = document.createElement(tag);
    if (attrs) {
      Object.keys(attrs).forEach(function (k) {
        if (k === "text") e.textContent = attrs[k];
        else e.setAttribute(k, attrs[k]);
      });
    }
    return e;
  }

  // Escapes the same 4 characters md4c-html does, no more (notably not
  // the single quote: every attribute in this app is double-quoted, never
  // single-quoted).
  function escapeHtml(str) {
    return String(str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  // A UTC timestamp from the server in the browser's time zone. Not for
  // due/done dates: they have no zone, and converting could change the day.
  // Any other format (front matter can be edited by hand) is returned as is:
  // Date would guess a zone or even a date ("draft 1" becomes 2001-01-01).
  function formatTimestamp(iso, withSeconds) {
    var isUtc = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$/.test(iso || "");
    var d = new Date(iso);
    if (!isUtc || isNaN(d.getTime())) return iso || "";
    function pad(n) {
      return String(n).padStart(2, "0");
    }
    return (
      d.getFullYear() + "-" + pad(d.getMonth() + 1) + "-" + pad(d.getDate()) +
      " " + pad(d.getHours()) + ":" + pad(d.getMinutes()) +
      (withSeconds ? ":" + pad(d.getSeconds()) : "")
    );
  }

  // Mirrors SearchRoutes.cpp's renderSnippet exactly, just moved
  // client-side: escape the WHOLE raw snippet first, THEN substitute the
  // FtsSearch match-marker control bytes (ASCII 0x01/0x02) for real
  // <mark>/</mark> tags. Escaping after inserting real tags would mangle
  // them; skipping escaping to preserve them would let the document body
  // through unescaped — the order here is the entire security property,
  // not a stylistic choice. Returns an HTML string, safe to assign to
  // .innerHTML as-is.
  //
  // The snippet is a plain-text excerpt of the RAW markdown body (FTS5's
  // snippet() isn't markdown-aware) — stripped of the most visually noisy
  // markdown syntax (image/link brackets, heading #s) before escaping,
  // purely for readability in a one-line search result; this is NOT a
  // markdown renderer and doesn't need to be one (renderedHtml from
  // GET /api/documents/{path} already exists for that — see view.js).
  // Deliberately NOT stripping *bold*/_italic_ markers too: unlike
  // image/link brackets and a leading heading #, a bare "_" or "*" is
  // genuinely ambiguous with ordinary text — stripping it would mangle
  // a filename like "photo_2026-09-03.jpg" into "photo2026-09-03.jpg",
  // reading the underscores around the date as an italic span. Both
  // regexes below only remove syntax CHARACTERS
  // and always keep whatever text was inside brackets/after # verbatim
  // (via a capture group), so a control byte that landed inside e.g.
  // `![al<mark-here>t](url)` survives intact in the kept text — only one
  // landing inside the discarded `(url)` portion itself would silently
  // lose its highlight, which degrades to "one fewer <mark>", never a
  // broken/mismatched tag.
  function stripMarkdownSyntax(text) {
    return text
      .replace(/!?\[([^\]]*)\]\([^)]*\)/g, "$1")
      // [[target|label]] / [[target]] — this app's OWN wiki-link syntax
      // (util/WikiLinks.h), a separate thing from the CommonMark
      // [text](url) handled above, and never rewritten server-side for a
      // search SNIPPET (rewriteWikiLinksToMarkdownLinks only runs on a
      // document's full body, at view time — see MarkdownRenderer.cpp).
      // Without this, a search match landing inside a "[[...]]" span
      // shows the raw brackets in the result list. Same "keep the
      // readable half" contract as WikiLinks' own normalizeTarget —
      // prefer the label when there is one, the bare target text
      // otherwise.
      .replace(/\[\[([^\]|]*)\|([^\]]*)\]\]/g, "$2")
      .replace(/\[\[([^\]]*)\]\]/g, "$1")
      // NOT `/^#{1,6}\s+/gm` (start-of-LINE anchored): FTS5's snippet()
      // flattens the document's original newlines into plain spaces, so
      // a heading that
      // was on its own line in the source (e.g. "...soup.\n\n## Ingredients\n- Beets...")
      // arrives as "...soup. ## Ingredients - Beets..." with no real "\n"
      // for `^`/`m` to anchor on — `##` sat there raw in every snippet
      // that crossed a heading. Anchoring on "start-of-string OR any
      // whitespace" instead catches both the un-flattened (real editor
      // body) and flattened (FTS5 snippet) cases alike, and still leaves
      // "C#"/"F#" alone (no whitespace immediately before that '#').
      .replace(/(^|\s)#{1,6}\s+/g, "$1")
      // FTS5's snippet() truncates with "..." — if that cut lands INSIDE
      // an image/link's URL portion, the pattern above never sees a
      // closing ')' and doesn't match at all, leaving raw "![alt](https:/..."
      // syntax visible right where the excerpt just happens to end. This
      // catches exactly that: an opened-but-never-closed pattern running
      // to the end of the string, keeping the alt/link text and dropping
      // the truncated URL fragment.
      .replace(/!?\[([^\]]*)\]\([^)]*$/, "$1")
      // Same truncation hazard, wiki-link shaped: an opened-but-never-
      // closed "[[..." (with or without a "|label" already typed) running
      // to the end of a truncated snippet.
      .replace(/\[\[([^\]|]*)\|([^\]]*)$/, "$2")
      .replace(/\[\[([^\]]*)$/, "$1");
  }

  function markSnippet(rawSnippet, isHighlighted) {
    var escaped = escapeHtml(stripMarkdownSyntax(rawSnippet));
    if (!isHighlighted) return escaped;
    // String.fromCharCode(1)/(2), not literal bytes in the source —
    // a control byte sitting invisibly between two quotes in a source
    // file is a bug waiting to happen the next time someone edits this
    // (confirmed the hard way while writing this very function).
    var startMarker = String.fromCharCode(1);
    var endMarker = String.fromCharCode(2);
    return escaped.split(startMarker).join("<mark>").split(endMarker).join("</mark>");
  }

  // "Home / notes / sub / foo.md" from a vault-relative path. Every
  // segment except the trailing one is a link to /folder/{cumulative
  // path up to and including that segment} — a plain-text middle segment
  // would make a breadcrumb trail from a document buried a few folders
  // deep purely decorative: you could see where you were, but not jump
  // back to any of the folders along the way without using the sidebar
  // tree instead. The LAST segment stays
  // non-clickable (crumb-current) either way — for a document path
  // that's the filename itself (not a folder, nothing to link to); for
  // a folder-browse path (folder.js) it's the folder currently being
  // viewed, i.e. exactly the page already open. `path` may be empty
  // (renders just "Home"). Returns an HTML string.
  function renderBreadcrumbs(path) {
    var html = '<nav class="breadcrumbs"><a href="' + basePath() + '/">Home</a>';
    var segments = path.split("/").filter(function (s) {
      return s.length > 0;
    });
    var cumulative = [];
    segments.forEach(function (seg, i) {
      var isLast = i === segments.length - 1;
      cumulative.push(seg);
      if (isLast) {
        html += ' / <span class="crumb-current">' + escapeHtml(seg) + "</span>";
      } else {
        html +=
          ' / <a class="crumb" href="' +
          basePath() +
          "/folder/" +
          encodeVaultPath(cumulative.join("/")) +
          '">' +
          escapeHtml(seg) +
          "</a>";
      }
    });
    html += "</nav>";
    return html;
  }

  // API error responses are JSON ({"error": "..."}) — extract the
  // actual message instead of surfacing the raw JSON blob in an
  // alert()/status line.
  function errorFromResponse(resp) {
    return resp.text().then(function (text) {
      try {
        var parsed = JSON.parse(text);
        if (parsed && parsed.error) return new Error(parsed.error);
      } catch (e) {
        // not JSON — fall through
      }
      return new Error(text || "HTTP " + resp.status);
    });
  }

  // GET /api/session — {authenticated: bool}. Every page needs this to
  // decide whether to show admin-only chrome (Edit/Delete/New/Rename
  // buttons); centralized here rather than repeated in every page module.
  function fetchSession() {
    return fetch(basePath() + "/api/session", { credentials: "same-origin" }).then(function (r) {
      return r.json();
    });
  }

  // Models (and Toast UI's markdown serializer on a WYSIWYG round-trip)
  // over-escape wiki-link punctuation: \[\[path\|Label\]\] instead of
  // [[path|Label]]. WikiLinks only matches a literal "[[". Repeat until
  // stable — a single pass leaves a doubled JSON escape still broken.
  function unescapeWikiMarkdown(text) {
    if (!text) return text;
    var special = "[]|-.()`";
    var out = String(text);
    for (var pass = 0; pass < 8; pass++) {
      var next = "";
      for (var i = 0; i < out.length; i++) {
        if (out.charAt(i) === "\\" && i + 1 < out.length &&
            special.indexOf(out.charAt(i + 1)) !== -1) {
          next += out.charAt(i + 1);
          i++;
        } else {
          next += out.charAt(i);
        }
      }
      if (next === out) return next;
      out = next;
    }
    return out;
  }

  // Run `fn` on markdown outside fenced code blocks so ```mermaid / ```
  // samples that mention [[wiki-links]] are left alone.
  function mapProse(text, fn) {
    var re = /```[\s\S]*?```/g;
    var out = "";
    var last = 0;
    var m;
    while ((m = re.exec(text))) {
      out += fn(text.slice(last, m.index));
      out += m[0];
      last = m.index + m[0].length;
    }
    out += fn(text.slice(last));
    return out;
  }

  // Toast UI WYSIWYG is CommonMark: [[path|label]] is not a link, so the
  // writer re-escapes it to \[\[path\|label\]\] (and the canvas smashes
  // path+label together). A real markdown link survives the round-trip.
  // wiki: is an editor-only scheme — rewritten back to [[ ]] before Save.
  // The path is percent-encoded because a space ends a CommonMark link
  // destination and "(...)" inside one parses as a link title;
  // encodeURIComponent leaves parentheses alone, so they are encoded here.
  function wikiHref(path) {
    return "wiki:" + encodeVaultPath(path).replace(/\(/g, "%28").replace(/\)/g, "%29");
  }

  function wikiBodyToEditor(text) {
    return mapProse(unescapeWikiMarkdown(text || ""), function (chunk) {
      return chunk.replace(/\[\[([^\]|\n]+)(?:\|([^\]\n]+))?\]\]/g, function (_, target, label) {
        var path = target.trim();
        var text = (label || target).trim();
        return "[" + text + "](" + wikiHref(path) + ")";
      });
    });
  }

  function wikiBodyFromEditor(text) {
    return mapProse(unescapeWikiMarkdown(text || ""), function (chunk) {
      return chunk.replace(
        /\[([^\]]+)\]\(\s*<?wiki:(?:\/\/)?([^)\s>]+)>?\s*\)/g,
        function (_, label, href) {
          var path = href;
          try {
            path = decodeURIComponent(href);
          } catch (e) {
            path = href;
          }
          path = path.replace(/^\/*/, "");
          if (label === path) return "[[" + path + "]]";
          return "[[" + path + "|" + label + "]]";
        }
      );
    });
  }

  // Reads a text/event-stream body to its end, calling onEvent(ev, id) for
  // each event: ev is {type, data}, data the parsed JSON (or {text} when it
  // is not JSON), id the numeric event id or undefined without one.
  function readSse(reader, onEvent) {
    var decoder = new TextDecoder();
    var buf = "";
    var eventType = "";
    var dataLines = [];
    var id = "";
    function flush() {
      if (!dataLines.length && !eventType) {
        eventType = "";
        id = "";
        return;
      }
      var dataStr = dataLines.join("\n");
      var data = {};
      try {
        data = JSON.parse(dataStr);
      } catch (e) {
        data = { text: dataStr };
      }
      var index = id === "" ? undefined : parseInt(id, 10);
      onEvent({ type: eventType || "message", data: data }, isNaN(index) ? undefined : index);
      eventType = "";
      dataLines = [];
      id = "";
    }
    function consume(chunk) {
      buf += chunk;
      var idx;
      while ((idx = buf.indexOf("\n")) >= 0) {
        var line = buf.slice(0, idx);
        buf = buf.slice(idx + 1);
        if (line.charAt(line.length - 1) === "\r") line = line.slice(0, -1);
        if (line === "") {
          flush();
          continue;
        }
        if (line.charAt(0) === ":") continue;
        var colon = line.indexOf(":");
        var field = colon === -1 ? line : line.slice(0, colon);
        var value = colon === -1 ? "" : line.slice(colon + 1);
        if (value.charAt(0) === " ") value = value.slice(1);
        if (field === "event") eventType = value;
        else if (field === "data") dataLines.push(value);
        else if (field === "id") id = value;
      }
    }
    function pump() {
      return reader.read().then(function (res) {
        if (res.done) {
          if (buf) consume("\n");
          return;
        }
        consume(decoder.decode(res.value, { stream: true }));
        return pump();
      });
    }
    return pump();
  }

  return {
    basePath: basePath,
    getCookie: getCookie,
    encodeVaultPath: encodeVaultPath,
    el: el,
    escapeHtml: escapeHtml,
    formatTimestamp: formatTimestamp,
    markSnippet: markSnippet,
    renderBreadcrumbs: renderBreadcrumbs,
    errorFromResponse: errorFromResponse,
    fetchSession: fetchSession,
    unescapeWikiMarkdown: unescapeWikiMarkdown,
    wikiBodyToEditor: wikiBodyToEditor,
    wikiBodyFromEditor: wikiBodyFromEditor,
    readSse: readSse,
  };
})();
