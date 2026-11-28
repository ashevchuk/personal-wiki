// Edit page — GET /api/documents/{path} (a 404 means "new, unsaved
// document" rather than an error), builds the whole form dynamically,
// mounts Toast UI Editor, saves via the JSON API, and owns attachment
// upload wiring.
window.WikiPages = window.WikiPages || {};

(function () {
  "use strict";

  var basePath = WikiCommon.basePath;
  var getCookie = WikiCommon.getCookie;
  var encodeVaultPath = WikiCommon.encodeVaultPath;
  var escapeHtml = WikiCommon.escapeHtml;
  var errorFromResponse = WikiCommon.errorFromResponse;
  var renderBreadcrumbs = WikiCommon.renderBreadcrumbs;

  function setStatus(message, kind) {
    var el = document.getElementById("f-status");
    if (el) {
      el.textContent = message;
      el.className = kind || "";
    }
  }

  window.WikiPages.renderEdit = function (container, docPath, session) {
    if (!session.authenticated) {
      window.location.href = basePath() + "/login";
      return;
    }

    // An empty path (sidebar "+ New") or one ending in "/" (a folder's
    // own "+ New Document", which pre-fills that folder as a prefix —
    // see folder.js::newDocument) can never be an EXISTING document's
    // path — skip the round-trip to the server and go straight to the
    // "new document" form instead of asking the backend to 404 on
    // something that was never going to be a real lookup. Also sidesteps
    // depending on how DocumentRoutes/PathGuard happen to answer a
    // trailing-slash or empty path, which was never a case worth
    // exercising over the network just to throw the answer away.
    // Quick-add entry points (sidebar "+ Bookmark", see folder.js's
    // newDocument) pass the preset as a query param rather than a path
    // segment -- the path itself stays exactly what the user types next,
    // same as a plain "+ New". Only ever applied to a genuinely NEW
    // document below; an existing document's own saved `type` always wins.
    var presetType = new URLSearchParams(window.location.search).get("type") || "";

    if (!docPath || docPath.endsWith("/")) {
      buildForm(container, docPath, { isNew: true, type: presetType }, session);
      return;
    }

    fetch(basePath() + "/api/documents/" + encodeVaultPath(docPath) + "?content=markdown", {
      credentials: "same-origin",
    })
      .then(function (resp) {
        if (resp.status === 404) return { isNew: true, type: presetType };
        if (!resp.ok) throw new Error("HTTP " + resp.status);
        return resp.json().then(function (doc) {
          doc.isNew = false;
          return doc;
        });
      })
      .then(function (data) {
        buildForm(container, docPath, data, session);
      })
      .catch(function () {
        container.textContent = "Failed to load document.";
      });
  };

  // A small typeahead/combobox, NOT the same shape as search.js's own
  // createMultiSelect (checkbox popover) -- that one filters over a
  // CLOSED set (you can only pick a tag/type that already exists in the
  // vault). Type and tags are free text -- the first document of a new
  // type, or the first use of a new tag, has to stay possible -- so this
  // is a plain text input with suggestions layered on top: pick one from
  // the dropdown, or just keep typing your own value, either works.
  //
  // input: the existing <input type="text"> to enhance in place (wrapped
  // in a positioning <span>, not replaced -- keeps its id/name/form
  // association intact). optionsUrl/jsonKey: where the suggestion list
  // comes from and which field of each returned object holds the value
  // (`/api/nav/types` returns {type, count}, `/api/nav/tags` returns
  // {tag, count} -- same shape as the tag cloud / search page's own
  // multiselect already consume, both already visibility-gated
  // server-side the same fail-safe-private way as everything else, so
  // this can never suggest a value that would leak what private content
  // exists). mode: "single" replaces the WHOLE field value (Type, which
  // only ever holds one value) -- "token" (Tags) only replaces the
  // comma-separated segment currently being typed, so picking a
  // suggestion for the second tag doesn't clobber the first one already
  // written.
  function createTypeahead(input, optionsUrl, jsonKey, mode) {
    var options = []; // [{value, count}]
    var filtered = [];
    var activeIndex = -1;

    var wrap = document.createElement("span");
    wrap.className = "typeahead-wrap";
    input.parentNode.insertBefore(wrap, input);
    wrap.appendChild(input);

    // Appended to document.body, NOT wrap -- a "portal", the standard
    // fix for exactly this class of problem. Toast UI Editor's own
    // WYSIWYG canvas (#editor) nests SEVERAL of its own
    // position:relative/absolute containers (.toastui-editor-main,
    // .toastui-editor-main-container, the ProseMirror root itself),
    // which makes the dropdown's stacking order relative to the
    // editor's body text UNRELIABLE even when giving .field-row
    // its own explicit position+z-index (which reliably beats the
    // editor's plain TOOLBAR, itself unpositioned, but not consistently
    // the WYSIWYG canvas text several positioned layers deep inside
    // #editor). Rendering the menu as a direct child of <body> instead,
    // with `position: fixed` and JS-computed coordinates (positionMenu
    // below), sidesteps ancestor stacking-context interactions with the
    // editor entirely -- the menu's own stacking rank is then compared
    // directly against #editor at the SAME (body-level) stacking depth,
    // not nested three layers inside it.
    var menu = document.createElement("div");
    menu.className = "typeahead-menu";
    menu.hidden = true;
    document.body.appendChild(menu);

    // input.getBoundingClientRect() is already viewport-relative -- the
    // exact same coordinate space `position: fixed` uses, so no
    // scroll-offset math is needed. Re-run before every render (not just
    // once on open) since fixed positioning doesn't auto-follow the
    // input if the page scrolls or resizes while the dropdown is open.
    function positionMenu() {
      var r = input.getBoundingClientRect();
      menu.style.top = (r.bottom + 4) + "px";
      menu.style.left = r.left + "px";
      menu.style.minWidth = r.width + "px";
    }

    fetch(basePath() + optionsUrl, { credentials: "same-origin" })
      .then(function (resp) { return resp.ok ? resp.json() : []; })
      .then(function (data) {
        options = data.map(function (d) { return { value: d[jsonKey], count: d.count }; });
      })
      .catch(function () {
        // Suggestions are a convenience layered on top of a plain text
        // field, never load-bearing -- a failed fetch just means an
        // empty dropdown, the field itself still works exactly like a
        // normal <input type="text">.
      });

    // Deliberately caret-position-agnostic for "token" mode: always
    // treats the LAST comma-separated segment as "what's currently being
    // typed", regardless of where the text cursor actually is. Covers
    // the overwhelmingly common case (typing new tags onto the end of
    // the list) with far less code than real caret-aware token editing;
    // editing a tag in the MIDDLE of an existing list just won't show
    // suggestions scoped to it, a deliberate simplicity trade-off, not
    // an oversight.
    function currentToken() {
      if (mode === "single") {
        return { query: input.value, start: 0 };
      }
      var lastComma = input.value.lastIndexOf(",");
      var segment = input.value.slice(lastComma + 1);
      var query = segment.replace(/^\s+/, "");
      return { query: query, start: input.value.length - query.length };
    }

    function otherTokenValues() {
      if (mode !== "token") return [];
      var tok = currentToken();
      return input.value
        .slice(0, tok.start)
        .split(",")
        .map(function (s) { return s.trim().toLowerCase(); })
        .filter(Boolean);
    }

    function applyToken(value) {
      var tok = currentToken();
      input.value =
        input.value.slice(0, tok.start) + value + (mode === "token" ? ", " : "");
      closeMenu();
      input.focus();
    }

    function renderMenu() {
      menu.innerHTML = "";
      filtered.forEach(function (opt, i) {
        var row = document.createElement("div");
        row.className = "typeahead-option";
        var label = document.createElement("span");
        label.textContent = opt.value;
        row.appendChild(label);
        var count = document.createElement("span");
        count.className = "typeahead-count";
        count.textContent = "(" + opt.count + ")";
        row.appendChild(count);
        // mousedown, not click -- fires BEFORE the input's own blur
        // handler below, so applyToken() runs before closeMenu()-on-blur
        // would otherwise race it and discard the pick.
        row.addEventListener("mousedown", function (evt) {
          evt.preventDefault();
          applyToken(opt.value);
        });
        row.addEventListener("mouseenter", function () { setActive(i); });
        menu.appendChild(row);
      });
      menu.hidden = filtered.length === 0;
    }

    function setActive(i) {
      var rows = menu.children;
      for (var j = 0; j < rows.length; j++) rows[j].classList.remove("active");
      activeIndex = i;
      if (i >= 0 && i < rows.length) rows[i].classList.add("active");
    }

    function closeMenu() {
      menu.hidden = true;
      activeIndex = -1;
    }

    function refreshMenu() {
      var tok = currentToken();
      var q = tok.query.toLowerCase();
      var exclude = otherTokenValues();
      filtered = options.filter(function (opt) {
        var v = opt.value.toLowerCase();
        if (exclude.indexOf(v) !== -1) return false; // already picked -- don't re-suggest
        return q === "" || v.indexOf(q) !== -1;
      });
      activeIndex = -1;
      if (filtered.length > 0) positionMenu();
      renderMenu();
    }

    input.addEventListener("input", refreshMenu);
    input.addEventListener("focus", refreshMenu);
    input.addEventListener("blur", function () {
      // Delayed so a suggestion row's own mousedown handler gets a
      // chance to run first -- an immediate close here would hide the
      // menu before that click actually lands.
      setTimeout(closeMenu, 150);
    });
    input.addEventListener("keydown", function (evt) {
      if (menu.hidden) return;
      if (evt.key === "ArrowDown") {
        evt.preventDefault();
        setActive(Math.min(activeIndex + 1, filtered.length - 1));
      } else if (evt.key === "ArrowUp") {
        evt.preventDefault();
        setActive(Math.max(activeIndex - 1, 0));
      } else if (evt.key === "Enter") {
        if (activeIndex >= 0) {
          evt.preventDefault();
          applyToken(filtered[activeIndex].value);
        }
        // else: no suggestion highlighted -- fall through to this
        // input's normal behavior (same as before this feature existed).
      } else if (evt.key === "Escape") {
        closeMenu();
      }
    });
  }

  // Toast UI's WYSIWYG code-block widget already has a language badge
  // that pops a plain <input> (createLanguageEditor in the vendored
  // bundle — no language list, no Editor option to feed it one). Don't
  // fork that min.js: watch for the input appearing and hang the same
  // body-portal typeahead the Type/Tags fields already use onto it.
  // Markdown-mode fences stay typed by hand (```cpp); this is the
  // WYSIWYG picker only.
  //
  // List is the Prism bundle (static/js/prism/VENDORED.md) plus the
  // aliases that bundle actually registers (js/ts/py/html/sh/yml) plus
  // circuit/latex/math/mermaid/query, which aren't Prism grammars but are real
  // fences this app understands. An unrecognized value still saves —
  // Toast UI writes whatever string is in the input, same as before.
  var CODE_FENCE_LANGUAGES = [
    "bash", "c", "circuit", "cpp", "css", "go", "html", "javascript", "js",
    "json", "latex", "math", "mermaid", "py", "python", "query", "rust", "sh", "sql", "toml",
    "ts", "typescript", "yaml", "yml",
  ];

  function attachCodeBlockLanguageTypeahead(input) {
    if (input.dataset.wikiLangTa === "1") return;
    input.dataset.wikiLangTa = "1";

    var filtered = [];
    var activeIndex = -1;
    var menu = document.createElement("div");
    menu.className = "typeahead-menu codeblock-lang-menu";
    menu.hidden = true;
    document.body.appendChild(menu);

    function positionMenu() {
      var r = input.getBoundingClientRect();
      menu.style.top = r.bottom + 4 + "px";
      menu.style.left = r.left + "px";
      menu.style.minWidth = Math.max(r.width, 160) + "px";
    }

    function closeMenu() {
      menu.hidden = true;
      activeIndex = -1;
    }

    function destroyMenu() {
      closeMenu();
      if (menu.parentNode) menu.parentNode.removeChild(menu);
    }

    function setActive(i) {
      var rows = menu.children;
      for (var j = 0; j < rows.length; j++) rows[j].classList.remove("active");
      activeIndex = i;
      if (i >= 0 && i < rows.length) rows[i].classList.add("active");
    }

    // Commit through Toast UI's own blur handler (changeLanguage), not
    // by poking ProseMirror ourselves — that handler also tears the
    // input down. Set the value first, then blur.
    function pick(value) {
      input.value = value;
      destroyMenu();
      input.blur();
    }

    function renderMenu() {
      menu.innerHTML = "";
      filtered.forEach(function (lang, i) {
        var row = document.createElement("div");
        row.className = "typeahead-option";
        row.textContent = lang;
        row.addEventListener("mousedown", function (evt) {
          evt.preventDefault();
          pick(lang);
        });
        row.addEventListener("mouseenter", function () {
          setActive(i);
        });
        menu.appendChild(row);
      });
      menu.hidden = filtered.length === 0;
    }

    function refreshMenu() {
      var q = (input.value || "").toLowerCase();
      filtered = CODE_FENCE_LANGUAGES.filter(function (lang) {
        return q === "" || lang.indexOf(q) !== -1;
      });
      activeIndex = -1;
      if (filtered.length > 0) positionMenu();
      renderMenu();
    }

    input.addEventListener("input", refreshMenu);
    input.addEventListener("focus", refreshMenu);
    // Toast UI focuses this input via setTimeout(0) after creating it.
    // The MutationObserver callback can run after that focus already
    // happened, so the focus listener above would miss the first open.
    if (document.activeElement === input) refreshMenu();
    input.addEventListener("blur", function () {
      setTimeout(destroyMenu, 150);
    });
    // capture: Toast UI's own keydown always commits on Enter
    // (preventDefault + changeLanguage). When a suggestion is
    // highlighted we have to win that race, otherwise Enter saves
    // whatever prefix was typed ("c") instead of the pick ("cpp").
    input.addEventListener(
      "keydown",
      function (evt) {
        if (menu.hidden) return;
        if (evt.key === "ArrowDown") {
          evt.preventDefault();
          evt.stopPropagation();
          setActive(Math.min(activeIndex + 1, filtered.length - 1));
        } else if (evt.key === "ArrowUp") {
          evt.preventDefault();
          evt.stopPropagation();
          setActive(Math.max(activeIndex - 1, 0));
        } else if (evt.key === "Enter" && activeIndex >= 0) {
          evt.preventDefault();
          evt.stopPropagation();
          pick(filtered[activeIndex]);
        } else if (evt.key === "Escape") {
          closeMenu();
        }
      },
      true
    );
  }

  function watchCodeBlockLanguageInputs(editorRoot) {
    function scan() {
      var nodes = editorRoot.querySelectorAll(
        ".toastui-editor-ww-code-block-language input"
      );
      for (var i = 0; i < nodes.length; i++) {
        attachCodeBlockLanguageTypeahead(nodes[i]);
      }
    }
    scan();
    var obs = new MutationObserver(scan);
    obs.observe(editorRoot, { childList: true, subtree: true });
  }

  function buildForm(container, docPath, data, session) {
    var isNew = data.isNew;
    document.getElementById("page-title").textContent =
      (isNew ? "New document" : "Edit — " + (data.title || docPath)) + " — wiki";

    container.innerHTML =
      renderBreadcrumbs(docPath) +
      '<form id="doc-form" autocomplete="off">' +
      '<div class="edit-meta">' +
      '<div class="edit-meta-fields">' +
      '<div class="field-row">' +
      '<label>Path <input type="text" id="f-path" placeholder="e.g. notes/getting-started.md" required></label>' +
      '<label>Type <input type="text" id="f-type" placeholder="note"></label>' +
      "</div>" +
      '<div class="field-row">' +
      '<label>Title <input type="text" id="f-title" required></label>' +
      '<label>Tags <input type="text" id="f-tags" placeholder="comma, separated"></label>' +
      '<label class="visibility-toggle"><input type="checkbox" id="f-visibility"> Public</label>' +
      "</div>" +
      '<div class="field-row">' +
      '<label>Calendar event' +
      '<button type="button" id="f-schedule-btn" class="btn dtp-trigger">No due date</button>' +
      "</label>" +
      '<label id="f-done-label" hidden>Done on' +
      '<button type="button" id="f-done-btn" class="btn dtp-trigger">Not done</button>' +
      "</label>" +
      "</div>" +
      '<div class="field-row">' +
      '<label>Description' +
      '<textarea id="f-description" rows="2" placeholder="What this document is about (for a skill: what it does and when to use it)"></textarea>' +
      "</label>" +
      '<span id="f-skill-status" class="skill-status" role="status"></span>' +
      "</div>" +
      "</div>" +
      '<div class="edit-attachments-slot" hidden>' +
      '<div id="edit-attachments" class="edit-attachments" hidden></div>' +
      "</div>" +
      "</div>" +
      '<div id="editor"></div>' +
      '<div class="field-row" id="edit-actions-row">' +
      '<button type="submit" id="f-save">Save</button>' +
      (isNew
        ? ""
        : '<a class="btn" id="f-view" href="' +
          escapeHtml(basePath() + "/d/" + encodeVaultPath(docPath)) +
          '">View</a>') +
      (session && session.agentEnabled
        ? '<button type="button" id="f-draft-btn">Draft</button>'
        : "") +
      '<button type="button" id="f-attach-btn" title="Attach a file (image, PDF, …) for this document to link to">Attach file</button>' +
      '<input type="file" id="f-attach" hidden>' +
      '<button type="button" id="f-upload-btn" title="Replace Path/Title/Tags/body above with a .md file\'s front matter and content">Upload</button>' +
      '<input type="file" id="f-upload" hidden accept=".md,text/markdown">' +
      (isNew
        ? ""
        : '<button type="button" id="doc-delete-btn" data-path="' +
          escapeHtml(docPath) +
          '">Delete</button>') +
      '<span id="f-status" role="status"></span>' +
      "</div>" +
      "</form>";

    var pathInput = document.getElementById("f-path");
    var titleInput = document.getElementById("f-title");
    var tagsInput = document.getElementById("f-tags");
    var typeInput = document.getElementById("f-type");
    var visibilityInput = document.getElementById("f-visibility");
    var descriptionInput = document.getElementById("f-description");
    var skillStatus = document.getElementById("f-skill-status");
    // Same rule as the server's isSkillType (src/vault/SkillDocuments.h).
    function isSkillType() {
      return typeInput.value.trim().toLowerCase() === "skill";
    }
    // Whether MCP clients get this document as a skill, from
    // GET /api/admin/skills, which reflects the last save.
    function refreshSkillStatus() {
      skillStatus.textContent = "";
      if (isNew || !isSkillType()) return;
      fetch(basePath() + "/api/admin/skills", { credentials: "same-origin" })
        .then(function (resp) {
          return resp.ok ? resp.json() : null;
        })
        .then(function (listing) {
          if (!listing) return;
          var path = pathInput.value.trim();
          var served = (listing.skills || []).filter(function (s) {
            return s.documentPath === path;
          })[0];
          var skipped = (listing.skipped || []).filter(function (s) {
            return s.documentPath === path;
          })[0];
          if (served) {
            skillStatus.textContent = "Served to MCP clients as skill \u201c" + served.name + "\u201d.";
            skillStatus.className = "skill-status ok";
          } else if (skipped) {
            skillStatus.textContent = "Not served to MCP clients: " + skipped.reason + ".";
            skillStatus.className = "skill-status error";
          }
        })
        .catch(function () {});
    }
    // Due/Time/Repeats live in one custom modal (date-time-picker.js)
    // instead of three native inputs — see that file's own header
    // comment for why. setDueFields/currentDueValue/setRecurFields/
    // currentRecurValue are the exact same four-function contract the
    // rest of this file already called before the modal existed (save
    // fingerprint, Draft snapshot, editorState restore, the real save
    // payload, Upload population) — only their insides changed, from
    // reading/writing DOM input values to reading/writing this closure's
    // own due/recur variables and the trigger button's label.
    var scheduleBtn = document.getElementById("f-schedule-btn");
    var currentDue = "";
    var currentRecur = "";
    function refreshScheduleBtn() {
      scheduleBtn.textContent = WikiDateTimePicker.formatSummary(currentDue, currentRecur);
    }
    function setDueFields(due) {
      currentDue = due || "";
      refreshScheduleBtn();
    }
    function currentDueValue() {
      return currentDue;
    }
    function setRecurFields(recur) {
      currentRecur = recur || "";
      refreshScheduleBtn();
    }
    function currentRecurValue() {
      return currentRecur;
    }
    scheduleBtn.addEventListener("click", function () {
      WikiDateTimePicker.open({ due: currentDue, recur: currentRecur }).then(function (result) {
        if (!result) return; // Cancel/Escape -- leave the existing value alone
        currentDue = result.due;
        currentRecur = result.recur;
        refreshScheduleBtn();
      });
    });

    // `done` only means something on a task (see FrontMatter.h), so the
    // field shows only for type "task" and is sent only then; otherwise
    // the stored value is left alone. A stored value with a time part is
    // kept as is until a different date is picked.
    var doneLabel = document.getElementById("f-done-label");
    var doneBtn = document.getElementById("f-done-btn");
    var currentDone = "";
    function isTaskType() {
      return typeInput.value.trim() === "task";
    }
    function refreshDoneField() {
      doneLabel.hidden = !isTaskType();
    }
    function setDoneField(done) {
      currentDone = done || "";
      doneBtn.textContent = currentDone
        ? WikiDateTimePicker.formatSummary(currentDone.slice(0, 10), "")
        : "Not done";
    }
    function currentDoneValue() {
      return currentDone;
    }
    doneBtn.addEventListener("click", function () {
      WikiDateTimePicker.openDate({
        value: currentDone.slice(0, 10),
        title: "Done on",
        clearLabel: "Not done",
      }).then(function (picked) {
        if (picked === null) return; // Cancel/Escape -- leave the existing value alone
        if (picked !== currentDone.slice(0, 10)) setDoneField(picked);
      });
    });
    setDoneField(data.done || "");
    ["input", "change", "blur"].forEach(function (ev) {
      typeInput.addEventListener(ev, refreshDoneField);
    });

    pathInput.value = isNew ? docPath : data.path;
    pathInput.readOnly = !isNew;
    titleInput.value = data.title || "";
    tagsInput.value = (data.tags || []).join(", ");
    typeInput.value = data.type || "";
    descriptionInput.value = data.description || "";
    setDueFields(data.due || "");
    setRecurFields(data.recur || "");
    visibilityInput.checked = data.visibility === "public";
    refreshDoneField();

    createTypeahead(typeInput, "/api/nav/types", "type", "single");
    ["change", "blur"].forEach(function (ev) {
      typeInput.addEventListener(ev, refreshSkillStatus);
    });
    refreshSkillStatus();
    createTypeahead(tagsInput, "/api/nav/tags", "tag", "token");

    // Attachments (POST /api/attachments/{docPath}) belong to an OWNING
    // document that has to exist already — refuse client-side too rather
    // than let a confusing 404 surface from inside the editor's own
    // upload UI.
    function currentDocPath() {
      return isNew ? null : pathInput.value.trim();
    }

    var ICON_DOWNLOAD =
      '<svg viewBox="0 0 16 16" width="14" height="14" aria-hidden="true">' +
      '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" ' +
      'stroke-linejoin="round" d="M8 2v8m-3-2.5L8 11l3-3.5M3 13.5h10"/></svg>';
    var ICON_DELETE =
      '<svg viewBox="0 0 16 16" width="14" height="14" aria-hidden="true">' +
      '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" ' +
      'stroke-linejoin="round" d="M3 4h10M6.5 4V3h3v1M5 4l.5 9h5L11 4"/></svg>';

    function attachmentBasename(p) {
      var i = p.lastIndexOf("/");
      return i < 0 ? p : p.slice(i + 1);
    }

    function loadAttachments() {
      var host = document.getElementById("edit-attachments");
      var slot = host && host.parentElement;
      function hideList() {
        if (host) {
          host.hidden = true;
          host.innerHTML = "";
        }
        if (slot) slot.hidden = true;
      }
      if (!host) return Promise.resolve();
      var docP = currentDocPath();
      if (!docP) {
        hideList();
        return Promise.resolve();
      }
      return fetch(basePath() + "/api/attachments/" + encodeVaultPath(docP), {
        credentials: "same-origin",
        cache: "no-store",
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
          return resp.json();
        })
        .then(function (data) {
          var files = (data && data.files) || [];
          if (!files.length) {
            hideList();
          } else {
            host.hidden = false;
            if (slot) slot.hidden = false;
            host.innerHTML = files
              .map(function (f) {
                var name = attachmentBasename(f.path);
                var href = basePath() + "/assets/" + encodeVaultPath(f.path);
                return (
                  '<div class="edit-att-row" data-path="' +
                  escapeHtml(f.path) +
                  '" data-mime="' +
                  escapeHtml(f.mimeType || "") +
                  '">' +
                  '<span class="edit-att-name" title="' +
                  escapeHtml(name) +
                  ' — double-click to insert">' +
                  escapeHtml(name) +
                  "</span>" +
                  '<a class="edit-att-icon" href="' +
                  escapeHtml(href) +
                  '" download="' +
                  escapeHtml(name) +
                  '" title="Download" aria-label="Download ' +
                  escapeHtml(name) +
                  '">' +
                  ICON_DOWNLOAD +
                  "</a>" +
                  '<button type="button" class="edit-att-icon edit-att-del" title="Delete" aria-label="Delete ' +
                  escapeHtml(name) +
                  '">' +
                  ICON_DELETE +
                  "</button>" +
                  "</div>"
                );
              })
              .join("");
          }
          if (editor && editor.setHeight) editor.setHeight(computeEditorHeight());
        })
        .catch(function () {
          hideList();
        });
    }

    document.getElementById("edit-attachments").addEventListener("click", function (ev) {
      var btn = ev.target.closest(".edit-att-del");
      if (!btn) return;
      var row = btn.closest(".edit-att-row");
      if (!row) return;
      var assetPath = row.getAttribute("data-path");
      var name = row.querySelector(".edit-att-name");
      name = name ? name.textContent : assetPath;
      WikiDialog.confirm(
        'Delete attachment "' + name + '"? The file is removed; markdown links to it stay in the document.',
        { danger: true, okLabel: "Delete" }
      ).then(function (ok) {
        if (!ok) return;
        fetch(basePath() + "/api/attachments/" + encodeVaultPath(assetPath), {
          method: "DELETE",
          headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
          credentials: "same-origin",
        })
          .then(function (resp) {
            if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
            setStatus("Deleted " + name + ".", "ok");
            return loadAttachments();
          })
          .catch(function (err) {
            setStatus("Delete failed: " + err.message, "error");
          });
      });
    });

    // Raster images become an image node / ![name](url) (svg is
    // image/svg+xml but not an <img> here — same rule as
    // AttachToDocument); everything else a regular link.
    // insertText("[name](url)") is correct in Markdown mode but in
    // WYSIWYG it dumps the brackets as literal text (Toast UI then
    // auto-linkifies the [name] piece and leaves "](url)" visible).
    // editor.exec("addLink"/"addImage") is the same command the
    // toolbar's own link/image popups use, and it writes the right
    // node in BOTH modes (markdown command inserts the []() source).
    function isInlineImageName(mime, name) {
      if (!mime || mime.indexOf("image/") !== 0) return false;
      if (mime === "image/svg+xml") return false;
      var lower = (name || "").toLowerCase();
      return !/\.svg$/.test(lower);
    }

    function insertAttachmentLink(url, name, mime) {
      editor.focus();
      if (isInlineImageName(mime, name)) {
        editor.exec("addImage", { imageUrl: url, altText: name || "image" });
      } else {
        editor.exec("addLink", { linkUrl: url, linkText: name || url });
      }
    }

    document.getElementById("edit-attachments").addEventListener("dblclick", function (ev) {
      var nameEl = ev.target.closest(".edit-att-name");
      if (!nameEl) return;
      var row = nameEl.closest(".edit-att-row");
      if (!row) return;
      ev.preventDefault();
      var sel = window.getSelection();
      if (sel && sel.removeAllRanges) sel.removeAllRanges();
      insertAttachmentLink(
        basePath() + "/assets/" + encodeVaultPath(row.getAttribute("data-path")),
        nameEl.textContent,
        row.getAttribute("data-mime") || ""
      );
      setStatus("Inserted " + nameEl.textContent + ".", "ok");
    });

    // Shared by both attachment paths below (drag/paste-an-image and the
    // explicit "Attach file" button). url is the ABSOLUTE /assets/...
    // path — this app's own /d/{path} view isn't a directory-shaped URL,
    // so a bare relative link (the way a hand-edited markdown file
    // outside the web UI might use it) wouldn't resolve correctly
    // through the browser here.
    function uploadAttachment(file) {
      var docP = currentDocPath();
      if (!docP) {
        return Promise.reject(
          new Error("Save the document first — attachments need an existing document to attach to.")
        );
      }
      var form = new FormData();
      form.append("file", file, file.name);
      return fetch(basePath() + "/api/attachments/" + encodeVaultPath(docP), {
        method: "POST",
        headers: { "X-CSRF-Token": getCookie("wiki_csrf_token") },
        credentials: "same-origin",
        body: form,
      }).then(function (resp) {
        if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
        return resp.json().then(function (info) {
          return { url: basePath() + "/assets/" + encodeVaultPath(info.path), filename: file.name, mimeType: info.mimeType || file.type || "" };
        });
      }).then(function (result) {
        return loadAttachments().then(function () { return result; });
      });
    }

    // Toast UI's own `theme` option ("light"/"dark") is separate from and
    // NOT auto-derived from this app's own CSS — shell.html unconditionally
    // loads both toastui-editor.css and toastui-editor-dark.css (the option
    // just toggles a `.toastui-editor-dark` class the library adds itself),
    // so nothing stops picking either one per site theme. Hardcoding this
    // to "dark" would mean a solid black editor panel sitting in the
    // middle of an otherwise white page on a light site theme like
    // classic.css. `<html data-theme="...">` is set
    // synchronously by shell.html's own bootstrap script before this file
    // ever runs, so it's already there to read — green/dark both want the
    // editor's dark theme (both have dark page backgrounds), only classic
    // wants Toast UI's own light one ("light" is the library's actual
    // documented/default value, confirmed in the vendored
    // toastui-editor.min.js itself — not "default").
    var siteTheme = document.documentElement.getAttribute("data-theme");
    var editorTheme = siteTheme === "classic" ? "light" : "dark";

    // Fill whatever vertical space is actually left in the viewport below
    // the editor's own top (path/title/tags fields above it) instead of a
    // fixed height that leaves a big dead gap on a tall screen and forces
    // a second, page-level scrollbar on a short one. Measured live, not
    // guessed: everything below #editor (the Save/Attach/Delete row) is
    // already in the DOM by this point (built in one innerHTML= call
    // above), so its real height is known before Toast UI Editor ever
    // mounts. 300px floor covers a very short viewport (e.g. a phone in
    // landscape) where the arithmetic would otherwise go negative.
    var actionsRow = document.getElementById("edit-actions-row");
    function computeEditorHeight() {
      var top = document.getElementById("editor").getBoundingClientRect().top;
      var actionsHeight = actionsRow ? actionsRow.getBoundingClientRect().height : 0;
      // 32px: the same breathing room #editor's own margin-bottom (see
      // edit.css) already reserves below it, plus a little more so the
      // action row never sits flush against the editor's own border.
      var available = window.innerHeight - top - actionsHeight - 32;
      return Math.max(available, 300) + "px";
    }

    // Prompts for a URL and inserts it as "![youtube](url)" via the same
    // editor.exec("addImage") command insertAttachmentLink uses above (see
    // its own comment: insertText() leaves literal "![youtube](url)" text
    // visible in WYSIWYG instead of a real node). altText MUST be exactly
    // "youtube" -- that's the sentinel util/YouTubeEmbed.h's
    // rewriteYouTubeEmbeds looks for server-side on save+view. The
    // customHTMLRenderer.image hook below (WikiYouTubeEmbedPreview) is what
    // keeps this from showing as a broken image icon while editing.
    function insertYouTubeVideo() {
      WikiDialog.prompt("YouTube video URL:").then(function (url) {
        if (!url) return;
        editor.focus();
        editor.exec("addImage", { imageUrl: url.trim(), altText: "youtube" });
      });
    }

    // A custom toolbar item is a real DOM element with its own click
    // listener (the `el` property), not a declarative onClick/command
    // field the library wires up itself -- confirmed against the
    // vendored bundle's own toolbar-item rendering (branches on `.el`)
    // after a first version using `onClick:` silently did nothing,
    // since the library never read that property at all.
    //
    // toastui-editor.css's own ".toastui-editor-defaultUI-toolbar button"
    // rule (a bare element selector) gives every button in this toolbar
    // a fixed 32x32 box AND its own margin: 7px 5px -- confirmed live via
    // getComputedStyle (not guessed) that a built-in button's effective
    // top offset only ever counts ONE 7px margin, while a custom `el`
    // button gets that same button-level margin-top from this generic
    // rule ON TOP OF its wrapping ".toastui-editor-toolbar-item-wrapper"
    // div's OWN margin: 7px 5px -- Toast UI's own buttons apparently
    // don't double up on this, ours did, 7px too low. Canceled on just
    // this button (not the shared .toastui-editor-toolbar-item-wrapper
    // rule) so no other toolbar item's spacing is touched.
    //
    // className "toastui-editor-toolbar-icons" is also needed for the
    // dark-theme border-color fix (edit.css's
    // ".toastui-editor-toolbar-icons:not(:disabled):hover" and whatever
    // else in the vendored bundle keys off this exact class) -- without
    // it this button kept the vendored default's light #f7f9fc resting
    // border, visible as a pale box against the dark/green themes'
    // panels while every bordered built-in icon blends in. That class
    // also turns on a background-image sprite position, which must be
    // cleared or some unrelated icon frame shows behind "YT"'s text.
    var youtubeToolbarButton = document.createElement("button");
    youtubeToolbarButton.type = "button";
    youtubeToolbarButton.className = "toastui-editor-toolbar-icons";
    youtubeToolbarButton.style.backgroundImage = "none";
    youtubeToolbarButton.style.marginTop = "0";
    youtubeToolbarButton.style.lineHeight = "32px";
    youtubeToolbarButton.textContent = "YT";
    youtubeToolbarButton.addEventListener("click", insertYouTubeVideo);

    var editor = new toastui.Editor({
      el: document.getElementById("editor"),
      height: computeEditorHeight(),
      initialEditType: "wysiwyg",
      previewStyle: "tab",
      theme: editorTheme,
      initialValue: window.WikiCommon.wikiBodyToEditor(data.body || ""),
      // Default toolbar plus one custom item (Toast UI's own built-in
      // groups, spelled out so inserting "youtube" into the image/link
      // group doesn't depend on positional insertToolbarItem() indices
      // matching whatever the vendored library's internal default layout
      // happens to be this version.
      toolbarItems: [
        ["heading", "bold", "italic", "strike"],
        ["hr", "quote"],
        ["ul", "ol", "task", "indent", "outdent"],
        [
          "table",
          "image",
          "link",
          {
            name: "youtube",
            tooltip: "Insert a YouTube video",
            el: youtubeToolbarButton,
          },
        ],
        ["code", "codeblock"],
      ],
      // Fires on paste/drag-drop of an image straight into the editor.
      // Toast UI's default with no hook is to inline the image as a
      // base64 data URI in the markdown — bad for a wiki (bloats the
      // document, no de-dup, no visibility gating on the image). Route
      // it through the same attachment pipeline as everything else.
      hooks: {
        addImageBlobHook: function (blob, callback) {
          uploadAttachment(blob)
            .then(function (result) {
              callback(result.url, result.filename);
            })
            .catch(function (err) {
              WikiDialog.alert("Image upload failed: " + err.message);
            });
        },
      },
      // Cosmetic only -- see youtube-embed-preview.js. The actual
      // ![youtube](url) -> <iframe> substitution happens server-side on
      // save+view (util/YouTubeEmbed.h, MarkdownRenderer.cpp); without
      // this hook the editor's own markdown engine would just try to
      // load the YouTube page URL as a normal <img> and show a broken
      // image icon while editing.
      //
      // codeBlock: same idea, for ```mermaid and ```query blocks -- see
      // mermaid-editor-preview.js / query-editor-preview.js for what each
      // actually renders and their shared limitation (Markdown-mode Preview
      // panel only, never the WYSIWYG canvas -- confirmed empirically, not
      // assumed). Toast UI only takes ONE function per node type here, so
      // this dispatches on node.info instead of picking one handler --
      // each module's own internal "wrong node.info -> context.origin()"
      // guard stays in place too, harmlessly redundant, so either module
      // still works fine on its own if used outside this dispatcher.
      customHTMLRenderer: {
        image: window.WikiYouTubeEmbedPreview.customImageRenderer,
        codeBlock: function (node, context) {
          if (node.info === "mermaid") {
            return window.WikiMermaidEditorPreview.customCodeBlockRenderer(node, context);
          }
          if (node.info === "query") {
            return window.WikiQueryEditorPreview.customCodeBlockRenderer(node, context);
          }
          return context.origin();
        },
      },
    });

    // Re-render mermaid diagrams in the Markdown-mode Preview panel after
    // every content change and mode switch (both debounced -- a diagram
    // re-render isn't free, and `change` fires on every single keystroke).
    // See mermaid-editor-preview.js's own comment for why this can only
    // ever affect the Preview panel, never the WYSIWYG canvas. No listener
    // cleanup needed here either, same reasoning as the resize listener
    // above: this app does a real full browser navigation on every page
    // change, so this whole JS context is torn down by the browser itself
    // when the user navigates away.
    var mermaidPreviewTimer = null;
    function scheduleMermaidPreviewRefresh() {
      if (mermaidPreviewTimer) clearTimeout(mermaidPreviewTimer);
      mermaidPreviewTimer = setTimeout(function () {
        window.WikiMermaidEditorPreview.refreshPreview();
      }, 300);
    }
    editor.on("change", scheduleMermaidPreviewRefresh);
    editor.on("changeMode", scheduleMermaidPreviewRefresh);

    // Same idea for ```query blocks, on its own longer debounce -- unlike
    // mermaid's free local re-render, this fires a real HTTP request to
    // /api/query (a real SQLite query) per visible block, so re-running it
    // on every single keystroke the way mermaid's 300ms allows would be
    // wasteful. See query-editor-preview.js's own comment.
    var queryPreviewTimer = null;
    function scheduleQueryPreviewRefresh() {
      if (queryPreviewTimer) clearTimeout(queryPreviewTimer);
      queryPreviewTimer = setTimeout(function () {
        window.WikiQueryEditorPreview.refreshPreview();
      }, 600);
    }
    editor.on("change", scheduleQueryPreviewRefresh);
    editor.on("changeMode", scheduleQueryPreviewRefresh);

    function currentSaveFingerprint() {
      return JSON.stringify({
        path: pathInput.value.trim(),
        title: titleInput.value.trim(),
        type: typeInput.value.trim(),
        description: descriptionInput.value.trim(),
        due: currentDueValue(),
        recur: currentRecurValue(),
        done: isTaskType() ? currentDoneValue() : null,
        tags: tagsInput.value
          .split(",")
          .map(function (t) {
            return t.trim();
          })
          .filter(function (t) {
            return t.length > 0;
          }),
        visibility: visibilityInput.checked ? "public" : "private",
        body: window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown()),
      });
    }
    var savedFingerprint = currentSaveFingerprint();
    function isDirty() {
      return currentSaveFingerprint() !== savedFingerprint;
    }
    function markSaved() {
      savedFingerprint = currentSaveFingerprint();
    }
    function wireViewLink(el) {
      if (!el || el.getAttribute("data-dirty-warn")) return;
      el.setAttribute("data-dirty-warn", "1");
      el.addEventListener("click", function (ev) {
        if (ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.altKey || ev.button !== 0) {
          return;
        }
        if (!isDirty()) return;
        ev.preventDefault();
        var href = el.getAttribute("href");
        WikiDialog.confirm("Leave without saving? Unsaved edits will be lost.", {
          okLabel: "Leave",
        }).then(function (ok) {
          if (ok) window.location.href = href;
        });
      });
    }
    wireViewLink(document.getElementById("f-view"));

    // Toast UI drops the visible caret/selection when the Draft panel
    // takes focus. Remember a non-empty span *before* that blur (mouseup
    // in the editor, plus pointerdown on Draft/the panel) so Send still
    // sees what the user highlighted. Clear both the stash and the
    // editor's own selection, otherwise the next click in the prompt
    // recaptures it.
    var lastEditorSelection = "";
    var lastCaretBefore = "";
    var lastCaretPlain = "";
    var hasCaret = false;
    var caretPrefixKnown = false;
    var ignoreEditorSelection = false;
    // Once focus leaves the editor, freeze the stash so a later
    // getSelection/window.getSelection (start of document) cannot
    // overwrite it. Clicking back in the editor unfreezes.
    var caretFrozen = false;
    function readEditorSelection() {
      try {
        return editor.getSelectedText() || "";
      } catch (e) {
        return "";
      }
    }
    function collapseEditorSelection() {
      try {
        var range = editor.getSelection();
        if (range && range[0] != null) {
          editor.setSelection(range[0], range[0]);
        }
      } catch (e) {}
    }
    function syncAgentSelectionChip() {
      if (window.WikiAgent && window.WikiAgent.syncSelection) {
        window.WikiAgent.syncSelection();
      }
    }
    function rememberSelection(clearIfEmpty) {
      if (ignoreEditorSelection && !clearIfEmpty) return;
      var text = readEditorSelection();
      if (text) {
        lastEditorSelection = text;
        ignoreEditorSelection = false;
        syncAgentSelectionChip();
      } else if (clearIfEmpty) {
        lastEditorSelection = "";
      }
    }
    // A user gesture in the editor always wins over Clear's ignore flag:
    // the next non-empty range is a new selection, not the one we just
    // collapsed. rAF waits until Toast UI has committed the range
    // (mouseup can beat ProseMirror's own handler).
    function editorHasFocus() {
      var root = document.getElementById("editor");
      return !!(root && root.contains(document.activeElement));
    }
    function acceptEditorSelection() {
      if (!editorHasFocus()) return;
      caretFrozen = false;
      requestAnimationFrame(function () {
        if (!editorHasFocus()) return;
        var text = readEditorSelection();
        if (text) {
          lastEditorSelection = text;
          hasCaret = false;
          caretPrefixKnown = false;
          lastCaretBefore = "";
          lastCaretPlain = "";
          ignoreEditorSelection = false;
          syncAgentSelectionChip();
          return;
        }
        if (ignoreEditorSelection) return;
        lastEditorSelection = "";
        captureCaretBefore(false);
        syncAgentSelectionChip();
      });
    }
    function selectionForAgent() {
      return lastEditorSelection
        ? window.WikiCommon.wikiBodyFromEditor(lastEditorSelection)
        : "";
    }
    function caretForAgent() {
      if (selectionForAgent() || !hasCaret) return null;
      return {
        before: lastCaretBefore,
        known: caretPrefixKnown,
        preview: lastCaretPlain || lastCaretBefore,
      };
    }
    function clearRememberedSelection() {
      collapseEditorSelection();
      lastEditorSelection = "";
      lastCaretBefore = "";
      lastCaretPlain = "";
      hasCaret = false;
      caretPrefixKnown = false;
      ignoreEditorSelection = true;
      caretFrozen = true;
    }
    function isCollapsedRange(range) {
      if (!range || range[0] == null) return false;
      if (typeof range[0] === "number") return range[0] === range[1];
      return (
        Array.isArray(range[0]) &&
        Array.isArray(range[1]) &&
        range[0][0] === range[1][0] &&
        range[0][1] === range[1][1]
      );
    }
    // Toast UI 3 markdown getSelection is [[line, ch], [line, ch]]
    // (1-based). Slicing getMarkdown at range[0] as a source index was
    // never valid in this bundle; that path only looked like it worked
    // for a caret at the start.
    function markdownOffsetFromLineCh(md, line, ch) {
      var lines = md.split("\n");
      var lineIdx = Math.max((line || 1) - 1, 0);
      var off = 0;
      var i;
      for (i = 0; i < lineIdx && i < lines.length; i++) {
        off += lines[i].length + 1;
      }
      var col = Math.max((ch || 1) - 1, 0);
      if (lineIdx < lines.length) col = Math.min(col, lines[lineIdx].length);
      return off + col;
    }
    function lineChFromOffset(md, offset) {
      if (offset < 0) offset = 0;
      if (offset > md.length) offset = md.length;
      var line = 1;
      var col = 1;
      var i;
      for (i = 0; i < offset; i++) {
        if (md.charAt(i) === "\n") {
          line += 1;
          col = 1;
        } else {
          col += 1;
        }
      }
      return [line, col];
    }
    function uniqueCaretToken(haystack) {
      var token = "WIKICARET";
      var n = 0;
      while ((haystack || "").indexOf(token) >= 0) {
        n += 1;
        token = "WIKICARET" + n;
      }
      return token;
    }
    function findTextInPm(doc, token) {
      var found = -1;
      if (!doc || !doc.descendants) return found;
      doc.descendants(function (node, pos) {
        if (found >= 0 || !node.isText || !node.text) return;
        var i = node.text.indexOf(token);
        if (i >= 0) found = pos + i;
      });
      return found;
    }
    // setMarkdown(..., true) moves the caret to the end of the document.
    // Drop a unique token at the wiki offset, convert, then put the
    // caret where the token was and delete it.
    function setBodyAndCaret(wikiBody, caretAt) {
      var token = uniqueCaretToken(wikiBody);
      var marked = wikiBody.slice(0, caretAt) + token + wikiBody.slice(caretAt);
      editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(marked), false);
      try {
        if (editor.isMarkdownMode && editor.isMarkdownMode()) {
          var md = editor.getMarkdown() || "";
          var idx = md.indexOf(token);
          if (idx < 0) {
            editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(wikiBody), false);
            return;
          }
          var cleaned = md.slice(0, idx) + md.slice(idx + token.length);
          editor.setMarkdown(cleaned, false);
          var lc = lineChFromOffset(cleaned, idx);
          editor.setSelection(lc, lc);
        } else {
          var view = wwView();
          var found = view && view.state ? findTextInPm(view.state.doc, token) : -1;
          if (found < 0) {
            editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(wikiBody), false);
            return;
          }
          view.dispatch(
            view.state.tr.delete(found, found + token.length).setMeta("addToHistory", false)
          );
          editor.setSelection(found, found);
        }
      } catch (e) {
        editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(wikiBody), false);
      }
      if (typeof editor.focus === "function") editor.focus();
    }
    function wwView() {
      try {
        return editor.wwEditor && editor.wwEditor.view;
      } catch (e) {
        return null;
      }
    }
    // WYSIWYG getSelection is a ProseMirror [from, to] — not a markdown
    // offset, and not a DOM window.getSelection() (that one jumps to the
    // start on blur). Drop a unique token at the PM caret, convert with
    // Toast UI's own WW→markdown, then delete the token off the undo
    // stack. That prefix is what insert_in_draft searches for.
    var capturingCaret = false;
    function captureWysiwygWikiPrefix() {
      if (capturingCaret) {
        return { before: lastCaretBefore, plain: lastCaretPlain, known: caretPrefixKnown };
      }
      var view = wwView();
      if (!view || !view.state) return { before: "", plain: "", known: false };
      var from = view.state.selection.from;
      var plain = "";
      try {
        plain = view.state.doc.textBetween(0, from, "\n\n", "\n") || "";
      } catch (e) {}
      var md0 = editor.getMarkdown() || "";
      var token = "WIKICARET";
      var n = 0;
      while (md0.indexOf(token) >= 0) {
        n += 1;
        token = "WIKICARET" + n;
      }
      capturingCaret = true;
      try {
        view.dispatch(view.state.tr.insertText(token).setMeta("addToHistory", false));
        var md = editor.getMarkdown() || "";
        var idx = md.indexOf(token);
        view = wwView();
        if (view) {
          view.dispatch(
            view.state.tr.delete(from, from + token.length).setMeta("addToHistory", false)
          );
        }
        if (idx < 0) return { before: "", plain: plain, known: false };
        return {
          before: window.WikiCommon.wikiBodyFromEditor(md.slice(0, idx)),
          plain: plain,
          known: true,
        };
      } catch (e) {
        return { before: "", plain: plain, known: false };
      } finally {
        capturingCaret = false;
      }
    }
    function captureCaretPreview() {
      var view = wwView();
      if (!view || !view.state) return;
      var from = view.state.selection.from;
      lastCaretPlain = "";
      try {
        lastCaretPlain = view.state.doc.textBetween(0, from, "\n\n", "\n") || "";
      } catch (e) {}
      hasCaret = true;
      caretPrefixKnown = false;
      lastCaretBefore = "";
    }
    function captureCaretBefore(exact) {
      if (caretFrozen || capturingCaret) return;
      if (lastEditorSelection || readEditorSelection()) {
        hasCaret = false;
        caretPrefixKnown = false;
        lastCaretBefore = "";
        lastCaretPlain = "";
        return;
      }
      try {
        var range = editor.getSelection();
        if (!range || range[0] == null || !isCollapsedRange(range)) return;
        if (editor.isMarkdownMode && editor.isMarkdownMode()) {
          var md = editor.getMarkdown() || "";
          var off;
          if (typeof range[0] === "number") off = range[0];
          else if (Array.isArray(range[0])) off = markdownOffsetFromLineCh(md, range[0][0], range[0][1]);
          else return;
          if (off < 0) off = 0;
          if (off > md.length) off = md.length;
          lastCaretBefore = window.WikiCommon.wikiBodyFromEditor(md.slice(0, off));
          lastCaretPlain = lastCaretBefore;
          hasCaret = true;
          caretPrefixKnown = true;
          return;
        }
        if (!exact) {
          captureCaretPreview();
          return;
        }
        var mapped = captureWysiwygWikiPrefix();
        hasCaret = true;
        lastCaretBefore = mapped.before;
        lastCaretPlain = mapped.plain || mapped.before;
        caretPrefixKnown = mapped.known;
      } catch (e) {}
    }
    function freezeCaret() {
      if (caretFrozen) return;
      rememberSelection(false);
      captureCaretBefore(true);
      caretFrozen = true;
      syncAgentSelectionChip();
    }
    function stashForAgent() {
      freezeCaret();
    }
    document.getElementById("editor").addEventListener("mouseup", function () {
      acceptEditorSelection();
    });
    document.getElementById("editor").addEventListener("keyup", function () {
      acceptEditorSelection();
    });
    document.getElementById("editor").addEventListener(
      "focusin",
      function () {
        caretFrozen = false;
        ignoreEditorSelection = false;
      }
    );
    document.getElementById("editor").addEventListener(
      "focusout",
      function () {
        if (ignoreEditorSelection) return;
        freezeCaret();
      },
      true
    );
    document.addEventListener("selectionchange", function () {
      if (capturingCaret || caretFrozen) return;
      if (!editorHasFocus() || ignoreEditorSelection) return;
      var text = readEditorSelection();
      if (text) {
        lastEditorSelection = text;
        hasCaret = false;
        caretPrefixKnown = false;
        lastCaretBefore = "";
        lastCaretPlain = "";
        syncAgentSelectionChip();
        return;
      }
      lastEditorSelection = "";
      captureCaretBefore(false);
      syncAgentSelectionChip();
    });
    document.addEventListener(
      "pointerdown",
      function (ev) {
        var t = ev.target;
        if (!t || !t.closest) return;
        if (!t.closest("#f-draft-btn") && !t.closest(".agent-panel")) return;
        if (t.closest(".agent-selection-clear")) return;
        stashForAgent();
      },
      true
    );
    // Also cover the initial mount: an existing document opened straight
    // into Markdown mode (or with a saved user preference -- editType
    // isn't currently persisted, but this costs nothing to be correct
    // either way) should show its diagrams immediately, not only after
    // the first edit.
    scheduleMermaidPreviewRefresh();
    scheduleQueryPreviewRefresh();
    // Also watch for the Write/Preview tab toggle specifically -- a bare
    // tab click fires neither `change` nor `changeMode` (confirmed
    // empirically), so without this, a diagram or query block typed while
    // on the Write tab would never actually render once the user switches
    // to Preview. See mermaid-editor-preview.js's own comment for the real,
    // previously-live bug (flowchart diagrams silently breaking) this
    // also fixes as a side effect.
    window.WikiMermaidEditorPreview.watchPreviewVisibility();
    window.WikiQueryEditorPreview.watchPreviewVisibility();
    watchCodeBlockLanguageInputs(document.getElementById("editor"));

    // Re-fit on viewport resize (window resize, or a mobile browser's
    // address bar showing/hiding changing innerHeight) -- debounced since
    // a drag-resize fires this dozens of times a second and setHeight()
    // forces Toast UI Editor to redo its own internal layout each call.
    // No listener cleanup needed: this app does a real full browser
    // navigation on every page change (see router.js's own comment), so
    // this whole JS context — this listener included — is torn down by
    // the browser itself the moment the user navigates away.
    var resizeTimer = null;
    window.addEventListener("resize", function () {
      if (resizeTimer) clearTimeout(resizeTimer);
      resizeTimer = setTimeout(function () {
        editor.setHeight(computeEditorHeight());
      }, 150);
    });

    loadAttachments();

    var draftBtn = document.getElementById("f-draft-btn");
    if (draftBtn && window.WikiAgent) {
      draftBtn.addEventListener("click", function () {
        stashForAgent();
        window.WikiAgent.open({
          snapshot: function () {
            var sel = selectionForAgent();
            var snap = {
              path: pathInput.value.trim(),
              title: titleInput.value.trim(),
              type: typeInput.value.trim(),
              due: currentDueValue(),
              recur: currentRecurValue(),
              tags: tagsInput.value
                .split(",")
                .map(function (t) {
                  return t.trim();
                })
                .filter(function (t) {
                  return t.length > 0;
                }),
              body: window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown()),
              selection: sel,
              isNew: isNew,
            };
            if (!sel) {
              if (editorHasFocus() && !caretFrozen) captureCaretBefore(true);
              if (hasCaret && caretPrefixKnown) snap.caretBefore = lastCaretBefore;
            }
            return snap;
          },
          captureSelection: function () {
            stashForAgent();
          },
          currentSelection: selectionForAgent,
          currentCaret: caretForAgent,
          clearSelection: clearRememberedSelection,
          currentBody: function () {
            return window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown());
          },
          editorState: function () {
            return {
              path: pathInput.value,
              title: titleInput.value,
              type: typeInput.value,
              due: currentDueValue(),
              recur: currentRecurValue(),
              tags: tagsInput.value,
              body: window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown()),
            };
          },
          restoreEditorState: function (state) {
            if (!state) return;
            if (isNew && !pathInput.readOnly && state.path) {
              pathInput.value = state.path;
            }
            titleInput.value = state.title || "";
            typeInput.value = state.type || "";
            setDueFields(state.due || "");
            setRecurFields(state.recur || "");
            refreshDoneField();
            tagsInput.value = state.tags || "";
            editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(state.body || ""));
            lastEditorSelection = "";
            lastCaretBefore = "";
            lastCaretPlain = "";
            hasCaret = false;
            caretPrefixKnown = false;
          },
          applyDraft: function (draft) {
            lastEditorSelection = "";
            lastCaretBefore = "";
            lastCaretPlain = "";
            hasCaret = false;
            caretPrefixKnown = false;
            if (draft.path && isNew && !pathInput.readOnly) {
              pathInput.value = draft.path;
            }
            if (draft.title) titleInput.value = draft.title;
            if (draft.type) typeInput.value = draft.type;
            if (draft.tags && draft.tags.length) {
              tagsInput.value = draft.tags.join(", ");
            }
            if (typeof draft.body === "string") {
              editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(draft.body));
            }
          },
          appendToBody: function (text) {
            lastEditorSelection = "";
            lastCaretBefore = "";
            lastCaretPlain = "";
            hasCaret = false;
            caretPrefixKnown = false;
            var body = window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown());
            if (body && body.charAt(body.length - 1) !== "\n") body += "\n";
            if (body) body += "\n";
            body += text || "";
            editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(body));
          },
          insertInBody: function (after, text) {
            var body = window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown());
            var pos = 0;
            if (after) {
              if (body.indexOf(after) === 0) {
                pos = after.length;
              } else {
                var idx = body.indexOf(after);
                if (idx < 0 || body.indexOf(after, idx + 1) >= 0) return false;
                pos = idx + after.length;
              }
            }
            var next = body.slice(0, pos) + (text || "") + body.slice(pos);
            setBodyAndCaret(next, pos + (text || "").length);
            lastEditorSelection = "";
            lastCaretBefore = "";
            lastCaretPlain = "";
            ignoreEditorSelection = false;
            caretFrozen = false;
            captureCaretBefore(true);
            caretFrozen = true;
            syncAgentSelectionChip();
            return true;
          },
          replaceInBody: function (find, replacement) {
            if (!find) return false;
            var body = window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown());
            var idx = body.indexOf(find);
            if (idx < 0) return false;
            var next = body.slice(0, idx) + replacement + body.slice(idx + find.length);
            editor.setMarkdown(window.WikiCommon.wikiBodyToEditor(next));
            lastEditorSelection = "";
            lastCaretBefore = "";
            lastCaretPlain = "";
            hasCaret = false;
            caretPrefixKnown = false;
            return true;
          },
        });
      });
    }

    document.getElementById("doc-form").addEventListener("submit", function (evt) {
      evt.preventDefault();
      setStatus("Saving...", "");

      var path = pathInput.value.trim();
      if (!path) {
        setStatus("Path is required.", "error");
        return;
      }
      if (isNew) {
        path = path.replace(/\/+$/, "");
        if (!path) {
          setStatus("Path is required.", "error");
          return;
        }
        if (/\.md$/i.test(path)) path = path.replace(/\.md$/i, ".md");
        else path = path + ".md";
        pathInput.value = path;
      }

      var payload = {
        title: titleInput.value.trim(),
        tags: tagsInput.value
          .split(",")
          .map(function (t) {
            return t.trim();
          })
          .filter(function (t) {
            return t.length > 0;
          }),
        type: typeInput.value.trim(),
        description: descriptionInput.value.trim(),
        due: currentDueValue(),
        recur: currentRecurValue(),
        visibility: visibilityInput.checked ? "public" : "private",
        body: window.WikiCommon.wikiBodyFromEditor(editor.getMarkdown()),
      };
      if (isTaskType()) payload.done = currentDoneValue();

      var url = isNew
        ? basePath() + "/api/documents"
        : basePath() + "/api/documents/" + encodeVaultPath(path);
      if (isNew) payload.path = path;

      fetch(url, {
        method: isNew ? "POST" : "PUT",
        headers: {
          "Content-Type": "application/json",
          "X-CSRF-Token": getCookie("wiki_csrf_token"),
        },
        credentials: "same-origin",
        body: JSON.stringify(payload),
      })
        .then(function (resp) {
          if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
          return resp.json().then(function (data) {
            var savedPath = (data && data.path) || path;
            if (isNew) {
              isNew = false;
              pathInput.readOnly = true;
              pathInput.value = savedPath;
              document.getElementById("page-title").textContent =
                "Edit — " + (titleInput.value.trim() || savedPath) + " — wiki";
              var crumbs = container.querySelector("nav.breadcrumbs");
              if (crumbs) {
                var wrap = document.createElement("div");
                wrap.innerHTML = renderBreadcrumbs(savedPath);
                if (wrap.firstChild) crumbs.replaceWith(wrap.firstChild);
              }
              if (!document.getElementById("f-view")) {
                var view = document.createElement("a");
                view.className = "btn";
                view.id = "f-view";
                view.href = basePath() + "/d/" + encodeVaultPath(savedPath);
                view.textContent = "View";
                var saveBtn = document.getElementById("f-save");
                saveBtn.parentNode.insertBefore(view, saveBtn.nextSibling);
                wireViewLink(view);
              } else {
                document.getElementById("f-view").href =
                  basePath() + "/d/" + encodeVaultPath(savedPath);
              }
              if (!document.getElementById("doc-delete-btn")) {
                var statusEl = document.getElementById("f-status");
                var del = document.createElement("button");
                del.type = "button";
                del.id = "doc-delete-btn";
                del.setAttribute("data-path", savedPath);
                del.textContent = "Delete";
                statusEl.parentNode.insertBefore(del, statusEl);
                if (window.WikiDocument) window.WikiDocument.wireDeleteButton(del);
              } else {
                document.getElementById("doc-delete-btn").setAttribute("data-path", savedPath);
              }
              history.replaceState(
                {},
                "",
                basePath() + "/edit/" + encodeVaultPath(savedPath)
              );
              loadAttachments();
            }
            setStatus("Saved.", "ok");
            markSaved();
            refreshSkillStatus();
          });
        })
        .catch(function (err) {
          setStatus("Save failed: " + err.message, "error");
        });
    });

    // Explicit "Attach file" button — covers anything addImageBlobHook
    // doesn't (PDFs, zips, audio/video, anything at all now — see
    // AttachmentService, no extension policy on upload anymore). Inserts
    // a markdown link at the cursor rather than trying to render inline.
    var attachInput = document.getElementById("f-attach");
    var attachBtn = document.getElementById("f-attach-btn");
    attachBtn.addEventListener("click", function () {
      attachInput.click();
    });
    attachInput.addEventListener("change", function () {
      var file = attachInput.files[0];
      attachInput.value = ""; // allow re-selecting the same file later
      if (!file) return;
      setStatus("Uploading " + file.name + "...", "");
      uploadAttachment(file)
        .then(function (result) {
          insertAttachmentLink(result.url, result.filename, result.mimeType);
          setStatus("Attached " + result.filename + ".", "ok");
        })
        .catch(function (err) {
          setStatus("Attachment failed: " + err.message, "error");
        });
    });

    // "Upload" button — imports a whole .md file (front-matter + body)
    // as this document's content, the reverse of the view page's
    // "Download" button. FileReader reads the file and
    // POST /api/documents/parse-import decodes it with the vault's own
    // YAML parser (no second parser lives here); nothing is saved until
    // the user hits Save themselves. `path` is deliberately left
    // alone -- for an existing document it's read-only anyway, and for a
    // new one it may already carry a folder prefix from "+ New" that the
    // uploaded file has no opinion about.
    var uploadInput = document.getElementById("f-upload");
    var uploadBtn = document.getElementById("f-upload-btn");
    uploadBtn.addEventListener("click", function () {
      uploadInput.click();
    });
    uploadInput.addEventListener("change", function () {
      var file = uploadInput.files[0];
      uploadInput.value = ""; // allow re-selecting the same file later
      if (!file) return;

      function applyFile() {
        var reader = new FileReader();
        reader.onload = function () {
          fetch(basePath() + "/api/documents/parse-import", {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              "X-CSRF-Token": getCookie("wiki_csrf_token"),
            },
            credentials: "same-origin",
            body: JSON.stringify({ content: String(reader.result) }),
          })
            .then(function (resp) {
              if (!resp.ok) return errorFromResponse(resp).then(function (err) { throw err; });
              return resp.json();
            })
            .then(function (parsed) {
              var f = parsed.fields;
              if (f.title !== undefined) titleInput.value = f.title;
              if (f.type !== undefined) typeInput.value = f.type;
              if (f.description !== undefined) descriptionInput.value = f.description;
              if (f.due !== undefined) setDueFields(f.due);
              if (f.recur !== undefined) setRecurFields(f.recur);
              if (f.done !== undefined) setDoneField(f.done);
              if (f.visibility !== undefined) visibilityInput.checked = f.visibility === "public";
              if (f.tags !== undefined) tagsInput.value = f.tags.join(", ");
              refreshDoneField();
              editor.setMarkdown(parsed.body);
              setStatus("Loaded " + file.name + ".", "ok");
            })
            .catch(function (err) {
              setStatus("Failed to import " + file.name + ": " + err.message, "error");
            });
        };
        reader.onerror = function () {
          setStatus("Failed to read " + file.name + ".", "error");
        };
        reader.readAsText(file);
      }

      if (editor.getMarkdown().trim() !== "") {
        WikiDialog.confirm('Replace the current editor content with "' + file.name + '"?', {
          okLabel: "Replace",
        }).then(function (ok) {
          if (ok) applyFile();
        });
        return;
      }
      applyFile();
    });

    var deleteBtn = document.getElementById("doc-delete-btn");
    if (deleteBtn && window.WikiDocument) {
      window.WikiDocument.wireDeleteButton(deleteBtn);
    }
  }
})();
