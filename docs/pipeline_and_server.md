# Map import and server

## Building a graph from OpenStreetMap

```sh
router_build --input MAP.osm.pbf --out graph.rrg [--landmarks 4] [--source-date D]
             [--validate 100] [--simplify METRES] [--merge yes|no]
```

1. Read the ways. Keep the ten classes from motorway to tertiary with their
   links; drop areas and roads closed to ordinary cars.
2. Read direction from `oneway`, roundabouts and motorways.
3. Read locations for just the points those ways use.
4. One piece per segment. Length is great-circle distance; time uses an
   **assumed** speed per class. Both round up, so no short segment costs zero.
5. Keep the largest strongly connected component, so every route exists. Between
   equally large components the choice is arbitrary but repeatable.
6. Merge pass-through points into roads, keeping them as road shape
   ([algorithms.md](algorithms.md#merging-pass-through-points)), and check on
   sampled pairs that shortest costs did not change.
7. Optionally simplify road shapes. Lengths and times are already fixed, so this
   affects only drawing and snapping.
8. Number nodes along a Hilbert curve and order roads by their first node, so
   neighbours on the map are close in memory.
9. Build the road index and the travel-time landmarks (none for distance).
10. Collect cities and towns by name (`name:en` if present) for place search.
11. Write to a temporary name, reload with full checks, and confirm the graph is
    strongly connected and that Dijkstra, A* and ALT agree on random node pairs
    and on random places partway along roads. Only then give the file its real
    name, so a failed build keeps the old graph.

`--validate N` sets the size of the checks in steps 6 and 11: about N pairs for
the merge comparison (rounded up to a square, per metric), and N node pairs and N
place pairs afterwards. With `--validate 0` only strong connectivity is checked.

Turn restrictions are counted but **not applied**. A segment whose end point is
absent from the file is dropped and counted.

A test compares `router_build` with `tools/count_tier_a.py`, an independent
Python implementation of the same rules, on 75 random maps: way, restriction,
component, node and arc counts before and after merging. The script merges across
changes of road class and the builder does not, so merged counts are compared
after adding back the points kept for that reason. Sparse maps often have several
largest components of equal size; there the builder's result must equal one of
them. The test checks filtering, direction and merging, not lengths or times.

## Server

```sh
router_server --graph graph.rrg [--host 127.0.0.1] [--port 8080]
              [--verify structure|full] [--closures FILE]
```

Set `ROUTER_ADMIN_TOKEN` to allow closures to be changed over the API.

| Endpoint | Purpose |
|---|---|
| `GET /healthz` | Liveness; takes no search slot, though like any request it needs a free worker thread |
| `GET /v1/info` | Graph version, source date, size, landmarks, closures in force |
| `GET /v1/places` | `q=` the start or any part of a city or town name; up to 10 results, ASCII case ignored |
| `GET /v1/route` | `from=lat,lon&to=lat,lon`, optional `metric=time\|distance`, `algorithm=dijkstra\|astar\|alt`, `geometry=true\|false` |
| `GET /v1/closures` | Every closed or slowed road, with its ends |
| `POST /v1/closures` | Close, slow or restore roads; needs `Authorization: Bearer <token>` |

The default algorithm is ALT if the graph has landmarks for the metric, otherwise
straight-line A*. A graph from `router_build` has them for time only. The port can
also be set with the `PORT` environment variable.

### Snapping and routing

Each point snaps to the nearest open road, anywhere along it, using the road
index. It is rejected beyond 5 km and marked `far_from_road` beyond 1 km. The
route starts and ends partway along those roads and obeys one-way rules; a point
within a metre of a road's end is the junction itself
([algorithms.md](algorithms.md#routing-between-places-partway-along-roads)).

The snap is to the nearest road whatever its direction. Beside a divided road,
this can pick the opposite carriageway and give a long way round.

An unknown parameter, or one given twice with different values, is refused. An
exact duplicate (`from=X&from=X`) is merged by the HTTP library and accepted.

### Closures

```json
{"changes": [{"at": "19.07600,72.87770", "action": "close"},
             {"road": 1234, "action": "slow", "factor": 2.5},
             {"road": 99, "action": "restore"}]}
```

A change names a road by ID, or by a point within 100 m of it, which selects the
single nearest road. Both directions of a two-way road change together, but each
carriageway of a divided road is its own road: closing one leaves the other open. `factor` is from 1 to 100 and slows travel time; speeding a road
up is refused because it would break the search bounds. A request changes all its
roads or none, with at most 100 changes per request and 10,000 roads affected in
all (the check counts every change in a request as a new road). A repeated field
is refused. A query sees one consistent state from start to finish.

Road IDs belong to one build of the graph. A request may carry `graph_version`,
and is then refused if it does not match, but the API does **not** require it.

Closures live in memory. After a restart the server has only those in the
`--closures` file, which uses the same format, allows 10,000 changes and must give
`graph_version` if it names roads by ID.

| Status | Meaning |
|---|---|
| 400 | Missing, repeated, unknown or invalid parameter or field |
| 401 | Missing or wrong admin token |
| 403 | No admin token configured, so closures cannot be changed |
| 404 | No route, or unknown path or method |
| 409 | Road IDs from another graph version, or too many closures |
| 413, 414 | Body or request line too long |
| 422 | No open road within 5 km of a point |
| 503 | Two searches running and four waiting |

**Loading.** The file is memory-mapped, so the graph is used where it lies. By
default (`--verify structure`) the server checks the header, its checksum, the
layout and every index, which keeps a damaged file from causing out-of-bounds
reads, but skips payload checksums. The engine still hashes the arcs and offsets
to match them with the landmark table, so a damaged weight is caught when the file
has landmarks. Damaged coordinates, shapes, index boxes, places or landmark
distances are not, and would give wrong answers. `router_build` and the image build
verify everything; pass `--verify full` for a file that has been copied since.

**Builder and server check different things.** The builder proves the graph is fit
to serve (step 11). The server only proves the file is safe to read and has roads;
it does not re-check connectivity or compare algorithms. Replace a live graph by renaming a new file over it, never by
overwriting it.

**Limits.** Two searches run, four wait, eight worker threads, at most 64 queued
connections, 5 s read and 10 s write timeouts, 16 KiB request bodies, one request
per connection. Send closure changes as `Content-Type: application/json`: the HTTP
library may apply a smaller limit of its own to form-encoded bodies (not tested
here). A search has no time limit of its own: an unreachable target (which
closures can create) makes it explore everything reachable. Each request is
logged as status and path; the query string, which holds locations, is not.

Not built: the map page, request rate limits and TLS (a hosting platform
normally terminates TLS). The admin token is a single shared secret, sent in
clear unless TLS is in front.

### Queueing, shutdown and slow clients

Waiting searches are served in order of arrival. On SIGINT or SIGTERM the server
stops accepting and lets requests in progress finish; if any is still unfinished
after 5 s it exits anyway, with status 0.

The server does **not** defend itself against slow clients: eight of them occupy
every worker. It needs a buffering reverse proxy in front
([technical_risks.md](technical_risks.md)).

## Image and memory gate

`docker/Dockerfile` builds an image holding the server and one graph file. By
default the file is a **synthetic** 1,000,000-node grid; a built graph can be put
in instead.

`docker/india.Dockerfile` instead downloads an extract and builds the India graph
while the image is built (`--build-arg INDIA_URL=...` picks the extract).

```sh
python tools/memory_gate.py                              # synthetic
python tools/memory_gate.py --graph-dir data                 # data/graph.rrg, built as in the README
```

It runs the image with 512 MB, no swap and 0.1 CPU, and fails on a peak above
300 MB, private memory above 100 MB, a failed health check, an unexpected status
or an unclean stop. Half the requests in its burst ask for the route's line.

### Results, 31 December 2026, final source

One machine: Docker Desktop on an AMD Ryzen 5 7530U laptop.

| Measure | SYNTHETIC grid | India, 5 m shapes | India, full shapes |
|---|---|---|---|
| Ready after start | 3.0 s | 5.4 s | 2.7 s |
| One request at a time (40), median | 196 ms | 27 ms | 22 ms |
| the same, p95 | 1,392 ms | 153 ms | 107 ms |
| Slowest health check during a burst | 0.10 s | 1.09 s | 1.01 s |
| Idle resident (private) | 158 (35) MB | 87 (22) MB | 102 (22) MB |
| Peak resident (private after load) | 199 (43) MB | 124 (26) MB | 162 (35) MB |

All passed. Timings vary widely on this laptop, especially for the synthetic
grid: a run started straight after several builds took 23.9 s to be ready, with a
median of 298 ms and a p95 of 3.3 s, and an immediate repeat gave the column
above. Memory figures were stable across runs.

## Continuous integration

`./tools/dev.ps1 ci` runs the tests in release, debug, ASan/UBSan, ThreadSanitizer
and Clang builds, fuzzing and the memory gate, and lints the workflow if the
`rhysd/actionlint` image is present. `.github/workflows/ci.yml` runs the same
builds and the gate on GitHub for every push and pull request
([workflow runs](https://github.com/Manasjain18/smart-city-route-planner-using-graph-algorithms/actions/workflows/ci.yml)).
