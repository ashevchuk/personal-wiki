#include "index/CalendarQueries.h"
#include "index/Database.h"
#include "index/IndexUpdater.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
using namespace wikicore::index;

namespace {

class TempDb {
 public:
  TempDb()
      : path_(fs::temp_directory_path() /
              fs::path("wiki-calendar-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)) +
                        ".db")) {
    fs::remove(path_);
  }
  ~TempDb() { fs::remove(path_); }
  TempDb(const TempDb&) = delete;
  TempDb& operator=(const TempDb&) = delete;
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

DocumentIndexEntry makeEntry(std::string path, std::string visibility, std::string dueAt,
                              std::string recur = "") {
  DocumentIndexEntry e;
  e.uuid = path;
  e.title = path;
  e.path = std::move(path);
  e.visibility = std::move(visibility);
  e.createdAt = e.updatedAt = "2026-01-01T00:00:00Z";
  e.dueAt = std::move(dueAt);
  e.recur = std::move(recur);
  return e;
}

bool hasDate(const std::vector<CalendarEvent>& events, const std::string& path,
             const std::string& date) {
  return std::any_of(events.begin(), events.end(), [&](const CalendarEvent& e) {
    return e.path == path && e.date == date;
  });
}

bool hasDateTime(const std::vector<CalendarEvent>& events, const std::string& path,
                  const std::string& date, const std::string& time) {
  return std::any_of(events.begin(), events.end(), [&](const CalendarEvent& e) {
    return e.path == path && e.date == date && e.time == time;
  });
}

}  // namespace

// --- parseRecurrenceRule (pure logic, no DB) --------------------------

TEST_CASE("parseRecurrenceRule accepts the four bare frequencies", "[CalendarQueries]") {
  REQUIRE(parseRecurrenceRule("daily")->frequency == RecurrenceRule::Frequency::kDaily);
  REQUIRE(parseRecurrenceRule("weekly")->frequency == RecurrenceRule::Frequency::kWeekly);
  REQUIRE(parseRecurrenceRule("monthly")->frequency == RecurrenceRule::Frequency::kMonthly);
  REQUIRE(parseRecurrenceRule("yearly")->frequency == RecurrenceRule::Frequency::kYearly);
}

TEST_CASE("parseRecurrenceRule rejects empty or unrecognized text", "[CalendarQueries]") {
  REQUIRE_FALSE(parseRecurrenceRule("").has_value());
  REQUIRE_FALSE(parseRecurrenceRule("fortnightly").has_value());
  REQUIRE_FALSE(parseRecurrenceRule("every tuesday").has_value());
}

TEST_CASE("parseRecurrenceRule reads interval/until/count modifiers", "[CalendarQueries]") {
  const auto rule = parseRecurrenceRule("weekly;interval=2;until=2027-01-01;count=5");
  REQUIRE(rule);
  REQUIRE(rule->frequency == RecurrenceRule::Frequency::kWeekly);
  REQUIRE(rule->interval == 2);
  REQUIRE(rule->until == "2027-01-01");
  REQUIRE(rule->count == 5);
}

TEST_CASE("parseRecurrenceRule ignores a malformed modifier instead of failing the "
          "whole rule",
          "[CalendarQueries]") {
  const auto rule = parseRecurrenceRule("daily;bogus;interval=3");
  REQUIRE(rule);
  REQUIRE(rule->interval == 3);
}

TEST_CASE("parseRecurrenceRule defaults interval to 1 and leaves until/count unbounded",
          "[CalendarQueries]") {
  const auto rule = parseRecurrenceRule("monthly");
  REQUIRE(rule);
  REQUIRE(rule->interval == 1);
  REQUIRE(rule->until.empty());
  REQUIRE(rule->count == 0);
}

// --- CalendarQueries::eventsBetween ------------------------------------

TEST_CASE("CalendarQueries: a one-off due date appears only when inside the window",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("a.md", "public", "2026-03-15"));

