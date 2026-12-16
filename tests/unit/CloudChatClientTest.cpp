// Must match CloudChatClient.cpp: both translation units include the same
// header-only httplib, which has to be configured the same way in each.
#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

#include "llm/CloudChatClient.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using wikicore::llm::ChatLogLevel;
using wikicore::llm::ChatMessage;
using wikicore::llm::CloudChatClient;
using wikicore::llm::CloudChatOptions;

namespace {

constexpr const char* kChatPath = "/v1/chat/completions";
constexpr const char* kResponsesPath = "/v1/responses";

struct Recorded {
  std::string path;
  nlohmann::json body;
  std::string userAgent;
};

// An OpenAI-style provider on 127.0.0.1. `reply` decides each answer from
// the path and the parsed request body.
class FakeProvider {
 public:
  using Reply = std::function<void(const std::string& path, const nlohmann::json& body,
                                   httplib::Response& res)>;

  explicit FakeProvider(Reply reply) : reply_(std::move(reply)) {
    server_.Post(R"(/v1/(chat/completions|responses))",
                 [this](const httplib::Request& req, httplib::Response& res) {
                   const auto body = nlohmann::json::parse(req.body);
                   {
                     std::lock_guard<std::mutex> lock(mu_);
                     requests_.push_back(
                         Recorded{req.path, body, req.get_header_value("User-Agent")});
                   }
                   reply_(req.path, body, res);
                 });
    port_ = server_.bind_to_any_port("127.0.0.1");
    thread_ = std::thread([this] { server_.listen_after_bind(); });
    server_.wait_until_ready();
  }
  ~FakeProvider() {
    server_.stop();
    thread_.join();
  }

  std::string apiBase() const { return "http://127.0.0.1:" + std::to_string(port_) + "/v1"; }

  std::vector<Recorded> requests() {
    std::lock_guard<std::mutex> lock(mu_);
    return requests_;
  }
  int hits(const std::string& path) {
    int n = 0;
    for (const auto& r : requests()) n += r.path == path ? 1 : 0;
    return n;
  }

 private:
  Reply reply_;
  httplib::Server server_;
  std::thread thread_;
  int port_ = 0;
  std::mutex mu_;
  std::vector<Recorded> requests_;
};

struct LogLine {
  ChatLogLevel level;
  std::string message;
};

struct Harness {
  std::vector<LogLine> lines;

  std::unique_ptr<CloudChatClient> client(const FakeProvider& provider, std::string api,
                                          std::string effort = "") {
    CloudChatOptions options;
    options.apiBase = provider.apiBase();
    options.model = "test-model";
    options.api = std::move(api);
    options.reasoningEffort = std::move(effort);
    options.log = [this](ChatLogLevel level, const std::string& message) {
      lines.push_back(LogLine{level, message});
    };
    return std::make_unique<CloudChatClient>(std::move(options));
  }

  int count(ChatLogLevel level, const std::string& needle) const {
    int n = 0;
    for (const auto& l : lines) {
      n += (l.level == level && l.message.find(needle) != std::string::npos) ? 1 : 0;
    }
    return n;
  }
};

std::vector<ChatMessage> conversation() {
  return {ChatMessage{"system", "Be brief.", "", {}}, ChatMessage{"user", "Hello", "", {}}};
}

nlohmann::json oneTool() {
  return nlohmann::json::parse(R"([{"type":"function","function":{"name":"list_tags",
    "description":"Tags","parameters":{"type":"object","properties":{}}}}])");
}

void chatStream(httplib::Response& res, const std::string& text) {
  res.set_content("data: {\"choices\":[{\"delta\":{\"content\":" + nlohmann::json(text).dump() +
                      "}}]}\n\ndata: {\"choices\":[{\"finish_reason\":\"stop\"}]}\n\n"
                      "data: [DONE]\n\n",
                  "text/event-stream");
}

