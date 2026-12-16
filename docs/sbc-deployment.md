# Deployment

Installing `wiki-server`/`wiki-mcp` on a Raspberry Pi, another SBC or any
Linux host: build, install, systemd, TLS, backup, remote MCP, updates.
Docker is covered in [`docker.md`](docker.md); connecting an MCP client in
[`mcp.md`](mcp.md).

Every step below can be run by [`tools/wiki-ops.sh`](wiki-ops.md) instead
of by hand. This document describes what those steps do.

## Choosing a path

| | Prebuilt release (C) | Native build (A) | Cross-compile (B) | Docker |
|---|---|---|---|---|
| Use when | You don't want to build anything | Modern distro, enough CPU/RAM and time | Old distro without a C++20 compiler, or a weak CPU | Modern 64-bit device, no toolchain wanted |
| Toolchain | `curl`, `tar`, `sudo` | Device's GCC/Clang with C++20 | [zig](https://ziglang.org/) on the dev machine | Docker |
| Output | Static musl binary from CI | Dynamically linked against the device's glibc | Static musl binary | Container image |

A static musl binary does not depend on the target's libc, so it runs on
end-of-life systems (e.g. Debian 9, glibc 2.24) where a binary built
against a newer glibc fails with `GLIBC_2.XX not found`. Release binaries
use the same `cross/<triplet>/` toolchains as Path B.

## Path C — Download a prebuilt release binary

[`.github/workflows/release.yml`](../.github/workflows/release.yml)
publishes static `wiki-server`/`wiki-mcp` builds and a `SHA256SUMS` file
with every version tag.

| Triplet | Hardware |
|---|---|
| `arm-musl` | 32-bit ARMv7 (Cortex-A7 class): Pi 2/3 armhf |
| `armv6-musl` | ARM1176JZF-S: Pi 1, Zero, Zero W |
| `aarch64-musl` | 64-bit ARM (Cortex-A53 class): Pi 3/4/5 on a 64-bit OS, other aarch64 boards |
| `x64-musl` | Any x86_64 Linux |

Release binaries include both local and cloud embeddings, so they work
with any `[embeddings]`/`[llm]` provider. For a build without them, build
from source with `-DWIKI_ENABLE_LOCAL_EMBEDDINGS=OFF` /
`-DWIKI_ENABLE_CLOUD_EMBEDDINGS=OFF` (see [`embeddings.md`](embeddings.md)).

**On the device:**

```sh
curl -fsSLO https://raw.githubusercontent.com/ashevchuk/personal-wiki/main/tools/wiki-install.sh
# read the script before running it as root
chmod +x wiki-install.sh
sudo ./wiki-install.sh
```

The script picks the tarball for `uname -m`, checks it against
`SHA256SUMS`, installs into `/opt/wiki` (creating `config.toml` from the
example and a `wiki` system user), installs and starts the systemd unit
and runs `--create-admin`. Options: `--version=vX.Y.Z` (default: latest),
`--install-root=DIR`, `--yes` (no overwrite prompt), `--skip-admin`.

