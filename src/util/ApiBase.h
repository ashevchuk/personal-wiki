#pragma once

#include <string>

namespace wikicore::util {

struct ApiBase {
  std::string origin;      // "https://host[:port]"
  std::string pathPrefix;  // "/v1", or empty
  std::string normalized;  // the base without trailing slashes
};

// Splits an OpenAI-style api_base. Trailing slashes are dropped; an empty
// base means `defaultBase`. Throws std::runtime_error, prefixed with
// `label` (e.g. "CloudChatClient: llm.api_base"), unless it is an
// absolute http(s) URL with a host.
ApiBase parseApiBase(std::string base, const std::string& defaultBase, const std::string& label);

}  // namespace wikicore::util