  CalendarQueries cal(database);
  REQUIRE(hasDate(cal.eventsBetween("2026-03-01", "2026-03-31", true), "a.md", "2026-03-15"));
  REQUIRE(cal.eventsBetween("2026-04-01", "2026-04-30", true).empty());
}

TEST_CASE("CalendarQueries: a document with no due date never appears", "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("no-date.md", "public", ""));

  CalendarQueries cal(database);
  REQUIRE(cal.eventsBetween("2026-01-01", "2026-12-31", true).empty());
}

TEST_CASE("CalendarQueries: visibility gates events the same fail-safe-private way "
          "as everything else",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("public-event.md", "public", "2026-06-01"));
  updater.upsertOne(makeEntry("private-event.md", "private", "2026-06-02"));

  CalendarQueries cal(database);
  const auto anon = cal.eventsBetween("2026-06-01", "2026-06-30", false);
  REQUIRE(hasDate(anon, "public-event.md", "2026-06-01"));
  REQUIRE_FALSE(hasDate(anon, "private-event.md", "2026-06-02"));

  const auto admin = cal.eventsBetween("2026-06-01", "2026-06-30", true);
  REQUIRE(hasDate(admin, "private-event.md", "2026-06-02"));
}

TEST_CASE("CalendarQueries: weekly recurrence expands multiple occurrences in range",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("standup.md", "public", "2026-03-02", "weekly"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDate(events, "standup.md", "2026-03-02"));
  REQUIRE(hasDate(events, "standup.md", "2026-03-09"));
  REQUIRE(hasDate(events, "standup.md", "2026-03-16"));
  REQUIRE(hasDate(events, "standup.md", "2026-03-23"));
  REQUIRE(hasDate(events, "standup.md", "2026-03-30"));
  REQUIRE_FALSE(hasDate(events, "standup.md", "2026-04-06"));
}

TEST_CASE("CalendarQueries: an anchor date far before the window still expands "
          "into it",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("old-weekly.md", "public", "2020-01-06", "weekly"));

  CalendarQueries cal(database);
  // 2020-01-06 is a Monday; weekly from there lands on every Monday
  // forever, including ones in 2026.
  REQUIRE(hasDate(cal.eventsBetween("2026-03-01", "2026-03-31", true), "old-weekly.md",
                   "2026-03-02"));
}

TEST_CASE("CalendarQueries: monthly recurrence clamps Jan 31 to the last day of "
          "shorter months",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("month-end.md", "public", "2026-01-31", "monthly"));

  CalendarQueries cal(database);
  REQUIRE(hasDate(cal.eventsBetween("2026-02-01", "2026-02-28", true), "month-end.md",
                   "2026-02-28"));
  REQUIRE(hasDate(cal.eventsBetween("2026-03-01", "2026-03-31", true), "month-end.md",
                   "2026-03-31"));
  REQUIRE(hasDate(cal.eventsBetween("2026-04-01", "2026-04-30", true), "month-end.md",
                   "2026-04-30"));
}

TEST_CASE("CalendarQueries: yearly recurrence clamps Feb 29 on non-leap years",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("leap-birthday.md", "public", "2024-02-29", "yearly"));

  CalendarQueries cal(database);
  // 2026 is not a leap year.
  REQUIRE(hasDate(cal.eventsBetween("2026-02-01", "2026-02-28", true), "leap-birthday.md",
                   "2026-02-28"));
}

TEST_CASE("CalendarQueries: until stops expansion after the bound", "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("limited.md", "public", "2026-03-02", "weekly;until=2026-03-09"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDate(events, "limited.md", "2026-03-02"));
  REQUIRE(hasDate(events, "limited.md", "2026-03-09"));
  REQUIRE_FALSE(hasDate(events, "limited.md", "2026-03-16"));
}

TEST_CASE("CalendarQueries: count stops expansion after N occurrences", "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("twice.md", "public", "2026-03-02", "weekly;count=2"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDate(events, "twice.md", "2026-03-02"));
  REQUIRE(hasDate(events, "twice.md", "2026-03-09"));
  REQUIRE_FALSE(hasDate(events, "twice.md", "2026-03-16"));
}

