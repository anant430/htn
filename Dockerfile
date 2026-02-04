# ---- build stage ------------------------------------------------------------
FROM ubuntu:24.04 AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake ninja-build gcc libc6-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# HTN_NATIVE=OFF: -march=native would bake this builder's ISA into the image
# and SIGILL on any host with a different CPU.
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DHTN_NATIVE=OFF \
        -DHTN_BUILD_TESTS=OFF \
 && cmake --build build --target htn htn_load

# ---- runtime stage ----------------------------------------------------------
FROM ubuntu:24.04

RUN apt-get update && apt-get install -y --no-install-recommends \
        libgcc-s1 curl \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --no-create-home htn

COPY --from=build /src/build/htn      /usr/local/bin/htn
COPY --from=build /src/build/htn_load /usr/local/bin/htn_load

# Nothing here needs root: the server binds 9100/9101, both above 1024.
USER 10001

EXPOSE 9100 9101

# Liveness, not readiness: /healthz says the process is alive. Compose and
# Kubernetes should gate traffic on /ready instead.
HEALTHCHECK --interval=10s --timeout=2s --start-period=2s --retries=3 \
    CMD curl -fs http://localhost:9101/healthz || exit 1

ENTRYPOINT ["/usr/local/bin/htn"]
CMD ["4"]
