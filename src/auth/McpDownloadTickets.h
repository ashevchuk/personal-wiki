#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace wikicore::auth {

// One-shot tickets for a remote-MCP attachment download: get_attachment_begin
// issues one, GET /mcp/downloads/{id} redeems it. Knowing the random UUID is
// what authorizes the download, so an agent can `curl -o` the file without
// the Bearer token and the bytes never enter the model's context. In memory
// only: a restart drops outstanding tickets, which a short TTL makes harmless.
class McpDownloadTickets {
 public:
  explicit McpDownloadTickets(std::chrono::seconds ttl = std::chrono::minutes(15)) : ttl_(ttl) {}

  std::string issue(const std::string& assetPath);

  // The asset path for a live ticket, which is consumed by this call;
  // nullopt for an unknown, already used or expired id.
  std::optional<std::string> redeem(std::string_view id);

 private:
  struct Ticket {
    std::string assetPath;
    std::chrono::steady_clock::time_point expires;
  };

  void dropExpiredLocked(std::chrono::steady_clock::time_point now);

  std::chrono::seconds ttl_;
  std::mutex mutex_;
  std::unordered_map<std::string, Ticket> tickets_;
};

}  // namespace wikicore::auth
