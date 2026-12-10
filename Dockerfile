# syntax=docker/dockerfile:1

# ---- build stage -----------------------------------------------------------
FROM debian:bookworm-slim AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY include ./include
COPY src ./src
COPY tests ./tests

RUN cmake -B /build -S . -DCMAKE_BUILD_TYPE=Release -DGEO_WERROR=ON \
    && cmake --build /build -j"$(nproc)" \
    && ctest --test-dir /build --output-on-failure

# ---- runtime stage ---------------------------------------------------------
FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        libstdc++6 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home --shell /usr/sbin/nologin geod

COPY --from=build /build/geod /usr/local/bin/geod

# The server binds 0.0.0.0 so it is reachable from outside the container.
ENV GEOD_HOST=0.0.0.0 \
    GEOD_PORT=8080 \
    GEOD_HTTP_THREADS=4

USER geod
EXPOSE 8080

HEALTHCHECK --interval=15s --timeout=3s --start-period=5s --retries=3 \
    CMD ["/usr/local/bin/geod", "--healthcheck-probe"]

ENTRYPOINT ["/usr/local/bin/geod"]
