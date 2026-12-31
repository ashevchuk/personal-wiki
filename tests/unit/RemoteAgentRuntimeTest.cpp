#include "index/CalendarQueries.h"
#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/IndexUpdater.h"
#include "index/McpAuditLog.h"
#include "index/NavQueries.h"
#include "llm/RemoteAgentRuntime.h"
#include "vault/DocumentService.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

namespace fs = std::filesystem;
using namespace wikicore;

namespace {

class TempEnv {
 public:
  TempEnv()
      : root_(fs::temp_directory_path() /
              fs::path("wiki-remote-agent-test-" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    fs::remove_all(root_);
    fs::create_directories(root_ / "vault");
  }
  ~TempEnv() { fs::remove_all(root_); }
  TempEnv(const TempEnv&) = delete;
  TempEnv& operator=(const TempEnv&) = delete;
  fs::path vaultRoot() const { return root_ / "vault"; }
  fs::path dbPath() const { return root_ / "index.db"; }

 private:
  fs::path root_;
};

class ScriptedChatClient : public llm::ChatClient {
 public:
  std::vector<llm::ChatCompletion> replies;
  std::size_t index = 0;
  std::vector<llm::ChatMessage> lastMessages;

  llm::ChatCompletion complete(const std::vector<llm::ChatMessage>& messages,
                               const nlohmann::json&, const llm::ChatDeltaFn&) override {
    lastMessages = messages;
    if (index >= replies.size()) {
      llm::ChatCompletion done;
      done.content = "done";
      return done;
    }
    return replies[index++];
  }
};

llm::ChatCompletion toolCall(const std::string& name, const std::string& args) {
  llm::ChatCompletion c;
  llm::ToolCall call;
  call.id = "call-" + name;
  call.name = name;
  call.arguments = args;
  c.toolCalls.push_back(call);
  return c;
}

llm::ChatCompletion textReply(const std::string& text) {
  llm::ChatCompletion c;
  c.content = text;
  return c;
}

struct Fixture {
  TempEnv env;
  index::Database db{env.dbPath()};
  index::IndexUpdater indexUpdater{db};
  index::SnapshotStore snapshots{db};
  vault::VaultRepository repo{env.vaultRoot()};
  vault::DocumentService documents{repo, indexUpdater, snapshots};
  index::FtsSearch search{db};
  index::NavQueries nav{db};
  index::CalendarQueries calendar{db};
  index::McpAuditLog auditLog{db};

  Fixture() { db.migrate(); }
};

}  // namespace

TEST_CASE("RemoteAgentRuntime: create_document on the first tool call, audited "
          "with the token's label",
          "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  chat.replies.push_back(toolCall(
      "create_document",
      R"({"path":"notes/a.md","title":"A","body":"hello","visibility":"private"})"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn =
      agent.run({llm::ChatMessage{"user", "create a note called A", "", {}}}, "tray-app");

  REQUIRE(turn.documentsCreated == std::vector<std::string>{"notes/a.md"});
  REQUIRE(turn.reply == "Created notes/a.md");

  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 1);
  REQUIRE(entries[0].toolName == "remote-agent:create_document");
  REQUIRE(entries[0].success);
  REQUIRE(entries[0].tokenLabel == "tray-app");
}

TEST_CASE("RemoteAgentRuntime: create_document with type skill is refused, fed back to "
          "the model, and audited as a failure",
          "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  chat.replies.push_back(toolCall(
      "create_document", R"({"path":"notes/s.md","title":"S","body":"x","type":"Skill"})"));
  chat.replies.push_back(textReply("could not create it"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "create a skill", "", {}}}, "tray-app");

  REQUIRE(turn.documentsCreated.empty());
  REQUIRE_FALSE(fs::exists(f.env.vaultRoot() / "notes" / "s.md"));
  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 1);
  REQUIRE(entries[0].toolName == "remote-agent:create_document");
  REQUIRE_FALSE(entries[0].success);
  REQUIRE(entries[0].detail == "skill documents are read-only over MCP");
}

TEST_CASE("RemoteAgentRuntime: a path collision is fed back to the model, which "
          "retries at a different path instead of failing the turn",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput existing;
  existing.title = "Existing";
  existing.body = "already here";
  f.documents.create("notes/a.md", existing);

  ScriptedChatClient chat;
  chat.replies.push_back(
      toolCall("create_document", R"({"path":"notes/a.md","title":"A","body":"x"})"));
  chat.replies.push_back(
      toolCall("create_document", R"({"path":"notes/a-2.md","title":"A","body":"x"})"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "create A", "", {}}}, "tray-app");

  REQUIRE(turn.documentsCreated == std::vector<std::string>{"notes/a-2.md"});

  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 2);
  // Newest first: the successful retry, then the original collision.
  REQUIRE(entries[0].success);
  REQUIRE_FALSE(entries[1].success);
}

