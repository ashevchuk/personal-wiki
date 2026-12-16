#include "controllers/RemoteMcpGate.h"

#include "auth/ClientIp.h"

#include <string_view>

using namespace drogon;

namespace wikicore::controllers {

namespace {

HttpResponsePtr emptyResponse(HttpStatusCode status) {
  auto resp = HttpResponse::newHttpResponse();
  resp->setStatusCode(status);
  return resp;
}

}  // namespace

std::optional<RemoteCaller> admitRemoteCaller(
    const HttpRequestPtr& req, const std::function<void(const HttpResponsePtr&)>& callback,
    auth::McpRemoteConfig& remoteConfig, auth::RateLimiter& rateLimiter,
    bool trustProxyHeaders) {
  const auth::RemoteMcpSettings settings = remoteConfig.get();
  if (!settings.enabled) {
    callback(emptyResponse(k404NotFound));
    return std::nullopt;
  }
  RemoteCaller caller{settings, auth::clientIp(req, trustProxyHeaders)};
  // Before any token work: blunts token guessing the way /login's own
  // limiter blunts password guessing.
  if (!rateLimiter.allow(caller.ip)) {
    callback(emptyResponse(k429TooManyRequests));
    return std::nullopt;
  }
  // Outside the allowlist a valid and an invalid token look the same, so
  // the status cannot confirm a stolen token, and last_used_at stays put.
  if (!remoteConfig.isIpAllowed(caller.ip)) {
    callback(emptyResponse(k403Forbidden));
    return std::nullopt;
  }
  return caller;
}

std::optional<auth::McpRemoteConfig::TokenMatch> authenticateRemoteCaller(
    const HttpRequestPtr& req, const std::function<void(const HttpResponsePtr&)>& callback,
    auth::McpRemoteConfig& remoteConfig, auth::RateLimiter& rateLimiter,
    const std::string& ip) {
  const std::string authHeader = req->getHeader("Authorization");
  constexpr std::string_view kBearerPrefix = "Bearer ";
  const bool hasBearer = authHeader.size() > kBearerPrefix.size() &&
                         authHeader.compare(0, kBearerPrefix.size(), kBearerPrefix) == 0;
  const auto match = hasBearer ? remoteConfig.verifyToken(authHeader.substr(kBearerPrefix.size()))
                               : auth::McpRemoteConfig::TokenMatch{};
  if (!match.matched) {
    rateLimiter.recordFailure(ip);
    callback(emptyResponse(k401Unauthorized));
    return std::nullopt;
  }
  rateLimiter.recordSuccess(ip);
  return match;
}

}  // namespace wikicore::controllers
