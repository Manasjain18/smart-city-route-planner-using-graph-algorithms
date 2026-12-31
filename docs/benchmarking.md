# Benchmarking

There are two benchmarks. `router_bench` generates **synthetic** grids;
`router_bench_graph` measures a built graph file. Never mix their numbers.

The India results come first. The [synthetic benchmark](#synthetic-benchmark)
uses jittered square grids with invented speeds, and says nothing about India.

## Benchmarking a built graph

```sh
build/release/router_bench_graph --graph graph.rrg [--queries 1000] [--seed 1]
```

- Place-to-place queries through the engine, one thread, not over HTTP: random
  places, city pairs, and straight-line separation bands up to 2,000 km.
- Travel time on every set, distance on the random set, then scattered closures
  and a regional closure around Mumbai.
- Up to 5 warm-up queries before each algorithm and set. Every cost is compared
  with Dijkstra's; a mismatch makes the run fail.
- Nearest-road timing at four scatter distances, with 50 points at each checked
  against every segment.
- Reports load time, engine start-up, and resident and peak memory. The file cache
  is not dropped, so the load time is not a cold start.

## India results, 31 December 2026

Source: `router_bench_graph --queries 1000 --seed 1` on the graphs built from
`india-261229` (586,885 nodes, 1,387,655 arcs). Release build with GCC 14.2 in
Docker on an AMD Ryzen 5 7530U laptop on mains power, one thread, one run.

Shapes simplified to 5 m, travel time, milliseconds (median / p95):

| Query set | Dijkstra | A* | ALT | ALT median settled |
|---|---|---|---|---|
| random places (median 1,263 km) | 37.4 / 68.5 | 19.3 / 79.2 | 2.9 / 14.7 | 20,029 |
| city to city (median 1,339 km) | 33.6 / 69.4 | 16.5 / 74.1 | 2.7 / 12.7 | 19,328 |
| 10 to 100 km apart | 0.29 / 1.84 | 0.16 / 1.41 | 0.05 / 0.49 | 281 |
| 100 to 500 km apart | 5.5 / 15.5 | 2.5 / 9.4 | 0.54 / 3.1 | 4,383 |
| 500 to 2,000 km apart | 36.7 / 68.9 | 20.3 / 65.1 | 3.6 / 12.3 | 26,191 |
| random, 1,000 roads closed or slowed | 38.9 / 70.6 | 19.9 / 79.9 | 3.1 / 16.1 | 22,768 |
| city pairs, 27,899 roads closed or slowed around Mumbai | 33.1 / 70.2 | 16.6 / 73.6 | 2.6 / 13.3 | 18,715 |

- No mismatch with Dijkstra in any set, on either graph.
- Settled node counts repeat exactly; times vary by a few per cent between runs.
- On long queries straight-line A* has a worse p95 than Dijkstra. At p95 on random
  places it settles 36% fewer nodes (358,510 against 557,963) yet takes 16% longer,
  so each node costs about 1.8 times as much. The likely cause is the great-circle
  calculation for every relaxed arc; it has not been profiled. The server uses ALT
  for time, and A* only for distance, where its median is a third of Dijkstra's.
- The query sets lean long (median over 1,200 km for random and city pairs), so
  they overstate the cost of typical use. The distance bands show shorter trips.
- Shortest distance (random places): Dijkstra 35.6 / 65.0, A* 11.0 / 53.6.
- Nearest road: median 6 to 9 microseconds, p95 about 13 or less, except the
  first set of points, whose p95 was 0.76 ms because it was still loading pages
  of the mapped file. 200 queries were checked against every segment, with no
  mismatch.
- Full shapes give nearly the same settled counts and similar times (ALT random
  places 3.0 / 15.2), with 297 MiB resident against 152 MiB.
- Eight landmarks instead of four settle about 30% fewer nodes, but times move
  little (ALT random places 2.7 / 14.6) and memory rises by about 19 MB. Four is
  kept.

These are engine times, without HTTP or JSON, and say nothing about 0.1 CPU.

## Simplification

The builder keeps exact shapes by default. **Serve with `--simplify 5`**: the file
is 132 MB instead of 278 MB. Over 977 routes answered by both builds, 5 of 1,954
snaps chose a different road, snap distances differed by at most 5 m, and route
length differed by 5 m at the median, 36 m at p95 and 3.8 km at worst.

## Synthetic benchmark

`router_bench` compares the three algorithms on generated grids.

### Run

```powershell
./tools/dev.ps1 bench
./tools/dev.ps1 bench --sizes 100,300 --queries 500 --landmarks 8 --seed 3
```

### Method

- The same seeded query pairs for all three algorithms, one thread, after 20
  untimed warm-up queries.
- Each cost is compared with Dijkstra's; any mismatch makes the run fail.
- "Nearby" targets are within 20 grid steps in each direction; "anywhere" pairs
  are two random nodes.
- Times include path reconstruction. Percentiles are nearest-rank.
- Memory: array sizes are computed; resident and peak are read from
  `/proc/self/status` and cover the whole process, including both metrics'
  tables. The peak is cumulative across sizes and includes preprocessing.

### Reading the results

On the million-node grid, "anywhere" pairs, time metric:

| | median | p95 |
|---|---|---|
| ALT speed-up over Dijkstra | about 6x | about 1.6x |
| ALT speed-up over straight-line A* | about 2x | about 1.3x |

- ALT helps the typical query much more than the slowest ones.
- On nearby pairs, ALT's p95 nodes settled can exceed A*'s under the distance
  metric, with four landmarks.
- Nodes are numbered row by row, which is cache-friendly. The map builder gets
  the same effect by numbering along a Hilbert curve.
- One run on a laptop inside Docker (AMD Ryzen 5 7530U). Times move from run to
  run, and have measured 15 to 40 per cent slower on battery; compare two
  versions back to back. Nodes settled are exactly repeatable.

### Full output, 31 December 2026

Seed 1, one thread. Compiler 14.2.0.

### SYNTHETIC grid 100 x 100: 10000 nodes, 35091 arcs

Generated in 0.00 s. Landmark selection and tables: time 0.01 s, distance 0.01 s.
Graph arrays 0.6 MiB; 4 landmarks 0.3 MiB per metric.

Nearby pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.043 | 0.141 | 686 | 2019 | 0 |
| astar | 0.027 | 0.079 | 210 | 617 | 0 |
| alt | 0.015 | 0.060 | 132 | 567 | 0 |

Unreachable pairs in this set: 0.

Nearby pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.039 | 0.122 | 631 | 1909 | 0 |
| astar | 0.018 | 0.054 | 116 | 383 | 0 |
| alt | 0.010 | 0.051 | 86 | 578 | 0 |

Unreachable pairs in this set: 0.

Anywhere pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.334 | 0.641 | 4877 | 9429 | 0 |
| astar | 0.158 | 0.692 | 1301 | 5794 | 0 |
| alt | 0.092 | 0.522 | 858 | 5062 | 0 |

Unreachable pairs in this set: 0.

Anywhere pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.293 | 0.581 | 4817 | 9470 | 0 |
| astar | 0.156 | 0.631 | 1158 | 4503 | 0 |
| alt | 0.084 | 0.473 | 859 | 4989 | 0 |

Unreachable pairs in this set: 0.

Process memory with this graph loaded: 6 MiB resident, 6 MiB peak so far.

### SYNTHETIC grid 300 x 300: 90000 nodes, 316699 arcs

Generated in 0.02 s. Landmark selection and tables: time 0.13 s, distance 0.13 s.
Graph arrays 5.9 MiB; 4 landmarks 2.7 MiB per metric.

Nearby pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.079 | 0.268 | 783 | 2361 | 0 |
| astar | 0.037 | 0.105 | 225 | 642 | 0 |
| alt | 0.020 | 0.072 | 145 | 528 | 0 |

Unreachable pairs in this set: 2.

Nearby pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.057 | 0.170 | 751 | 2074 | 0 |
| astar | 0.020 | 0.060 | 120 | 380 | 0 |
| alt | 0.012 | 0.059 | 75 | 462 | 0 |

Unreachable pairs in this set: 2.

Anywhere pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 4.930 | 11.035 | 45979 | 85707 | 0 |
| astar | 2.110 | 10.423 | 12378 | 55321 | 0 |
| alt | 0.738 | 5.831 | 4975 | 39041 | 0 |

Unreachable pairs in this set: 1.

Anywhere pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 4.013 | 9.285 | 45762 | 85710 | 0 |
| astar | 1.704 | 7.139 | 10399 | 42840 | 0 |
| alt | 0.721 | 5.321 | 5186 | 35967 | 0 |

Unreachable pairs in this set: 1.

Process memory with this graph loaded: 27 MiB resident, 27 MiB peak so far.

### SYNTHETIC grid 1000 x 1000: 1000000 nodes, 3523797 arcs

Generated in 0.20 s. Landmark selection and tables: time 2.06 s, distance 1.99 s.
Graph arrays 65.2 MiB; 4 landmarks 30.5 MiB per metric.

Nearby pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.120 | 0.334 | 870 | 2358 | 0 |
| astar | 0.050 | 0.129 | 234 | 647 | 0 |
| alt | 0.034 | 0.110 | 165 | 605 | 0 |

Unreachable pairs in this set: 0.

Nearby pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 0.101 | 0.268 | 819 | 2055 | 0 |
| astar | 0.032 | 0.082 | 128 | 379 | 0 |
| alt | 0.026 | 0.107 | 95 | 549 | 0 |

Unreachable pairs in this set: 0.

Anywhere pairs, time metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 91.800 | 193.967 | 481549 | 949033 | 0 |
| astar | 31.551 | 156.770 | 131514 | 586759 | 0 |
| alt | 15.287 | 121.749 | 67464 | 480558 | 0 |

Unreachable pairs in this set: 0.

Anywhere pairs, distance metric, 1000 queries

| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |
|---|---|---|---|---|---|
| dijkstra | 88.848 | 193.555 | 483612 | 948165 | 0 |
| astar | 26.650 | 121.142 | 112238 | 449767 | 0 |
| alt | 14.973 | 104.729 | 75009 | 468571 | 0 |

Unreachable pairs in this set: 0.

Process memory with this graph loaded: 157 MiB resident, 259 MiB peak so far.

Total mismatches against Dijkstra: 0
