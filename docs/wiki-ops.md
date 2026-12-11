# tools/wiki-ops.sh

Builds, verifies, packages and deploys the wiki. Each subcommand runs a
sequence from [`sbc-deployment.md`](sbc-deployment.md).
`./tools/wiki-ops.sh help` prints the current flag set.

## Configuration

Each value (host, install root, port, …) is resolved from the first source
that supplies it:

1. A command-line flag (`--target=...`).
2. `deploy.local.env` in the repository root (gitignored).
3. An interactive prompt, only when stdin and stdout are a terminal.
4. A built-in default (port `8080`, install root `/opt/wiki`).

Without a value and without a terminal the script stops with an error.
An empty `WIKI_DEPLOY_HOST` means "install on this machine, no ssh".

```sh
./tools/wiki-ops.sh config init     # copy deploy.local.env.example; refuses if the file exists or isn't gitignored
$EDITOR deploy.local.env
./tools/wiki-ops.sh config show     # print the set values
```

Example for an armv7 board reached over ssh:

```sh
WIKI_DEPLOY_HOST=root@192.0.2.10
WIKI_DEPLOY_SSH_PORT=22
WIKI_DEPLOY_INSTALL_ROOT=/opt/wiki
WIKI_DEPLOY_VARIANT=cross
WIKI_DEPLOY_SERVICE_USER=wiki
WIKI_DEPLOY_DOMAIN=wiki.example.com
WIKI_DEPLOY_BASE_PATH=
WIKI_DEPLOY_PORT=
WIKI_DEPLOY_BACKUP_DIR=/mnt/usb-backup
WIKI_DEPLOY_WITH_BACKUP_TIMER=true
WIKI_DEPLOY_EMBEDDINGS_API_KEY_ENV=
WIKI_DEPLOY_LLM_API_KEY_ENV=
WIKI_DEPLOY_LLM_PROVIDER=
WIKI_DEPLOY_LLM_API_BASE=
WIKI_DEPLOY_LLM_MODEL=
WIKI_DEPLOY_LLM_API=
WIKI_DEPLOY_LLM_REASONING_EFFORT=
WIKI_DEPLOY_LLM_USER_AGENT=
WIKI_DEPLOY_TLS_ENABLED=false
WIKI_DEPLOY_TLS_CERT_FILE=
WIKI_DEPLOY_TLS_KEY_FILE=
WIKI_DEPLOY_LISTEN_ADDR=
```

