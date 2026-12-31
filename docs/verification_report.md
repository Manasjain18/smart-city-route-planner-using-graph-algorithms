# Verification report, 31 December 2026

## Summary

The test matrix passes locally, and the builds and the memory gate pass in
[GitHub Actions](https://github.com/Manasjain18/smart-city-route-planner-using-graph-algorithms/actions/workflows/ci.yml). Two items must be dealt with before any public
deployment: slow clients, and the accuracy of routes, which has not been
independently validated (see [Open items](#open-items)).

The India measurements below were taken on this source code. Since then, only a
comment in `tools/count_tier_a.py` and one check in `tools/verify_server.py` have
changed, and the test matrix and all 541 server checks were run again and passed.

## Test results

| Configuration | Result |
|---|---|
| Release | 93 passed, 0 failed |
| Debug | 93 passed, 0 failed |
| ASan + UBSan | 93 passed, 0 failed |
| ThreadSanitizer | 93 passed, 0 failed |
| Clang | 93 passed, 0 failed |
| Compiler warnings | 0 |
| Memory gate, synthetic | passed |
| Workflow lint | passed |

## Defects found by testing and fixed

Each new test was run against the unfixed code first.

| Defect | Before the fix | Fix |
|---|---|---|
| `RoutingEngine::between` priced the ends of a trip before checking that the closure snapshot belonged to the graph | segmentation fault; AddressSanitizer: invalid read in `ClosureSnapshot::cost` | check first (`src/engine.cpp`) |
| A new request could take a freed search slot ahead of one already queued | order `lw` instead of `wl`; failed in 20 of 20 repeats | tickets, served in arrival order (`src/service.cpp`, `service.hpp`) |
| One client trickling its request stopped the server exiting on SIGTERM | test: "server ignored SIGTERM"; with eight, `docker stop` took 30.6 s and killed it (137) | exit after a 5 s grace (`app/router_server.cpp`); now 5.4 s, exit 0 |

The first could not be triggered through the server, which always passes a
matching snapshot. The slot test depends on timing without the fix, although it
failed every time here; with the fix it cannot fail that way, and it passed 200
repeats.

Testing also led to fixes for a non-finite road fraction, an unnecessary full
search for a closed destination, an out-of-bounds read with closures on a graph
without roads, silently accepted duplicate JSON fields, and identical build IDs
for full and simplified graphs.

## Fuzzing on the final source

| Target | Seed | Duration | Inputs | Result |
|---|---|---|---|---|
| `fuzz_graph_file` | 1 | 901 s | 14,956,965 | no failure |
| `fuzz_text_graph` | 1 | 901 s | 5,852,123 | no failure |

The seed fixes the mutation sequence; the count depends on machine speed. The
OpenStreetMap reader is not fuzzed.

## India verification on the final source

- Dataset unchanged: `india-261229.osm.pbf`,
  SHA-256 `e4d9603a600023d1db46fb1cdee4c9fee3e4173b0b236ef33fe3cfdd71461354`.
- Both graphs rebuilt and byte-identical to the earlier ones: full
  `d69572b4bc57e557b287e3953155d39d24dc3229cb4a5f55b5966b9b9e2719cd` (188 s, peak
  3,138 MB), 5 m `5f672771cf07acb2724a24e30657a0718b2effe4052a1dd53aeaebdb9e480443`
  (535 s, peak 3,135 MB).
- 586,885 nodes, 1,387,655 arcs, 867,427 roads, 4,665 places; 2,040 turn
  restrictions ignored.
- `router_bench_graph`, both graphs: 0 mismatches against Dijkstra; 0 mismatches
  in 200 brute-force snaps each.
- `tools/verify_server.py`: 541 checks, 0 failures; server exit 0.

### Speed (engine only, one thread, travel time, median / p95 ms)

| Queries | Dijkstra | A* | ALT |
|---|---|---|---|
| random places (median 1,263 km) | 37.4 / 68.5 | 19.3 / 79.2 | 2.9 / 14.7 |
| city pairs | 33.6 / 69.4 | 16.5 / 74.1 | 2.7 / 12.7 |
| 10 to 100 km apart | 0.29 / 1.84 | 0.16 / 1.41 | 0.05 / 0.49 |

These are for the 5 m graph. Over HTTP with 4 clients,
`verify_server.py` saw 335 routes a second, median 9 ms, p95 28 ms.

### Memory and the gate (512 MB, 0.1 CPU)

| Graph | Ready | Median / p95 | Peak resident | Private |
|---|---|---|---|---|
| India, 5 m | 5.4 s | 27 / 153 ms | 124 MB | 26 MB |
| India, full | 2.7 s | 22 / 107 ms | 162 MB | 35 MB |
| Synthetic (repeat run) | 3.0 s | 196 / 1,392 ms | 199 MB | 43 MB |

Timings vary on this laptop: the synthetic run inside the matrix gave 23.9 s and a
p95 of 3.3 s, while an immediate repeat gave the figures above.

## Comparisons between graph variants

These used the engine before the snapshot check, on identical graph files.

- Eight landmarks against four: about 30% fewer settled nodes, similar times,
  about 19 MB more.
- Full against 5 m shapes over 977 routes: 5 of 1,954 snaps chose another road;
  length differed by 5 m at the median and 3.8 km at worst.
- The walkthrough example gives the documented 3 nodes, 3 roads and 5 arcs.

## Checks on a clean export

Run locally in Docker. The files were exported from the Git index into an empty
folder, as a clone would get them.

| Check | Result |
|---|---|
| Toolchain image without cache, then the README build and test command | exit 0, 93 of 93 |
| `./tools/dev.ps1 ci` | exit 0: 93 of 93 in five builds, fuzz 317,024 and 160,474 inputs, gate and lint passed |
| README India build (extract copied, not downloaded) | exit 0, 202 s, counts as above |
| Image with that graph | health, place search and routes answered; stopped with code 0 |
| `docker/india.Dockerfile` without cache, `india-latest` | exit 0, 768 s, image 356 MB as listed by Docker |
| That image with 512 MB and 0.1 CPU | ready in 1.6 s, three routes answered, 97 MB peak, stopped with code 0 |
| Graph build alone with 2 CPUs and 4 GB | 152 s, no out-of-memory event; the cgroup reached the 4 GB cap, file cache included |

The `india-latest` graph had 587,008 nodes and 867,618 roads.

## Open items

- **Slow clients.** With seven slow connections `/healthz` answered in 0.02 s;
  with eight it timed out after 20 s. The HTTP library has a per-read timeout but
  no deadline for a whole request. A buffering reverse proxy is needed and has
  not been set up or tested. 300 abrupt disconnects did no harm.
- **No comparison with another router.** `osrm-extract` exited 137 (most likely
  out of memory; Docker had 7.4 GiB) with 12 threads and with 2, so
  `tools/compare_osrm.py` has not run.
- Turn restrictions are not applied, speeds are assumed, and there is no live
  traffic.
- No reverse proxy, TLS or rate limiting, and no run on a hosting service.
- A listener that fails while running would exit with status 0 (seen by reading
  the code, not reproduced).
- MSVC, native Windows and the non-mapping loader are untested.

The full list is in [technical_risks.md](technical_risks.md).

## Reproduce

From a clone, in PowerShell with Docker running. Python 3.9+ is needed for the
gate and the server checks.

```powershell
./tools/dev.ps1 ci
./tools/dev.ps1 fuzz 900 1
```

Get the extract (about 1.7 GB) and build both graphs. `test` creates
`build/release` first.

```powershell
./tools/dev.ps1 test
New-Item -ItemType Directory -Force data/full
curl.exe -L -o data/india-261229.osm.pbf https://download.geofabrik.de/asia/india/india-261229.osm.pbf

docker run --rm -v "${PWD}:/src" -w /src road-router-dev build/release/router_build `
  --input data/india-261229.osm.pbf --out data/graph.rrg `
  --source-date 2026-12-29 --validate 1000 --simplify 5
docker run --rm -v "${PWD}:/src" -w /src road-router-dev build/release/router_build `
  --input data/india-261229.osm.pbf --out data/full/graph.rrg `
  --source-date 2026-12-29 --validate 100 --simplify 0
Get-FileHash data/graph.rrg, data/full/graph.rrg   # compare with the hashes above

python tools/memory_gate.py --graph-dir data
python tools/memory_gate.py --graph-dir data/full
```

Server checks and benchmark:

```powershell
docker run -d --name rp -p 127.0.0.1:8081:8080 -e ROUTER_ADMIN_TOKEN=local-test `
  -v "${PWD}:/src:ro" -w /src road-router-dev `
  build/release/router_server --graph data/graph.rrg --host 0.0.0.0
python tools/verify_server.py --url http://127.0.0.1:8081 --token local-test
docker rm -f rp

docker run --rm -v "${PWD}:/src:ro" -w /src road-router-dev sh -c `
  "cp data/graph.rrg /tmp/g.rrg && build/release/router_bench_graph --graph /tmp/g.rrg"
```