void responsesStream(httplib::Response& res, const std::string& text) {
  const std::string delta =
      nlohmann::json{{"type", "response.output_text.delta"}, {"output_index", 0}, {"delta", text}}
          .dump();
  res.set_content("event: response.created\ndata: {\"type\":\"response.created\"}\n\n"
                  "event: response.output_text.delta\ndata: " + delta + "\n\n"
                  "event: response.completed\ndata: {\"type\":\"response.completed\","
                  "\"response\":{\"status\":\"completed\",\"output\":[]}}\n\n",
                  "text/event-stream");
}

void responsesToolCall(httplib::Response& res) {
  res.set_content(
      "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":"
      "{\"type\":\"function_call\",\"call_id\":\"call_7\",\"name\":\"list_tags\",\"arguments\":\"\"}}\n\n"
      "data: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":0,"
      "\"delta\":\"{}\"}\n\n"
      "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\","
      "\"output\":[]}}\n\n",
      "text/event-stream");
}

void error(httplib::Response& res, int status, const std::string& code, const std::string& message) {
  res.status = status;
  res.set_content(nlohmann::json{{"error", {{"message", message}, {"type", "invalid_request_error"},
                                            {"code", code}}}}
                      .dump(),
                  "application/json");
}

void chatDisabled(httplib::Response& res) {
  error(res, 400, "chat_completions_disabled",
        "Chat Completions is disabled for this API; use /v1/responses");
}

}  // namespace

TEST_CASE("CloudChatClient auto: a working Chat Completions endpoint is used and kept",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) chatStream(res, "from chat");
    else responsesStream(res, "from responses");
  });
  Harness h;
  auto client = h.client(provider, "auto");
  std::string streamed;
  const auto out =
      client->complete(conversation(), oneTool(), [&](std::string_view s) { streamed.append(s); });
  REQUIRE(out.content == "from chat");
  REQUIRE(streamed == "from chat");
  REQUIRE(client->complete(conversation(), oneTool(), {}).content == "from chat");
  REQUIRE(provider.hits(kChatPath) == 2);
  REQUIRE(provider.hits(kResponsesPath) == 0);
  REQUIRE(h.count(ChatLogLevel::Info, "using the Chat Completions API") == 1);
  REQUIRE(h.count(ChatLogLevel::Warning, "") == 0);
}

TEST_CASE("CloudChatClient auto: switches to Responses when Chat Completions is turned off",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) chatDisabled(res);
    else responsesStream(res, "from responses");
  });
  Harness h;
  auto client = h.client(provider, "");
  std::string streamed;
  const auto out =
      client->complete(conversation(), oneTool(), [&](std::string_view s) { streamed.append(s); });
  REQUIRE(out.content == "from responses");
  REQUIRE(streamed == "from responses");
  // The disabled answer is not retried without streaming.
  REQUIRE(provider.hits(kChatPath) == 1);
  REQUIRE(provider.hits(kResponsesPath) == 1);
  REQUIRE(h.count(ChatLogLevel::Info, "using the Responses API (POST /v1/responses) because "
                                      "POST /v1/chat/completions: HTTP 400 "
                                      "(chat_completions_disabled)") == 1);

  // Remembered: the next turn goes straight to /responses.
  REQUIRE(client->complete(conversation(), oneTool(), {}).content == "from responses");
  REQUIRE(provider.hits(kChatPath) == 1);
  REQUIRE(provider.hits(kResponsesPath) == 2);
  REQUIRE(h.count(ChatLogLevel::Warning, "") == 0);

  const auto sent = provider.requests().back().body;
  REQUIRE(sent["instructions"] == "Be brief.");
  REQUIRE(sent["store"] == false);
  REQUIRE(sent["stream"] == true);
  REQUIRE(sent["tools"][0]["name"] == "list_tags");
  REQUIRE(sent["tools"][0]["strict"] == false);
}

TEST_CASE("CloudChatClient auto: a missing /chat/completions path also switches",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) {
      res.status = 404;
      res.set_content("404 page not found", "text/plain");
    } else {
      responsesStream(res, "ok");
    }
  });
  Harness h;
  REQUIRE(h.client(provider, "auto")->complete(conversation(), {}, {}).content == "ok");
}

