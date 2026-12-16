# syntax=docker/dockerfile:1
#
# Containerized cross-toolchain: produces the exact same static binaries
# as docs/sbc-deployment.md's "Path B" / `wiki-ops.sh build cross` for
# whichever cross/<name>/ toolchain WIKI_CROSS_TRIPLET names (armv7
# arm-musl by default; armv6-musl works too — see cross/armv6-musl/),
# without needing zig or vcpkg installed on the host — only Docker. This
# is a build-only image; its output is extracted
# via `docker create`+`docker cp` (see `wiki-ops.sh build cross-container`),
# never run as a container itself. Deliberately NOT using a buildx
# `--output` target, so this stays usable with plain `docker build` too,
# independent of the buildx/QEMU requirement the container-arm variant
# (the main Dockerfile, built with --platform) actually needs.

# Empty unless the build passes --build-context vcpkg-archives=DIR, which
# replaces this stage with a directory of vcpkg binary packages to reuse.
FROM scratch AS vcpkg-archives

FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build git curl xz-utils zip unzip tar \
    pkg-config ca-certificates python3 \
    && rm -rf /var/lib/apt/lists/*

# zig bundles its own libc/libc++ for the target — no separate ARM
# cross-toolchain package needed beyond this one tarball.
ARG ZIG_VERSION=0.16.0
# Which cross/<name>/ toolchain to use — defaults to the long-documented
# armv7 target. The directory name always equals the triplet name, so
# this one ARG is enough; no separate cross-dir ARG needed.
ARG WIKI_CROSS_TRIPLET=arm-musl
# Extra -D... CMake cache flags (see the main Dockerfile's own
# WIKI_CMAKE_EXTRA_ARGS comment — same mechanism, same
# --local-embeddings/--cloud-embeddings wiki-ops.sh flags). UNVERIFIED for
# WIKI_ENABLE_LOCAL_EMBEDDINGS specifically under this zig toolchain —
# llama.cpp's own CMake has never been exercised against zig's
# cross-compilation path here; see docs/wiki-ops.md.
ARG WIKI_CMAKE_EXTRA_ARGS=
RUN curl -sSfL "https://ziglang.org/download/${ZIG_VERSION}/zig-x86_64-linux-${ZIG_VERSION}.tar.xz" \
      -o /tmp/zig.tar.xz \
    && tar -C /usr/local -xJf /tmp/zig.tar.xz \
    && ln -s "/usr/local/zig-x86_64-linux-${ZIG_VERSION}/zig" /usr/local/bin/zig \
    && rm /tmp/zig.tar.xz

WORKDIR /src

COPY vcpkg.json .

# vcpkg bootstrapped fresh inside the image, not vendored — same
# reasoning as the main Dockerfile and .gitignore's own comment on vcpkg/.
# FULL clone, not --depth 1 (manifest mode needs the exact pinned
# builtin-baseline commit reachable) — AND checked out to that exact
# commit before bootstrapping, not left on whatever HEAD this clone
# happens to land on. Classic mode (used below, for the arm-musl
# triplet) has no builtin-baseline pinning of its own; pinning it here
# anyway keeps a fresh clone reproducible against the same ports state
# the host's own vcpkg/ checkout uses — worth doing on principle, though
# NOT what fixed the SQLite3::SQLite3 target issue actually hit here
# (that was a CMake-version difference — see CMakeLists.txt's own
# comment on its fallback).
RUN git clone https://github.com/microsoft/vcpkg.git vcpkg \
    && cd vcpkg \
    && git checkout "$(python3 -c "import json; print(json.load(open('../vcpkg.json'))['builtin-baseline'])")" \
    && cd .. \
    && ./vcpkg/bootstrap-vcpkg.sh -disableMetrics

ENV VCPKG_DEFAULT_BINARY_CACHE=/vcpkg-archives
RUN mkdir -p /vcpkg-archives
COPY --from=vcpkg-archives / /vcpkg-archives/

# Native x64-linux drogon_ctl, built first: classic-mode cross builds
# reuse this host tool instead of cross-building the `ctl` code-generator
# (drogon[ctl] isn't supported cross — see docs/sbc-deployment.md's Path B).
RUN ./vcpkg/vcpkg install --triplet x64-linux

# Before the sources, so a source change doesn't rebuild the dependencies.
COPY cross ./cross

RUN cd vcpkg && ./vcpkg install --classic --triplet "${WIKI_CROSS_TRIPLET}" \
      --overlay-triplets="../cross/${WIKI_CROSS_TRIPLET}" --overlay-ports=../cross/overlay-ports \
      --x-install-root=../vcpkg_installed_arm \
      drogon sqlite3[core,fts5,json1] argon2 nlohmann-json md4c yaml-cpp \
      tomlplusplus catch2 cpp-httplib[core,openssl]

ENV PKG_CONFIG_LIBDIR=/src/vcpkg_installed_arm/${WIKI_CROSS_TRIPLET}/lib/pkgconfig:/src/vcpkg_installed_arm/${WIKI_CROSS_TRIPLET}/share/pkgconfig
ENV PKG_CONFIG_SYSROOT_DIR=""

COPY CMakeLists.txt ./
COPY src ./src
COPY tests ./tests

RUN cmake -S . -B build-arm -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE="cross/${WIKI_CROSS_TRIPLET}/toolchain.cmake" \
      -DCMAKE_PREFIX_PATH="/src/vcpkg_installed_arm/${WIKI_CROSS_TRIPLET}" \
      -DCMAKE_FIND_ROOT_PATH="/src/vcpkg_installed_arm/${WIKI_CROSS_TRIPLET}" \
      -DDROGON_CTL_COMMAND=/src/vcpkg_installed/x64-linux/tools/drogon/drogon_ctl \
      -DCMAKE_BUILD_TYPE=Release \
      ${WIKI_CMAKE_EXTRA_ARGS} \
    && cmake --build build-arm -j"$(nproc)"

RUN mkdir -p /out && cp build-arm/wiki-server build-arm/wiki-mcp build-arm/tests/unit_tests /out/
