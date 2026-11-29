# Tasks

A task is a document with `type: task`. Unlike an event (any other document
with a `due` date), a task can be **open**, **overdue** or **done**. Tasks
show up on the calendar, in `tasks:` query blocks and over MCP, all computed
by the same engine, so every place agrees on what is overdue.

There is no separate task store: a task is an ordinary markdown file with a
few front-matter fields. It can hold notes, links and attachments like any
other document, and project documents link to it with `[[...]]` like any
other document.

## Creating a task

In the web UI: **New document** (the `+` in the sidebar), set **Type** to
`task`, and pick a date under **Calendar event** (date, optional time,
optional repeat). A task without a date is fine too — it is open until done
and never overdue.

The same task as front matter, for hand-editing or a file dropped into the
vault:

```yaml
---
title: Pay internet
type: task
visibility: private
due: 2026-12-05
recur: monthly
---
```

| Field | Meaning |
|---|---|
| `type: task` | Makes the document a task. Without it, a dated document is an event and is never overdue. |
| `due` | `YYYY-MM-DD`, or `YYYY-MM-DDTHH:MM` for a set time. Optional. |
| `recur` | Repeat rule: `daily`, `weekly`, `monthly` or `yearly`, optionally with `;interval=N`, `;until=YYYY-MM-DD`, `;count=N` (see [`calendar.md`](calendar.md#recurrence-rules)). |
| `done` | Completion. Normally set by the Done button, not by hand — see below. |

## Statuses

| Status | One-off task | Recurring task |
|---|---|---|
| **open** | no `done`, and `due` is today or later (or there is no `due`) | the earliest occurrence not yet closed is today or later |
| **overdue** | no `done`, and `due` is in the past | the earliest occurrence not yet closed is in the past |
| **done** | `done` is set | the series has ended (`count`/`until`) and every occurrence is closed |

"Today" is the server's local date (UTC in Docker unless the host's time
zone is mounted, see [`docker.md`](docker.md#time-zone)). A task becomes overdue the day after its
date, not at its time: a task due today at 10:00 is still open at 15:00.

### What `done` means

- **One-off task:** the date it was done. `done: 2026-12-04` closes the task.
- **Recurring task:** the date the task is closed *through*, inclusive. Each
  occurrence on or before that date is done; later ones are not.

Example, on 2026-11-29:

```yaml
due: 2026-01-05
recur: monthly
done: 2026-09-05
```

January through September are done. October 5 and November 5 have passed
without being closed, so the task is **overdue since 2026-10-05, 2 missed**.
December 5 is next. Closing one occurrence moves `done` to 2026-10-05, then
to 2026-11-05, and the task is open again until December 5 passes. A missed
month never disappears on its own — it stays overdue until it is closed.

Only a valid date counts as `done` (a time part is ignored). Anything else,
such as `done: yes`, reads as empty, so a typo leaves the task visible
instead of hiding it.

## Marking a task done

- **Done button** on the task's page (signed in). On a recurring task it
  names the occurrence it closes, e.g. **Done for 2026-10-05**, and closes
  exactly that one. Clicking it twice, or clicking it in a tab opened before
  someone else already closed that month, does not close the next month too.
- **Done on** field in the editor, shown only when Type is `task`. Set any
  date by hand there, e.g. to close several missed months at once on a
  recurring task.
- **Reopening:** clear **Done on** and save. For a recurring task, set it to
  an earlier date instead to reopen just the later occurrences.

## Seeing what is planned and what is overdue

**Calendar** (`/calendar`): task chips are styled by status — overdue ones
highlighted, done ones struck through. An **Overdue** list above the grid
gathers every overdue task, however far back its date is, so nothing hides
in a month you aren't looking at.

**Query blocks** give automatic lists, always sorted: overdue first, then
open by date (undated last), then done, most recently closed first.

An "everything overdue" list on a dashboard page:

````
```query
tasks: overdue
```
````

A project page listing its own tasks — keep them in the project's folder, or
give them a tag:

````
```query
tasks: open
folder: projects/earth-meter/
```
````

````
```query
tasks: all
tag: bills
columns: title, due, status
```
````

`tasks:` takes `open` (includes overdue), `overdue`, `done` or `all`; see
[`query-blocks.md`](query-blocks.md#tasks-with-tasks) for the rest of the
grammar. Linking tasks from the project document with `[[...]]` as well puts
them in the project's backlinks and graph.

**Several task lists** are tags or folders, the same way
[multiple calendars](calendar.md#multiple-calendars) are: `tag: work` and
`tag: home`, or `tasks/work/` and `tasks/home/`.

## Tasks from an AI assistant (MCP)

With MCP write access on (see [`mcp.md`](mcp.md)), an assistant such as
Claude can manage tasks directly. Things to ask, and what it does:

| You say | It calls |
|---|---|
| "Remind me to pay the internet bill on the 5th of every month" | `create_document` with `type: task`, `due`, `recur: monthly` |
| "What's overdue?" | `run_query` with `tasks: overdue` |
| "What do I have this week?" | `get_calendar_events` for the week (each row has `kind` and `status`) |
| "I paid the internet" | `complete_task` — closes the earliest open month |
| "I paid October and November" | `complete_task` with `occurrence: 2026-11-05` |
| "Reopen that task" | `update_document` with `done: ""` |

`get_document` shows a task's `Due`, `Repeats`, `Done` and `Status` lines, so
the assistant can read where a task stands before acting on it.

The remote agent endpoint (`POST /mcp/agent`) can
create dated and recurring tasks and complete them from a free-text request.
It completes at most one task per request and then stops, so a single "paid
the internet" never closes two months.

## HTTP API

For scripts. All writes need an admin session and the CSRF token, like every
other write route.

| Request | Effect |
|---|---|
| `POST /api/documents/{path}/complete` | Marks the task done: a one-off gets today's date, a recurring task closes its earliest open occurrence. Responds `{"path", "done"}`. A non-task document is a `400`. |
| `POST /api/documents/{path}/complete` with `{"occurrence": "YYYY-MM-DD"}` | A recurring task is closed through that date; a one-off gets that date. `done` never moves backwards. |
| `GET /api/documents/{path}` | For a task, includes `task`: `status`, `nextOpenDate`, `missed`, `recurring`, `summary`. |
| `GET /api/calendar?start=…&end=…` | Each event has `kind` (`task`/`event`) and `status`. |
| `GET /api/query?q=tasks: overdue` | The `tasks:` list as JSON rows with `due`, `status`, `missed`. |

## Visibility

Tasks follow the usual rules: a private task never appears to an anonymous
visitor in a page, a query block or search, and the calendar is admin-only
altogether (see [`calendar.md`](calendar.md#visibility)).

## Checkboxes

GFM checkboxes (`- [ ] buy milk`) inside a document are a separate, lighter
mechanism: `todos: open` lists them, but they have no date and do not appear
on the calendar. For something with a deadline or a repeat, make it a task.
