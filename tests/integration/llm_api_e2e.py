#!/usr/bin/env python3
"""
End-to-end checks for [llm] API selection against a real wiki-server
process and a fake OpenAI-style provider on 127.0.0.1:

- api = "auto" switches to /responses when /chat/completions says it is
  turned off, keeps that choice, and logs it; Chat, Draft and
  POST /mcp/agent all complete a tool-calling turn through it.
- api = "auto" stays on /chat/completions when it works.
- When neither API works, the Chat and Draft panels get one error naming
  both answers, the server log gets a warning, and /mcp/agent returns a
  generic 502 without the provider's text.
- An explicit api = "responses" never calls /chat/completions.
- An unknown api value stops startup with exit code 1.

Written for Python 3.5 (no f-strings), so it also runs on old SBC
distributions against the installed binary.

Usage: llm_api_e2e.py <path-to-wiki-server-binary> [static-dir]
"""
import http.client
import http.server
import json
import os
import shutil
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

HOST = "127.0.0.1"
KEY_ENV = "WIKI_E2E_LLM_KEY"
KEY_VALUE = "e2e-placeholder-key"
ADMIN_PASSWORD = "SuperSecret123"

FAILURES = []


def check(desc, cond, detail=""):
    if cond:
        print("OK   " + desc)
    else:
        print("FAIL " + desc + (" (" + detail + ")" if detail else ""))
        FAILURES.append(desc)


def free_port():
    s = socket.socket()
    s.bind((HOST, 0))
    port = s.getsockname()[1]
    s.close()
    return port


# --- Fake provider --------------------------------------------------------

def saw_alpha(tool_output):
    if "alpha.md" in tool_output:
        return "saw alpha.md"
    return "missed: " + tool_output[:120]


def sse(event):
    return ("event: " + event["type"] + "\ndata: " + json.dumps(event) + "\n\n").encode()


def responses_events(body):
    """A tool call on the first turn, a text answer once the tool result is back."""
    last = body["input"][-1]
    if last.get("type") == "function_call_output":
        text = "responses answer after tool: " + saw_alpha(last["output"])
        return [
            {"type": "response.created", "response": {"status": "in_progress"}},
            {"type": "response.output_text.delta", "output_index": 0, "delta": text[:10]},
            {"type": "response.output_text.delta", "output_index": 0, "delta": text[10:]},
            {"type": "response.completed", "response": {"status": "completed", "output": []}},
        ]
    return [
        {"type": "response.output_item.added", "output_index": 0,
         "item": {"type": "function_call", "id": "fc_1", "call_id": "call_e2e",
                  "name": "search_documents", "arguments": ""}},
        {"type": "response.function_call_arguments.delta", "output_index": 0,
         "delta": "{\"query\":"},
        {"type": "response.function_call_arguments.delta", "output_index": 0,
         "delta": "\"alpha\"}"},
        {"type": "response.completed", "response": {"status": "completed", "output": []}},
    ]


def chat_events(body):
    last = body["messages"][-1]
    if last.get("role") == "tool":
        text = "chat answer after tool: " + saw_alpha(last["content"])
        return [{"choices": [{"delta": {"content": text}}]},
                {"choices": [{"finish_reason": "stop", "delta": {}}]}]
    return [{"choices": [{"delta": {"tool_calls": [
                {"index": 0, "id": "call_chat", "type": "function",
                 "function": {"name": "search_documents",
                              "arguments": "{\"query\":\"alpha\"}"}}]}}]},
            {"choices": [{"finish_reason": "tool_calls", "delta": {}}]}]


def error_body(code, message):
    return json.dumps({"error": {"message": message, "type": "invalid_request_error",
                                 "code": code}}).encode()


class Provider(object):
    def __init__(self):
        self.mode = "responses_only"
        self.requests = []
        self.lock = threading.Lock()

    def hits(self, path):
        with self.lock:
            return sum(1 for r in self.requests if r["path"] == path)

    def last(self, path):
        with self.lock:
            matching = [r for r in self.requests if r["path"] == path]
        return matching[-1] if matching else None


class ThreadingServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def make_handler(provider):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def send_json(self, status, payload):
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def send_stream(self, chunks):
            # Chunked, as real providers stream.
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for chunk in chunks:
                self.wfile.write(("%x\r\n" % len(chunk)).encode() + chunk + b"\r\n")
                self.wfile.flush()
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()

        def do_POST(self):
            raw = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            body = json.loads(raw.decode("utf-8"))
            with provider.lock:
                provider.requests.append({"path": self.path, "body": body,
                                          "auth": self.headers.get("Authorization", ""),
                                          "ua": self.headers.get("User-Agent", "")})
            mode = provider.mode
            if self.path == "/v1/chat/completions":
                if mode == "chat_only":
                    chunks = [("data: " + json.dumps(c) + "\n\n").encode()
                              for c in chat_events(body)]
                    self.send_stream(chunks + [b"data: [DONE]\n\n"])
                else:
                    self.send_json(400, error_body(
                        "chat_completions_disabled",
                        "Chat Completions is disabled for this API; use /v1/responses"))
            elif self.path == "/v1/responses":
                if mode == "responses_only":
                    self.send_stream([sse(e) for e in responses_events(body)])
                elif mode == "both_down":
                    self.send_json(401, error_body("invalid_api_key",
                                                   "Incorrect API key provided"))
                else:
                    self.send_json(404, b"404 page not found")
            else:
                self.send_json(404, b"404 page not found")

    return Handler


# --- wiki-server ----------------------------------------------------------

class Client(object):
    def __init__(self, port):
        self.port = port
        self.cookies = {}

    def request(self, method, path, obj=None, headers=None):
        conn = http.client.HTTPConnection(HOST, self.port, timeout=10)
        h = dict(headers or {})
        if self.cookies:
            h["Cookie"] = "; ".join(k + "=" + v for k, v in self.cookies.items())
        data = None
        if obj is not None:
            data = json.dumps(obj).encode()
            h["Content-Type"] = "application/json"
        try:
            conn.request(method, path, body=data, headers=h)
            resp = conn.getresponse()
            content = resp.read().decode("utf-8", "replace")
            for name, value in resp.getheaders():
                if name.lower() == "set-cookie":
                    kv = value.split(";", 1)[0]
                    if "=" in kv:
                        k, v = kv.split("=", 1)
                        self.cookies[k] = v
            return resp.status, content
        finally:
            conn.close()


class Wiki(object):
    def __init__(self, server_bin, static_dir, provider_port, api, user_agent=""):
        self.sandbox = tempfile.mkdtemp(prefix="wiki-llm-e2e-")
        self.port = free_port()
        self.log_path = os.path.join(self.sandbox, "server.log")
        vault = os.path.join(self.sandbox, "vault")
        os.makedirs(os.path.join(vault, "notes"))
        with open(os.path.join(vault, "notes", "alpha.md"), "w") as f:
            f.write("---\ntitle: Alpha note\nvisibility: private\n---\nalpha content\n")
        api_line = 'api = "' + api + '"\n' if api is not None else ""
        if user_agent:
            api_line += 'user_agent = "' + user_agent + '"\n'
        with open(os.path.join(self.sandbox, "config.toml"), "w") as f:
            f.write("[server]\nlisten_addr = \"" + HOST + "\"\nport = " + str(self.port) +
                    "\nthreads = 2\n[vault]\npath = \"" + vault + "\"\n[index]\ndb_path = \"" +
                    self.sandbox + "/index.db\"\n[mcp]\nscope = \"admin\"\n[log]\nlevel = \"info\"\n"
                    "[llm]\nprovider = \"cloud\"\napi_key_env = \"" + KEY_ENV + "\"\n"
                    "api_base = \"http://" + HOST + ":" + str(provider_port) + "/v1\"\n"
                    "model = \"e2e-model\"\n" + api_line)
        shutil.copytree(static_dir, os.path.join(self.sandbox, "static"))
        self.server_bin = server_bin
        self.proc = None
        self.env = dict(os.environ)
        self.env[KEY_ENV] = KEY_VALUE

    def create_admin(self):
        proc = subprocess.Popen([self.server_bin, "--create-admin"], cwd=self.sandbox,
                                env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, universal_newlines=True)
        out, _ = proc.communicate("admin\n" + ADMIN_PASSWORD + "\n" + ADMIN_PASSWORD + "\n",
                                  timeout=60)
        return proc.returncode, out

    def start(self):
        self.proc = subprocess.Popen([self.server_bin], cwd=self.sandbox, env=self.env,
                                     stdout=open(self.log_path, "w"), stderr=subprocess.STDOUT)
        deadline = time.time() + 60
        while time.time() < deadline:
            if self.proc.poll() is not None:
                return False
            try:
                status, _ = Client(self.port).request("GET", "/healthz")
                if status == 200:
                    return True
            except OSError:
                pass
            time.sleep(0.2)
        return False

    def run_to_exit(self, timeout=60):
        proc = subprocess.Popen([self.server_bin], cwd=self.sandbox, env=self.env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                universal_newlines=True)
        try:
            out, _ = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
            return None, out
        return proc.returncode, out

    def log(self):
        with open(self.log_path) as f:
            return f.read()

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    def cleanup(self):
        self.stop()
        if FAILURES and os.path.exists(self.log_path):
            print("--- server.log tail ---")
            print("".join(self.log().splitlines(True)[-20:]))
        shutil.rmtree(self.sandbox, ignore_errors=True)