TEST_CASE("CloudChatClient auto: other errors are shown, not hidden behind a switch",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) error(res, 401, "invalid_api_key", "Incorrect API key provided");
    else responsesStream(res, "should not be reached");
  });
  Harness h;
  auto client = h.client(provider, "auto");
  REQUIRE_THROWS_WITH(client->complete(conversation(), {}, {}),
                      ContainsSubstring("POST /v1/chat/completions: HTTP 401 (invalid_api_key): "
                                        "Incorrect API key provided"));
  REQUIRE(provider.hits(kResponsesPath) == 0);
  REQUIRE(h.count(ChatLogLevel::Warning, "llm request failed: POST /v1/chat/completions: HTTP 401") ==
          1);
}

TEST_CASE("CloudChatClient auto: both answers are reported when Responses fails too",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) chatDisabled(res);
    else error(res, 404, "model_not_found", "The model test-model does not exist");
  });
  Harness h;
  auto client = h.client(provider, "auto");
  try {
    client->complete(conversation(), {}, {});
    FAIL("expected an exception");
  } catch (const std::runtime_error& e) {
    const std::string msg = e.what();
    REQUIRE_THAT(msg, ContainsSubstring("POST /v1/chat/completions: HTTP 400 "
                                        "(chat_completions_disabled)"));
    REQUIRE_THAT(msg, ContainsSubstring("; then POST /v1/responses: HTTP 404 (model_not_found): "
                                        "The model test-model does not exist"));
  }
  REQUIRE(h.count(ChatLogLevel::Warning, "llm request failed:") == 1);

  // /responses exists (the 404 was about the model), so it is kept.
  REQUIRE_THROWS(client->complete(conversation(), {}, {}));
  REQUIRE(provider.hits(kChatPath) == 1);
  REQUIRE(provider.hits(kResponsesPath) == 2);
}

TEST_CASE("CloudChatClient auto: neither endpoint exists", "[CloudChatClient]") {
  FakeProvider provider([](const std::string&, const nlohmann::json&, httplib::Response& res) {
    res.status = 404;
    res.set_content("Not Found", "text/plain");
  });
  Harness h;
  auto client = h.client(provider, "auto");
  REQUIRE_THROWS_WITH(
      client->complete(conversation(), {}, {}),
      ContainsSubstring("neither Chat Completions nor Responses is available at llm.api_base") &&
          ContainsSubstring("POST /v1/chat/completions: HTTP 404: Not Found") &&
          ContainsSubstring("POST /v1/responses: HTTP 404: Not Found"));
  // Nothing was learned, so the next request tries Chat Completions again.
  REQUIRE_THROWS(client->complete(conversation(), {}, {}));
  REQUIRE(provider.hits(kChatPath) == 2);
  REQUIRE(provider.hits(kResponsesPath) == 2);
  REQUIRE(h.count(ChatLogLevel::Info, "") == 0);
  REQUIRE(h.count(ChatLogLevel::Warning, "llm request failed:") == 2);
}

TEST_CASE("CloudChatClient: api = \"responses\" never calls /chat/completions",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json& body,
                           httplib::Response& res) {
    if (path == kChatPath) {
      chatStream(res, "wrong endpoint");
      return;
    }
    // Second turn: the tool result must come back as function_call_output.
    const auto& input = body["input"];
    if (input.back().value("type", "") == "function_call_output") {
      responsesStream(res, "tags listed");
    } else {
      responsesToolCall(res);
    }
  });
  Harness h;
  auto client = h.client(provider, "responses", "low");

  auto history = conversation();
  const auto first = client->complete(history, oneTool(), {});
  REQUIRE(first.toolCalls.size() == 1);
  REQUIRE(first.toolCalls[0].id == "call_7");
  REQUIRE(first.toolCalls[0].arguments == "{}");
  history.push_back(ChatMessage{"assistant", "", "", first.toolCalls});
  history.push_back(ChatMessage{"tool", "[\"cpp\"]", "call_7", {}});
  REQUIRE(client->complete(history, oneTool(), {}).content == "tags listed");

  REQUIRE(provider.hits(kChatPath) == 0);
  const auto requests = provider.requests();
  REQUIRE(requests.size() == 2);
  const auto& second = requests[1].body;
  REQUIRE(second["reasoning"]["effort"] == "low");
  REQUIRE_FALSE(second.contains("temperature"));
  REQUIRE(second["input"][1] == nlohmann::json::parse(
                                    R"({"type":"function_call","call_id":"call_7",
                                        "name":"list_tags","arguments":"{}"})"));
  REQUIRE(second["input"][2] == nlohmann::json::parse(
                                    R"({"type":"function_call_output","call_id":"call_7",
                                        "output":"[\"cpp\"]"})"));
  // An explicit setting logs no detection.
  REQUIRE(h.lines.empty());
}