TEST_CASE("CalendarQueries: interval=2 skips every other period", "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("biweekly.md", "public", "2026-03-02", "weekly;interval=2"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDate(events, "biweekly.md", "2026-03-02"));
  REQUIRE_FALSE(hasDate(events, "biweekly.md", "2026-03-09"));
  REQUIRE(hasDate(events, "biweekly.md", "2026-03-16"));
  REQUIRE_FALSE(hasDate(events, "biweekly.md", "2026-03-23"));
  REQUIRE(hasDate(events, "biweekly.md", "2026-03-30"));
}

TEST_CASE("CalendarQueries: a due date with a time carries that time through, "
          "an all-day due date has no time",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("timed.md", "public", "2026-03-15T16:00"));
  updater.upsertOne(makeEntry("allday.md", "public", "2026-03-15"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDateTime(events, "timed.md", "2026-03-15", "16:00"));
  REQUIRE(hasDateTime(events, "allday.md", "2026-03-15", ""));
}

TEST_CASE("CalendarQueries: a recurring series keeps the same time on every "
          "occurrence, only the date moves",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("standup.md", "public", "2026-03-02T09:30", "weekly"));

  CalendarQueries cal(database);
  const auto events = cal.eventsBetween("2026-03-01", "2026-03-31", true);
  REQUIRE(hasDateTime(events, "standup.md", "2026-03-02", "09:30"));
  REQUIRE(hasDateTime(events, "standup.md", "2026-03-09", "09:30"));
  REQUIRE(hasDateTime(events, "standup.md", "2026-03-16", "09:30"));
}

TEST_CASE("CalendarQueries: a timed event on the LAST day of the range is not "
          "dropped by the SQL-level date prefilter",
          "[CalendarQueries]") {
  // A real, previously-live bug: comparing the full "due_at" TEXT column
  // (date+time) against a bare end-date boundary via plain BETWEEN made a
  // timed event on the range's own last day sort as "greater than" that
  // boundary (a longer string that starts with a shorter one sorts after
  // it) and get wrongly excluded. Pinned here so it can't silently come
  // back if the SQL ever gets rewritten.
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("late.md", "public", "2026-03-31T23:45"));

  CalendarQueries cal(database);
  REQUIRE(hasDateTime(cal.eventsBetween("2026-03-01", "2026-03-31", true), "late.md",
                       "2026-03-31", "23:45"));
}

TEST_CASE("CalendarQueries: a malformed time suffix degrades to all-day instead "
          "of showing garbage",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("bad-time.md", "public", "2026-03-15T25:99"));

  CalendarQueries cal(database);
  REQUIRE(hasDateTime(cal.eventsBetween("2026-03-01", "2026-03-31", true), "bad-time.md",
                       "2026-03-15", ""));
}

TEST_CASE("CalendarQueries: an unparseable recur string falls back to the single "
          "due date instead of losing the event entirely",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("bad-recur.md", "public", "2026-03-15", "fortnightly"));

  CalendarQueries cal(database);
  REQUIRE(hasDate(cal.eventsBetween("2026-03-01", "2026-03-31", true), "bad-recur.md",
                   "2026-03-15"));
  // Still just the one date -- a typo'd recur doesn't somehow fabricate
  // a real recurrence, it degrades to "no recurrence at all".
  REQUIRE(cal.eventsBetween("2026-04-01", "2026-04-30", true).empty());
}

TEST_CASE("CalendarQueries: folder filter scopes to one calendar", "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  updater.upsertOne(makeEntry("work/standup.md", "public", "2026-03-02"));
  updater.upsertOne(makeEntry("personal/dentist.md", "public", "2026-03-03"));

  CalendarQueries cal(database);
  const auto workOnly = cal.eventsBetween("2026-03-01", "2026-03-31", true, "work/");
  REQUIRE(hasDate(workOnly, "work/standup.md", "2026-03-02"));
  REQUIRE_FALSE(hasDate(workOnly, "personal/dentist.md", "2026-03-03"));
}