def login(wiki):
    admin = Client(wiki.port)
    status, _ = admin.request("POST", "/api/login",
                              {"username": "admin", "password": ADMIN_PASSWORD})
    check("admin login -> 200", status == 200, "got " + str(status))
    # The startup index runs in the background; the tool call below
    # searches for this document.
    deadline = time.time() + 30
    indexed = False
    while time.time() < deadline and not indexed:
        _, body = admin.request("GET", "/api/search?q=alpha")
        indexed = "alpha.md" in body
        if not indexed:
            time.sleep(0.2)
    check("vault indexed", indexed)
    return admin, {"X-CSRF-Token": admin.cookies.get("wiki_csrf_token", "")}


def run_session(admin, csrf, payload):
    status, body = admin.request("POST", "/api/agent/sessions", payload, csrf)
    if status != 200:
        return None, "start -> " + str(status) + " " + body
    session = json.loads(body)
    deadline = time.time() + 60
    while session["status"] == "running" and time.time() < deadline:
        time.sleep(0.2)
        _, body = admin.request("GET", "/api/agent/sessions/" + session["id"])
        session = json.loads(body)
    return session, ""


def follow_up(admin, csrf, session_id, payload):
    status, body = admin.request("POST", "/api/agent/sessions/" + session_id + "/messages",
                                 payload, csrf)
    if status != 200:
        return None, "follow-up -> " + str(status) + " " + body
    deadline = time.time() + 60
    session = {"status": "running"}
    while time.time() < deadline:
        _, body = admin.request("GET", "/api/agent/sessions/" + session_id)
        session = json.loads(body)
        if session["status"] != "running":
            break
        time.sleep(0.2)
    return session, ""


def assistant_text(session):
    return "".join(e["data"].get("text", "") for e in session["events"]
                   if e["type"] == "assistant")


def error_text(session):
    return " ".join(e["data"].get("text", "") for e in session["events"] if e["type"] == "error")


def agent_token(admin, csrf):
    status, _ = admin.request("PUT", "/api/admin/mcp-remote-config",
                              {"enabled": True, "writeEnabled": True}, csrf)
    check("enable remote MCP -> 200", status == 200, "got " + str(status))
    status, body = admin.request("POST", "/api/admin/mcp-remote-config/tokens",
                                 {"label": "llm-e2e"}, csrf)
    check("create token -> 200", status == 200, "got " + str(status))
    created = json.loads(body)
    status, _ = admin.request("POST", "/api/admin/mcp-remote-config/tokens/agent-access",
                              {"id": created["id"], "enabled": True}, csrf)
    check("enable agent access -> 200", status == 200, "got " + str(status))
    return {"Authorization": "Bearer " + created["token"]}


DRAFT_SNAPSHOT = {"path": "notes/new.md", "title": "New", "type": "note", "body": "",
                  "isNew": True, "tags": []}