TEST_CASE("CloudChatClient: api = \"chat_completions\" never falls back", "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) chatDisabled(res);
    else responsesStream(res, "should not be reached");
  });
  Harness h;
  auto client = h.client(provider, "chat_completions");
  REQUIRE_THROWS_WITH(client->complete(conversation(), {}, {}),
                      ContainsSubstring("HTTP 400 (chat_completions_disabled)"));
  REQUIRE(provider.hits(kResponsesPath) == 0);
  REQUIRE(provider.hits(kChatPath) == 1);
}

TEST_CASE("CloudChatClient: Chat Completions still retries a 4xx without streaming",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string&, const nlohmann::json& body, httplib::Response& res) {
    if (body.contains("stream")) {
      error(res, 400, "invalid_request", "bad request");
      return;
    }
    res.set_content(R"({"choices":[{"message":{"content":"plain"},"finish_reason":"stop"}]})",
                    "application/json");
  });
  Harness h;
  std::string streamed;
  const auto out = h.client(provider, "chat_completions")
                       ->complete(conversation(), {}, [&](std::string_view s) { streamed.append(s); });
  REQUIRE(out.content == "plain");
  REQUIRE(streamed == "plain");
  REQUIRE(provider.hits(kChatPath) == 2);
}

TEST_CASE("CloudChatClient: Responses retries without streaming only when told to",
          "[CloudChatClient]") {
  SECTION("streaming not supported") {
    FakeProvider provider([](const std::string&, const nlohmann::json& body,
                             httplib::Response& res) {
      if (body.contains("stream")) {
        error(res, 400, "unsupported_value", "stream is not supported for this model");
        return;
      }
      res.set_content(R"({"status":"completed","output":[{"type":"message","content":[)"
                      R"({"type":"output_text","text":"whole answer"}]}]})",
                      "application/json");
    });
    Harness h;
    std::string streamed;
    const auto out = h.client(provider, "responses")
                         ->complete(conversation(), {}, [&](std::string_view s) { streamed.append(s); });
    REQUIRE(out.content == "whole answer");
    REQUIRE(streamed == "whole answer");
    REQUIRE(provider.hits(kResponsesPath) == 2);
  }
  SECTION("any other 4xx") {
    FakeProvider provider([](const std::string&, const nlohmann::json&, httplib::Response& res) {
      error(res, 400, "context_length_exceeded", "Input is too long");
    });
    Harness h;
    REQUIRE_THROWS_WITH(h.client(provider, "responses")->complete(conversation(), {}, {}),
                        ContainsSubstring("context_length_exceeded"));
    REQUIRE(provider.hits(kResponsesPath) == 1);
  }
}

TEST_CASE("CloudChatClient: a failure inside a 200 stream is reported", "[CloudChatClient]") {
  FakeProvider provider([](const std::string&, const nlohmann::json&, httplib::Response& res) {
    res.set_content("data: {\"type\":\"response.failed\",\"response\":{\"status\":\"failed\","
                    "\"error\":{\"code\":\"server_error\",\"message\":\"overloaded\"}}}\n\n",
                    "text/event-stream");
  });
  Harness h;
  REQUIRE_THROWS_WITH(h.client(provider, "responses")->complete(conversation(), {}, {}),
                      ContainsSubstring("server_error: overloaded"));
  REQUIRE(h.count(ChatLogLevel::Warning, "server_error: overloaded") == 1);
}