TEST_CASE("CalendarQueries: tag filter includes subtags and still ANDs the listed tags",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);
  auto tagged = [](std::string path, std::vector<std::string> tags) {
    DocumentIndexEntry e = makeEntry(std::move(path), "public", "2026-03-10");
    e.tags = std::move(tags);
    return e;
  };
  updater.upsertOne(tagged("both.md", {"work/team", "standup"}));
  updater.upsertOne(tagged("two-subtags.md", {"work/team", "work/client"}));
  updater.upsertOne(tagged("similar.md", {"workshop", "standup"}));

  CalendarQueries calendar(database);
  const auto work = calendar.eventsBetween("2026-03-01", "2026-03-31", true, "", {"work"});
  REQUIRE(work.size() == 2);
  REQUIRE(hasDate(work, "both.md", "2026-03-10"));
  REQUIRE(hasDate(work, "two-subtags.md", "2026-03-10"));

  const auto standups =
      calendar.eventsBetween("2026-03-01", "2026-03-31", true, "", {"work", "standup"});
  REQUIRE(standups.size() == 1);
  REQUIRE(hasDate(standups, "both.md", "2026-03-10"));
}

TEST_CASE("CalendarQueries: an invalid date range returns nothing rather than "
          "throwing",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  CalendarQueries cal(database);
  REQUIRE(cal.eventsBetween("not-a-date", "2026-03-31", true).empty());
  REQUIRE(cal.eventsBetween("2026-03-31", "2026-03-01", true).empty());  // end before start
}

// --- taskState (pure logic, no DB) -------------------------------------

TEST_CASE("taskState: one-off task is open, overdue, or done", "[CalendarQueries]") {
  const auto open = taskState("2026-12-05", "", "", "2026-12-01");
  REQUIRE(open.status == TaskStatus::kOpen);
  REQUIRE(open.nextOpenDate == "2026-12-05");
  REQUIRE(open.missed == 0);

  const auto dueToday = taskState("2026-12-05T16:00", "", "", "2026-12-05");
  REQUIRE(dueToday.status == TaskStatus::kOpen);

  const auto overdue = taskState("2026-12-05", "", "", "2026-12-06");
  REQUIRE(overdue.status == TaskStatus::kOverdue);
  REQUIRE(overdue.missed == 1);

  const auto doneEarly = taskState("2026-12-05", "", "2026-11-30", "2026-12-06");
  REQUIRE(doneEarly.status == TaskStatus::kDone);
  REQUIRE(doneEarly.nextOpenDate.empty());
}

TEST_CASE("taskState: a task without a due date is open until done, never overdue",
          "[CalendarQueries]") {
  REQUIRE(taskState("", "", "", "2026-12-06").status == TaskStatus::kOpen);
  REQUIRE(taskState("", "", "2026-12-01", "2026-12-06").status == TaskStatus::kDone);
  REQUIRE(taskState("garbage", "", "", "2026-12-06").status == TaskStatus::kOpen);
}

TEST_CASE("taskState: a malformed done reads as empty", "[CalendarQueries]") {
  REQUIRE(taskState("2026-12-05", "", "yes", "2026-12-06").status == TaskStatus::kOverdue);
  REQUIRE(taskState("2026-12-05", "", "2026-12-04T09:30", "2026-12-06").status ==
          TaskStatus::kDone);
}

