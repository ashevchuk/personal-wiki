// Search page — q/tag/type filters, debounced live results. Used to be
// htmx wired to a server-rendered HTML fragment (GET /api/search); now
// that endpoint is JSON, so this file owns rendering entirely — htmx has
// nothing left to do here (its whole point was swapping in server HTML)
// and isn't loaded on this page.
window.WikiPages = window.WikiPages || {};

(function () {
  "use strict";

  var basePath = WikiCommon.basePath;
  var encodeVaultPath = WikiCommon.encodeVaultPath;
  var escapeHtml = WikiCommon.escapeHtml;
  var markSnippet = WikiCommon.markSnippet;

  // Checkbox-list dropdown, not a free-text <input name="tag">/
  // <input name="type"> — a free-text field would require the user to
  // already know exact tag/type spelling and type it by hand, with zero
  // discoverability of what actually exists in the vault. Options come
  // from /api/nav/tags and /api/nav/types (both already visibility-gated
  // server-side, same as the sidebar's tag cloud), so this can never
  // offer a choice that would silently 404/empty-result against content
  // the caller isn't allowed to see.
  //
  // Deliberately hand-rolled instead of a native <select multiple> —
  // the native widget's default rendering (a fixed-height listbox
  // needing Ctrl/Cmd-click to multi-pick) doesn't fit this app's
  // hover/keyboard-light UI at all and can't be restyled to match the
  // rest of the theme. A checkbox popover is the standard replacement.
  //
  // opts: [{value, count}], initialSelected: string[]. onChange(selected
  // string[]) fires on every checkbox toggle — no debounce here, unlike
  // the free-text `q` input, since a checkbox click is already a single
  // discrete action, not a keystroke stream.
  // Every createMultiSelect() instance's own menu, so opening one can
  // close the others -- otherwise each instance only knows to close
  // itself on an outside click, and since the toggle button's own click
  // handler calls stopPropagation() (so clicking a checkbox's label
  // doesn't also register as "outside"), clicking one dropdown's toggle
  // never reaches the other's close-on-outside-click listener at all.
  // Two menus open at once then don't even just visually overlap --
  // the covered one is still fully "open" underneath, catching nothing.
  var openDropdownMenus = [];

  function createMultiSelect(mount, label, opts, initialSelected, onChange) {
    var selected = {};
    initialSelected.forEach(function (v) {
      if (v) selected[v] = true;
    });

    var root = document.createElement("div");
    root.className = "ms-select";

    var toggle = document.createElement("button");
    toggle.type = "button";
    toggle.className = "ms-toggle";

    var menu = document.createElement("div");
    menu.className = "ms-menu";
    menu.hidden = true;

    function selectedList() {
      return Object.keys(selected).filter(function (k) {
        return selected[k];
      });
    }

    function updateToggleLabel() {
      var n = selectedList().length;
      toggle.textContent = label + (n > 0 ? " (" + n + ")" : "");
    }

    if (opts.length === 0) {
      var empty = document.createElement("p");
      empty.className = "ms-empty";
      empty.textContent = "None yet.";
      menu.appendChild(empty);
    }
    opts.forEach(function (opt) {
      var row = document.createElement("label");
      var cb = document.createElement("input");
      cb.type = "checkbox";
      cb.value = opt.value;
      cb.checked = !!selected[opt.value];
      cb.addEventListener("change", function () {
        if (cb.checked) selected[opt.value] = true;
        else delete selected[opt.value];
        updateToggleLabel();
        onChange(selectedList());
      });
      row.appendChild(cb);
      row.appendChild(document.createTextNode(" " + opt.value + " "));
      var count = document.createElement("span");
      count.className = "ms-count";
      count.textContent = "(" + opt.count + ")";
      row.appendChild(count);
      menu.appendChild(row);
    });

    openDropdownMenus.push(menu);
    toggle.addEventListener("click", function (evt) {
      evt.stopPropagation();
      if (menu.hidden) {
        openDropdownMenus.forEach(function (m) {
          if (m !== menu) m.hidden = true;
        });
      }
      menu.hidden = !menu.hidden;
    });
    menu.addEventListener("click", function (evt) {
      evt.stopPropagation(); // clicking a checkbox/label shouldn't close the menu
    });
    document.addEventListener("click", function () {
      menu.hidden = true;
    });
    document.addEventListener("keydown", function (evt) {
      if (evt.key === "Escape") menu.hidden = true;
    });

    updateToggleLabel();
    root.appendChild(toggle);
    root.appendChild(menu);
    mount.appendChild(root);
    return {
      setSelected: function (values) {
        selected = {};
        values.forEach(function (v) {
          selected[v] = true;
        });
        menu.querySelectorAll("input").forEach(function (cb) {
          cb.checked = !!selected[cb.value];
        });
        updateToggleLabel();
      },
    };
  }

  function renderResults(resultsEl, results) {
    if (results.length === 0) {
      resultsEl.innerHTML = '<p class="empty">No documents found.</p>';
      return;
    }
    var html = '<ul class="results">';
    results.forEach(function (item) {
      html +=
        '<li><a href="' +
        basePath() +
        "/d/" +
        encodeVaultPath(item.path) +
        '">' +
        escapeHtml(item.title || item.path) +
        "</a>";
      if (item.visibility !== "public") html += " <em>(private)</em>";
      html += '<p class="snippet">' + markSnippet(item.snippet, item.snippetIsHighlighted) + "</p>";
      if (item.tags && item.tags.length > 0) {
        html += '<p class="tags">';
        item.tags.forEach(function (t) {
          html += escapeHtml(t) + " ";
        });
        html += "</p>";
      }
      html += "</li>";
    });
    html += "</ul>";
    resultsEl.innerHTML = html;
  }

  // SearchRoutes.cpp's own page size (kPageSize) — kept in sync by hand,
  // same as every other server/client constant pair in this app (no
  // shared-config mechanism exists between the two).
  var PAGE_SIZE = 50;

  function renderPager(pagerEl, page, pageCount, onPage) {
    if (pageCount <= 1) {
      pagerEl.innerHTML = "";
      return;
    }
    pagerEl.innerHTML =
      '<button type="button" class="search-pager-prev"' +
      (page === 1 ? " disabled" : "") +
      ">Prev</button>" +
      '<span class="search-pager-status">' +
      page +
      " / " +
      pageCount +
      "</span>" +
      '<button type="button" class="search-pager-next"' +
      (page === pageCount ? " disabled" : "") +
      ">Next</button>";
    pagerEl.querySelector(".search-pager-prev").addEventListener("click", function () {
      onPage(page - 1);
    });
    pagerEl.querySelector(".search-pager-next").addEventListener("click", function () {
      onPage(page + 1);
    });
  }

  window.WikiPages.renderSearch = function (container) {
    document.getElementById("page-title").textContent = "Search — wiki";

    container.innerHTML =
      "<h1>Search</h1>" +
      '<form id="search-form" class="search-form" onsubmit="return false">' +
      '<input type="search" name="q" placeholder="Search documents..." autofocus>' +
      '<div id="tag-select-mount"></div>' +
      '<div id="type-select-mount"></div>' +
      "</form>" +
      '<div id="results">Loading&hellip;</div>' +
      '<div id="search-pager" class="search-pager"></div>';

    var form = document.getElementById("search-form");
    var resultsEl = document.getElementById("results");
    var pagerEl = document.getElementById("search-pager");
    var selectedTags, selectedTypes, page;
    var latestRequest = 0;

    // ?q=&tag=&type=&page=; tag and type are comma-separated, like the API's.
    // A missing or invalid page means the first one.
    function readLocation() {
      var params = new URLSearchParams(location.search);
      form.q.value = params.get("q") || "";
      selectedTags = (params.get("tag") || "").split(",").filter(Boolean);
      selectedTypes = (params.get("type") || "").split(",").filter(Boolean);
      var pageParam = params.get("page") || "";
      page = /^[1-9]\d{0,5}$/.test(pageParam) ? Number(pageParam) : 1;
    }

    function searchParams() {
      var q = new URLSearchParams();
      if (form.q.value) q.set("q", form.q.value);
      if (selectedTags.length > 0) q.set("tag", selectedTags.join(","));
      if (selectedTypes.length > 0) q.set("type", selectedTypes.join(","));
      return q;
    }

    // A new page gets its own history entry; typing and filters update the
    // current one, or Back would step through every keystroke.
    function writeLocation(method) {
      var q = searchParams();
      if (page > 1) q.set("page", String(page));
      // location.pathname: a bare "?..." would resolve against <base>.
      history[method](null, "", location.pathname + (q.toString() ? "?" + q : ""));
    }

    function goToPage(nextPage) {
      // A double click, before the first click's results replaced the pager.
      if (nextPage === page) return;
      page = nextPage;
      writeLocation("pushState");
      runSearch().then(function (shown) {
        if (shown) container.querySelector("h1").scrollIntoView();
      });
    }

    // Resolves to whether this search's results were shown: a newer search
    // may have started in the meantime.
    function runSearch() {
      var request = ++latestRequest;
      var q = searchParams();
      if (page > 1) q.set("offset", String((page - 1) * PAGE_SIZE));
      return fetch(basePath() + "/api/search?" + q.toString(), { credentials: "same-origin" })
        .then(function (r) {
          if (!r.ok) throw new Error("HTTP " + r.status);
          return r.json();
        })
        .then(function (data) {
          if (request !== latestRequest) return false;
          var pageCount = Math.max(1, Math.ceil(data.total / PAGE_SIZE));
          if (page > pageCount) {
            page = pageCount;
            writeLocation("replaceState");
            return runSearch();
          }
          renderResults(resultsEl, data.results);
          renderPager(pagerEl, page, pageCount, goToPage);
          return true;
        })
        .catch(function () {
          if (request !== latestRequest) return false;
          resultsEl.textContent = "Search failed.";
          pagerEl.innerHTML = "";
          return false;
        });
    }

    // The old page number means nothing for different results.
    function newSearch() {
      page = 1;
      writeLocation("replaceState");
      runSearch();
    }

    var debounceTimer = null;
    function debouncedSearch() {
      if (debounceTimer) clearTimeout(debounceTimer);
      debounceTimer = setTimeout(newSearch, 300);
    }
    form.q.addEventListener("input", debouncedSearch);

    var tagSelect, typeSelect;

    // Both option lists are visibility-gated server-side the same way the
    // sidebar's tag cloud is (see NavRoutes.cpp) — an anonymous caller
    // never even sees a private-only tag/type as a choice here, so there's
    // no separate client-side filtering to get wrong.
    Promise.all([
      fetch(basePath() + "/api/nav/tags", { credentials: "same-origin" }).then(function (r) {
        return r.json();
      }),
      fetch(basePath() + "/api/nav/types", { credentials: "same-origin" }).then(function (r) {
        return r.json();
      }),
    ])
      .then(function (results) {
        var tagOpts = results[0].map(function (t) {
          return { value: t.tag, count: t.count };
        });
        var typeOpts = results[1].map(function (t) {
          return { value: t.type, count: t.count };
        });
        tagSelect = createMultiSelect(
          document.getElementById("tag-select-mount"),
          "Tags",
          tagOpts,
          selectedTags,
          function (sel) {
            selectedTags = sel;
            newSearch();
          }
        );
        typeSelect = createMultiSelect(
          document.getElementById("type-select-mount"),
          "Type",
          typeOpts,
          selectedTypes,
          function (sel) {
            selectedTypes = sel;
            newSearch();
          }
        );
      })
      .catch(function () {
        // Filter options failed to load — search by text alone still
        // works fine without them, so this is degraded, not broken.
      });

    window.addEventListener("popstate", function () {
      clearTimeout(debounceTimer);
      readLocation();
      if (tagSelect) {
        tagSelect.setSelected(selectedTags);
        typeSelect.setSelected(selectedTypes);
      }
      runSearch();
    });

    readLocation();
    runSearch();
  };
})();