TEST_CASE("RemoteAgentRuntime: search_documents results reach the model with "
          "plain markdown emphasis, not raw FTS5 match-marker bytes",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput existing;
  existing.title = "Smart Pointers Cheat Sheet";
  existing.visibility = "private";
  existing.tags = {"lang/cpp"};
  existing.body = "unique_ptr owns a value; shared_ptr shares it with others.\n";
  f.documents.create("notes/smart-pointers.md", existing);

  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("search_documents", R"({"query":"smart pointers"})"));
  chat.replies.push_back(textReply("You already have notes/smart-pointers.md for that."));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn =
      agent.run({llm::ChatMessage{"user", "create a smart pointers note", "", {}}}, "tray-app");

  REQUIRE(turn.documentsCreated.empty());
  REQUIRE(turn.reply == "You already have notes/smart-pointers.md for that.");

  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 1);
  REQUIRE(entries[0].toolName == "remote-agent:search_documents");
  for (char c : entries[0].detail) {
    REQUIRE(static_cast<unsigned char>(c) != 0x01);
    REQUIRE(static_cast<unsigned char>(c) != 0x02);
  }
}

TEST_CASE("RemoteAgentRuntime: get_document on a real document, and on a miss",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput existing;
  existing.title = "Existing";
  existing.body = "body text";
  f.documents.create("notes/a.md", existing);

  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("get_document", R"({"id_or_path":"notes/a.md"})"));
  chat.replies.push_back(toolCall("get_document", R"({"id_or_path":"notes/missing.md"})"));
  chat.replies.push_back(textReply("ok"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "what's in notes/a.md?", "", {}}},
                               "tray-app");

  REQUIRE(turn.reply == "ok");
  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 2);
  // Newest first: the miss, then the hit.
  REQUIRE_FALSE(entries[0].success);
  REQUIRE(entries[1].success);
  REQUIRE(entries[1].path == "notes/a.md");
}

TEST_CASE("RemoteAgentRuntime: list_tags and an unknown tool name are both "
          "handled without throwing",
          "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("list_tags", "{}"));
  chat.replies.push_back(toolCall("update_document", R"({"path":"x"})"));
  chat.replies.push_back(textReply("done"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "what tags exist?", "", {}}}, "tray-app");

  REQUIRE(turn.reply == "done");
  REQUIRE(turn.documentsCreated.empty());
}

TEST_CASE("RemoteAgentRuntime: hitting the step limit without ever writing "
          "returns a fallback reply instead of hanging or throwing",
          "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  for (int i = 0; i < 10; ++i) {
    chat.replies.push_back(toolCall("list_tags", "{}"));
  }

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "loop forever", "", {}}}, "tray-app");

  REQUIRE(turn.documentsCreated.empty());
  REQUIRE_FALSE(turn.reply.empty());
}

