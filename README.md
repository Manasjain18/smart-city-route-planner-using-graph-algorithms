# Smart City Route Planner Using Graph Algorithms

A road router for India's main roads, written in C++20 and built from
OpenStreetMap data. It finds fastest or shortest routes with Dijkstra, A* and
ALT (A* with landmarks), and serves them over an HTTP API. On its India graph of
587,000 nodes and 867,000 roads, ALT answers queries between random places
(median route 1,263 km) in 2.9 ms at the median and 14.7 ms at p95 (search engine
only, one thread, on a laptop).

## Features

- Fastest (`time`) and shortest (`distance`) routes on a directed graph that
  obeys one-way rules
- Routes that start and end partway along a road, not only at junctions
- Place search by city or town name
- Road closures and slowdowns that apply without rebuilding anything
- A checksummed, memory-mapped graph file
- Admission control: two searches run, four wait, the rest get `503`

## Technology

| Area | Used |
|---|---|
| Language and build | C++20, CMake with presets, Ninja; GCC 14 and Clang on Linux |
| OpenStreetMap reader | libosmium (offline builder only) |
| HTTP and JSON | cpp-httplib, nlohmann/json |
| Testing | GoogleTest, AddressSanitizer, UBSan, ThreadSanitizer, libFuzzer |
| Packaging and CI | Docker, GitHub Actions |

There is no database, web framework or front end.

## Architecture

```mermaid
flowchart LR
    osm[OpenStreetMap extract] --> build[router_build<br/>offline]
    build --> file[(graph file)]
    file -- memory-mapped --> server[router_server]
    client[HTTP client] <--> server
```

Everything slow or memory-hungry happens once, offline. The server only maps the
finished file.

One request: parse and validate, take a search slot, take the current closure
snapshot, snap both points to roads, search, reply.

| Part | Contents |
|---|---|
| `router_core` | Graph, road table, spatial index, search, closures; no input or output |
| `router_io` | Graph file format, text import, tag rules, validation |
| `router_osm` | OpenStreetMap reader |
| `router_service` | The API as parameters in, JSON out |

Details and design decisions: [docs/architecture.md](docs/architecture.md).

## Algorithms

All three are **one best-first search** with a different lower bound on the
remaining cost ([search.hpp](include/router/search.hpp)).

| Algorithm | Lower bound | Preprocessing |
|---|---|---|
| Dijkstra | none | none |
| A* | straight-line distance, scaled by the best ratio found in the graph | none |
| ALT | triangle inequality over precomputed distances to and from 4 landmarks | a few Dijkstra runs |

ALT suits live closures: closing or slowing a road only raises costs, so the
landmark bounds stay valid and nothing is recomputed. Proofs and trade-offs:
[docs/algorithms.md](docs/algorithms.md).

## From OpenStreetMap to a graph

1. Keep the ten road classes from motorway to tertiary that cars may use, and
   read their one-way direction.
2. Cut them into directed segments with a great-circle length and a time at an
   assumed speed per class.
3. Keep the largest strongly connected component, so that every route exists.
4. Merge points that only bend a road; keep them as the road's shape.
5. Build the spatial index and the landmarks.
6. Write the file, reload it, check it, and only then give it its final name.

A worked example: [docs/data_ingestion.md](docs/data_ingestion.md).

## Build and test

You need Git and Docker. Every command below runs from the project folder, in
PowerShell or in bash on Linux. In Git Bash on Windows, first run
`export MSYS_NO_PATHCONV=1`, so that container paths are not rewritten.

```sh
git clone https://github.com/Manasjain18/smart-city-route-planner-using-graph-algorithms.git
cd smart-city-route-planner-using-graph-algorithms
docker build -f docker/dev.Dockerfile -t road-router-dev docker
docker run --rm -v "${PWD}:/src" -w /src road-router-dev sh -c "cmake --preset release && cmake --build --preset release && ctest --preset release"
```

With PowerShell there is a shortcut: `./tools/dev.ps1 test`, or
`./tools/dev.ps1 ci` for all five builds, fuzzing and the memory gate (the gate
also needs Python 3.9+). Other steps: `debug`, `asan`, `tsan`, `clang`, `fuzz`.

Building without Docker needs GCC 14, CMake 3.25+, Ninja, GoogleTest, libosmium,
cpp-httplib and nlohmann/json on Linux. MSVC and native Windows are untested.

## Build the India graph