def scenario_auto_switches(server_bin, static_dir, provider, provider_port):
    print("\n== auto, provider without Chat Completions")
    provider.mode = "responses_only"
    wiki = Wiki(server_bin, static_dir, provider_port, None, "e2e-client/1.0")
    try:
        rc, out = wiki.create_admin()
        check("--create-admin succeeds", rc == 0, out)
        check("server starts with [llm] configured", wiki.start(), wiki.log()[-500:])
        admin, csrf = login(wiki)

        session, err = run_session(admin, csrf, {"kind": "chat", "instruction": "find alpha"})
        check("chat session started", session is not None, err)
        if session is None:
            return
        text = assistant_text(session)
        check("chat turn finished", session["status"] == "done",
              session["status"] + " " + error_text(session))
        check("chat answer came from /responses after the tool ran",
              text.startswith("responses answer after tool:") and "alpha.md" in text, text)
        check("one /chat/completions probe", provider.hits("/v1/chat/completions") == 1,
              str(provider.hits("/v1/chat/completions")))
        check("two /responses turns (tool call, answer)", provider.hits("/v1/responses") == 2,
              str(provider.hits("/v1/responses")))
        sent = provider.last("/v1/responses")
        check("API key sent as a bearer token", sent["auth"] == "Bearer " + KEY_VALUE)
        check("configured user_agent sent on both APIs",
              sent["ua"] == "e2e-client/1.0" and
              provider.last("/v1/chat/completions")["ua"] == "e2e-client/1.0",
              sent["ua"])
        body = sent["body"]
        check("system prompt sent as instructions",
              isinstance(body.get("instructions"), str) and len(body["instructions"]) > 100)
        check("request has store=false and no temperature",
              body.get("store") is False and "temperature" not in body)
        check("tools flattened with strict=false",
              all(t.get("strict") is False and "name" in t for t in body.get("tools", [])))
        kinds = [i.get("type", i.get("role")) for i in body["input"]]
        check("history carries function_call and function_call_output",
              "function_call" in kinds and kinds[-1] == "function_call_output", str(kinds))
        log = wiki.log()
        check("server log names the switch",
              "llm: using the Responses API (POST /v1/responses) because POST "
              "/v1/chat/completions: HTTP 400 (chat_completions_disabled)" in log, log[-800:])

        session2, err = follow_up(admin, csrf, session["id"], {"instruction": "again"})
        check("chat follow-up finished", session2 is not None and session2["status"] == "done",
              err or (session2 or {}).get("status", ""))
        check("follow-up skipped /chat/completions (choice kept)",
              provider.hits("/v1/chat/completions") == 1,
              str(provider.hits("/v1/chat/completions")))

        payload = {"instruction": "write about alpha"}
        payload.update(DRAFT_SNAPSHOT)
        draft, err = run_session(admin, csrf, payload)
        check("draft turn finished via /responses",
              draft is not None and draft["status"] == "done" and
              assistant_text(draft).startswith("responses answer after tool:"),
              err or (draft and (draft["status"] + " " + error_text(draft))) or "")

        auth = agent_token(admin, csrf)
        status, body = admin.request("POST", "/mcp/agent",
                                     {"messages": [{"role": "user", "content": "find alpha"}]},
                                     auth)
        reply = json.loads(body).get("reply", "") if status == 200 else body
        check("/mcp/agent answers through /responses",
              status == 200 and reply.startswith("responses answer after tool:"),
              str(status) + " " + reply[:200])
        check("/mcp/agent has its own detection, logged with its prefix",
              "/mcp/agent: llm: using the Responses API" in wiki.log())
        check("no warnings logged on the working path", "llm request failed" not in wiki.log())
    finally:
        wiki.cleanup()


def scenario_auto_keeps_chat(server_bin, static_dir, provider, provider_port):
    print("\n== auto, provider with Chat Completions")
    provider.mode = "chat_only"
    before_responses = provider.hits("/v1/responses")
    wiki = Wiki(server_bin, static_dir, provider_port, "auto")
    try:
        wiki.create_admin()
        check("server starts", wiki.start(), wiki.log()[-500:])
        admin, csrf = login(wiki)
        session, err = run_session(admin, csrf, {"kind": "chat", "instruction": "find alpha"})
        text = assistant_text(session) if session else err
        check("chat answer came from /chat/completions",
              session is not None and session["status"] == "done" and
              text.startswith("chat answer after tool:") and "alpha.md" in text, text)
        check("/responses never called", provider.hits("/v1/responses") == before_responses)
        last = provider.last("/v1/chat/completions")["body"]
        check("no User-Agent without user_agent",
              provider.last("/v1/chat/completions")["ua"] == "",
              provider.last("/v1/chat/completions")["ua"])
        check("Chat Completions request keeps temperature and messages",
              last.get("temperature") == 0.3 and "messages" in last)
        check("server log names Chat Completions",
              "llm: using the Chat Completions API (POST /v1/chat/completions)" in wiki.log())
    finally:
        wiki.cleanup()


