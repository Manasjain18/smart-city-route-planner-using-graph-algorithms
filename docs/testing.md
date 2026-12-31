# Testing

## Run

`./tools/dev.ps1 ci` runs everything. Single steps: `test`, `debug`, `asan`,
`tsan`, `clang`, `fuzz`. Builds treat warnings as errors.

## Layers

| File | What it checks |
|---|---|
| `test_search.cpp` | Hand-worked answers: one-way arcs, disconnection, invalid IDs, ties, parallel and zero-weight arcs, costs above 32 bits, workspace reuse, an inconsistent bound |
| `test_differential.cpp` | Dijkstra, A* and ALT against a Bellman-Ford reference: all pairs on 400 tie-heavy and 400 geometric random graphs, both metrics, with path validity; a larger synthetic grid |
| `test_landmarks.cpp` | ALT bound admissible, consistent and truthful about unreachability, on every node and arc of 300 graphs; selection; overflow; stale tables |
| `test_graph.cpp` | CSR construction and validation, reversal, distances, repeatable generation |
| `test_io.cpp` | Round trips; every truncation; flipping bits in every byte; damage with repaired checksums; text import errors |
| `test_graph_ops.cpp` | Strong components against mutual reachability on 500 graphs; a million-node chain; reordering keeps every distance |
| `test_road_rules.cpp`, `test_osm.cpp` | Tag rules; importing a hand-written map and broken files |
| `test_roads.cpp` | Merging against Bellman-Ford on the unmerged graph; place-to-place routes against cutting the roads and running Bellman-Ford, on unmerged and merged maps, with and without closures; loops, one-way and parallel roads, same-road trips, junction tolerance; closure snapshots under a writer |
| `test_road_index.cpp` | Nearest road against checking every segment; rejected roads |
| `crosscheck_count.py` | Builder counts against the Python counting script on 75 random maps, including maps with equally large components |
| `test_service.cpp` | API replies and errors, snapping limits, queue limits, admin token, closure changes and files, queries while closures change |
| `server_test.py` | The real server over sockets: statuses, limits, closures and the token, a request burst, the log, and stopping straight after start |
| `fuzz/` | libFuzzer on the graph loader (then querying what it accepts) and on the text format |
| `test_concurrency.cpp` | Four threads sharing one engine (meaningful under `tsan`) |
| `cli_test.cmake` | Commands, outputs and exit codes end to end |

The reference solver shares no logic with the search, so the two are unlikely to
be wrong in the same way. Several tests also assert that the interesting case
actually occurred (unreachable pairs, non-zero bounds), so they cannot pass
vacuously.

## Checks on the real India graph

The tests above use small maps. These run on the built graph:

| Tool | What it checks |
|---|---|
| `router_build --validate N` | Shortest costs before and after merging; strong connectivity; Dijkstra, A* and ALT agree on N node pairs and N pairs of places |
| `router_bench_graph` | Every timed query against Dijkstra, with and without closures; nearest road against every segment |
| `tools/verify_server.py` | A running server: routes between cities checked for length, speed, geometry lying on roads and agreement between algorithms; closures; errors; load |
| `tools/compare_osrm.py` | Distances and times against OSRM on random city pairs (not yet run, see Gaps) |

## Results

All of these are from 31 December 2026, after the last code change, in Debian
trixie containers (GCC 14.2 and Clang), starting from a deleted `build/`
directory and an image built without cache. The same builds and the memory gate
run in [GitHub Actions](https://github.com/Manasjain18/smart-city-route-planner-using-graph-algorithms/actions/workflows/ci.yml) on every push.

| Configuration | Result |
|---|---|
| Release | 93 of 93 passed |
| Debug | 93 of 93 passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | 93 of 93 passed |
| ThreadSanitizer | 93 of 93 passed |
| Clang, release | 93 of 93 passed |
| Compiler warnings (treated as errors) | none |
| Fuzz, graph file, seed 1, 901 s | 14,956,965 inputs, no failure |
| Fuzz, text graph, seed 1, 901 s | 5,852,123 inputs, no failure |
| Memory gate, synthetic graph | passed |
| Workflow lint (`actionlint`) | passed |

A clean fuzz run is not evidence that no defect exists.

In the cross-check, one of the 75 maps has tied largest components; a separate
C++ test covers repeatable choice between two equal ones.

### India graph

Both graphs were rebuilt with the final `router_build` from the Geofabrik extract
`india-261229` and are **byte-identical** to the ones benchmarked earlier.

| File | SHA-256 |
|---|---|
| extract | `e4d9603a600023d1db46fb1cdee4c9fee3e4173b0b236ef33fe3cfdd71461354` |
| full shapes | `d69572b4bc57e557b287e3953155d39d24dc3229cb4a5f55b5966b9b9e2719cd` |
| 5 m shapes | `5f672771cf07acb2724a24e30657a0718b2effe4052a1dd53aeaebdb9e480443` |

The builder's way, point, arc, component and merged-node counts equal those of
`tools/count_tier_a.py` run on the same file (merged nodes after adding the 3,448
kept for a change of road class). The 5 m build passed 2,048 cost comparisons
between the unmerged and merged graph and 1,000 node pairs and 1,000 place pairs
on which the algorithms agreed; the full build passed 200, 100 and 100.

| Check on the final source | Result |
|---|---|
| `router_bench_graph --queries 1000`, both graphs | no mismatch with Dijkstra; 200 snaps each matched brute force |
| `tools/verify_server.py`, 5 m graph | 541 of 541 checks passed |
| Memory gate, 5 m graph (512 MB, 0.1 CPU) | passed: ready 5.4 s, median 27 ms, p95 153 ms, peak 124 MB, private 26 MB |
| Memory gate, full-shape graph | passed: ready 2.7 s, median 22 ms, p95 107 ms, peak 162 MB, private 35 MB |

The gate times 40 requests one at a time; its burst also gets 503 replies, which
is admission control working. Its timings move from run to run on this laptop: an
earlier run of the 5 m graph gave a median of 13 ms and a p95 of 100 ms.

## Gaps

- **No comparison with another router.** OSRM was unavailable: on this machine
  (Docker with 7.4 GiB) `osrm-extract` of the same India roads was killed with exit
  code 137, with 12 threads and with 2, while generating its edge-expanded graph.
  Running out of memory is the likely cause. `tools/compare_osrm.py` has never
  run. Dijkstra and ALT read the same graph and would agree on a wrong one.
- Turn restrictions, speeds and the choice of roads are not checked against
  reality by any test.
- Each parser has been fuzzed for 15 minutes at most, and the OpenStreetMap
  reader (libosmium) is not fuzzed.
- The HTTP library's request handling is tested only for the cases listed above.
- The workspace epoch wrapping after 2^32 queries is not tested.
- MSVC and native Windows are untested, including the non-mapping loader.
