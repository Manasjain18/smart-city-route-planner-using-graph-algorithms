# Architecture

## Parts

```
                 ┌──────────── offline ────────────┐
 OSM .pbf ──▶ router_build ──▶ graph file ──▶ router_server ◀── HTTP
              router_osm        (mmap)        router_service
                  │                                │
                  └────────▶ router_io ◀───────────┘
                                 │
                            router_core

 router_cli ──▶ router_io, router_synthetic ──▶ router_core
 router_bench, router_bench_graph ──▶ the libraries
```

| Library | Contents |
|---|---|
| `router_core` | Graph, road table, road index, search, bounds, closures, `RoutingEngine` |
| `router_io` | Graph file, text import, OpenStreetMap tag rules, validation |
| `router_osm` | OpenStreetMap reader; the only user of libosmium, never deployed |
| `router_service` | The HTTP API as parameters in, JSON out, plus admission control |
| `router_synthetic` | Seeded test graphs |

The core does no input or output. `router_server` only moves bytes between the
socket and `Service`.

## Data structures

| Structure | Layout | Size |
|---|---|---|
| Graph | Compressed sparse row: `first_out[n+1]` and 16-byte arcs (head, time, length, road) | 4 B/node, 16 B/arc |
| Coordinates | 1e-7 degree integers | 8 B/node |
| Road table | from, to, forward arc, backward arc, first shape point | 20 B/road |
| Shape points | coordinates, contiguous per road | 8 B/point |
| Road index | runs of up to 8 segments, plus boxes 16 to a group | 8 B/run + about 1 B |
| Landmarks | two node-major arrays of 32-bit distances | 8 B/node/landmark/metric |
| Search workspace | cost, parent arc, epoch stamp, plus the queue | 16 B/node/thread + queue |
| Closures | one 16-bit factor per road | 2 B/road per live snapshot |

The graph is separate from the geometry so that a search touches only the compact
arrays. Time is in milliseconds and length in decimetres, as 32-bit integers;
path costs are 64-bit. Integers make "ALT equals Dijkstra" an exact test.

`Graph`, `RoadGeometry`, `RoadIndex` and `LandmarkTable` hold views plus a shared
owner, so the same code reads arrays in memory or in a mapped file.

## One query

```
request ─▶ parse ─▶ take a search slot (2 run, 4 wait, else 503)
        ─▶ take the current closure snapshot
        ─▶ snap both points (road index)
        ─▶ RoutingEngine::between (A* with landmarks)
        ─▶ JSON ─▶ release the slot
```

## Concurrency

The graph, roads, index, landmarks and places never change after start-up, so
threads share them without locks. Each search slot owns one workspace. Closures
are the only changing map state: an immutable snapshot behind a pointer, replaced
as a whole ([algorithms.md](algorithms.md#closures)).

## Graph file, format 1

```
header (32 bytes): magic, version, byte order, section count, header CRC, file size
section table (32 bytes each): id, element size, count, offset, CRC
payloads, each starting on an 8-byte boundary
```

Sections: metadata, node offsets, arcs, coordinates, places and their names, road
table, shape points, index entries and boxes, and per metric a landmark set with
the fingerprint of the graph it was built for.

The loader rejects wrong magic, version or byte order, truncation, extra data,
checksum mismatches, non-zero padding, unknown or repeated sections, sizes that
would overflow, indexes out of range, roads and arcs that do not describe each
other, and landmarks built for another graph. Saving writes a temporary file and
renames it. Files of another version are refused; rebuild them. Payload checksum
and stored-fingerprint checks happen only under full verification; the quick load
the server uses by default does the rest, and the engine compares landmark
fingerprints itself.

The build ID records the speed table, a hash of topology and weights, and the
simplification applied. Closures that name roads by ID carry it.

## Decisions

| Decision | Reason | Cost |
|---|---|---|
| ALT, not contraction hierarchies | Closures need no re-preprocessing | Much slower queries on long routes |
| Keep a point where road class changes | Position along a road maps closely to time | A few more nodes |
| Shapes simplified only for drawing and snapping | Whole-road costs are unchanged | Snapped position, and so partial-road cost, is approximate |
| Only the largest strongly connected component | Every pair has a route unless closures cut it | Islands and dead-end one-ways are unreachable |
| Map the file instead of loading it | Little private memory, fast start | POSIX only; other systems read it whole |
| Server checks indexes but not payload checksums at start | Faster start, still memory safe | Damaged values would give wrong answers |

## Not built

A map page, turn restrictions, live traffic, contraction hierarchies, accounts,
rate limiting, TLS and deployment.
