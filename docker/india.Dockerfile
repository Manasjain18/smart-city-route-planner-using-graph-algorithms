# A deployable image that makes its own India graph: it downloads an extract from
# Geofabrik, builds the graph and keeps only the server and that file. For hosts
# that build from the repository and offer no way to supply a graph.
#
# The build downloads about 1.7 GB and needs about 3.2 GB of memory. From the
# project root:
#   docker build -f docker/india.Dockerfile -t smart-city-route-planner:india .
#
# The resulting image contains data derived from OpenStreetMap, which is under
# the Open Database License: https://www.openstreetmap.org/copyright
ARG INDIA_URL=https://download.geofabrik.de/asia/india-latest.osm.pbf

FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      g++ cmake ninja-build libcpp-httplib-dev nlohmann-json3-dev \
      libosmium2-dev libprotozero-dev libexpat1-dev zlib1g-dev libbz2-dev \
      curl ca-certificates \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY include include
COPY src src
COPY app app
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DROUTER_BUILD_TESTS=OFF -DROUTER_BUILD_BENCHMARKS=OFF \
 && cmake --build /build

FROM build AS graph
ARG INDIA_URL
# The extract is removed in the same step, so it never becomes part of a layer.
RUN curl -fL --retry 3 -o /tmp/india.osm.pbf "${INDIA_URL}" \
 && /build/router_build --input /tmp/india.osm.pbf --out /graph.rrg --simplify 5 \
 && rm /tmp/india.osm.pbf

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
