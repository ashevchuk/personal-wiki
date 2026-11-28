#pragma once

#include "index/Database.h"

#include <optional>
#include <string>
#include <vector>

namespace wikicore::index {

struct CalendarEvent {
  std::string path;
  std::string title;
  std::string visibility;
  std::string date;  // ISO8601 YYYY-MM-DD -- the concrete occurrence date,
                      // not necessarily the document's own `due` (a
                      // recurring series' Nth occurrence lands here)
  std::string time;  // "HH:MM" (24h), or "" for an all-day event. Carried
                      // through unchanged across every occurrence of a
                      // recurring series -- only the date part moves.
  std::string kind;    // "task" for a `type: task` document, else "event"
  std::string status;  // toString(TaskStatus) for a task, "" for an event
};

// The `type` value that makes a dated document a task (it can be done or
// overdue) instead of an event (it never is).
inline constexpr const char* kTaskType = "task";

enum class TaskStatus { kOpen, kDone, kOverdue };

// "open" | "done" | "overdue".
std::string toString(TaskStatus status);

// Where a task stands as of `today`. `due`/`recur`/`done` are the raw
// front-matter strings, `today` is YYYY-MM-DD. `done` counts only when its
// date part is a valid YYYY-MM-DD; anything else reads as empty, so a typo
// leaves a task visible instead of hiding it. A one-off task is done when
// `done` is set. A recurring task's `done` means "closed through this
// date, inclusive"; the task is done only once its series is exhausted.
// A `recur` that does not parse makes the task a one-off, as on the
// calendar.
struct TaskState {
  TaskStatus status = TaskStatus::kOpen;
  // Earliest occurrence that is not done (YYYY-MM-DD), or "" when there is
  // none: the task is done, or has no valid `due`.
  std::string nextOpenDate;
  // Not-done occurrences dated before `today` (0 or 1 for a one-off).
  int missed = 0;
  // A valid `due` plus a `recur` that parses.
  bool recurring = false;
};

TaskState taskState(const std::string& due, const std::string& recur, const std::string& done,
                    const std::string& today);

// The server's local date, YYYY-MM-DD.
std::string localTodayIso();

// True for a valid calendar date in strict YYYY-MM-DD form.
bool isIsoDate(const std::string& s);

// One line, e.g. "overdue since 2026-10-05 (2 missed)", "open, next due
// 2026-12-05", "open (no due date)", "done".
std::string describeTaskState(const TaskState& state);

// "Due:", "Repeats:" and "Done:" lines for whichever are set, plus a
// "Status:" line when `type` is a task; "" when there is nothing to say.
// Each line ends in '\n'. For model-facing get_document output.
std::string scheduleSummary(const std::string& type, const std::string& due,
                            const std::string& recur, const std::string& done,
                            const std::string& today);

// Recurrence rule grammar, same whitelisted-DSL-not-raw-anything
// discipline as QueryBlocks' own `key: value` grammar -- one bare
// frequency token, then optional ';'-separated 'key=value' modifiers:
//
//   daily | weekly | monthly | yearly
//   ;interval=N      -- every N periods instead of every 1 (default 1)
//   ;until=YYYY-MM-DD -- stop generating occurrences after this date
//   ;count=N          -- stop after N occurrences
//
// `until` and `count` may both be given -- whichever bound is hit FIRST
// stops expansion (an AND, not an error to combine); omitting both means
// "no end", bounded in practice by whatever date range the caller asked
// for. Meaningless without `due` set on the same document (the anchor
// date for the series) -- see FrontMatter.h's own comment. A `recur`
// string that doesn't start with one of the four frequency words is
// simply treated as "not recurring" (parseRecurrenceRule returns
// nullopt) -- same fail-safe-skip-rather-than-throw precedent as a
// malformed `due`, not QueryBlocks' own hard-parse-error discipline:
// this is scanning the VAULT'S OWN STORED DATA across many documents at
// once, where one bad row must never take the whole calendar down with
// it, not validating a single admin-typed query block.
struct RecurrenceRule {
  enum class Frequency { kDaily, kWeekly, kMonthly, kYearly };
  Frequency frequency = Frequency::kDaily;
  int interval = 1;
  std::string until;  // ISO8601 date, or "" for no bound
  int count = 0;       // 0 means no bound
};

// Returns nullopt for an empty or unrecognized string -- see the grammar
// comment above.
std::optional<RecurrenceRule> parseRecurrenceRule(const std::string& recur);

// Read-only, visibility-gated (same fail-safe-private direction as
// NavQueries) calendar backend: every document carrying a `due` date,
// recurring series expanded into concrete occurrences, restricted to
// [startDate, endDate] inclusive (both ISO8601 YYYY-MM-DD). `folder`
// non-empty scopes to a path prefix, same convention as QueryBlocks'
// own `folder:` -- this plus `tag` are how "multiple calendars" works in
// this app: there's no separate calendar entity, just this same filter
// applied to a different tag/folder (see docs/calendar.md).
class CalendarQueries {
 public:
  explicit CalendarQueries(Database& db) : db_(db) {}

  // `today` (YYYY-MM-DD) decides open vs overdue for task occurrences;
  // empty means localTodayIso().
  std::vector<CalendarEvent> eventsBetween(const std::string& startDate,
                                            const std::string& endDate,
                                            bool includePrivate,
                                            const std::string& folder = "",
                                            const std::vector<std::string>& tags = {},
                                            const std::string& today = "") const;

 private:
  Database& db_;
};

}  // namespace wikicore::index
