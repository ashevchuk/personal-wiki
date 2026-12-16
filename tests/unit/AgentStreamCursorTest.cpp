#include "llm/AgentStreamCursor.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using wikicore::llm::AgentEvent;
using wikicore::llm::AgentStreamCursor;

namespace {

AgentEvent user(const std::string& text) { return {"user", {{"text", text}}}; }
AgentEvent streaming(const std::string& text) {
  return {"assistant", {{"text", text}, {"streaming", true}}};
}
AgentEvent finished(const std::string& text) { return {"assistant", {{"text", text}}}; }
AgentEvent done() { return {"done", nlohmann::json::object()}; }

using Indices = std::vector<std::size_t>;

}  // namespace

TEST_CASE("AgentStreamCursor sends each new event once, in order", "[AgentStreamCursor]") {
  AgentStreamCursor cursor(0);
  std::vector<AgentEvent> events{user("hi")};
  REQUIRE(cursor.next(events) == Indices{0});
  REQUIRE(cursor.next(events).empty());
  events.push_back({"tool", {{"name", "search_documents"}}});
  REQUIRE(cursor.next(events) == Indices{1});
}

TEST_CASE("AgentStreamCursor re-sends the streaming reply while it grows",
          "[AgentStreamCursor]") {
  AgentStreamCursor cursor(0);
  std::vector<AgentEvent> events{user("hi"), streaming("Hel")};
  REQUIRE(cursor.next(events) == Indices{0, 1});
  events[1] = streaming("Hello");
  REQUIRE(cursor.next(events) == Indices{1});
  REQUIRE(cursor.next(events).empty());
}

TEST_CASE("AgentStreamCursor sends the finished reply before the done that follows it",
          "[AgentStreamCursor]") {
  AgentStreamCursor cursor(0);
  std::vector<AgentEvent> events{user("hi"), streaming("Hel")};
  REQUIRE(cursor.next(events) == Indices{0, 1});

  // The reply is finished and `done` is appended between two snapshots.
  events[1] = finished("Hello");
  events.push_back(done());
  REQUIRE(cursor.next(events) == Indices{1, 2});
}

TEST_CASE("AgentStreamCursor resumes after `after` and refreshes the reply the client has",
          "[AgentStreamCursor]") {
  std::vector<AgentEvent> events{user("hi"), finished("Hello"), done()};
  AgentStreamCursor cursor(2);
  REQUIRE(cursor.next(events) == Indices{1, 2});
  REQUIRE(cursor.next(events).empty());

  AgentStreamCursor fresh(0);
  REQUIRE(fresh.next(events) == Indices{0, 1, 2});
}

TEST_CASE("AgentStreamCursor tracks only the newest reply", "[AgentStreamCursor]") {
  AgentStreamCursor cursor(0);
  std::vector<AgentEvent> events{user("a"), finished("first"), user("b"), streaming("sec")};
  REQUIRE(cursor.next(events) == Indices{0, 1, 2, 3});
  events[3] = finished("second");
  events.push_back(done());
  REQUIRE(cursor.next(events) == Indices{3, 4});
}
