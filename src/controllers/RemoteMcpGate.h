#pragma once

#include "auth/McpRemoteConfig.h"
#include "auth/RateLimiter.h"

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <functional>
#include <optional>
#include <string>

namespace wikicore::controllers {

struct RemoteCaller {
  auth::RemoteMcpSettings settings;
  std::string ip;
};

// The checks every /mcp route makes first, in this order: remote MCP off
// -> 404, indistinguishable from a route that does not exist; address
// rate-limited -> 429; address outside the IP allowlist -> 403, before any
// token is looked at. On refusal sends the response and returns nullopt.
std::optional<RemoteCaller> admitRemoteCaller(
    const drogon::HttpRequestPtr& req,
    const std::function<void(const drogon::HttpResponsePtr&)>& callback,
    auth::McpRemoteConfig& remoteConfig, auth::RateLimiter& rateLimiter,
    bool trustProxyHeaders);

// The bearer token check that follows admitRemoteCaller on token-gated
// routes. A missing or unknown token gets 401 and counts as a failure for
// the caller's address; on refusal sends the response and returns nullopt.
std::optional<auth::McpRemoteConfig::TokenMatch> authenticateRemoteCaller(
    const drogon::HttpRequestPtr& req,
    const std::function<void(const drogon::HttpResponsePtr&)>& callback,
    auth::McpRemoteConfig& remoteConfig, auth::RateLimiter& rateLimiter,
    const std::string& ip);

}  // namespace wikicore::controllers
