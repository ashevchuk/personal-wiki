// Calendar page — GET /api/calendar?start=&end= (CalendarQueries.cpp),
// rendered as month/week/day views. Recurring events are already expanded
// into concrete per-day occurrences server-side; this file only groups
// what it's given by date and draws cells, same "server decides what's
// visible, client just renders it" split as query-block.js.
window.WikiPages = window.WikiPages || {};

(function () {
  "use strict";

  var basePath = WikiCommon.basePath;
  var escapeHtml = WikiCommon.escapeHtml;
  var encodeVaultPath = WikiCommon.encodeVaultPath;

  var MONTH_NAMES = [
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December",
  ];
  // Monday-first weeks throughout this file.
  var DAY_NAMES = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"];
  var DAY_NAMES_LONG = [
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday",
  ];

  var MONTH_GRID_DAYS = 42;

  function pad2(n) {
    return n < 10 ? "0" + n : String(n);
  }

  function isoDate(y, mZeroBased, d) {
    return y + "-" + pad2(mZeroBased + 1) + "-" + pad2(d);
  }

  function dateFromIso(iso) {
    var parts = iso.split("-");
    return new Date(Number(parts[0]), Number(parts[1]) - 1, Number(parts[2]));
  }

  function isoFromDate(d) {
    return isoDate(d.getFullYear(), d.getMonth(), d.getDate());
  }

  function addDays(d, n) {
    var copy = new Date(d.getFullYear(), d.getMonth(), d.getDate());
    copy.setDate(copy.getDate() + n);
    return copy;
  }

  // Monday=0 .. Sunday=6, from JS's native Sunday=0 .. Saturday=6.
  function mondayFirstWeekday(d) {
    return (d.getDay() + 6) % 7;
  }

  // The Monday on or before `d`.
  function startOfWeek(d) {
    return addDays(d, -mondayFirstWeekday(d));
  }

  // The Monday the month view's grid starts on, often in the previous month.
  function monthGridStart(anchor) {
    return startOfWeek(new Date(anchor.getFullYear(), anchor.getMonth(), 1));
  }

  function todayIso() {
    return isoFromDate(new Date());
  }

  function longDayLabel(d) {
    return DAY_NAMES_LONG[mondayFirstWeekday(d)] + ", " + isoFromDate(d);
  }

  // "Dec 1" on the first of a month, a bare number on every other day.
  function shortDayLabel(d) {
    var day = d.getDate();
    return day === 1 ? MONTH_NAMES[d.getMonth()].slice(0, 3) + " 1" : String(day);
  }

  // All-day events (time === "") sort first -- an empty string compares
  // less than any "HH:MM" one -- then ascending by time.
  function eventsFor(eventsByDate, iso) {
    var events = (eventsByDate[iso] || []).slice();
    events.sort(function (a, b) {
      return (a.time || "").localeCompare(b.time || "");
    });
    return events;
  }

  function eventLabel(ev) {
    return ev.time ? ev.time + " " + ev.title : ev.title;
  }

  function renderEventLinks(events) {
    var html = "";
    for (var i = 0; i < events.length; i++) {
      var ev = events[i];
      var label = eventLabel(ev);
      // Task occurrences carry a status from the server (CalendarQueries);
      // events never do.
      var statusClass = ev.kind === "task" && ev.status ? " task-" + ev.status : "";
      html +=
        '<a class="calendar-event' + statusClass + '" href="' +
        basePath() +
        "/d/" +
        encodeVaultPath(ev.path) +
        '" title="' +
        escapeHtml(label) +
        '">' +
        escapeHtml(label) +
        "</a>";
    }
    return html;
  }

  function renderDayCell(day, eventsByDate, extraClass) {
    var date = isoFromDate(day);
    return (
      '<div class="calendar-cell' +
      extraClass +
      (date === todayIso() ? " calendar-cell-today" : "") +
      '"><button type="button" class="calendar-day-num" data-date="' +
      date +
      '" aria-label="' +
      longDayLabel(day) +
      '">' +
      shortDayLabel(day) +
      "</button>" +
      renderEventLinks(eventsFor(eventsByDate, date)) +
      "</div>"
    );
  }

  // Always 6 full weeks (42 cells) -- a 4-week February next to a
  // 6-week October otherwise resizes this whole page by two row-heights
  // on every Prev/Next click (same fixed-height fix as the Due-date
  // picker's own calendar widget in date-time-picker.js).
  // Leading/trailing cells belong to the adjacent months: dimmed, but
  // with their events like any other day.
  function renderMonthGrid(anchor, eventsByDate) {
    var gridStart = monthGridStart(anchor);

    var html = '<div class="calendar-grid">';
    for (var i = 0; i < DAY_NAMES.length; i++) {
      html += '<div class="calendar-weekday">' + DAY_NAMES[i] + "</div>";
    }
    for (var d = 0; d < MONTH_GRID_DAYS; d++) {
      var day = addDays(gridStart, d);
      var inMonth = day.getMonth() === anchor.getMonth();
      html += renderDayCell(day, eventsByDate, inMonth ? "" : " calendar-cell-pad");
    }
    html += "</div>";
    return html;
  }

  function renderWeekGrid(anchor, eventsByDate) {
    var monday = startOfWeek(anchor);

    var html = '<div class="calendar-grid calendar-grid-week">';
    for (var i = 0; i < DAY_NAMES.length; i++) {
      html += '<div class="calendar-weekday">' + DAY_NAMES[i] + "</div>";
    }
    for (var d = 0; d < 7; d++) {
      html += renderDayCell(addDays(monday, d), eventsByDate, "");
    }
    html += "</div>";
    return html;
  }

  // An hour-by-hour day planner (00:00-23:00), the way any real calendar
  // app's day view works -- a flat list loses exactly the thing a day
  // view is for: seeing at a glance where the gaps are. All-day events
  // (no due TIME, just a date) get their own section above the grid
  // instead of a fake "00:00" slot -- they aren't scheduled at any
  // particular hour, placing them in the grid would be a made-up fact.
  function renderDayView(anchor, eventsByDate) {
    var date = isoFromDate(anchor);
    var events = eventsFor(eventsByDate, date);

    var allDay = [];
    var byHour = {};
    for (var i = 0; i < events.length; i++) {
      var ev = events[i];
      if (!ev.time) {
        allDay.push(ev);
        continue;
      }
      var hour = Number(ev.time.slice(0, 2));
      if (!byHour[hour]) byHour[hour] = [];
      byHour[hour].push(ev);
    }

    var html = '<div class="calendar-day-view">';
    if (allDay.length > 0) {
      html +=
        '<div class="calendar-allday"><div class="calendar-allday-label">All day</div>' +
        renderEventLinks(allDay) +
        "</div>";
    }
    html += '<div class="calendar-hour-grid">';
    for (var h = 0; h < 24; h++) {
      html +=
        '<div class="calendar-hour-row">' +
        '<div class="calendar-hour-label">' +
        pad2(h) +
        ":00</div>" +
        '<div class="calendar-hour-events">' +
        renderEventLinks(byHour[h] || []) +
        "</div>" +
        "</div>";
    }
    html += "</div></div>";
    return html;
  }

  // Returns { start, end (ISO, inclusive), label } for the current
  // view mode/anchor -- the only three things load() needs to fetch and
  // caption the right range.
  function computeRange(viewMode, anchor) {
    if (viewMode === "day") {
      var iso = isoFromDate(anchor);
      return { start: iso, end: iso, label: longDayLabel(anchor) };
    }
    if (viewMode === "week") {
      var monday = startOfWeek(anchor);
      var sunday = addDays(monday, 6);
      return {
        start: isoFromDate(monday),
        end: isoFromDate(sunday),
        label: isoFromDate(monday) + " – " + isoFromDate(sunday),
      };
    }
    // month
    var gridStart = monthGridStart(anchor);
    return {
      start: isoFromDate(gridStart),
      end: isoFromDate(addDays(gridStart, MONTH_GRID_DAYS - 1)),
      label: MONTH_NAMES[anchor.getMonth()] + " " + anchor.getFullYear(),
    };
  }

  window.WikiPages.renderCalendar = function (container, session) {
    document.getElementById("page-title").textContent = "Calendar — wiki";

    // Same gate every admin-only page module uses (see account.js) — a
    // direct hit on /calendar while logged out bounces to /login rather
    // than rendering a toolbar whose first fetch would just 401.
    // GET /api/calendar itself also hard-gates this server-side
    // (CalendarRoutes.cpp) — this is belt-and-suspenders for a page
    // that would otherwise flash empty before that fetch even returns.
    if (!session.authenticated) {
      window.location.href = basePath() + "/login";
      return;
    }

    var anchor;
    var viewMode; // "month" | "week" | "day"

    container.classList.add("content--calendar");
    container.innerHTML =
      "<h1>Calendar</h1>" +
      '<div class="calendar-toolbar">' +
      '<button type="button" id="cal-prev" class="btn">&lsaquo; Prev</button>' +
      '<span id="cal-label" class="calendar-label"></span>' +
      '<button type="button" id="cal-next" class="btn">Next &rsaquo;</button>' +
      '<button type="button" id="cal-today" class="btn">Today</button>' +
      '<span class="calendar-view-toggle">' +
      '<button type="button" id="cal-view-month" class="btn">Month</button>' +
      '<button type="button" id="cal-view-week" class="btn">Week</button>' +
      '<button type="button" id="cal-view-day" class="btn">Day</button>' +
      "</span>" +
      "</div>" +
      '<div id="cal-overdue" class="calendar-overdue" hidden></div>' +
      '<div id="cal-body"><p>Loading…</p></div>';

    var label = document.getElementById("cal-label");
    var body = document.getElementById("cal-body");

    // Overdue tasks can lie before any window this page shows, so they
    // come from the `tasks: overdue` query, not from the calendar fetch.
    function loadOverdue() {
      var overdue = document.getElementById("cal-overdue");
      var query = "tasks: overdue\nlimit: 100";
      fetch(basePath() + "/api/query?q=" + encodeURIComponent(query), {
        credentials: "same-origin",
      })
        .then(function (resp) {
          if (!resp.ok) throw new Error("HTTP " + resp.status);
          return resp.json();
        })
        .then(function (data) {
          var rows = data.rows || [];
          if (rows.length === 0) {
            overdue.hidden = true;
            return;
          }
          var html = '<div class="calendar-overdue-label">Overdue</div><ul>';
          for (var i = 0; i < rows.length; i++) {
            var row = rows[i];
            var since = "since " + row.due + (row.missed > 1 ? ", " + row.missed + " missed" : "");
            html +=
              '<li><a href="' +
              basePath() +
              "/d/" +
              encodeVaultPath(row.path) +
              '">' +
              escapeHtml(row.title || row.path) +
              "</a> <span class=\"task-status task-status-overdue\">" +
              escapeHtml(since) +
              "</span></li>";
          }
          overdue.innerHTML = html + "</ul>";
          overdue.hidden = false;
        })
        .catch(function (err) {
          overdue.innerHTML =
            '<p class="calendar-error">Failed to load overdue tasks: ' +
            escapeHtml(err.message) +
            "</p>";
          overdue.hidden = false;
        });
    }
    loadOverdue();

    // Month/Year dropdowns instead of a plain text label -- only in
    // Month view, where "jump to a specific month" is one change event
    // instead of many Prev/Next clicks; Week/Day keep the plain label
    // (their own range text, e.g. a date span or a weekday+date, isn't
    // a single month to pick from a dropdown). Year range is just
    // "today ± 10" plus the current anchor's own year if it's ever
    // navigated outside that window (Today always re-centers it).
    function renderMonthLabel() {
      var curYear = anchor.getFullYear();
      var curMonth = anchor.getMonth();
      var monthOptions = MONTH_NAMES.map(function (name, m) {
        return { value: m, label: name };
      });
      var todayYear = new Date().getFullYear();
      var minYear = Math.min(todayYear - 10, curYear);
      var maxYear = Math.max(todayYear + 10, curYear);
      var yearOptions = [];
      for (var y = minYear; y <= maxYear; y++) {
        yearOptions.push({ value: y, label: String(y) });
      }
      function jump(nextMonth, nextYear) {
        navigate(viewMode, new Date(nextYear, nextMonth, 1));
      }
      var monthDd = WikiDropdown.create({
        options: monthOptions,
        value: curMonth,
        ariaLabel: "Month",
        triggerClass: "calendar-label-select",
        onChange: function (v) {
          jump(Number(v), Number(yearDd.getValue()));
        },
      });
      var yearDd = WikiDropdown.create({
        options: yearOptions,
        value: curYear,
        ariaLabel: "Year",
        triggerClass: "calendar-label-select",
        onChange: function (v) {
          jump(Number(monthDd.getValue()), Number(v));
        },
      });
      label.innerHTML = "";
      label.appendChild(monthDd.element);
      label.appendChild(yearDd.element);
    }
    // Week/Day views get the same kind of jump control as Month, just a
    // full day-grid popup instead of two dropdowns -- "pick a month"
    // doesn't apply when the range itself is a week or a single day, but
    // "jump to any date" still beats clicking Prev/Next dozens of times.
    // Reuses WikiDateTimePicker's own calendar widget (date-time-picker.js)
    // rather than a second implementation of the same 42-cell month grid.
    function renderJumpLabel() {
      var range = computeRange(viewMode, anchor);
      var trigger = document.createElement("button");
      trigger.type = "button";
      trigger.className = "calendar-label-select calendar-jump-trigger";
      trigger.textContent = range.label;

      var popup = document.createElement("div");
      popup.className = "calendar-jump-popup";
      popup.hidden = true;

      var widget = WikiDateTimePicker.createCalendarWidget({
        initialIso: isoFromDate(anchor),
        onSelect: function (iso) {
          closePopup();
          navigate(viewMode, dateFromIso(iso));
        },
      });
      popup.appendChild(widget.element);

      // Listens on document only while open, like WikiDropdown.
      function closePopup() {
        document.removeEventListener("click", closePopup);
        popup.hidden = true;
      }
      popup.addEventListener("click", function (ev) {
        ev.stopPropagation();
      });

      trigger.addEventListener("click", function (ev) {
        ev.stopPropagation();
        if (!popup.hidden) {
          closePopup();
          return;
        }
        var rect = trigger.getBoundingClientRect();
        popup.style.top = rect.bottom + 4 + "px";
        popup.style.left = rect.left + "px";
        popup.hidden = false;
        document.addEventListener("click", closePopup);
      });

      label.innerHTML = "";
      label.appendChild(trigger);
      label.appendChild(popup);
    }
    var viewButtons = {
      month: document.getElementById("cal-view-month"),
      week: document.getElementById("cal-view-week"),
      day: document.getElementById("cal-view-day"),
    };

    function updateViewButtons() {
      Object.keys(viewButtons).forEach(function (mode) {
        viewButtons[mode].setAttribute("aria-pressed", mode === viewMode ? "true" : "false");
      });
    }

    function scrollToCurrentHour() {
      var rows = body.querySelectorAll(".calendar-hour-row");
      rows[new Date().getHours()].scrollIntoView({ block: "center" });
    }

    // Responses can arrive out of order; only the latest request may render.
    var latestRequest = 0;

    function load() {
      var request = ++latestRequest;
      updateViewButtons();
      var range = computeRange(viewMode, anchor);
      if (viewMode === "month") {
        renderMonthLabel();
      } else {
        renderJumpLabel();
      }
      fetch(
        basePath() + "/api/calendar?start=" + range.start + "&end=" + range.end,
        { credentials: "same-origin" }
      )
        .then(function (resp) {
          if (!resp.ok) throw new Error("HTTP " + resp.status);
          return resp.json();
        })
        .then(function (data) {
          if (request !== latestRequest) return;
          var byDate = {};
          var events = data.events || [];
          for (var i = 0; i < events.length; i++) {
            var ev = events[i];
            if (!byDate[ev.date]) byDate[ev.date] = [];
            byDate[ev.date].push(ev);
          }
          if (viewMode === "day") {
            body.innerHTML = renderDayView(anchor, byDate);
            if (range.start === todayIso()) scrollToCurrentHour();
          } else if (viewMode === "week") {
            body.innerHTML = renderWeekGrid(anchor, byDate);
          } else {
            body.innerHTML = renderMonthGrid(anchor, byDate);
          }
        })
        .catch(function (err) {
          if (request !== latestRequest) return;
          body.innerHTML =
            '<p class="calendar-error">Failed to load calendar: ' +
            escapeHtml(err.message) +
            "</p>";
        });
    }

    // ?view=&date=; a missing or invalid value means month / today.
    function readLocation() {
      var params = new URLSearchParams(location.search);
      var view = params.get("view");
      var iso = params.get("date") || "";
      var date = dateFromIso(iso);
      viewMode = viewButtons.hasOwnProperty(view) ? view : "month";
      anchor = isoFromDate(date) === iso ? date : new Date();
    }

    function navigate(nextView, nextAnchor) {
      var changed = nextView !== viewMode || isoFromDate(nextAnchor) !== isoFromDate(anchor);
      viewMode = nextView;
      anchor = nextAnchor;
      if (changed) {
        // location.pathname: a bare "?..." would resolve against <base>.
        history.pushState(
          null,
          "",
          location.pathname + "?view=" + viewMode + "&date=" + isoFromDate(anchor)
        );
      }
      load();
    }

    function step(direction) {
      if (viewMode === "day") {
        navigate(viewMode, addDays(anchor, direction));
      } else if (viewMode === "week") {
        navigate(viewMode, addDays(anchor, direction * 7));
      } else {
        navigate(viewMode, new Date(anchor.getFullYear(), anchor.getMonth() + direction, 1));
      }
    }

    document.getElementById("cal-prev").addEventListener("click", function () {
      step(-1);
    });
    document.getElementById("cal-next").addEventListener("click", function () {
      step(1);
    });
    document.getElementById("cal-today").addEventListener("click", function () {
      navigate(viewMode, new Date());
    });
    body.addEventListener("click", function (ev) {
      var dayNum = ev.target.closest(".calendar-day-num");
      if (!dayNum) return;
      navigate("day", dateFromIso(dayNum.dataset.date));
      // The re-render removes the clicked button, which would drop
      // keyboard focus back to the top of the page.
      label.querySelector(".calendar-jump-trigger").focus();
    });
    Object.keys(viewButtons).forEach(function (mode) {
      viewButtons[mode].addEventListener("click", function () {
        navigate(mode, anchor);
      });
    });
    window.addEventListener("popstate", function () {
      readLocation();
      load();
    });

    readLocation();
    load();
  };
})();
