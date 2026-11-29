#include "auth/McpDownloadTickets.h"

#include <catch2/catch_test_macros.hpp>

using namespace wikicore;

TEST_CASE("McpDownloadTickets redeems a ticket exactly once", "[McpDownloadTickets]") {
  auth::McpDownloadTickets tickets;
  const std::string id = tickets.issue("notes/a.assets/paper.pdf");
  REQUIRE(id.size() == 36);

  const auto first = tickets.redeem(id);
  REQUIRE(first.has_value());
  REQUIRE(*first == "notes/a.assets/paper.pdf");
  REQUIRE_FALSE(tickets.redeem(id).has_value());
}

TEST_CASE("McpDownloadTickets rejects unknown and expired ids", "[McpDownloadTickets]") {
  auth::McpDownloadTickets live;
  REQUIRE_FALSE(live.redeem("00000000-0000-4000-8000-000000000000").has_value());
  REQUIRE_FALSE(live.redeem("").has_value());

  auth::McpDownloadTickets expired(std::chrono::seconds(0));
  const std::string id = expired.issue("notes/a.assets/paper.pdf");
  REQUIRE_FALSE(expired.redeem(id).has_value());
}

TEST_CASE("McpDownloadTickets issues distinct ids", "[McpDownloadTickets]") {
  auth::McpDownloadTickets tickets;
  const std::string a = tickets.issue("notes/a.assets/x.pdf");
  const std::string b = tickets.issue("notes/a.assets/x.pdf");
  REQUIRE(a != b);
  REQUIRE(tickets.redeem(b).has_value());
  REQUIRE(tickets.redeem(a).has_value());
}
