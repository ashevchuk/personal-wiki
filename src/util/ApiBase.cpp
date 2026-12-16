#include "util/ApiBase.h"

#include <stdexcept>

namespace wikicore::util {

ApiBase parseApiBase(std::string base, const std::string& defaultBase, const std::string& label) {
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  if (base.empty()) {
    base = defaultBase;
  }

  const auto schemeEnd = base.find("://");
  if (schemeEnd == std::string::npos) {
    throw std::runtime_error(label + " must be an absolute http(s) URL (got \"" + base + "\")");
  }
  const std::string scheme = base.substr(0, schemeEnd);
  if (scheme != "http" && scheme != "https") {
    throw std::runtime_error(label + " must use http or https (got scheme \"" + scheme + "\")");
  }
  const std::string rest = base.substr(schemeEnd + 3);
  const auto slash = rest.find('/');
  const std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
  if (hostport.empty()) {
    throw std::runtime_error(label + " has no host (got \"" + base + "\")");
  }
  const std::string pathPrefix = slash == std::string::npos ? std::string() : rest.substr(slash);
  return ApiBase{scheme + "://" + hostport, pathPrefix, base};
}

}  // namespace wikicore::util
