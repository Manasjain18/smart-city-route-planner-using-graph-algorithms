# The deployable image: the server and one graph file, nothing else.
# Build from the project root:  docker build -f docker/Dockerfile -t smart-city-route-planner .
#
# By default the image holds a SYNTHETIC grid, so that it builds from the sources
# alone. To serve a graph built by router_build, pass its directory:
#   --build-context graphs=data/built --build-arg GRAPH=prebuilt
# where the directory holds graph.rrg.
ARG GRAPH=synthetic

FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      g++ cmake ninja-build libcpp-httplib-dev nlohmann-json3-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY include include
COPY src src
COPY app app
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DROUTER_BUILD_TESTS=OFF -DROUTER_BUILD_BENCHMARKS=OFF -DROUTER_BUILD_OSM=OFF \
 && cmake --build /build

# Replaced by the directory given with --build-context graphs=...
FROM scratch AS graphs

FROM build AS synthetic
ARG SYNTHETIC_SIDE=1000
RUN /build/router_cli generate --width ${SYNTHETIC_SIDE} --height ${SYNTHETIC_SIDE} --out /graph.rrg \
 && /build/router_cli landmarks --graph /graph.rrg --count 4

FROM build AS prebuilt
COPY --from=graphs graph.rrg /graph.rrg

# Loading in "info" verifies every checksum once, here rather than at each start.
FROM ${GRAPH} AS graph
RUN /build/router_cli info --graph /graph.rrg

FROM debian:trixie-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libcpp-httplib0.18 \
 && rm -rf /var/lib/apt/lists/*
COPY --from=build /build/router_server /usr/local/bin/router_server
COPY --from=graph /graph.rrg /app/graph.rrg
USER nobody
ENV PORT=8080
EXPOSE 8080
CMD ["router_server", "--graph", "/app/graph.rrg", "--host", "0.0.0.0"]
