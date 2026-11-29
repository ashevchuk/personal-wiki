#include "auth/McpDownloadTickets.h"

#include "util/Uuid.h"

namespace wikicore::auth {

std::string McpDownloadTickets::issue(const std::string& assetPath) {
  const auto now = std::chrono::steady_clock::now();
  std::string id = util::newUuidV4();
  std::lock_guard lock(mutex_);
  dropExpiredLocked(now);
  tickets_[id] = Ticket{assetPath, now + ttl_};
  return id;
}

std::optional<std::string> McpDownloadTickets::redeem(std::string_view id) {
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(mutex_);
  const auto it = tickets_.find(std::string(id));
  if (it == tickets_.end()) return std::nullopt;
  Ticket ticket = std::move(it->second);
  tickets_.erase(it);
  if (now >= ticket.expires) return std::nullopt;
  return std::move(ticket.assetPath);
}

void McpDownloadTickets::dropExpiredLocked(std::chrono::steady_clock::time_point now) {
  for (auto it = tickets_.begin(); it != tickets_.end();) {
    it = now >= it->second.expires ? tickets_.erase(it) : std::next(it);
  }
}

}  // namespace wikicore::auth