TEST_CASE("CloudChatClient: an unreachable provider is reported and logged",
          "[CloudChatClient]") {
  std::string deadBase;
  {
    FakeProvider gone([](const std::string&, const nlohmann::json&, httplib::Response&) {});
    deadBase = gone.apiBase();
  }
  Harness h;
  CloudChatOptions options;
  options.apiBase = deadBase;
  options.api = "auto";
  options.log = [&](ChatLogLevel level, const std::string& m) { h.lines.push_back({level, m}); };
  CloudChatClient client(std::move(options));
  REQUIRE_THROWS_WITH(client.complete(conversation(), {}, {}),
                      ContainsSubstring("POST /v1/chat/completions: HTTP request failed"));
  REQUIRE(h.count(ChatLogLevel::Warning, "HTTP request failed") == 1);
}

TEST_CASE("CloudChatClient: user_agent replaces the default User-Agent on both APIs",
          "[CloudChatClient]") {
  FakeProvider provider([](const std::string& path, const nlohmann::json&, httplib::Response& res) {
    if (path == kChatPath) chatDisabled(res);
    else responsesStream(res, "ok");
  });
  Harness h;
  CloudChatOptions options;
  options.apiBase = provider.apiBase();
  options.userAgent = "example-client/1.0";
  CloudChatClient client(std::move(options));
  REQUIRE(client.complete(conversation(), {}, {}).content == "ok");
  const auto requests = provider.requests();
  REQUIRE(requests.size() == 2);
  for (const auto& r : requests) REQUIRE(r.userAgent == "example-client/1.0");

  FakeProvider plain([](const std::string&, const nlohmann::json&, httplib::Response& res) {
    chatStream(res, "ok");
  });
  h.client(plain, "auto")->complete(conversation(), {}, {});
  // httplib adds its own User-Agent only to requests without a
  // content receiver; these always have one, so none is sent by default.
  REQUIRE(plain.requests().at(0).userAgent.empty());
}

TEST_CASE("CloudChatClient: an unknown api value is refused", "[CloudChatClient]") {
  CloudChatOptions options;
  options.api = "completions";
  REQUIRE_THROWS_WITH(CloudChatClient(std::move(options)), ContainsSubstring("llm.api must be"));
}

TEST_CASE("CloudChatClient: api_base trailing slashes are dropped", "[CloudChatClient]") {
  FakeProvider provider([](const std::string&, const nlohmann::json&, httplib::Response& res) {
    chatStream(res, "ok");
  });
  CloudChatOptions options;
  options.apiBase = provider.apiBase() + "//";
  options.api = "chat_completions";
  CloudChatClient client(std::move(options));
  REQUIRE(client.complete(conversation(), {}, {}).content == "ok");
  REQUIRE(provider.hits(kChatPath) == 1);
}

TEST_CASE("CloudChatClient: a malformed api_base is refused with a message naming it",
          "[CloudChatClient]") {
  using Catch::Matchers::Equals;
  const auto refusal = [](std::string base) {
    CloudChatOptions options;
    options.apiBase = std::move(base);
    try {
      CloudChatClient client(std::move(options));
    } catch (const std::runtime_error& e) {
      return std::string(e.what());
    }
    return std::string("accepted");
  };
  REQUIRE_THAT(refusal("example.com/v1"),
               Equals("CloudChatClient: llm.api_base must be an absolute http(s) URL "
                      "(got \"example.com/v1\")"));
  REQUIRE_THAT(refusal("ftp://example.com/v1"),
               Equals("CloudChatClient: llm.api_base must use http or https "
                      "(got scheme \"ftp\")"));
  REQUIRE_THAT(refusal("https://"),
               Equals("CloudChatClient: llm.api_base must be an absolute http(s) URL "
                      "(got \"https:\")"));
  REQUIRE_THAT(refusal("https:///v1"),
               Equals("CloudChatClient: llm.api_base has no host (got \"https:///v1\")"));
  REQUIRE(refusal("http://127.0.0.1:9") == "accepted");
}
