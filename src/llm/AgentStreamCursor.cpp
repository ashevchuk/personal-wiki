#include "llm/AgentStreamCursor.h"

#include <algorithm>

namespace wikicore::llm {

namespace {

std::string changeKey(const AgentEvent& ev) {
  return ev.data.value("text", std::string()) + (ev.data.value("streaming", false) ? "|s" : "");
}

}  // namespace

std::vector<std::size_t> AgentStreamCursor::next(const std::vector<AgentEvent>& events) {
  if (!started_) {
    started_ = true;
    // The newest reply the client already has may have changed since it
    // read it, so it is sent once more.
    for (std::size_t i = std::min(sent_, events.size()); i-- > 0;) {
      if (events[i].type == "assistant") {
        assistant_ = i;
        break;
      }
    }
  }

  std::vector<std::size_t> out;
  if (assistant_ && *assistant_ < std::min(sent_, events.size())) {
    const std::string key = changeKey(events[*assistant_]);
    if (key != assistantKey_) {
      out.push_back(*assistant_);
      assistantKey_ = key;
    }
  }
  for (std::size_t i = sent_; i < events.size(); ++i) {
    out.push_back(i);
    if (events[i].type == "assistant") {
      assistant_ = i;
      assistantKey_ = changeKey(events[i]);
    }
  }
  sent_ = events.size();
  return out;
}

}  // namespace wikicore::llm