TEST_CASE("taskState: recurring done is a closed-through watermark", "[CalendarQueries]") {
  // Monthly on the 5th from January; closed through November.
  const auto paidUp = taskState("2026-01-05", "monthly", "2026-11-05", "2026-11-28");
  REQUIRE(paidUp.status == TaskStatus::kOpen);
  REQUIRE(paidUp.nextOpenDate == "2026-12-05");
  REQUIRE(paidUp.missed == 0);

  // Closed through September, today is late November: October and
  // November are missed, the earliest open one is October.
  const auto behind = taskState("2026-01-05", "monthly", "2026-09-05", "2026-11-28");
  REQUIRE(behind.status == TaskStatus::kOverdue);
  REQUIRE(behind.nextOpenDate == "2026-10-05");
  REQUIRE(behind.missed == 2);

  // A watermark between occurrences closes only the ones on or before it.
  const auto between = taskState("2026-01-05", "monthly", "2026-10-20", "2026-11-28");
  REQUIRE(between.nextOpenDate == "2026-11-05");
  REQUIRE(between.missed == 1);

  // Never done at all.
  const auto never = taskState("2026-10-05", "monthly", "", "2026-11-28");
  REQUIRE(never.nextOpenDate == "2026-10-05");
  REQUIRE(never.missed == 2);
}

TEST_CASE("taskState: an exhausted recurring series is done", "[CalendarQueries]") {
  const auto counted = taskState("2026-01-05", "monthly;count=3", "2026-03-05", "2026-11-28");
  REQUIRE(counted.status == TaskStatus::kDone);
  REQUIRE(counted.nextOpenDate.empty());

  const auto until = taskState("2026-01-05", "monthly;until=2026-02-28", "2026-02-05", "2026-11-28");
  REQUIRE(until.status == TaskStatus::kDone);

  const auto unpaidLast = taskState("2026-01-05", "monthly;count=3", "2026-02-05", "2026-11-28");
  REQUIRE(unpaidLast.status == TaskStatus::kOverdue);
  REQUIRE(unpaidLast.nextOpenDate == "2026-03-05");
  REQUIRE(unpaidLast.missed == 1);
}

TEST_CASE("taskState: an unparseable recur makes the task a one-off", "[CalendarQueries]") {
  const auto s = taskState("2026-10-05", "fortnightly", "", "2026-11-28");
  REQUIRE(s.status == TaskStatus::kOverdue);
  REQUIRE(s.missed == 1);
  REQUIRE(taskState("2026-10-05", "fortnightly", "2026-10-05", "2026-11-28").status ==
          TaskStatus::kDone);
}

TEST_CASE("eventsBetween: tasks carry kind and per-occurrence status, events do not",
          "[CalendarQueries]") {
  TempDb db;
  Database database(db.path());
  database.migrate();
  IndexUpdater updater(database);

  auto task = [](std::string path, std::string due, std::string recur, std::string done) {
    DocumentIndexEntry e = makeEntry(std::move(path), "public", std::move(due), std::move(recur));
    e.docType = kTaskType;
    e.doneAt = std::move(done);
    return e;
  };
  updater.upsertOne(task("rent.md", "2026-09-05", "monthly", "2026-09-05"));
  updater.upsertOne(task("oneoff.md", "2026-11-10", "", ""));
  updater.upsertOne(task("closed.md", "2026-11-12", "", "2026-11-11"));
  updater.upsertOne(makeEntry("standup.md", "public", "2026-11-02", "weekly"));

  CalendarQueries calendar(database);
  const auto events =
      calendar.eventsBetween("2026-09-01", "2026-12-31", true, "", {}, "2026-11-28");

  auto statusOf = [&](const std::string& path, const std::string& date) {
    for (const auto& e : events) {
      if (e.path == path && e.date == date) return e.kind + "/" + e.status;
    }
    return std::string("missing");
  };
  REQUIRE(statusOf("rent.md", "2026-09-05") == "task/done");
  REQUIRE(statusOf("rent.md", "2026-10-05") == "task/overdue");
  REQUIRE(statusOf("rent.md", "2026-11-05") == "task/overdue");
  REQUIRE(statusOf("rent.md", "2026-12-05") == "task/open");
  REQUIRE(statusOf("oneoff.md", "2026-11-10") == "task/overdue");
  REQUIRE(statusOf("closed.md", "2026-11-12") == "task/done");
  REQUIRE(statusOf("standup.md", "2026-11-02") == "event/");
  REQUIRE(statusOf("standup.md", "2026-11-23") == "event/");
}