The script covers [Install](#install), [First-time setup](#first-time-setup)
and [systemd](#systemd); continue with
[Public access and TLS](#public-access-and-tls) and [Backup](#backup). The
server listens on `127.0.0.1:8080` only until you change that.

To update later, run the script again with `--skip-admin`. It replaces
`bin/` and `static/` and keeps `config.toml`, the vault and the account.

**From a dev machine over SSH:**

```sh
tools/wiki-ops.sh deploy --target=user@host --variant=release --triplet=arm-musl \
  --first-time --with-backup-timer
```

See [`wiki-ops.md`](wiki-ops.md#deploy) for `--release-tag`.

## Path A — Native build, on the device

Requirements: a C++20 compiler (GCC 10 or newer), CMake 3.21+, Ninja and
the tools vcpkg needs. On Debian/Ubuntu:

```sh
sudo apt install build-essential cmake ninja-build git curl zip unzip tar \
  pkg-config perl ca-certificates python3
```

Python 3 is used only by the tests.

```sh
git clone https://github.com/ashevchuk/personal-wiki.git wiki && cd wiki

# Full clone: vcpkg.json pins a baseline commit a shallow clone may lack.
git clone https://github.com/microsoft/vcpkg.git vcpkg
./vcpkg/bootstrap-vcpkg.sh -disableMetrics

cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

The first build compiles Drogon, OpenSSL and trantor from source, which
takes a long time on an SBC. On a board with about 1 GiB of RAM, add swap
before building.

## Path B — Cross-compile from an x86_64 dev machine

Requirements on the dev machine: zig 0.16.x, a completed native build in
`build/` (its `drogon_ctl` is reused, because Drogon's `ctl` tool must run
on the build host), and `qemu-user-static` for verification.

The repository ships the toolchains under `cross/`:

- `cross/<triplet>/{cc,c++,ar,ranlib}`: zig wrappers pinning the target.
- `cross/<triplet>/toolchain.cmake`: the CMake toolchain file.
- `cross/<triplet>/<triplet>.cmake`: the vcpkg overlay triplet (static,
  release only).
- `cross/overlay-ports/`: vcpkg ports patched to skip executables that
  crash zig's linker.

Build the dependencies (vcpkg classic mode, since `drogon[ctl]` can't be
cross-built):

```sh
cd vcpkg
./vcpkg install --classic --triplet arm-musl \
  --overlay-triplets=../cross/arm-musl --overlay-ports=../cross/overlay-ports \
  --x-install-root=../vcpkg_installed_arm \
  drogon sqlite3[core,fts5,json1] argon2 nlohmann-json md4c yaml-cpp \
  tomlplusplus catch2 cpp-httplib[core,openssl]
cd ..
```

Configure and build:

```sh
# PKG_CONFIG_LIBDIR replaces the search path, so no host .pc file is found.
export PKG_CONFIG_LIBDIR="$PWD/vcpkg_installed_arm/arm-musl/lib/pkgconfig:$PWD/vcpkg_installed_arm/arm-musl/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR=""

cmake -S . -B build-arm -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cross/arm-musl/toolchain.cmake \
  -DCMAKE_PREFIX_PATH=$PWD/vcpkg_installed_arm/arm-musl \
  -DCMAKE_FIND_ROOT_PATH=$PWD/vcpkg_installed_arm/arm-musl \
  -DDROGON_CTL_COMMAND=$PWD/build/vcpkg_installed/x64-linux/tools/drogon/drogon_ctl \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-arm -j"$(nproc)"
```

Verify under emulation before copying anything to the device:

```sh
qemu-arm-static ./build-arm/tests/unit_tests      # must report "All tests passed"
qemu-arm-static ./build-arm/wiki-server --create-admin
```

On distributions that ship only `qemu-user` (e.g. Ubuntu 26.04) the binary
is `qemu-arm`. For `armv6-musl`, pass `-cpu arm1176`: qemu's default CPU
accepts instructions ARMv6 lacks.

## Install

Paths A and B only; Docker has its own layout.

```sh
sudo cmake --install build --prefix /opt/wiki       # build-arm for a cross build
```

This installs `bin/wiki-server`, `bin/wiki-mcp`, `bin/wiki-backup.sh`,
`static/`, `config.example.toml` and `share/wiki/systemd/`. It does not
create `config.toml`. For a cross build, install into a local staging
prefix and copy the tree to the device:

```sh
cmake --install build-arm --prefix ./stage
tar -C stage -czf wiki.tar.gz . && scp wiki.tar.gz user@device:
ssh user@device 'sudo mkdir -p /opt/wiki && sudo tar -xzf wiki.tar.gz -C /opt/wiki'
```

## First-time setup

```sh
sudo useradd --system --home-dir /opt/wiki --shell /usr/sbin/nologin wiki
sudo chown -R wiki:wiki /opt/wiki
cd /opt/wiki
sudo -u wiki cp config.example.toml config.toml
```

The settings that matter for a deployment:

```toml
[server]
listen_addr = "127.0.0.1"   # loopback; a reverse proxy handles public access
port = 8080
threads = 2
# base_path = "/wiki"       # optional, see "Reverse proxy"
# theme = "classic"         # default theme for a browser with no saved choice

[vault]
path = "./vault_data"       # relative to WorkingDirectory= of the unit

[mcp]
scope = "admin"             # "admin": public+private; "public": public only
```

Restart the service after any change to `config.toml`.

Create the admin account:

```sh
sudo -u wiki ./bin/wiki-server --create-admin
```

It asks for a username and password without echo. Running it again, also
while the service runs, replaces both; this is the only way to recover a
lost password.

After the service starts (next section), the wiki answers on
`http://127.0.0.1:8080` on the device itself. To open it from another
machine, see [Public access and TLS](#public-access-and-tls).

## systemd

```sh
sudo cp /opt/wiki/share/wiki/systemd/wiki.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now wiki.service
```

The unit is hardened (`ProtectSystem=strict`, `NoNewPrivileges=yes`,
`ProtectHome=yes`, reduced capabilities; see the comments in
`systemd/wiki.service`) and can write only to `/opt/wiki/vault_data`.
Drogon's upload buffer lives in `vault_data/.uploads-tmp`, inside that
path. `systemd-analyze security wiki.service` shows the score. After
changing the hardening directives, test login, document creation, search
and an upload: a too-strict unit breaks routes at runtime, not at
`daemon-reload`.

`EnvironmentFile=-/etc/opt/wiki/wiki.env` is optional. It is needed only
for an API key named by `[embeddings].api_key_env` or `[llm].api_key_env`
(see `systemd/wiki.env.example`, [`embeddings.md`](embeddings.md),
[`llm.md`](llm.md)).

## Public access and TLS

By default `wiki-server` speaks plain HTTP on `127.0.0.1:8080`, reachable
only from the device itself. Ways to open it from elsewhere:

- **One-off, from your computer:** an SSH tunnel, then
  `http://127.0.0.1:8080` in your browser:
  ```sh
  ssh -L 8080:127.0.0.1:8080 user@device
  ```
- **Home network you trust:** set `listen_addr = "0.0.0.0"` and open
  `http://device:8080`. Passwords and session cookies then cross the
  network unencrypted, and a client can fake its IP address in the
  `X-Real-IP` header, which defeats the login rate limit and the remote MCP
  IP allowlist. Never forward this port from the internet.
- **From the internet:** a [reverse proxy](#reverse-proxy) with TLS, or
  [standalone TLS](#standalone-tls-no-reverse-proxy).

### Standalone TLS (no reverse proxy)

```toml
[server]
listen_addr = "0.0.0.0"

[tls]
enabled = true
cert_file = "/etc/letsencrypt/live/example.com/fullchain.pem"
key_file = "/etc/letsencrypt/live/example.com/privkey.pem"
```

The wiki then answers on `https://example.com:8080` (`[server].port`).
The service runs as `wiki` without capabilities, so it can't bind ports
below 1024 such as 443; use a port above 1024, or a reverse proxy for 443.
Certificate renewals are picked up without a restart. The app sends
`Strict-Transport-Security` itself.

Get a certificate with certbot, for example
`sudo certbot certonly --standalone -d example.com` (port 80 must be
reachable from the internet while it runs). `/etc/letsencrypt/{live,archive}`
is root-only by default; grant the service user read access once, the ACL
survives renewals:

```sh
sudo setfacl -R -m u:wiki:rx /etc/letsencrypt/live /etc/letsencrypt/archive
```

In this mode the client IP is the TCP peer, and `X-Real-IP` /
`X-Forwarded-For` are ignored.

## Reverse proxy

With `[tls].enabled = false` the app trusts `X-Real-IP` and the last
`X-Forwarded-For` entry. The proxy must set them exactly as below.

### On its own (sub)domain

```nginx
server {
    listen 443 ssl;
    server_name wiki.example.com;
    ssl_certificate     /etc/letsencrypt/live/wiki.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/wiki.example.com/privkey.pem;

    location / {
        client_max_body_size 100m;
        proxy_pass http://127.0.0.1:8080/;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;
    }
}
```

`client_max_body_size 100m` matches the server's own 100 MiB request
limit; nginx's default of 1m rejects large uploads with `413`. The agent's
SSE stream sends `X-Accel-Buffering: no`, so `proxy_buffering` can stay
on.

### Under a subpath (e.g. `/wiki`)

```nginx
location = /wiki {
    return 301 /wiki/;
}

location /wiki/ {
    client_max_body_size 100m;
    proxy_pass http://127.0.0.1:8080/;
    proxy_set_header Host $host;
    proxy_set_header X-Real-IP $remote_addr;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header X-Forwarded-Proto $scheme;
}
```

No `sub_filter` or `proxy_redirect` is needed: the client detects its own
mount prefix. One case it can't detect: a browser with nothing cached
opening an unknown path (a stale link) directly gets an unstyled page.
Setting `[server].base_path = "/wiki"` and restarting removes that case.
Remove `base_path` again if the wiki moves to its own domain.

## Remote MCP

`POST /mcp` lets an MCP client reach the wiki over the network with a
bearer token (protocol: [`mcp.md`](mcp.md)). Enabling it, write access,
skill writes, tokens and the IP allowlist are managed on the Account page,
without a restart.

- **Use TLS on any network.** The token travels in the `Authorization`
  header of every request. The server does not enforce this.
- **The IP allowlist relies on the proxy headers above.** With a different
  proxy chain, make sure the last `X-Forwarded-For` entry and `X-Real-IP`
  are set by your own proxy. The token remains the actual access check;
  the allowlist is an extra layer.
- **Use one token per client.** A token is shown once, on creation or
  regeneration. Regenerating invalidates the old value immediately.
- **Allow creating and editing skills** (off by default) lets the MCP
  write tools, remote and local `wiki-mcp` alike, change `type: skill`
  documents, which steer later client sessions. Turn it on only while you
  need it.
- **Agent access** (per token, off by default) enables `POST /mcp/agent`,
  where the wiki's own `[llm]` decides what to write. Leave it off for
  clients that call tools directly.

## Backup

The vault directory (`[vault].path`, including `.trash/`) holds every
document and attachment. The SQLite db (`[index].db_path`, default
`vault_data/.index.db`) can be rebuilt from the vault, but it also holds
the admin account, sessions, remote MCP settings and tokens, the MCP audit
log, agent chats and document version history. Both backup methods below
include it when it lives inside the vault.

Both copy the db while the server may be writing to it. If a restored db
fails SQLite's integrity check, the server quarantines and rebuilds it on
startup. It keeps the admin account, sessions, remote MCP settings and
tokens, the audit log, agent chats and the semantic search toggle where
they are still readable; document version history is lost. Stop
`wiki.service` first for a guaranteed consistent copy.

**Restore:** stop the service, replace the vault directory with the one
from the archive, then `sudo chown -R wiki:wiki /opt/wiki/vault_data`
(Docker: `1000:1000`) and start the service.

**From the web UI:** Account page → "Download backup" streams a `.tar.gz`
of the vault, excluding `.uploads-tmp/` and `.mcp-uploads/`. It works only
while the server is running.

**Scheduled, with a systemd timer** (opt-in):

`tools/wiki-ops.sh systemd install --with-backup-timer` does all of this.
By hand:

```sh
sudo cp /opt/wiki/share/wiki/systemd/wiki-backup.{service,timer} /etc/systemd/system/
sudo mkdir -p /etc/opt/wiki
sudo cp /opt/wiki/share/wiki/systemd/wiki-backup.env.example /etc/opt/wiki/wiki-backup.env
sudo "$EDITOR" /etc/opt/wiki/wiki-backup.env   # set BACKUP_DIR, e.g. /media/usb/wiki-backups

# The unit can write only where a drop-in allows it:
sudo mkdir -p /media/usb/wiki-backups
sudo chown wiki:wiki /media/usb/wiki-backups
sudo mkdir -p /etc/systemd/system/wiki-backup.service.d
printf '[Service]\nReadWritePaths=/media/usb/wiki-backups\n' \
  | sudo tee /etc/systemd/system/wiki-backup.service.d/paths.conf

sudo systemctl daemon-reload
sudo systemctl enable --now wiki-backup.timer
```

`wiki-backup.sh` archives the vault directly from disk, without the
server, and keeps the newest `RETENTION_COUNT` archives (default 14). The
timer runs daily and catches up on a missed run (`Persistent=true`).

Point `BACKUP_DIR` at a different disk than the vault (USB drive, network
share). The unit runs with `ProtectSystem=strict`, so without the
`ReadWritePaths=` drop-in every backup fails with `Read-only file system`.
If `VAULT_PATH` is under `/home`, add `ProtectHome=read-only` to the same
drop-in.

Check: `systemctl list-timers wiki-backup.timer`,
`journalctl -u wiki-backup.service`.

## Update

A release install (Path C) is updated by running `wiki-install.sh` again
with `--skip-admin`. For builds from source, `tools/wiki-ops.sh update
--target=HOST` does all of this. By hand, for a native build:

```sh
cd wiki && git pull
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
sudo cmake --install build --prefix /opt/wiki
sudo systemctl restart wiki.service
```

For a cross build, rebuild `build-arm`, run `unit_tests` under qemu, then
swap the binaries and `static/` on the device. Copy into a private staging
directory first, so an interrupted transfer never leaves a partial binary
in place:

```sh
cmake --build build-arm -j"$(nproc)"
qemu-arm-static ./build-arm/tests/unit_tests

STAGE=$(ssh root@<target> mktemp -d /tmp/wiki-deploy.XXXXXX)
scp build-arm/wiki-server build-arm/wiki-mcp root@<target>:"$STAGE/"
scp -r static root@<target>:"$STAGE/static-new"

ssh root@<target> "
  set -e
  STAMP=\$(date +%Y%m%d-%H%M%S)
  cp /opt/wiki/bin/wiki-server /opt/wiki/bin/wiki-server.bak-\$STAMP
  cp /opt/wiki/bin/wiki-mcp /opt/wiki/bin/wiki-mcp.bak-\$STAMP
  mv /opt/wiki/static /opt/wiki/static.bak-\$STAMP
  chmod +x '$STAGE/wiki-server' '$STAGE/wiki-mcp'
  strip --strip-all '$STAGE/wiki-server' '$STAGE/wiki-mcp'
  mv '$STAGE/wiki-server' '$STAGE/wiki-mcp' /opt/wiki/bin/
  mv '$STAGE/static-new' /opt/wiki/static
  rmdir '$STAGE'
  chown -R wiki:wiki /opt/wiki/bin /opt/wiki/static
  systemctl restart wiki.service
  sleep 1
  systemctl is-active wiki.service
  curl -s -o /dev/null -w 'healthz: %{http_code}\n' http://127.0.0.1:8080/healthz
"
```

Strip on the device: neither the dev machine's `strip` nor
`zig objcopy` handles a static musl ARM binary. Keep an unstripped
`RelWithDebInfo` build on the dev machine if you need symbols for
`addr2line`/`gdb`.

These commands never remove `.bak-$STAMP` copies; `wiki-ops.sh deploy` and
`update` keep only the newest five `bin`/`static` pairs. To roll back, move
one back into place and restart.

## Static-assets-only redeploy (frontend change, no rebuild needed)

When only `static/` changed, `tools/wiki-ops.sh static-redeploy` does this:

```sh
rm -rf /tmp/static-stage && cp -r static /tmp/static-stage
tools/compress-static.sh /tmp/static-stage     # .gz sidecars
tar -czf static-deploy.tar.gz -C /tmp/static-stage .
STAGE=$(ssh root@<target> mktemp -d /tmp/wiki-deploy.XXXXXX)
scp static-deploy.tar.gz root@<target>:"$STAGE/static-deploy.tar.gz"

ssh root@<target> "
  set -e
  mkdir '$STAGE/static-new'
  tar -xzf '$STAGE/static-deploy.tar.gz' -C '$STAGE/static-new'
  chown -R wiki:wiki '$STAGE/static-new'
  cd /opt/wiki
  rm -rf static.old
  mv static static.old && mv '$STAGE/static-new' static
  systemctl restart wiki.service
  rm -rf static.old '$STAGE'
"
```

- Always ship the whole tree. A partial copy leaves stale JS/CSS that
  fails silently.
- The restart is required: `shell.html` is read once at startup and
  cached in memory.

Compare every file afterwards:

```sh
find /tmp/static-stage -type f -exec md5sum {} \; | sed 's|/tmp/static-stage/||' | sort > /tmp/local.md5
ssh root@<target> 'cd /opt/wiki/static && find . -type f -exec md5sum {} \;' \
  | sed 's|  \./|  |' | sort > /tmp/remote.md5
diff /tmp/local.md5 /tmp/remote.md5 && echo "identical" || echo "MISMATCH"
```

## Troubleshooting

- **`Read-only file system` in `journalctl -u wiki.service`:** something
  writes outside `ReadWritePaths=`. Add the path to the unit or move it
  under the vault.
- **`GET /` returns 404:** check that `/healthz` and `/search` return
  `200`; `/` serves the same shell as `/search`.
- **CSS/JS 404 under a subpath:** set `[server].base_path` and restart.
- **Cross link crashes with `code=139`:** the toolchain file must keep
  `set(CMAKE_LINK_DEPENDS_USE_LINKER OFF)`, as in
  `cross/arm-musl/toolchain.cmake`.
- **Locked out of the admin account:** in `/opt/wiki`, run
  `sudo -u wiki ./bin/wiki-server --create-admin`. It works while the
  service runs.
