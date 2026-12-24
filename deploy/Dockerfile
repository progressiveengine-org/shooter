# SPDX-License-Identifier: AGPL-3.0-only
# Multi-stage headless build for Shooter MMO cluster binaries:
#   sh_router, sh_cell_node, sh_server

FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    gcc-14 \
    g++-14 \
    cmake \
    ninja-build \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src

COPY CMakeLists.txt ./
COPY src ./src
COPY tests ./tests

ENV CC=gcc-14 \
    CXX=g++-14

RUN cmake -B build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DSH_SANDBOX=OFF \
      -DSH_TESTS=OFF \
      -DSH_WITH_ENGINE=OFF \
    && cmake --build build --target sh_router sh_cell_node sh_server -j"$(nproc)"

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 \
    libgcc-s1 \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

RUN useradd --system --create-home --shell /usr/sbin/nologin shooter

WORKDIR /app

COPY --from=builder /src/build/sh_router /app/sh_router
COPY --from=builder /src/build/sh_cell_node /app/sh_cell_node
COPY --from=builder /src/build/sh_server /app/sh_server

RUN chmod 0755 /app/sh_router /app/sh_cell_node /app/sh_server \
    && mkdir -p /data && chown shooter:shooter /data

USER shooter

EXPOSE 27015/udp 27016/tcp 27050/udp 8088/tcp

ENTRYPOINT ["/app/sh_router"]