With this file, `./tools/wiki-ops.sh deploy --first-time` needs no flags.
Secret values never go into this file; see [`secrets`](#secrets).

## Variants

| Target | Variant | Dev machine needs | Target needs | Build time |
|---|---|---|---|---|
| Modern 64-bit SBC | `native`: run the script on the device itself, empty `--target` | — | C++20 compiler, CMake, Ninja | Long on an SBC |
| Pi 2/3 armhf, generic armv7 | `cross` | zig, a native `build/` | nothing | Short |
| Pi 1, Zero, Zero W (ARMv6) | `cross --triplet=armv6-musl` | same as `cross` | nothing | Short |
| 64-bit ARM, static | `cross --triplet=aarch64-musl` | same as `cross` | nothing | Short |
| x86_64, static | `cross --triplet=x64-musl` | same as `cross` | nothing | Short |
| Any of the above without local zig/vcpkg | `cross-container` | Docker | nothing | Short |
| x86_64/arm64 host with Docker | `container` | Docker | Docker | Short for the host's own architecture |
| ARM host with Docker | `container-arm` | Docker, buildx, QEMU binfmt | Docker | Very long (emulated) |
| Bare binary built in Docker | `container-native` | Docker (buildx for `--platform`) | glibc ≥ Debian bookworm | Short; very long with a foreign `--platform` |
| Release tarball, no build | `deploy --variant=release`, or `tools/wiki-install.sh` on the device | `curl` | `curl`, `tar`, `sudo` | None |
| Release tarball in a Docker image | `container-release` | Docker | Docker | Short |

## `build`

```
build native|cross|container|cross-container|container-arm|container-native|container-release
      [--skip-tests] [--triplet=NAME] [--cross-dir=PATH] [--platform=P]
      [--local-embeddings] [--no-local-embeddings]
      [--cloud-embeddings] [--no-cloud-embeddings]
      [--release-tag=vX.Y.Z] [--dry-run]
```

Both embeddings providers are compiled in by default;
`--no-local-embeddings`/`--no-cloud-embeddings` build without them (see
[`embeddings.md`](embeddings.md)). The LLM features have no build flag;
they are switched by `[llm]` in `config.toml` (see [`llm.md`](llm.md)).

- **`native`**: configure, build and test into `build/`. `--skip-tests`
  skips `ctest`.
- **`cross`**: zig cross build. Needs `build/` from `build native` (for its
  `drogon_ctl`). `--triplet` selects `cross/<triplet>/` (default
  `arm-musl`); `--cross-dir` overrides the directory. Output:
  `build-arm/` for `arm-musl`, `build-<triplet>/` otherwise.
- **`cross-container`**: the same build inside `cross/Dockerfile.builder`.
  With `WIKI_VCPKG_ARCHIVES=DIR`, reuses the vcpkg packages in `DIR` and
  saves newly built ones there.
  Output: `build-arm-container/` or `build-<triplet>-container/`.
  `--cross-dir` has no effect.
- **`container`**: `docker compose build` for the host architecture.
- **`container-arm`**: `docker buildx build --platform P --load` (default
  `linux/arm/v7`, tag `personal-wiki:arm`; other platforms are tagged
  `personal-wiki:<arch>`). Needs a buildx builder
  (`docker buildx create --use`) and, for a foreign architecture, QEMU
  binfmt (`docker run --privileged --rm tonistiigi/binfmt --install all`).
  Every step runs emulated, so the build is very long; `cross` is the fast
  alternative.
- **`container-native`**: builds the main `Dockerfile`'s `build` stage and
  copies the installed tree out. The binary is linked against the image's
  glibc (Debian bookworm) and fails on older systems with
  `GLIBC_2.XX not found`; use `cross` for those.
- **`container-release`**: an image from a GitHub Release tarball
  (`Dockerfile.release`, tag `personal-wiki:release`), checked against
  `SHA256SUMS`. An empty `--release-tag` means the latest release at build
  time. Embeddings flags are rejected (see [`docker.md`](docker.md)).

## `verify`

```
verify cross|container|cross-container|container-arm|container-native|container-release
       [--triplet=NAME] [--platform=P] [--qemu-cpu=NAME] [--skip-admin-smoke]
```

Run before a binary or image reaches a device. Ignores `--dry-run`.

- **`cross`, `cross-container`**: runs `unit_tests` under
  `qemu-arm-static` or `qemu-aarch64-static` (chosen from the ELF header;
  `qemu-arm`/`qemu-aarch64` also work), then `wiki-server --create-admin`.
  `x64-musl` runs natively. Pass the same `--triplet` as for `build`.
- **`--qemu-cpu=NAME`**: pins the emulated CPU. Required for
  `armv6-musl` (`--qemu-cpu=arm1176`): qemu's default CPU accepts
  instructions ARMv6 lacks. `qemu-arm-static -cpu help` lists the models.
- **`--skip-admin-smoke`**: skips `--create-admin`, which needs a terminal.
  CI uses it.
- **`container`**: builds, runs on port 18080, checks `/healthz`.
- **`container-arm`**: runs the image `build container-arm` produced on
  port 18081 and checks `/healthz`; does not rebuild.
- **`container-release`**: rebuilds as `personal-wiki:release-verify`,
  runs on port 18082, checks `/healthz`.
- **`container-native`**: runs `wiki-server --create-admin` natively. With
  a foreign `--platform`, only the `ctest` run inside the Docker build
  applies.

## `package`

```
package --variant=native|cross|cross-container|container-native
        [--triplet=NAME] --out=DIR [--archive]
```

Stages a build into `DIR/<triplet-or-variant>/` with the same layout
`deploy` ships (`bin/`, `static/`, `config.example.toml`,
`share/wiki/systemd/`). `--archive` also writes
`DIR/wiki-<VERSION>-<NAME>.tar.gz`. Binaries are not stripped. The release
workflow runs, per triplet:

```sh
./tools/wiki-ops.sh build cross-container --triplet=arm-musl
./tools/wiki-ops.sh verify cross-container --triplet=arm-musl --skip-admin-smoke
./tools/wiki-ops.sh package --variant=cross-container --triplet=arm-musl --out=dist --archive
```

## `deploy`

```
deploy [--target=HOST] [--variant=V] [--triplet=NAME] [--first-time]
       [--with-backup-timer] [--static-only] [--skip-verify]
       [--qemu-cpu=NAME] [--port=N] [--release-tag=vX.Y.Z] [--yes] [--dry-run]
```

Never builds; run `build` first (except for `--variant=release`). An empty
`--target` installs locally.

**Binary variants** (`native`, `cross`, `cross-container`,
`container-native`, `release`):

1. Stops if the build directory is missing.
2. Runs `verify` unless `--skip-verify` (not for `native`).
3. Ships the install tree and swaps it in atomically: the live `bin/` and
   `static/` are kept as `.bak-$STAMP`, the new binaries are stripped on
   the target.
4. With `--first-time`:
   - writes `listen_addr`, `port`, `threads`, `[vault].path`,
     `[mcp].scope` and, if set, `[server].base_path` into `config.toml`;
     `[embeddings]` is left for manual editing;
   - sets `[llm]` from `WIKI_DEPLOY_LLM_*` when `WIKI_DEPLOY_LLM_PROVIDER`
     is set (see [`llm`](#llm));
   - asks whether to use standalone TLS (`WIKI_DEPLOY_TLS_ENABLED`); if
     yes, writes `[tls]` from `WIKI_DEPLOY_TLS_CERT_FILE`/`_KEY_FILE`,
     defaults `listen_addr` to `0.0.0.0` (`WIKI_DEPLOY_LISTEN_ADDR`
     overrides) and prints the `setfacl` command the service user needs;
   - runs [`secrets`](#secrets) and `--create-admin`.
5. Installs and enables `wiki.service`. If it is already running, asks
   before restarting (`--yes` skips the question).
   `--with-backup-timer` also installs the backup timer; set `BACKUP_DIR`
   on the target unless `WIKI_DEPLOY_BACKUP_DIR` provided it (see
   [`systemd`](#systemd) for the write-access drop-in).
6. Deletes old `bin.bak-$STAMP`/`static.bak-$STAMP` copies, keeping the
   newest five pairs. Other `.bak` names are left alone.

`--port=N` sets `[server].port` (with `--first-time` only).
`--triplet` (or `WIKI_DEPLOY_TRIPLET`) selects the `cross` build
directory. `--static-only` runs [`static-redeploy`](#static-redeploy)
instead.

**`--variant=release`** downloads the release tarball for `--triplet`,
checks it against `SHA256SUMS` (a mismatch aborts), then continues from
step 3. `--release-tag` (or `WIKI_DEPLOY_RELEASE_TAG`) pins a version;
empty means latest.

**Container variants** (`container`, `container-arm`,
`container-release`): `docker save`, `scp`, `docker load`,
`docker compose up -d` (locally just `docker compose up -d`). Remote
deploys need the image built first. `--port=N` sets `WIKI_HOST_PORT`, the
host side of the port mapping. `--first-time` does nothing: the config is
baked from `docker/config.docker.toml`, and the admin account is created
with `docker compose exec wiki wiki-server --create-admin`.
`--with-backup-timer` works as for binary variants.

## `update`

```
update [--target=HOST] [--variant=V] [--triplet=NAME] [--platform=P]
       [--static-only] [--with-backup-timer] [--skip-verify]
       [--qemu-cpu=NAME] [--port=N] [--yes] [--dry-run]
```

`git pull` in the local checkout, `build`, then `deploy` without
`--first-time`, so `config.toml`, the vault and the admin account stay
untouched. `--static-only` runs `static-redeploy` instead of building.
The re-verify step skips `--create-admin`. Not valid with
`--variant=release`.

Under `--dry-run`, read-only checks (verify, `systemctl is-active`) still
run; nothing that changes state does.

## `static-redeploy`

```
static-redeploy [--target=HOST] [--variant=V] [--dry-run]
```

Ships the whole `static/` tree, swaps it in atomically, restarts
`wiki.service` and compares every file by md5. Binary installs only;
refuses for container variants.

## `setup-admin`

```
setup-admin [--target=HOST] [--variant=V] [--yes]
```

Runs `--create-admin` on the target with an interactive terminal. It
replaces the existing username and password. Binary installs only.

Unattended: set `WIKI_DEPLOY_ADMIN_USERNAME` and
`WIKI_DEPLOY_SECRET_ADMIN_PASSWORD` and pass `--yes`; the values are sent
on stdin. Change that password on the Account page right afterwards.

## `secrets`

```
secrets [--target=HOST] [--variant=V]
```

For each env-var name in `WIKI_DEPLOY_EMBEDDINGS_API_KEY_ENV` and
`WIKI_DEPLOY_LLM_API_KEY_ENV`, asks for the value without echo and writes
`NAME=value` to the target's `/etc/opt/wiki/wiki.env` (mode `600`, owned
by the service user). Other lines in the file are kept; an empty answer
leaves the line unchanged. The value is sent on stdin and never appears in
logs or `--dry-run` output. `config.toml`'s `api_key_env` is set by
[`llm`](#llm) for `[llm]`, by hand for `[embeddings]`. Runs as part of
`deploy --first-time`; run it again to rotate a key.
Container deployments keep keys in `docker-compose.yml` instead.

Without a terminal the value comes from the environment variable
`WIKI_DEPLOY_SECRET_<NAME>` (e.g. `WIKI_DEPLOY_SECRET_ANTHROPIC_API_KEY`);
a missing variable is an error. There is no flag for it, because
command-line arguments are visible in `ps`.

## `llm`

```
llm [--target=HOST] [--variant=V] [--yes] [--dry-run]
```

Sets these keys of `config.toml`'s `[llm]` table on the target:

| Variable | Key |
|---|---|
| `WIKI_DEPLOY_LLM_PROVIDER` | `provider` (`none` or `cloud`; required) |
| `WIKI_DEPLOY_LLM_API_KEY_ENV` | `api_key_env` |
| `WIKI_DEPLOY_LLM_API_BASE` | `api_base` |
| `WIKI_DEPLOY_LLM_MODEL` | `model` |
| `WIKI_DEPLOY_LLM_API` | `api` (empty, `auto`, `chat_completions` or `responses`) |
| `WIKI_DEPLOY_LLM_REASONING_EFFORT` | `reasoning_effort` |
| `WIKI_DEPLOY_LLM_USER_AGENT` | `user_agent` |

All seven keys are replaced: an empty variable removes its key, so the
built-in default applies. Other keys in `[llm]` (the prompts), comments
and other tables are kept, so alternative settings can stay in the file
as commented-out lines. A missing `[llm]` table is appended. Values with a
quote, backslash, `$`, backtick or line break are refused.

The previous file is kept as `config.toml.bak-llm-<stamp>`. Then
`wiki.service` is restarted; if it isn't active with `/healthz` answering
within 30 seconds (for example, `api_key_env` names a variable that
`wiki.env` doesn't have), the previous file is put back and the service
restarted on it, and the command exits 1. Asks before restarting unless
`--yes`. Set the key itself with [`secrets`](#secrets) first. Runs without
the restart as part of `deploy --first-time` when
`WIKI_DEPLOY_LLM_PROVIDER` is set. Container deployments: edit the
mounted `config.toml` instead.

Switching to another provider:

```sh
# deploy.local.env: WIKI_DEPLOY_LLM_API_KEY_ENV=OTHER_API_KEY, _API_BASE, _MODEL, ...
./tools/wiki-ops.sh secrets   # writes OTHER_API_KEY to wiki.env
./tools/wiki-ops.sh llm
```

## `systemd`

```
systemd install [--target=HOST] [--variant=V] [--with-backup-timer] [--yes] [--dry-run]
systemd status  [--target=HOST]
```

`install` (re)installs `wiki.service` and, with `--with-backup-timer`, the
backup timer. It is idempotent. The backup unit can write only where a
drop-in allows it: `install` reads `BACKUP_DIR` and `VAULT_PATH` from
`/etc/opt/wiki/wiki-backup.env`, creates `BACKUP_DIR` owned by the service
user and writes `/etc/systemd/system/wiki-backup.service.d/paths.conf`
(`ReadWritePaths=`, plus `ProtectHome=read-only` for a vault under
`/home`). While `BACKUP_DIR` is still the example value it skips this and
says so; after editing the file, run `install` again. The existing unit is backed up as
`wiki.service.bak-$STAMP`; if its `EnvironmentFile=` differs from the
shipped one, it asks first (`--yes` skips). For container variants it
skips `wiki.service`.

`status` prints `systemctl status wiki.service` and the backup timer.

## `nginx-config`

```
nginx-config root --domain=D [--out=FILE]
nginx-config subpath --base-path=/wiki [--out=FILE]
```

Writes the matching block from [Reverse proxy](sbc-deployment.md#reverse-proxy)
to a file or stdout. It does not touch nginx on the target or issue
certificates. For `subpath`, also set `[server].base_path`; for `root`,
remove it if it was set.

## Examples

```sh
# armv7 board, first deploy
./tools/wiki-ops.sh build native --skip-tests
./tools/wiki-ops.sh build cross
./tools/wiki-ops.sh verify cross
./tools/wiki-ops.sh deploy --target=root@192.0.2.10 --variant=cross --first-time --with-backup-timer

# Pi Zero/1: pass --triplet and --qemu-cpu to deploy too (it re-verifies)
./tools/wiki-ops.sh build cross --triplet=armv6-musl
./tools/wiki-ops.sh verify cross --triplet=armv6-musl --qemu-cpu=arm1176
./tools/wiki-ops.sh deploy --target=root@192.0.2.20 --variant=cross --triplet=armv6-musl \
    --qemu-cpu=arm1176 --first-time

# Release binary, no build
./tools/wiki-ops.sh deploy --target=root@192.0.2.10 --variant=release --triplet=arm-musl \
    --first-time --with-backup-timer

# Bare binary built in Docker
./tools/wiki-ops.sh build container-native
./tools/wiki-ops.sh verify container-native
./tools/wiki-ops.sh deploy --target=root@192.0.2.30 --variant=container-native --first-time

# Local Docker Compose
./tools/wiki-ops.sh build container
./tools/wiki-ops.sh verify container
./tools/wiki-ops.sh deploy --variant=container
docker compose exec wiki wiki-server --create-admin

# Update an existing deployment
./tools/wiki-ops.sh update --target=root@192.0.2.10 --variant=cross

# Add the backup timer to a container deployment
./tools/wiki-ops.sh systemd install --target=root@192.0.2.10 --variant=container --with-backup-timer
```

## Known limitations

- No rollback command. Restore a `.bak-$STAMP` copy by hand and restart.
- The target's login shell must be bash.
- `--local-embeddings` with `cross`/`cross-container` is untested; the
  script prints a warning.
- One `deploy.local.env` describes one target. For several, override with
  flags or keep separate env files.