TEST_CASE("RemoteAgentRuntime: wrong-type tool arguments from the model are fed back as an "
          "error instead of ending the turn",
          "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("search_documents", R"({"query":5})"));
  chat.replies.push_back(toolCall("get_document", R"({"id_or_path":[]})"));
  chat.replies.push_back(toolCall("create_document", R"({"path":123,"title":{}})"));
  chat.replies.push_back(textReply("gave up"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  llm::RemoteAgentTurn turn;
  REQUIRE_NOTHROW(turn = agent.run({llm::ChatMessage{"user", "do things", "", {}}}, "tray-app"));
  REQUIRE(turn.documentsCreated.empty());
  REQUIRE(turn.reply == "gave up");
}

TEST_CASE("RemoteAgentRuntime: create_document stores due and recur", "[RemoteAgentRuntime]") {
  Fixture f;
  ScriptedChatClient chat;
  chat.replies.push_back(toolCall(
      "create_document",
      R"({"path":"tasks/internet.md","title":"Pay internet","body":"x","type":"task",)"
      R"("due":"2026-12-05","recur":"monthly"})"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  agent.run({llm::ChatMessage{"user", "remind me to pay internet on the 5th", "", {}}},
            "tray-app");

  const auto fm = f.documents.get("tasks/internet.md").frontMatter;
  REQUIRE(fm.due == "2026-12-05");
  REQUIRE(fm.recur == "monthly");
}

TEST_CASE("RemoteAgentRuntime: complete_task closes one occurrence and ends the turn",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput task;
  task.title = "Pay internet";
  task.type = "task";
  task.due = "2020-01-05";
  task.recur = "monthly";
  task.done = "2020-01-05";
  f.documents.create("tasks/internet.md", task);

  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("complete_task", R"({"path":"tasks/internet.md"})"));
  chat.replies.push_back(toolCall("complete_task", R"({"path":"tasks/internet.md"})"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn =
      agent.run({llm::ChatMessage{"user", "paid the internet", "", {}}}, "tray-app");

  REQUIRE(f.documents.get("tasks/internet.md").frontMatter.done == "2020-02-05");
  REQUIRE(turn.reply.rfind("Closed tasks/internet.md through 2020-02-05", 0) == 0);
  REQUIRE(chat.index == 1);
  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 1);
  REQUIRE(entries[0].toolName == "remote-agent:complete_task");
  REQUIRE(entries[0].success);
  REQUIRE(entries[0].tokenLabel == "tray-app");
}

TEST_CASE("RemoteAgentRuntime: complete_task on a non-task is fed back to the model",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput note;
  note.title = "Note";
  note.type = "note";
  f.documents.create("notes/n.md", note);

  ScriptedChatClient chat;
  chat.replies.push_back(toolCall("complete_task", R"({"path":"notes/n.md"})"));
  chat.replies.push_back(textReply("that is not a task"));

  llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar, f.indexUpdater,
                                f.auditLog, "");
  const auto turn = agent.run({llm::ChatMessage{"user", "done with notes/n", "", {}}}, "tray-app");

  REQUIRE(turn.reply == "that is not a task");
  REQUIRE(f.documents.get("notes/n.md").frontMatter.done.empty());
  const auto entries = f.auditLog.listRecent(10);
  REQUIRE(entries.size() == 1);
  REQUIRE_FALSE(entries[0].success);
  REQUIRE(entries[0].detail == "not a task");
}

TEST_CASE("RemoteAgentRuntime: list_documents and search_documents report and filter by "
          "visibility",
          "[RemoteAgentRuntime]") {
  Fixture f;
  vault::DocumentInput pub;
  pub.title = "Public Gadget";
  pub.visibility = "public";
  pub.body = "gadget notes";
  f.documents.create("notes/public.md", pub);
  vault::DocumentInput priv;
  priv.title = "Private Gadget";
  priv.visibility = "private";
  priv.body = "gadget notes";
  f.documents.create("notes/private.md", priv);

  auto toolResult = [&](const std::string& name, const std::string& args) {
    ScriptedChatClient chat;
    chat.replies.push_back(toolCall(name, args));
    chat.replies.push_back(textReply("ok"));
    llm::RemoteAgentRuntime agent(chat, f.documents, f.search, f.nav, f.calendar,
                                  f.indexUpdater, f.auditLog, "");
    agent.run({llm::ChatMessage{"user", "list", "", {}}}, "tray-app");
    REQUIRE_FALSE(chat.lastMessages.empty());
    REQUIRE(chat.lastMessages.back().role == "tool");
    return chat.lastMessages.back().content;
  };

  SECTION("unfiltered list carries each document's visibility") {
    const auto arr = nlohmann::json::parse(toolResult("list_documents", "{}"));
    REQUIRE(arr.size() == 2);
    for (const auto& item : arr) {
      const std::string expected =
          item["path"] == "notes/public.md" ? "public" : "private";
      REQUIRE(item["visibility"] == expected);
    }
  }

  SECTION("list filtered to public") {
    const auto arr =
        nlohmann::json::parse(toolResult("list_documents", R"({"visibility":"public"})"));
    REQUIRE(arr.size() == 1);
    REQUIRE(arr[0]["path"] == "notes/public.md");
  }

  SECTION("search filtered to private") {
    const auto arr = nlohmann::json::parse(
        toolResult("search_documents", R"({"query":"gadget","visibility":"private"})"));
    REQUIRE(arr.size() == 1);
    REQUIRE(arr[0]["path"] == "notes/private.md");
    REQUIRE(arr[0]["visibility"] == "private");
  }

  SECTION("an unknown value is a correctable error, not an ignored filter") {
    REQUIRE(toolResult("list_documents", R"({"visibility":"secret"})").rfind("error:", 0) == 0);
  }

  SECTION("get_document reports visibility") {
    REQUIRE(toolResult("get_document", R"({"id_or_path":"notes/public.md"})")
                .find("Visibility: public\n") != std::string::npos);
  }
}
