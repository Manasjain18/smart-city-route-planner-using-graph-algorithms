# Development and test toolchain only. The deployable image is docker/Dockerfile.
# Build:  docker build -f docker/dev.Dockerfile -t road-router-dev docker
FROM debian:trixie-slim

# libosmium and its codecs: the offline graph builder. cpp-httplib and
# nlohmann-json: the server. The Python packages run tools/count_tier_a.py, which
# the tests use as an independent check of the builder.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      g++ clang libclang-rt-dev cmake ninja-build libgtest-dev curl \
      libosmium2-dev libprotozero-dev libexpat1-dev zlib1g-dev libbz2-dev \
      libcpp-httplib-dev nlohmann-json3-dev \
      python3 python3-pyosmium python3-numpy python3-scipy \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
