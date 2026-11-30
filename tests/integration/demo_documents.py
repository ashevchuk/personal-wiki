#!/usr/bin/env python3
"""The documents in demo/ work in a real wiki, and docs/demo.md matches them.

Copies demo/ into an empty vault, starts wiki-server and checks that every
block, query, link and attachment works, that nothing is public and that
nothing shows up in the current calendar or the open lists.

Usage: demo_documents.py /path/to/wiki-server
"""

import datetime
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import urllib.parse

import security_e2e as e2e

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
DEMO = REPO_ROOT / "demo"
GUIDE = REPO_ROOT / "docs" / "demo.md"
# links-a.md links to this on purpose, to show a missing document.
MISSING_DOCUMENT = "demo/not-written-yet.md"
PASSWORD = "SuperSecret123"

e2e.PORT = 8197
check = e2e.check


def front_matter_and_body(path):
    _, front_matter, body = path.read_text().split("---\n", 2)
    return front_matter, body


def field(front_matter, name):
    match = re.search(rf"(?m)^{name}: (.*)$", front_matter)
    return match.group(1).strip('"') if match else ""


def fences(body, *names):
    """The contents of the fenced blocks with one of these info strings."""
    return [text for name, text in re.findall(r"(?ms)^```(\S*)\n(.*?)^```$", body)
            if name in names]


def without_code(body):
    return re.sub(r"`[^`\n]*`", "", re.sub(r"(?ms)^```.*?^```$", "", body))


def check_guide(documents):
    links = re.findall(r"\]\(([^)#\s]+)(?:#[^)]*)?\)", without_code(GUIDE.read_text()))
    # Link texts are code (`name.md`), so read the table links separately.
    links += re.findall(r"\]\((\.\./demo/[^)]+)\)", GUIDE.read_text())
    relative = {link for link in links if "://" not in link and "<" not in link}
    broken = sorted(link for link in relative if not (GUIDE.parent / link).resolve().exists())
    check("every relative link in docs/demo.md exists", relative and not broken,
          f"broken={broken}")
    linked = {(GUIDE.parent / link).resolve() for link in relative}
    unlinked = [d.name for d in documents if d.resolve() not in linked]
    check("docs/demo.md links to every demo document", not unlinked, f"unlinked={unlinked}")


def check_document(admin, anon, path):
    vault_path = f"demo/{path.name}"
    front_matter, body = front_matter_and_body(path)
    check(f"{path.name}: private, no id",
          "visibility: private\n" in front_matter and not re.search(r"(?m)^id:", front_matter))
    status, _, _ = anon.get(f"/api/documents/{vault_path}")
    check(f"{path.name}: anonymous -> 404", status == 404, f"got {status}")

    status, _, document = admin.get_json(f"/api/documents/{vault_path}?content=html")
    html = next((v for v in (document or {}).values() if isinstance(v, str) and "<p>" in v), "")
    check(f"{path.name}: renders", status == 200 and html, f"got {status}")

    # Invalid YAML (an unquoted ": " in a title) makes the server drop every
    # field and treat the document as private.
    for name in ("title", "type", "created", "updated", "due"):
        check(f"{path.name}: the server reads its {name}",
              document.get(name, "") == field(front_matter, name),
              f"server={document.get(name)!r} file={field(front_matter, name)!r}")
    check(f"{path.name}: the server reads its tags", document.get("tags") == ["demo"],
          f"got {document.get('tags')!r}")
    check(f"{path.name}: has dates for sorting", field(front_matter, "updated"))

    prose = without_code(body)
    expected = {
        '<pre class="mermaid">': len(fences(body, "mermaid")),
        'class="circuit-embed"': len(fences(body, "circuit")),
        'class="math-display"': len(fences(body, "math", "latex")),
        '<pre class="query">': len(fences(body, "query")),
        'class="youtube-embed"': len(re.findall(r"!\[youtube\]\(", prose)),
    }
    found = {marker: html.count(marker) for marker in expected}
    check(f"{path.name}: every block is rendered", found == expected,
          f"expected={expected} found={found}")

    for query in fences(body, "query"):
        status, _, result = admin.get_json("/api/query?" + urllib.parse.urlencode({"q": query}))
        check(f"{path.name}: query returns rows: {query.strip().splitlines()}",
              status == 200 and result["rows"], f"got {status}: {result!r}")

    for target in re.findall(r"\[\[([^\]|]+)", prose):
        target = target if target.endswith(".md") else target + ".md"
        exists = (REPO_ROOT / target).is_file()
        check(f"{path.name}: [[{target}]]", exists != (target == MISSING_DOCUMENT))

    for asset in re.findall(r"\]\((assets/[^)]+)\)", prose):
        status, headers, content = admin.get("/" + asset)
        source = REPO_ROOT / asset.removeprefix("assets/")
        check(f"{path.name}: {asset} is served",
              status == 200 and content == source.read_bytes()
              and headers.get("Content-Type", headers.get("content-type", "")) == "image/png",
              f"got {status} {headers}")


