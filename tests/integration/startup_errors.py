#!/usr/bin/env python3
"""wiki-server and wiki-mcp report a startup failure and exit with status 1.

A vault or database path that cannot be created (here: a path that runs
through a regular file, which fails for root too) must produce an error
message on stderr and exit status 1 in every mode, never an uncaught
exception that aborts the process.

Usage: startup_errors.py /path/to/wiki-server /path/to/wiki-mcp
"""

import pathlib
import re
import subprocess
import sys
import tempfile

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
EXPECTED_EXIT_STATUS = 1
failures = 0


def check(desc, cond, detail=""):
    global failures
    if cond:
        print(f"ok    {desc}")
    else:
        failures += 1
        print(f"FAIL  {desc}\n      {detail}")


def write_config(workdir, vault_dir):
    example = (REPO_ROOT / "config.example.toml").read_text()
    config, vault_subs = re.subn(r'(?m)^path = ".*"$', f'path = "{vault_dir}"', example)
    config, db_subs = re.subn(r'(?m)^db_path = ".*"$', f'db_path = "{vault_dir}/.index.db"', config)
    if vault_subs != 1 or db_subs != 1:
        sys.exit(f"config.example.toml changed shape: vault path lines={vault_subs}, db_path lines={db_subs}")
    (workdir / "config.toml").write_text(config)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    server = str(pathlib.Path(sys.argv[1]).resolve())
    mcp = str(pathlib.Path(sys.argv[2]).resolve())

    with tempfile.TemporaryDirectory() as tmp:
        workdir = pathlib.Path(tmp)
        blocker = workdir / "blocker"
        blocker.write_text("a regular file where a directory is expected\n")
        write_config(workdir, blocker / "vault")

        cases = {
            "wiki-server --create-admin": [server, "--create-admin"],
            "wiki-server --reindex": [server, "--reindex"],
            "wiki-server start": [server],
            "wiki-mcp start": [mcp],
        }
        for name, command in cases.items():
            proc = subprocess.run(
                command,
                cwd=workdir,
                input="admin\nsome-long-password\nsome-long-password\n",
                capture_output=True,
                text=True,
                timeout=30,
            )
            stderr = proc.stderr
            check(f"{name}: exits with status {EXPECTED_EXIT_STATUS}",
                  proc.returncode == EXPECTED_EXIT_STATUS,
                  f"exit status {proc.returncode}; stderr tail: {stderr[-300:]!r}")
            check(f"{name}: no uncaught exception",
                  "terminat" not in stderr and "uncaught" not in stderr,
                  f"stderr tail: {stderr[-300:]!r}")
            check(f"{name}: error names the path",
                  "blocker" in stderr,
                  f"stderr tail: {stderr[-300:]!r}")

        # An upgrade mustn't stop a server over a level that used to be ignored.
        write_config(workdir, workdir / "vault")
        config = workdir / "config.toml"
        valid = config.read_text()
        for level in ("trace", "debug", "info", "warn", "error", "warning"):
            text, subs = re.subn(r'(?m)^level = "info"', f'level = "{level}"', valid)
            if subs != 1:
                sys.exit(f"config.example.toml changed shape: log level lines={subs}")
            config.write_text(text)
            proc = subprocess.run([server, "--reindex"], cwd=workdir, capture_output=True,
                                  text=True, timeout=30)
            warned = f'unknown [log] level "{level}", using "info"' in proc.stdout
            check(f"[log] level = {level}: runs, warns only if unknown",
                  proc.returncode == 0 and warned == (level == "warning"),
                  f"exit status {proc.returncode}; output: {(proc.stdout + proc.stderr)[-300:]!r}")

    if failures:
        print(f"\n{failures} check(s) failed")
        sys.exit(1)
    print("\nall checks passed")


if __name__ == "__main__":
    main()