The map data is not in this repository. Download it from
[Geofabrik](https://download.geofabrik.de/asia/india.html): about 1.7 GB, and
the build needs about 3.2 GB of memory and roughly 10 minutes. Run the
[build](#build-and-test) first.

```sh
mkdir data
docker run --rm -v "${PWD}:/src" -w /src road-router-dev curl -fL -o data/india.osm.pbf https://download.geofabrik.de/asia/india-latest.osm.pbf
docker run --rm -v "${PWD}:/src" -w /src road-router-dev build/release/router_build --input data/india.osm.pbf --out data/graph.rrg --simplify 5
```

The results in this README come from the dated extract `india-261229`. To use the
same input, download
`https://download.geofabrik.de/asia/india/india-261229.osm.pbf` (MD5
`71e2fba693f0c3721cd7538815a5a2cc`). Geofabrik does not keep every dated file
for ever. `india-latest` changes daily, so its counts will differ.

## Run the server

Build an image holding the server and your graph, then start it:

```sh
docker build -f docker/Dockerfile --build-context graphs=data --build-arg GRAPH=prebuilt -t smart-city-route-planner .
docker run -d --name router -p 127.0.0.1:8080:8080 smart-city-route-planner
```

```sh
curl "http://127.0.0.1:8080/healthz"
curl "http://127.0.0.1:8080/v1/places?q=pune"
curl "http://127.0.0.1:8080/v1/route?from=19.076,72.878&to=18.520,73.857"
docker stop router
docker rm router
```

In Windows PowerShell 5, type `curl.exe` instead of `curl`.

`docker/india.Dockerfile` does the download, graph build and packaging in one
command, for hosts that build from the repository. It needs no local graph, but
downloads the extract again on every uncached build:

```sh
docker build -f docker/india.Dockerfile -t smart-city-route-planner .
```

To try the server **without map data**, leave out `--build-context` and
`--build-arg`. The image then holds a synthetic grid (made-up roads) covering
about latitude 20 to 24.5 and longitude 75 to 79.5:

```sh
docker build -f docker/Dockerfile -t smart-city-route-planner .
```

| Endpoint | Purpose |
|---|---|
| `GET /healthz` | Liveness |
| `GET /v1/info` | Graph version, size, landmarks, closures in force |
| `GET /v1/places?q=` | Find a city or town |
| `GET /v1/route?from=lat,lon&to=lat,lon` | Route; optional `metric`, `algorithm`, `geometry` |
| `GET /v1/closures` | Closed and slowed roads |
| `POST /v1/closures` | Change closures; needs `ROUTER_ADMIN_TOKEN` |

Request formats, status codes and limits:
[docs/pipeline_and_server.md](docs/pipeline_and_server.md).

## Deployment

The project is not hosted publicly. The Docker image is built and checked
locally and in CI. A public instance needs a reverse proxy that buffers requests
in front of it (see [Known limitations](#known-limitations)).

## Results

Measured on 31 December 2026 on one laptop (AMD Ryzen 5 7530U, Docker Desktop),
on the graph built from `india-261229` with 5 m shapes: 586,885 nodes,
1,387,655 arcs, 867,427 roads, 132 MB.

### Search time

`router_bench_graph --queries 1000 --seed 1`: place-to-place queries through the
engine, one thread, without HTTP. Travel time, median / p95 in milliseconds.

| Queries | Dijkstra | A* | ALT |
|---|---|---|---|
| random places (median route 1,263 km) | 37.4 / 68.5 | 19.3 / 79.2 | 2.9 / 14.7 |
| city to city (median 1,339 km) | 33.6 / 69.4 | 16.5 / 74.1 | 2.7 / 12.7 |
| 10 to 100 km apart | 0.29 / 1.84 | 0.16 / 1.41 | 0.05 / 0.49 |

Every cost matched Dijkstra's. On the two long-route sets (random places and city
to city), straight-line A* has a worse p95 than Dijkstra despite settling fewer
nodes, because each node costs it more work.

### Under hosting limits

`tools/memory_gate.py` runs the image with 512 MB, no swap and 0.1 CPU: ready in
5.4 s, median 27 ms and p95 153 ms (40 requests, one at a time), peak memory
124 MB. Timings vary between runs on this laptop.

### Tests

93 of 93 tests pass in Release, Debug, ASan/UBSan, ThreadSanitizer and Clang
builds. [GitHub Actions](https://github.com/Manasjain18/smart-city-route-planner-using-graph-algorithms/actions/workflows/ci.yml) runs those builds, a short
fuzzing pass and the memory gate on every push. The graph-file and text parsers
were also each fuzzed for 15 minutes with no failure. Method and full numbers: [docs/benchmarking.md](docs/benchmarking.md),
[docs/testing.md](docs/testing.md),
[docs/verification_report.md](docs/verification_report.md).

## Known limitations

- **Slow clients can stop the server.** Eight connections that trickle their
  headers occupy every worker. Do not expose it without a reverse proxy that
  buffers requests; none is configured here.
- **Route accuracy is not independently validated**, either against real journeys
  or against another router (the OSRM comparison did not run: see the
  [report](docs/verification_report.md#open-items)).
- **Turn restrictions are not applied**, so a route can include a forbidden turn.
- **Speeds are assumed**, one per road class. No `maxspeed`, no live traffic.
- Roads below tertiary are not included.
- No TLS or rate limiting; closures are lost on restart.

The full list: [docs/technical_risks.md](docs/technical_risks.md).

## Documentation

| Document | Contents |
|---|---|
| [architecture.md](docs/architecture.md) | Parts, data structures, decisions |
| [data_ingestion.md](docs/data_ingestion.md) | OpenStreetMap to a route, on a small example |
| [algorithms.md](docs/algorithms.md) | Search, bounds, merging, snapping, closures |
| [pipeline_and_server.md](docs/pipeline_and_server.md) | Builder, API, limits, image |
| [testing.md](docs/testing.md), [benchmarking.md](docs/benchmarking.md) | What is checked and measured |
| [technical_risks.md](docs/technical_risks.md) | Limitations and open risks |
| [verification_report.md](docs/verification_report.md) | Verification results and open items |

## License and data

The code is under the [MIT License](LICENSE). Its dependencies keep their own
licenses: libosmium (BSL-1.0), protozero (BSD-2-Clause, with Apache-2.0 parts),
cpp-httplib and nlohmann/json (MIT), Expat (MIT), zlib (zlib), bzip2 (BSD-like),
GoogleTest (BSD-3-Clause).

Map data is © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright),
available under the
[Open Database License](https://opendatacommons.org/licenses/odbl/) (ODbL). The
MIT license does **not** cover it. No OpenStreetMap data is in this repository;
the example maps are made up. If you use a graph built from it:

- credit OpenStreetMap contributors wherever routes or places are shown, and
- if you publicly distribute the graph file, or an image containing it, or offer
  public use of it after adapting the data, the ODbL's share-alike terms apply:
  offer that data under the ODbL.

This is a summary, not legal advice.
