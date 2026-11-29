# Docker

For a desktop, NAS, cloud VM or a Pi 4/5 on a 64-bit OS. Docker needs a
reasonably modern kernel and glibc; for old or weak ARM boards use a
static binary instead (see [`sbc-deployment.md`](sbc-deployment.md)).

## Quick start

```sh
git clone https://github.com/ashevchuk/personal-wiki.git wiki && cd wiki
mkdir -p vault_data
docker compose up -d
docker compose exec wiki wiki-server --create-admin   # interactive, one time
```

`http://localhost:8080` should now answer. `./vault_data` on the host is
bind-mounted at `/data/vault`, so the markdown files stay reachable from
the host (editor, `git`, backups).

Without compose:

```sh
docker build -t personal-wiki .
docker run -d --name wiki -p 8080:8080 -v "$PWD/vault_data:/data/vault" personal-wiki
docker exec -it wiki wiki-server --create-admin
```

**Don't expose the published port to an untrusted network as is.** The
container speaks plain HTTP and, with `[tls]` off, trusts the
`X-Real-IP`/`X-Forwarded-For` headers of whatever connects to it. That is
right behind a reverse proxy that overwrites them
([`docs/sbc-deployment.md`](sbc-deployment.md), "Reverse proxy"), and wrong
for a client connecting to the port directly: it can claim any address,
which defeats the login and remote-MCP rate limits and the remote-MCP IP
allowlist. For anything beyond localhost, bind the port to loopback
(`127.0.0.1:8080:8080`) and put such a proxy in front, or enable `[tls]`
in `docker/config.docker.toml`.

## What's actually in the image

A two-stage build (`Dockerfile`). A `debian:bookworm-slim` builder stage
runs the [README](../README.md#quick-start) build including `ctest`; the
image build fails if the tests fail. `cmake --install` then goes into a
minimal `debian:bookworm-slim` runtime stage. vcpkg's Linux triplets are
static, so the binaries need little beyond glibc.

`vcpkg.json` is copied in its own layer before the source, so changing
code does not rebuild the dependencies; only changing `vcpkg.json` does.
The first build compiles Drogon, OpenSSL and trantor and takes a while.

The container runs as a fixed, non-root `uid:gid 1000:1000`, which
matches the default first-user id on most Linux distros — so a freshly
`mkdir -p vault_data`'d host directory usually just works as a bind mount
with no extra step. If your host user has a different uid, either run
`chown -R 1000:1000 vault_data` once, or add `user: "<uid>:<gid>"` with
the numbers from `id -u` and `id -g` (compose does not run shell commands)
to `docker-compose.yml` and run `docker compose up -d` again.

## Configuration

The image ships its own `docker/config.docker.toml` (baked in as
`/opt/wiki/config.toml` at build time). The one setting that has to differ
from `config.example.toml` is `[vault].path`/`[index].db_path`, which
points at `/data/vault` (the volume) instead of the relative
`./vault_data` every other deployment path uses — everything else matches
the example defaults.

To change a setting (log level, MCP scope, embeddings provider, Draft
agent, etc.), edit `docker/config.docker.toml` and rebuild the image, or
mount your own copy over the baked-in one and restart the container:

```yaml
    volumes:
      - ./my-config.toml:/opt/wiki/config.toml:ro
```

Config keys are not read from the environment. API keys are the
exception: the variables named by `[embeddings].api_key_env` and
`[llm].api_key_env` are read at runtime. Pass those when
starting the container (`docker run -e WIKI_EMBEDDINGS_API_KEY=... -e
ANTHROPIC_API_KEY=...`, or compose's `environment:`) — never bake a key
into the image itself. Leave them unset if you're using
`provider = "none"`, embeddings `"local"`, or a loopback
OpenAI-compatible server that doesn't authenticate. See
[`docs/embeddings.md`](embeddings.md) and [`docs/llm.md`](llm.md).

## Building from a release instead of source

`Dockerfile.release` skips compilation entirely: it fetches an
already-built, already-tested static-musl tarball straight from a GitHub
Release (the same ones `release.yml` publishes — see
[`docs/sbc-deployment.md`](sbc-deployment.md)'s "Path C") and verifies it
against the release's own `SHA256SUMS` before unpacking it into the same
runtime stage the main `Dockerfile` uses. No vcpkg, no Drogon/OpenSSL
compile, no `ctest` run inside the image — that already happened in CI
before the release was published.

```sh
docker build -f Dockerfile.release -t personal-wiki .
```

By default it uses the **latest** release at build time, so the same
command can produce a different image later. Pin a tag for a reproducible
build:

```sh
docker build -f Dockerfile.release --build-arg WIKI_VERSION=vX.Y.Z -t personal-wiki:X.Y.Z .
```

Cross-arch works the same way as the main `Dockerfile`, via buildx:

```sh
docker buildx build -f Dockerfile.release --platform linux/arm64 -t personal-wiki:arm64 .
```

This path needs network access to `github.com` during the build (to
resolve the release tag and download the asset) — the main `Dockerfile`
needs no such access beyond vcpkg's own dependency downloads. It's
otherwise interchangeable with the main `Dockerfile`: same
`docker-compose.yml` works by pointing `build.dockerfile` at it (see
`docker-compose.release.yml`, the override file that actually does
this), same runtime image shape, same `docker/config.docker.toml`.

`tools/wiki-ops.sh` wraps this as the `container-release` variant (see
[`wiki-ops.md`](wiki-ops.md)).

## `wiki-mcp` from a container

The image also ships `wiki-mcp` (in `/opt/wiki/bin/`), even though the
container's own `ENTRYPOINT` runs `wiki-server`. An MCP client can start
it in the running compose service; `-f` makes the command work from any
directory and `-T` turns off the pseudo-terminal, which would corrupt the
JSON-RPC stream:

```json
{
  "mcpServers": {
    "personal-wiki": {
      "command": "docker",
      "args": ["compose", "-f", "/path/to/wiki/docker-compose.yml",
               "exec", "-T", "wiki", "wiki-mcp"]
    }
  }
}
```

With plain `docker run --name wiki`, use `["exec", "-i", "wiki", "wiki-mcp"]`.

The remote (HTTP) MCP transport ([`docs/mcp.md`](mcp.md)) needs nothing
Docker-specific: it is a route on the published port.

## Backup

The Account page's backup button works as in a native install (see
[Backup](sbc-deployment.md#backup)). `./vault_data` is a plain host
directory, so any host backup tool works. On a host with systemd, the
backup timer can archive it too: run
`tools/wiki-ops.sh systemd install --variant=container --with-backup-timer`,
set `VAULT_PATH` (the bind-mounted directory) and `BACKUP_DIR` in
`/etc/opt/wiki/wiki-backup.env`, then run the same command again so the
unit is allowed to read the vault and write the backups.

## Time zone

The image has no time zone data, so the server's "today" (task due and
overdue dates) is UTC. To use the host's zone, mount its `/etc/localtime`:

```yaml
    volumes:
      - /etc/localtime:/etc/localtime:ro
```