def scenario_nothing_works(server_bin, static_dir, provider, provider_port):
    print("\n== auto, neither API works")
    provider.mode = "both_down"
    wiki = Wiki(server_bin, static_dir, provider_port, None)
    try:
        wiki.create_admin()
        check("server starts", wiki.start(), wiki.log()[-500:])
        admin, csrf = login(wiki)
        session, err = run_session(admin, csrf, {"kind": "chat", "instruction": "hello"})
        shown = error_text(session) if session else err
        check("chat session ends in error", session is not None and session["status"] == "error",
              shown)
        check("chat panel error names both answers",
              "POST /v1/chat/completions: HTTP 400 (chat_completions_disabled)" in shown and
              "then POST /v1/responses: HTTP 401 (invalid_api_key): Incorrect API key provided"
              in shown, shown)
        check("the API key never appears in the panel error", KEY_VALUE not in shown)

        payload = {"instruction": "write"}
        payload.update(DRAFT_SNAPSHOT)
        draft, err = run_session(admin, csrf, payload)
        shown = error_text(draft) if draft else err
        check("draft panel shows the same error",
              draft is not None and draft["status"] == "error" and "invalid_api_key" in shown,
              shown)

        auth = agent_token(admin, csrf)
        status, body = admin.request("POST", "/mcp/agent",
                                     {"messages": [{"role": "user", "content": "hi"}]}, auth)
        check("/mcp/agent -> 502 with a generic message",
              status == 502 and "invalid_api_key" not in body and "agent request failed" in body,
              str(status) + " " + body[:200])

        log = wiki.log()
        check("server log has a warning for each failed request",
              log.count("llm request failed:") >= 3, str(log.count("llm request failed:")))
        check("server log has the provider's error", "invalid_api_key" in log)
        check("the API key never appears in the server log", KEY_VALUE not in log)
    finally:
        wiki.cleanup()


def scenario_explicit_responses(server_bin, static_dir, provider, provider_port):
    print("\n== api = \"responses\"")
    provider.mode = "chat_only"
    before_chat = provider.hits("/v1/chat/completions")
    wiki = Wiki(server_bin, static_dir, provider_port, "responses")
    try:
        wiki.create_admin()
        check("server starts", wiki.start(), wiki.log()[-500:])
        admin, csrf = login(wiki)
        session, err = run_session(admin, csrf, {"kind": "chat", "instruction": "hello"})
        shown = error_text(session) if session else err
        check("missing /responses is reported as such",
              session is not None and session["status"] == "error" and
              "POST /v1/responses: HTTP 404" in shown, shown)
        check("/chat/completions never called",
              provider.hits("/v1/chat/completions") == before_chat)
    finally:
        wiki.cleanup()


def scenario_invalid_api(server_bin, static_dir, provider_port):
    print("\n== unknown api value")
    wiki = Wiki(server_bin, static_dir, provider_port, "completions")
    try:
        rc, out = wiki.run_to_exit()
        check("startup fails with exit code 1", rc == 1, "rc=" + str(rc) + " " + out[-300:])
        check("the error names llm.api", "llm.api must be" in out, out[-300:])
    finally:
        wiki.cleanup()


def main():
    if len(sys.argv) < 2:
        print("usage: llm_api_e2e.py <path-to-wiki-server-binary> [static-dir]", file=sys.stderr)
        return 2
    server_bin = os.path.abspath(sys.argv[1])
    project_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    static_dir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(project_root, "static")

    provider = Provider()
    provider_port = free_port()
    httpd = ThreadingServer((HOST, provider_port), make_handler(provider))
    thread = threading.Thread(target=httpd.serve_forever)
    thread.daemon = True
    thread.start()
    try:
        scenario_auto_switches(server_bin, static_dir, provider, provider_port)
        scenario_auto_keeps_chat(server_bin, static_dir, provider, provider_port)
        scenario_nothing_works(server_bin, static_dir, provider, provider_port)
        scenario_explicit_responses(server_bin, static_dir, provider, provider_port)
        scenario_invalid_api(server_bin, static_dir, provider_port)
    finally:
        httpd.shutdown()

    print("\n" + "=" * 60)
    if FAILURES:
        print(str(len(FAILURES)) + " FAILURE(S):")
        for f in FAILURES:
            print("  - " + f)
        return 1
    print("All LLM API checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