def check_no_clutter(admin):
    for query in ("tasks: open", "tasks: overdue", "todos: open"):
        status, _, result = admin.get_json("/api/query?" + urllib.parse.urlencode({"q": query}))
        check(f"demo adds nothing to '{query}'", status == 200 and result["rows"] == [],
              f"got {status}: {result!r}")

    def events(start, end):
        status, _, result = admin.get_json(f"/api/calendar?start={start}&end={end}")
        if status != 200:
            return None
        return len(result if isinstance(result, list) else next(iter(result.values())))

    today = datetime.date.today()
    current = events(today - datetime.timedelta(days=60), today + datetime.timedelta(days=365))
    past = events("2025-01-01", "2025-02-28")
    check("demo events are in January 2025 only (3 occurrences and the task)",
          past == 4 and current == 0, f"past={past} current={current}")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    server_bin = os.path.abspath(sys.argv[1])
    documents = sorted(DEMO.glob("*.md"))
    check("demo/ has documents", bool(documents))
    check_guide(documents)

    sandbox = pathlib.Path(tempfile.mkdtemp(prefix="wiki-demo-documents-"))
    server = None
    try:
        shutil.copytree(DEMO, sandbox / "vault" / "demo")
        shutil.copytree(REPO_ROOT / "static", sandbox / "static")
        (sandbox / "config.toml").write_text(f"""
[server]
listen_addr = "{e2e.HOST}"
port = {e2e.PORT}
threads = 2
[vault]
path = "{sandbox}/vault"
[index]
db_path = "{sandbox}/index.db"
[log]
level = "warn"
""")
        subprocess.run([server_bin, "--create-admin"], cwd=sandbox, text=True, check=True,
                       capture_output=True, input=f"admin\n{PASSWORD}\n{PASSWORD}\n")
        subprocess.run([server_bin, "--reindex"], cwd=sandbox, check=True, capture_output=True)
        with open(sandbox / "server.log", "w") as log:
            server = subprocess.Popen([server_bin], cwd=sandbox, stdout=log,
                                      stderr=subprocess.STDOUT)
        if not e2e.wait_for_healthz():
            sys.exit("server never became healthy:\n" + (sandbox / "server.log").read_text())

        anon = e2e.Client(e2e.HOST, e2e.PORT)
        admin = e2e.Client(e2e.HOST, e2e.PORT)
        status, _, _ = admin.post_json("/api/login", {"username": "admin", "password": PASSWORD})
        check("login", status == 200, f"got {status}")
        _, _, seen = anon.get_json("/api/search")
        check("anonymous visitors see no demo document", seen["total"] == 0, f"{seen!r}")
        _, _, seen = admin.get_json("/api/search")
        check("every demo document is indexed", seen["total"] == len(documents),
              f"total={seen['total']} files={len(documents)}")

        for path in documents:
            check_document(admin, anon, path)
        check_no_clutter(admin)

        unchanged = all((sandbox / "vault" / "demo" / d.name).read_bytes() == d.read_bytes()
                        for d in documents)
        check("the server didn't rewrite the copied documents", unchanged)
    finally:
        if server:
            server.send_signal(signal.SIGTERM)
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
        shutil.rmtree(sandbox, ignore_errors=True)

    if e2e.FAILURES:
        print(f"\n{len(e2e.FAILURES)} check(s) failed")
        return 1
    print("\nAll demo checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
