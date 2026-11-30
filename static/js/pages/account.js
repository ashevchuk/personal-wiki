// Account page — admin-only "change password" form. Renders into
// #app-content, posts to POST /api/account/password (JSON, CSRF-protected
// same as every other mutating route — see common.js's getCookie() use
// below). No HTML from C++ at any point, per the project's standing
// mandate: this whole page exists client-side, the backend only ever
// answers with {ok:true}/{error:"..."} (see AuthRoutes.cpp).
window.WikiPages = window.WikiPages || {};

(function () {
  "use strict";

  var basePath = WikiCommon.basePath;
  var errorFromResponse = WikiCommon.errorFromResponse;
  var getCookie = WikiCommon.getCookie;

  // Remote MCP settings — see AdminRoutes.h for the exact route shapes
  // and docs/mcp.md for what this feature actually does. Every control
  // here applies immediately (PUT/POST on change, no separate "Save"
  // button) — that immediacy (no server restart) is the entire point of
  // storing this in SQLite instead of config.toml.
  // Backup — GET /api/admin/backup (AdminRoutes.h) streams the whole
  // vault as a .tar.gz with a Content-Disposition header, so a plain
  // navigation to the URL is enough to trigger the browser's own download
  // prompt: no fetch()+blob dance, no CSRF token (it's a pure GET that
  // mutates nothing, same convention as the audit-log fetch below).
  function renderBackupSection() {
    return (
      "<h2>Backup</h2>" +
      "<p>Downloads the entire vault (documents, <code>.trash/</code>, and the " +
      "index database, which also holds the admin account, MCP tokens, chats and " +
      "version history) as one <code>.tar.gz</code> — see docs/sbc-deployment.md's " +
      '"Backup" section for the full story, including automating this on a ' +
      "schedule outside the browser.</p>" +
      '<p><button type="button" id="backup-download-btn">Download backup</button></p>'
    );
  }

  function wireBackupSection() {
    document.getElementById("backup-download-btn").addEventListener("click", function () {
      window.location.href = basePath() + "/api/admin/backup";
    });
  }

  // Trash — soft-delete (document.js's own Delete button) moves a
  // document under .trash/ instead of removing it, but until now nothing
  // in the Web UI showed what had accumulated there, let alone undid one
  // or actually freed the disk space. GET/POST/DELETE /api/admin/trash*
  // (AdminRoutes.h has the full shapes).
  var TRASH_PAGE_SIZE = 8;

  // Same currentColor-stroke-SVG treatment as every icon in shell.html's
  // sidebar (nav-icon) — these aren't a new icon system, just the two
  // extra glyphs this page needed, drawn the same way.
  var ICON_RESTORE =
    '<svg class="nav-icon" width="16" height="16" viewBox="0 0 24 24" fill="none" ' +
    'stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" ' +
    'aria-hidden="true"><path d="M3 4v6h6"/><path d="M3.51 15a9 9 0 1 0 2.13-9.36L3 10"/></svg>';
  var ICON_PURGE =
    '<svg class="nav-icon" width="16" height="16" viewBox="0 0 24 24" fill="none" ' +
    'stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" ' +
    'aria-hidden="true"><path d="M3 6h18"/>' +
    '<path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6m3 0V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2"/>' +
    '<path d="M10 11v6M14 11v6"/></svg>';

  function renderTrashSection() {
    return (
      "<h2>Trash</h2>" +
      "<p>Documents removed via Delete go here, not straight to disk — " +
      "nothing purges them on its own.</p>" +
      '<p id="trash-error" style="color:#ff5555"></p>' +
      '<p id="trash-success" style="color:#50fa7b"></p>' +
      '<table class="trash-table" id="trash-table" hidden>' +
      "<thead><tr><th>Document</th><th>Deleted</th><th>Actions</th></tr></thead>" +
      "<tbody></tbody></table>" +
      '<p id="trash-empty">Loading&hellip;</p>' +
      '<p class="audit-pager" id="trash-pager" hidden>' +
      '<button type="button" class="audit-pager-newer">Newer</button>' +
      '<span class="audit-pager-status"></span>' +
      '<button type="button" class="audit-pager-older">Older</button></p>'
    );
  }

  function wireTrashSection(container) {
    var table = document.getElementById("trash-table");
    var tbody = table.querySelector("tbody");
    var emptyEl = document.getElementById("trash-empty");
    var errorEl = document.getElementById("trash-error");
    var successEl = document.getElementById("trash-success");
    var pager = document.getElementById("trash-pager");
    var items = [];
    var page = 0;

    // A native title-attribute tooltip can't be styled, isn't visible to
    // this project's own browser-automation tooling, and doesn't
    // reliably follow the active theme — the exact reasons every other
    // floating bit of UI in this app (WikiDropdown, the date-time
    // picker's own popups) already moved off native browser chrome. One
    // shared popup, repositioned and refilled per row on hover, rather
    // than one per row — there's only ever one visible at a time.
    var previewPopup = document.createElement("div");
    previewPopup.className = "trash-preview-popup";
    previewPopup.hidden = true;
    document.body.appendChild(previewPopup);

    function showPreview(cell, html) {
      if (!html) return;
      previewPopup.innerHTML = html;
      var rect = cell.getBoundingClientRect();
      previewPopup.style.top = rect.bottom + 4 + "px";
      previewPopup.style.left = rect.left + "px";
      previewPopup.hidden = false;
    }
    function hidePreview() {
      previewPopup.hidden = true;
    }

    function showError(err) {
      errorEl.textContent = err.message || String(err);
      successEl.textContent = "";
    }
    function showSuccess(msg) {
      successEl.textContent = msg;
      errorEl.textContent = "";
    }

    function pageCount() {
      return items.length ? Math.ceil(items.length / TRASH_PAGE_SIZE) : 1;
    }

    function renderFillerRow() {
      var tr = document.createElement("tr");
      tr.className = "trash-filler-row";
      tr.setAttribute("aria-hidden", "true");
      var td = document.createElement("td");
      td.colSpan = 3;
      td.innerHTML = "&nbsp;";
      tr.appendChild(td);
      return tr;
    }

    function renderRow(item) {
      var tr = document.createElement("tr");

      // Title (falls back to the path when the document had none) plus
      // the real path underneath, dim — a bare path alone often isn't
      // enough to recognize what a trashed document actually was
      // without restoring it first just to look. The rendered-
      // markdown preview (excerptHtml, AdminRoutes.cpp's own
      // renderMarkdownToHtml call) stays out of the row itself, shown in
      // the shared popup on hover instead of permanently occupying row
      // space with it.
      var docTd = document.createElement("td");
      if (item.excerptHtml) {
        docTd.addEventListener("mouseenter", function () {
          showPreview(docTd, item.excerptHtml);
        });
        docTd.addEventListener("mouseleave", hidePreview);
      }
      var titleDiv = document.createElement("div");
      titleDiv.className = "trash-title";
      titleDiv.textContent = item.title || item.path;
      var pathDiv = document.createElement("div");
      pathDiv.className = "trash-path";
      pathDiv.textContent = item.path;
      docTd.appendChild(titleDiv);
      docTd.appendChild(pathDiv);

      var deletedTd = document.createElement("td");
      deletedTd.textContent = formatAuditAt(item.deletedAt);

      var actionsTd = document.createElement("td");
      var restoreBtn = document.createElement("button");
      restoreBtn.type = "button";
      restoreBtn.className = "icon-btn";
      restoreBtn.innerHTML = ICON_RESTORE;
      restoreBtn.setAttribute("aria-label", "Restore");
      restoreBtn.title = "Restore";
      restoreBtn.addEventListener("click", function () {
        fetch(basePath() + "/api/admin/trash/restore", {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "X-CSRF-Token": getCookie("wiki_csrf_token"),
          },
          credentials: "same-origin",
          body: JSON.stringify({ path: item.path }),
        })
          .then(function (resp) {
            if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
            showSuccess('Restored "' + item.path + '".');
            load();
          })
          .catch(showError);
      });

      var purgeBtn = document.createElement("button");
      purgeBtn.type = "button";
      purgeBtn.className = "icon-btn";
      purgeBtn.innerHTML = ICON_PURGE;
      purgeBtn.setAttribute("aria-label", "Delete permanently");
      purgeBtn.title = "Delete permanently";
      purgeBtn.addEventListener("click", function () {
        WikiDialog.confirm(
          'Permanently delete "' + item.path + '"? This cannot be undone -- ' +
            "there is no second trash.",
          { danger: true, okLabel: "Delete permanently" }
        ).then(function (ok) {
          if (!ok) return;
          fetch(basePath() + "/api/admin/trash?path=" + encodeURIComponent(item.path), {
            method: "DELETE",
            headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
            credentials: "same-origin",
          })
            .then(function (resp) {
              if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
              showSuccess('Permanently deleted "' + item.path + '".');
              load();
            })
            .catch(showError);
        });
      });

      actionsTd.appendChild(restoreBtn);
      actionsTd.appendChild(purgeBtn);
      tr.appendChild(docTd);
      tr.appendChild(deletedTd);
      tr.appendChild(actionsTd);
      return tr;
    }

    function render() {
      // A row about to be removed from the DOM isn't guaranteed to fire
      // its own mouseleave first -- drop any preview still showing
      // rather than leave it pointing at a row that's gone.
      hidePreview();
      if (items.length === 0) {
        table.hidden = true;
        pager.hidden = true;
        emptyEl.hidden = false;
        emptyEl.textContent = "Trash is empty.";
        return;
      }
      emptyEl.hidden = true;
      table.hidden = false;

      var pages = pageCount();
      if (page > pages - 1) page = pages - 1;
      if (page < 0) page = 0;
      var slice = items.slice(page * TRASH_PAGE_SIZE, (page + 1) * TRASH_PAGE_SIZE);

      tbody.innerHTML = "";
      slice.forEach(function (item) {
        tbody.appendChild(renderRow(item));
      });
      // A page with fewer than TRASH_PAGE_SIZE rows (almost always the
      // last one) would otherwise make the table shorter and the pager
      // buttons below it jump up a page-to-page -- invisible filler rows
      // keep every page the same number of row-slots tall. This is about
      // row COUNT, not per-row wrap height: a long path still wraps to
      // two lines same as before, that residual wobble is accepted (see
      // .trash-table td's own word-break: break-all comment on why the
      // path is never truncated to avoid it).
      for (var i = slice.length; i < TRASH_PAGE_SIZE; i++) {
        tbody.appendChild(renderFillerRow());
      }

      pager.hidden = pages <= 1;
      pager.querySelector(".audit-pager-status").textContent = page + 1 + " / " + pages;
      pager.querySelector(".audit-pager-newer").disabled = page === 0;
      pager.querySelector(".audit-pager-older").disabled = page >= pages - 1;
    }

    if (pager.getAttribute("data-wired") !== "1") {
      pager.setAttribute("data-wired", "1");
      pager.querySelector(".audit-pager-newer").addEventListener("click", function () {
        page -= 1;
        render();
      });
      pager.querySelector(".audit-pager-older").addEventListener("click", function () {
        page += 1;
        render();
      });
    }

    function load() {
      fetch(basePath() + "/api/admin/trash", { credentials: "same-origin" })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
          return resp.json();
        })
        .then(function (data) {
          items = data.items || [];
          render();
        })
        .catch(showError);
    }

    load();
  }

  function renderRemoteMcpSection() {
    return (
      "<h2>Remote MCP</h2>" +
      "<p>Lets an MCP client (Claude Desktop/Code, or anything else that speaks " +
      "MCP) reach this wiki over HTTPS instead of only a local stdio spawn — " +
      "off by default. Requires TLS in front of this server (a reverse proxy, " +
      "same as any other public exposure of this app) — the bearer token below " +
      "travels in a plain HTTP header.</p>" +
      '<p id="mcp-remote-error" style="color:#ff5555"></p>' +
      '<p id="mcp-remote-success" style="color:#50fa7b"></p>' +
      '<p><label class="checkbox-label"><input type="checkbox" id="mcp-remote-enabled"> Enabled</label></p>' +
      '<p><label class="checkbox-label"><input type="checkbox" id="mcp-remote-write"> ' +
      "Allow create/update through remote MCP (independent of the local " +
      "stdio server's own write-access setting)</label></p>" +
      '<p><label class="checkbox-label"><input type="checkbox" id="mcp-remote-skill-write"> ' +
      "Allow creating and editing skills through MCP: remote MCP (needs the " +
      "option above) and the local wiki-mcp (needs write_access in its " +
      "config.toml). Skills are instructions MCP clients load into later sessions: " +
      "with this on, text a model has read (a web page, an attachment) can end " +
      "up steering every future session.</label></p>" +
      "<h3>Tokens</h3>" +
      "<p>One token per client (Claude Desktop, a Claude Code remote connection, " +
      "a tray app, ...) — each can be regenerated or deleted on its own without " +
      "affecting the others. Enabled/write-access/IP allowlist above apply to " +
      "every token alike. \"Agent access\" is different: it lets that one token " +
      "call POST /mcp/agent, where the wiki's own configured model can search/" +
      "browse/read documents and the calendar, then decides on its own when to " +
      "create a new one — off by default even for a token that already has " +
      "ordinary create/update/attach access.</p>" +
      '<ul id="mcp-remote-token-list" class="mcp-token-list"></ul>' +
      '<p class="mcp-token-create-row">' +
      '<input type="text" id="mcp-remote-token-label-input" placeholder="Label, e.g. tray-app">' +
      ' <button type="button" id="mcp-remote-token-create-btn">Create token</button></p>' +
      '<div id="mcp-remote-token-reveal" class="mcp-token-reveal" hidden>' +
      "<p>New token — shown once, right here. Copy it now; nothing in this " +
      "app displays it again.</p>" +
      '<p class="mcp-token-value-row">' +
      '<input type="text" id="mcp-remote-token-value" readonly onclick="this.select()">' +
      ' <button type="button" id="mcp-remote-token-copy-btn">Copy</button></p></div>' +
      "<h3>Connect a client</h3>" +
      "<p>Endpoint (the token is not shown here — replace <code>&lt;TOKEN&gt;</code> " +
      "in the examples below with the one from Regenerate token):</p>" +
      '<div id="mcp-remote-connect"></div>' +
      "<h3>Allowed IPs / CIDRs</h3>" +
      "<p>Empty means no IP restriction — the bearer token is the actual gate; " +
      "this is an optional extra layer.</p>" +
      '<ul id="mcp-remote-cidr-list"></ul>' +
      '<p><input type="text" id="mcp-remote-cidr-input" placeholder="e.g. 203.0.113.0/24 or 2001:db8::1">' +
      ' <button type="button" id="mcp-remote-cidr-add-btn">Add</button></p>' +
      "<h3>Recent activity</h3>" +
      auditListMarkup("mcp-remote-audit-list", "mcp-remote-audit-pager")
    );
  }

  function renderDraftAuditSection() {
    return (
      "<h2>Draft agent</h2>" +
      "<p>Tool calls from the edit-page Draft panel.</p>" +
      "<h3>Recent activity</h3>" +
      auditListMarkup("compose-audit-list", "compose-audit-pager")
    );
  }

  function renderChatAuditSection() {
    return (
      "<h2>Chat</h2>" +
      "<p>Tool calls from the sidebar Chat panel.</p>" +
      "<h3>Recent activity</h3>" +
      auditListMarkup("chat-audit-list", "chat-audit-pager")
    );
  }

  var AUDIT_PAGE_SIZE = 8;

  function auditListMarkup(listId, pagerId) {
    return (
      '<ul class="audit-log" id="' +
      listId +
      '"><li class="empty">Loading&hellip;</li></ul>' +
      '<p class="audit-pager" id="' +
      pagerId +
      '" hidden>' +
      '<button type="button" class="audit-pager-newer">Newer</button>' +
      '<span class="audit-pager-status"></span>' +
      '<button type="button" class="audit-pager-older">Older</button></p>'
    );
  }

  function formatAuditAt(at) {
    var m = /^(\d{4}-\d{2}-\d{2})T(\d{2}:\d{2})/.exec(at || "");
    if (!m) return at || "";
    return m[1] + " " + m[2] + " UTC";
  }

  function bindAuditLog(listId, pagerId, source, entries, total, emptyMsg) {
    var list = document.getElementById(listId);
    var pager = document.getElementById(pagerId);
    if (!list) return;
    var page = 0;

    function pageCount() {
      if (!entries.length) return 1;
      return Math.ceil(total / AUDIT_PAGE_SIZE);
    }

    function render() {
      if (!entries.length) {
        list.innerHTML = '<li class="empty">' + emptyMsg + "</li>";
        if (pager) pager.hidden = true;
        return;
      }
      var pages = pageCount();
      if (page > pages - 1) page = pages - 1;
      if (page < 0) page = 0;
      var slice = entries.slice(page * AUDIT_PAGE_SIZE, (page + 1) * AUDIT_PAGE_SIZE);
      list.innerHTML = "";
      slice.forEach(function (e) {
        var li = document.createElement("li");
        var status = e.success ? "ok" : "FAILED";
        var path = e.path ? e.path + " " : "";
        var detail = e.detail ? ": " + e.detail : "";
        var tokenTag = e.tokenLabel ? " [" + e.tokenLabel + "]" : "";
        li.textContent =
          formatAuditAt(e.at) + " — " + e.toolName + tokenTag + " " + path + "(" + status +
          detail + ")";
        // One line per entry (see .audit-log li's CSS truncation) means a
        // long detail string gets clipped with an ellipsis -- the title
        // attribute keeps the full text reachable on hover instead of
        // just losing it.
        li.title = li.textContent;
        if (!e.success) li.className = "fail";
        list.appendChild(li);
      });
      if (pager) {
        pager.hidden = pages <= 1;
        var statusEl = pager.querySelector(".audit-pager-status");
        var newer = pager.querySelector(".audit-pager-newer");
        var older = pager.querySelector(".audit-pager-older");
        if (statusEl) statusEl.textContent = page + 1 + " / " + pages;
        if (newer) newer.disabled = page === 0;
        if (older) older.disabled = page >= pages - 1;
      }
    }

    function showOlderPage() {
      var needed = Math.min((page + 2) * AUDIT_PAGE_SIZE, total);
      if (entries.length >= needed) {
        page += 1;
        render();
        return;
      }
      pager.querySelector(".audit-pager-newer").disabled = true;
      pager.querySelector(".audit-pager-older").disabled = true;
      fetchAuditLog("?source=" + source + "&before=" + entries[entries.length - 1].id)
        .then(function (data) {
          entries = entries.concat(data.entries);
          // Rows can be pruned on the server while the page is open.
          if (!data.entries.length) total = entries.length;
          page += 1;
          render();
        })
        .catch(function () {
          render();
          pager.querySelector(".audit-pager-status").textContent = "Failed to load.";
        });
    }

    if (pager && pager.getAttribute("data-wired") !== "1") {
      pager.setAttribute("data-wired", "1");
      pager.querySelector(".audit-pager-newer").addEventListener("click", function () {
        page -= 1;
        render();
      });
      pager.querySelector(".audit-pager-older").addEventListener("click", showOlderPage);
    }
    render();
  }

  function fetchAuditLog(query) {
    return fetch(basePath() + "/api/admin/mcp-audit-log" + query, {
      credentials: "same-origin",
    }).then(function (r) {
      if (!r.ok) throw new Error("HTTP " + r.status);
      return r.json();
    });
  }

  function loadAuditLogs() {
    function bindAll(data, emptyMsg) {
      [
        { source: "mcp", id: "mcp-remote-audit" },
        { source: "compose", id: "compose-audit" },
        { source: "chat", id: "chat-audit" },
      ].forEach(function (list) {
        var entries = data.entries.filter(function (e) {
          return e.source === list.source;
        });
        bindAuditLog(
          list.id + "-list",
          list.id + "-pager",
          list.source,
          entries,
          data.totals[list.source],
          emptyMsg
        );
      });
    }
    fetchAuditLog("")
      .then(function (data) {
        bindAll(data, "Nothing recorded yet.");
      })
      .catch(function () {
        bindAll({ entries: [], totals: {} }, "Failed to load.");
      });
  }

  // navigator.clipboard only exists in secure contexts, and this app is
  // commonly served over plain http on a LAN.
  function copyText(text) {
    if (navigator.clipboard && window.isSecureContext) {
      return navigator.clipboard.writeText(text);
    }
    return new Promise(function (resolve, reject) {
      var ta = document.createElement("textarea");
      ta.value = text;
      ta.style.position = "fixed";
      ta.style.opacity = "0";
      document.body.appendChild(ta);
      ta.select();
      var ok = document.execCommand("copy");
      document.body.removeChild(ta);
      if (ok) resolve();
      else reject(new Error("copy failed"));
    });
  }

  function mcpConnectExamples(url) {
    return [
      { label: "Endpoint", text: url },
      {
        label: "Claude Code",
        text:
          "claude mcp add --transport http personal-wiki-remote " +
          url +
          ' --header "Authorization: Bearer <TOKEN>"',
      },
      {
        label: "mcpServers JSON (Claude Desktop/Code config)",
        text: JSON.stringify(
          {
            mcpServers: {
              "personal-wiki-remote": {
                type: "http",
                url: url,
                headers: { Authorization: "Bearer <TOKEN>" },
              },
            },
          },
          null,
          2
        ),
      },
      {
        label: "curl (list tools)",
        text:
          "curl -X POST " +
          url +
          ' \\\n  -H "Authorization: Bearer <TOKEN>" \\\n  -H "Content-Type: application/json" \\\n' +
          "  -d '{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}'",
      },
    ];
  }

  function renderMcpConnectExamples() {
    var host = document.getElementById("mcp-remote-connect");
    var url = window.location.origin + basePath() + "/mcp";
    mcpConnectExamples(url).forEach(function (ex) {
      var label = document.createElement("p");
      label.textContent = ex.label + " ";
      var btn = document.createElement("button");
      btn.type = "button";
      btn.textContent = "Copy";
      btn.addEventListener("click", function () {
        copyText(ex.text).then(
          function () {
            btn.textContent = "Copied";
            setTimeout(function () { btn.textContent = "Copy"; }, 1500);
          },
          function () {
            btn.textContent = "Copy failed";
          }
        );
      });
      label.appendChild(btn);
      var pre = document.createElement("pre");
      pre.textContent = ex.text;
      host.appendChild(label);
      host.appendChild(pre);
    });
  }

  function wireRemoteMcpSection() {
    renderMcpConnectExamples();
    var errorEl = document.getElementById("mcp-remote-error");
    var successEl = document.getElementById("mcp-remote-success");
    var enabledCb = document.getElementById("mcp-remote-enabled");
    var writeCb = document.getElementById("mcp-remote-write");
    var skillWriteCb = document.getElementById("mcp-remote-skill-write");
    var tokenList = document.getElementById("mcp-remote-token-list");
    var cidrList = document.getElementById("mcp-remote-cidr-list");

    function showError(err) {
      errorEl.textContent = err.message || String(err);
      successEl.textContent = "";
    }
    function showSuccess(msg) {
      successEl.textContent = msg;
      errorEl.textContent = "";
    }

    function renderSettings(settings) {
      enabledCb.checked = settings.enabled;
      writeCb.checked = settings.writeEnabled;
      skillWriteCb.checked = settings.skillWriteEnabled;

      cidrList.innerHTML = "";
      if (settings.allowedCidrs.length === 0) {
        cidrList.innerHTML = '<li class="empty">None — no IP restriction.</li>';
      } else {
        settings.allowedCidrs.forEach(function (cidr) {
          var li = document.createElement("li");
          li.appendChild(document.createTextNode(cidr + " "));
          var removeBtn = document.createElement("button");
          removeBtn.type = "button";
          removeBtn.textContent = "Remove";
          removeBtn.addEventListener("click", function () {
            fetch(
              basePath() +
                "/api/admin/mcp-remote-config/allowed-cidrs?cidr=" +
                encodeURIComponent(cidr),
              {
                method: "DELETE",
                headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
                credentials: "same-origin",
              }
            )
              .then(function (resp) {
                if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
                return resp.json();
              })
              .then(function (settings) {
                renderSettings(settings);
                showSuccess("Removed " + cidr + ".");
              })
              .catch(showError);
          });
          li.appendChild(removeBtn);
          cidrList.appendChild(li);
        });
      }
    }

    function loadSettings() {
      fetch(basePath() + "/api/admin/mcp-remote-config", { credentials: "same-origin" })
        .then(function (r) {
          return r.json();
        })
        .then(renderSettings)
        .catch(showError);
    }

    function revealToken(token) {
      document.getElementById("mcp-remote-token-reveal").hidden = false;
      document.getElementById("mcp-remote-token-value").value = token;
    }

    document.getElementById("mcp-remote-token-copy-btn").addEventListener("click", function (e) {
      var btn = e.currentTarget;
      copyText(document.getElementById("mcp-remote-token-value").value).then(
        function () {
          btn.textContent = "Copied";
          setTimeout(function () { btn.textContent = "Copy"; }, 1500);
        },
        function () {
          btn.textContent = "Copy failed";
        }
      );
    });

    function renderTokens(data) {
      var tokens = data.tokens || [];
      tokenList.innerHTML = "";
      if (tokens.length === 0) {
        tokenList.innerHTML = '<li class="empty">No tokens yet.</li>';
        return;
      }
      tokens.forEach(function (t) {
        var li = document.createElement("li");
        li.className = "mcp-token-row";

        var info = document.createElement("div");
        info.className = "mcp-token-info";
        var label = document.createElement("strong");
        label.textContent = t.label;
        info.appendChild(label);
        if (t.tokenPrefix) {
          var prefix = document.createElement("code");
          prefix.textContent = t.tokenPrefix + "…";
          info.appendChild(prefix);
        }
        var meta = document.createElement("span");
        meta.className = "mcp-token-meta";
        meta.textContent =
          "created " + formatAuditAt(t.createdAt) +
          (t.lastUsedAt ? ", last used " + formatAuditAt(t.lastUsedAt) : ", never used");
        info.appendChild(meta);
        li.appendChild(info);

        var actions = document.createElement("div");
        actions.className = "mcp-token-actions";

        var agentLabel = document.createElement("label");
        agentLabel.className = "checkbox-label";
        var agentCb = document.createElement("input");
        agentCb.type = "checkbox";
        agentCb.checked = !!t.agentAccess;
        agentCb.addEventListener("change", function () {
          fetch(basePath() + "/api/admin/mcp-remote-config/tokens/agent-access", {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              "X-CSRF-Token": getCookie("wiki_csrf_token"),
            },
            credentials: "same-origin",
            body: JSON.stringify({ id: t.id, enabled: agentCb.checked }),
          })
            .then(function (resp) {
              if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
              return resp.json();
            })
            .then(function (data) {
              renderTokens(data);
              showSuccess('Agent access for "' + t.label + '" ' +
                (agentCb.checked ? "enabled" : "disabled") + ".");
            })
            .catch(function (e) {
              agentCb.checked = !agentCb.checked;
              showError(e);
            });
        });
        agentLabel.appendChild(agentCb);
        agentLabel.appendChild(document.createTextNode(" Agent access"));
        actions.appendChild(agentLabel);

        var regenBtn = document.createElement("button");
        regenBtn.type = "button";
        regenBtn.textContent = "Regenerate";
        regenBtn.addEventListener("click", function () {
          WikiDialog.confirm(
            'Regenerate the token "' + t.label +
              '"? The CURRENT value stops working immediately; other tokens are unaffected.',
            { danger: true, okLabel: "Regenerate" }
          ).then(function (ok) {
            if (!ok) return;
            fetch(basePath() + "/api/admin/mcp-remote-config/tokens/regenerate", {
              method: "POST",
              headers: {
                "Content-Type": "application/json",
                "X-CSRF-Token": getCookie("wiki_csrf_token"),
              },
              credentials: "same-origin",
              body: JSON.stringify({ id: t.id }),
            })
              .then(function (resp) {
                if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
                return resp.json();
              })
              .then(function (data) {
                revealToken(data.token);
                showSuccess('New value for "' + t.label + '" — copy it now, it won\'t be shown again.');
                loadTokens();
              })
              .catch(showError);
          });
        });

        var deleteBtn = document.createElement("button");
        deleteBtn.type = "button";
        deleteBtn.textContent = "Delete";
        deleteBtn.addEventListener("click", function () {
          WikiDialog.confirm(
            'Delete the token "' + t.label + '"? Any client using it loses access immediately.',
            { danger: true, okLabel: "Delete" }
          ).then(function (ok) {
            if (!ok) return;
            fetch(
              basePath() + "/api/admin/mcp-remote-config/tokens?id=" + encodeURIComponent(t.id),
              {
                method: "DELETE",
                headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
                credentials: "same-origin",
              }
            )
              .then(function (resp) {
                if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
                return resp.json();
              })
              .then(function (data) {
                renderTokens(data);
                showSuccess('Deleted "' + t.label + '".');
              })
              .catch(showError);
          });
        });

        actions.appendChild(regenBtn);
        actions.appendChild(deleteBtn);
        li.appendChild(actions);
        tokenList.appendChild(li);
      });
    }

    function loadTokens() {
      fetch(basePath() + "/api/admin/mcp-remote-config/tokens", { credentials: "same-origin" })
        .then(function (r) {
          return r.json();
        })
        .then(renderTokens)
        .catch(showError);
    }

    function putFlag(field, value) {
      var body = {};
      body[field] = value;
      fetch(basePath() + "/api/admin/mcp-remote-config", {
        method: "PUT",
        headers: {
          "Content-Type": "application/json",
          "X-CSRF-Token": getCookie("wiki_csrf_token"),
        },
        credentials: "same-origin",
        body: JSON.stringify(body),
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
          return resp.json();
        })
        .then(function (settings) {
          renderSettings(settings);
          showSuccess("Saved.");
        })
        .catch(showError);
    }

    enabledCb.addEventListener("change", function () {
      putFlag("enabled", enabledCb.checked);
    });
    writeCb.addEventListener("change", function () {
      putFlag("writeEnabled", writeCb.checked);
    });
    skillWriteCb.addEventListener("change", function () {
      putFlag("skillWriteEnabled", skillWriteCb.checked);
    });

    document.getElementById("mcp-remote-token-create-btn").addEventListener("click", function () {
      var input = document.getElementById("mcp-remote-token-label-input");
      var label = input.value.trim();
      if (!label) return;
      fetch(basePath() + "/api/admin/mcp-remote-config/tokens", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-CSRF-Token": getCookie("wiki_csrf_token"),
        },
        credentials: "same-origin",
        body: JSON.stringify({ label: label }),
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
          return resp.json();
        })
        .then(function (data) {
          input.value = "";
          revealToken(data.token);
          showSuccess('Created "' + label + '" — copy it now, it won\'t be shown again.');
          loadTokens();
        })
        .catch(showError);
    });

    document.getElementById("mcp-remote-cidr-add-btn").addEventListener("click", function () {
      var input = document.getElementById("mcp-remote-cidr-input");
      var cidr = input.value.trim();
      if (!cidr) return;
      fetch(basePath() + "/api/admin/mcp-remote-config/allowed-cidrs", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-CSRF-Token": getCookie("wiki_csrf_token"),
        },
        credentials: "same-origin",
        body: JSON.stringify({ cidr: cidr }),
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (e) { throw e; });
          return resp.json();
        })
        .then(function (settings) {
          input.value = "";
          renderSettings(settings);
          showSuccess("Added " + cidr + ".");
        })
        .catch(showError);
    });

    loadSettings();
    loadTokens();
    loadAuditLogs();
  }

  // Embeddings (semantic search) admin — GET/PUT/POST
  // /api/admin/embeddings-status (AdminRoutes.h). These routes only exist
  // on a WIKI_ENABLE_SQLITE_VEC build; on any other build the GET below
  // 404s and this whole section is left out entirely rather than showing
  // broken controls for a feature that isn't compiled in. Same
  // apply-immediately convention as the Remote MCP section above — no
  // "Save" button, every control fires its own request on change/click.
  // Reindex progress — GET /api/admin/reindex-status (AdminRoutes.h),
  // registered on every build (not gated behind WIKI_ENABLE_SQLITE_VEC
  // like the embeddings section below — a full-vault rescan is relevant
  // with or without embeddings configured). Hidden entirely whenever
  // nothing is running, so this adds no visual noise the overwhelming
  // majority of the time a restart's background rescan has already
  // finished by the time anyone loads this page.
  function wireReindexStatusSection(container) {
    var el = document.createElement("p");
    el.id = "reindex-status";
    el.hidden = true;
    container.appendChild(el);

    var pollTimer = null;
    function poll() {
      fetch(basePath() + "/api/admin/reindex-status", { credentials: "same-origin" })
        .then(function (r) {
          return r.json();
        })
        .then(function (status) {
          if (status.inProgress) {
            el.hidden = false;
            el.textContent =
              "Reindexing in progress — " + status.documentsIndexed + " document(s) so far.";
            if (!pollTimer) pollTimer = setInterval(poll, 1500);
          } else {
            el.hidden = true;
            if (pollTimer) {
              clearInterval(pollTimer);
              pollTimer = null;
            }
          }
        })
        .catch(function () {
          // Transient fetch failure — not worth surfacing as an error for
          // a purely informational, self-hiding status line; the next
          // poll (or the next page load) will just try again.
        });
    }
    poll();
  }

  var embeddingsSectionHtml =
    "<h2>Semantic search (embeddings)</h2>" +
    '<p id="embeddings-error" style="color:#ff5555"></p>' +
    '<p id="embeddings-success" style="color:#50fa7b"></p>' +
    '<p id="embeddings-summary">Loading&hellip;</p>' +
    '<p><label class="checkbox-label"><input type="checkbox" id="embeddings-enabled-cb"> ' +
    "Vector search enabled</label> " +
    "(turning this off falls back to plain full-text search immediately, " +
    "no restart needed)</p>" +
    "<h3>Documents needing attention</h3>" +
    "<p>Never successfully embedded yet, or the last attempt failed — NOT " +
    "documents merely due for a routine re-embed on next save.</p>" +
    '<p><button type="button" id="embeddings-retry-all-btn">Retry all</button></p>' +
    '<ul id="embeddings-needing-attention-list"><li class="empty">Loading&hellip;</li></ul>';

  function wireEmbeddingsSection(container) {
    fetch(basePath() + "/api/admin/embeddings-status", { credentials: "same-origin" })
      .then(function (resp) {
        // Not a build with embeddings compiled in at all — leave the
        // section out rather than rendering controls for an API that
        // will 404 on every subsequent click.
        if (resp.status === 404) return null;
        if (!resp.ok) {
          return errorFromResponse(resp).then(function (e) {
            throw e;
          });
        }
        return resp.json();
      })
      .then(function (status) {
        if (!status) {
          container.innerHTML =
            '<p class="empty">Semantic search is not compiled into this build.</p>';
          return;
        }

        var section = document.createElement("div");
        section.innerHTML = embeddingsSectionHtml;
        container.appendChild(section);

        var errorEl = document.getElementById("embeddings-error");
        var successEl = document.getElementById("embeddings-success");
        var summaryEl = document.getElementById("embeddings-summary");
        var enabledCb = document.getElementById("embeddings-enabled-cb");
        var listEl = document.getElementById("embeddings-needing-attention-list");

        function showError(err) {
          errorEl.textContent = err.message || String(err);
          successEl.textContent = "";
        }
        function showSuccess(msg) {
          successEl.textContent = msg;
          errorEl.textContent = "";
        }

        function renderStatus(status) {
          summaryEl.textContent = status.configured
            ? "Provider: " +
              status.providerModel +
              " (" +
              status.dimensions +
              " dimensions)"
            : "No embeddings provider configured (embeddings.provider = " +
              '"none" in config.toml) — nothing below applies until one is set up. ' +
              "See docs/embeddings.md.";
          enabledCb.checked = status.vectorSearchEnabled;
          enabledCb.disabled = !status.configured;

          var needing = status.needingAttention || [];
          if (needing.length === 0) {
            listEl.innerHTML = '<li class="empty">None — every document is embedded.</li>';
            return;
          }
          listEl.innerHTML = "";
          needing.forEach(function (doc) {
            var li = document.createElement("li");
            var label = doc.path + (doc.lastError ? " — " + doc.lastError : " — never attempted");
            li.appendChild(document.createTextNode(label + " "));
            var retryBtn = document.createElement("button");
            retryBtn.type = "button";
            retryBtn.textContent = "Retry";
            retryBtn.addEventListener("click", function () {
              retryBtn.disabled = true;
              fetch(basePath() + "/api/admin/embeddings-status/reembed", {
                method: "POST",
                headers: {
                  "Content-Type": "application/json",
                  "X-CSRF-Token": getCookie("wiki_csrf_token"),
                },
                credentials: "same-origin",
                body: JSON.stringify({ path: doc.path }),
              })
                .then(function (resp) {
                  if (!resp.ok) {
                    return errorFromResponse(resp).then(function (e) {
                      throw e;
                    });
                  }
                  return loadStatus();
                })
                .then(function () {
                  showSuccess("Retried " + doc.path + ".");
                })
                .catch(showError);
            });
            li.appendChild(retryBtn);
            listEl.appendChild(li);
          });
        }

        function loadStatus() {
          return fetch(basePath() + "/api/admin/embeddings-status", {
            credentials: "same-origin",
          })
            .then(function (r) {
              return r.json();
            })
            .then(renderStatus);
        }

        enabledCb.addEventListener("change", function () {
          fetch(basePath() + "/api/admin/embeddings-status", {
            method: "PUT",
            headers: {
              "Content-Type": "application/json",
              "X-CSRF-Token": getCookie("wiki_csrf_token"),
            },
            credentials: "same-origin",
            body: JSON.stringify({ vectorSearchEnabled: enabledCb.checked }),
          })
            .then(function (resp) {
              if (!resp.ok) {
                return errorFromResponse(resp).then(function (e) {
                  throw e;
                });
              }
              return resp.json();
            })
            .then(function (status) {
              renderStatus(status);
              showSuccess("Saved.");
            })
            .catch(showError);
        });

        document
          .getElementById("embeddings-retry-all-btn")
          .addEventListener("click", function () {
            fetch(basePath() + "/api/admin/embeddings-status/reembed-all", {
              method: "POST",
              headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
              credentials: "same-origin",
            })
              .then(function (resp) {
                if (!resp.ok) {
                  return errorFromResponse(resp).then(function (e) {
                    throw e;
                  });
                }
                return resp.json();
              })
              .then(function (result) {
                return loadStatus().then(function () {
                  showSuccess(
                    "Retried " +
                      result.attempted +
                      " document(s); " +
                      result.stillFailing +
                      " still failing."
                  );
                });
              })
              .catch(showError);
          });

        renderStatus(status);
      })
      .catch(function (err) {
        // The section itself may not exist in the DOM yet if this is the
        // initial GET failing (network error, non-404 error before any
        // element with an id above was created) — nowhere in-page to show
        // this, so at least surface it in the console rather than fail
        // silently.
        console.error("failed to load embeddings status:", err);
      });
  }

  window.WikiPages.renderAccount = function (container, session) {
    document.getElementById("page-title").textContent = "Account — wiki";

    // Same gate every admin-only page module uses (see edit.js) — a
    // direct hit on /account while logged out bounces to /login rather
    // than rendering a form that would just 401 on submit.
    if (!session.authenticated) {
      window.location.href = basePath() + "/login";
      return;
    }

    var passwordPanelHtml =
      "<h2>Change password</h2>" +
      '<p id="account-error" style="color:#ff5555"></p>' +
      '<p id="account-success" style="color:#50fa7b"></p>' +
      '<form id="account-form">' +
      '<p><label>Current password ' +
      '<input type="password" name="currentPassword" autocomplete="current-password" required></label></p>' +
      '<p><label>New password ' +
      '<input type="password" name="newPassword" autocomplete="new-password" required></label></p>' +
      '<p><label>Confirm new password ' +
      '<input type="password" name="confirmPassword" autocomplete="new-password" required></label></p>' +
      '<p><button type="submit">Change password</button></p>' +
      "</form>";

    var tabs = [
      { id: "password", label: "Password", html: passwordPanelHtml },
      { id: "data", label: "Backup & Trash", html: renderBackupSection() + renderTrashSection() },
      { id: "mcp", label: "Remote MCP", html: renderRemoteMcpSection() },
      { id: "agents", label: "Agents", html: renderDraftAuditSection() + renderChatAuditSection() },
      { id: "embeddings", label: "Embeddings", html: "" },
    ];

    container.innerHTML =
      "<h1>Account</h1>" +
      '<div id="account-status"></div>' +
      '<div class="account-tabs" role="tablist">' +
      tabs
        .map(function (t) {
          return (
            '<button type="button" class="account-tab" role="tab" data-tab="' +
            t.id +
            '">' +
            WikiCommon.escapeHtml(t.label) +
            "</button>"
          );
        })
        .join("") +
      "</div>" +
      tabs
        .map(function (t) {
          return (
            '<div class="account-panel" role="tabpanel" id="account-panel-' +
            t.id +
            '">' +
            t.html +
            "</div>"
          );
        })
        .join("");

    function showTab(id) {
      if (!tabs.some(function (t) { return t.id === id; })) id = tabs[0].id;
      tabs.forEach(function (t) {
        document.getElementById("account-panel-" + t.id).hidden = t.id !== id;
        document
          .querySelector('.account-tab[data-tab="' + t.id + '"]')
          .setAttribute("aria-selected", String(t.id === id));
      });
    }
    Array.prototype.forEach.call(container.querySelectorAll(".account-tab"), function (btn) {
      btn.addEventListener("click", function () {
        window.location.hash = btn.getAttribute("data-tab");
      });
    });
    window.addEventListener("hashchange", function () {
      showTab(window.location.hash.slice(1));
    });
    showTab(window.location.hash.slice(1));

    wireBackupSection();
    wireTrashSection(container);
    wireRemoteMcpSection();
    wireReindexStatusSection(document.getElementById("account-status"));
    wireEmbeddingsSection(document.getElementById("account-panel-embeddings"));

    var errorEl = document.getElementById("account-error");
    var successEl = document.getElementById("account-success");

    document.getElementById("account-form").addEventListener("submit", function (evt) {
      evt.preventDefault();
      errorEl.textContent = "";
      successEl.textContent = "";

      var form = evt.target;
      var currentPassword = form.currentPassword.value;
      var newPassword = form.newPassword.value;
      var confirmPassword = form.confirmPassword.value;

      if (newPassword !== confirmPassword) {
        errorEl.textContent = "New password and confirmation don't match.";
        return;
      }

      fetch(basePath() + "/api/account/password", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-CSRF-Token": WikiCommon.getCookie("wiki_csrf_token"),
        },
        credentials: "same-origin",
        body: JSON.stringify({ currentPassword: currentPassword, newPassword: newPassword }),
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
          form.reset();
          successEl.textContent =
            "Password changed. Any other active sessions were signed out.";
        })
        .catch(function (err) {
          errorEl.textContent = err.message;
        });
    });
  };
})();
