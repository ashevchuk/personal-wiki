#pragma once

#include "llm/AgentRuntime.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace wikicore::llm {

// Which of a session's events a live stream sends next. Each new event goes
// out once, in order. The newest assistant event changes in place while it
// streams; it goes out again whenever it changed, and before the events
// that follow it, so a client that stops reading at `done` still gets the
// reply's final form.
class AgentStreamCursor {
 public:
  // `after`: the number of events the client already has.
  explicit AgentStreamCursor(std::size_t after) : sent_(after) {}

  std::vector<std::size_t> next(const std::vector<AgentEvent>& events);

 private:
  std::size_t sent_;
  bool started_ = false;
  std::optional<std::size_t> assistant_;
  std::string assistantKey_;
};

}  // namespace wikicore::llm
