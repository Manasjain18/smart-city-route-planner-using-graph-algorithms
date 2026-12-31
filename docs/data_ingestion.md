# From OpenStreetMap to a route

```
India PBF
   │  read ways, keep ten road classes and read their direction
   ▼
road ways ── read the locations of the points they use
   │  one piece per segment: length, assumed time, direction
   ▼
directed graph ── keep the largest strongly connected component
   │
   ▼
pass-through merging ── removed points become road shape
   │  optional shape simplification, Hilbert numbering
   ▼
graph + road table + road index + landmarks + places
   │  write, reload, validate, rename
   ▼
graph file ── mapped by router_server ── snap ── search ── reply
```

Everything up to the file happens once, offline, in `router_build`
([osm_import.cpp](../src/osm_import.cpp)). The server never sees OpenStreetMap.

## What OpenStreetMap contains

- A **node** is a point with a latitude, longitude and optional tags.
- A **way** is an ordered list of node references with tags. A road is a way
  tagged `highway=...`. A long road is many ways; a way crosses junctions freely.
- Two ways meet only if they **share a node**. Lines that merely cross, as at a
  flyover, do not.
- A **relation** groups other objects. Turn restrictions are relations.

## The example

[examples/walkthrough.osm](../examples/walkthrough.osm):

```
                 6                                7
                 ┊ residential                    ↑ secondary, one-way
  1 ──────────── 2 ──────────── 3 ──────────────── 4
   ↖             (primary)     ↙
     ╲── one-way tertiary ── 5 ┘
```

Ways 10 and 11 are a two-way primary road `1-2-3-4`. Way 12 is a one-way
tertiary road `3 → 5 → 1`. Way 13 is a residential street from node 2. Way 14 is
one-way from 4 to a dead end at 7.

```sh
router_build --input examples/walkthrough.osm --out /tmp/walk.rrg
```

### 1. Filtering ([road_rules.cpp](../src/road_rules.cpp))

A way is kept if `highway` is motorway, trunk, primary, secondary, tertiary or
one of their `_link` forms, it is not `area=yes`, and cars may use it: the first
of `motorcar`, `motor_vehicle`, `vehicle`, `access` that is present must not be
`no` or `private`.

Way 13 is residential and is dropped. Four ways remain.

### 2. Direction

| Tags | Drivable |
|---|---|
| `oneway=yes`, `true` or `1` | along the way's node order |
| `oneway=-1` or `reverse` | against it |
| `oneway=no`, `false` or `0` | both |
| otherwise, `junction=roundabout`/`circular` or `highway=motorway` | along |
| anything else | both |

A two-way segment becomes two directed **arcs** sharing one road ID; a one-way
segment becomes one.

### 3. Weights

Each segment's length is the great-circle distance between its ends. Its time is
that length at an assumed speed for the class:

| class | motorway | trunk | primary | secondary | tertiary |
|---|---|---|---|---|---|
| km/h | 80 | 65 | 55 | 45 | 35 |
| `_link` km/h | 50 | 40 | 35 | 30 | 25 |

Both are stored as integers (decimetres, milliseconds), rounded up.

### 4. Largest strongly connected component

A component is *strongly* connected if every point can reach every other while
obeying direction. From node 7 nothing can be left, so it forms its own
component and is removed with way 14. Without this, a route could be asked into
a place with no way out.

### 5. Merging pass-through points

| node | pieces meeting there | decision |
|---|---|---|
| 2 | two primary, two-way (the street is gone) | **removed** |
| 5 | one-way in, one-way out, both tertiary | **removed** |
| 1 | primary and one-way tertiary | kept |
| 3 | three | kept: a junction |
| 4 | one | kept: a dead end |

The result has 3 nodes, 3 roads and 5 arcs:

| road | arcs | shape points |
|---|---|---|
| 1 ↔ 3 (primary) | two | node 2 |
| 3 ↔ 4 (primary) | two | none |
| 3 → 1 (tertiary) | one | node 5 |

**Preserved:** the cost between any two remaining nodes, the line on the map, and
direction. **Changed:** a removed point is no longer a node; it survives only as
shape. A point is not removed where the road class changes, so that "40% of the
way along this road" also means 40% of its travel time.

### 6. Indexing and writing

Nodes are renumbered along a Hilbert curve so that neighbours on the map are
close in memory. The [road index](algorithms.md#finding-the-nearest-road) is
built over road shapes, landmark distances are computed, and named cities and
towns are collected ("Example Town"). The file is written under a temporary name,
reloaded, validated and renamed.

## Loading and querying

`router_server` maps the file into memory. It checks the header, layout and every
index, then uses the arrays in place: only the metadata and place records are
copied out.

For `GET /v1/route?from=28.6001,77.2025&to=28.6,77.215`:

1. **Snap.** The road index finds the nearest open road to each point, and how far
   along it the nearest spot lies: about a quarter of the way from node 1 on road
   `1 ↔ 3`, and halfway along road `3 ↔ 4`.
2. **Seed.** The search starts at both ends of the first road, each with the cost
   of driving there from the spot.
3. **Search.** A* with landmark bounds, until nothing cheaper can remain.
4. **Finish.** The destination can be entered from either end of its road, each
   owing the rest of the distance.
5. **Reply.** Time, distance, and on request the line, cut from the road shapes.

See [algorithms.md](algorithms.md) for each step, and
[pipeline_and_server.md](pipeline_and_server.md) for the commands and the API.

## What the data cannot say here

- **Turn restrictions are not applied**, so a route may make a forbidden turn.
- **Speeds are assumptions**, one per class. `maxspeed` is ignored. There is no
  live traffic.
- `oneway=reversible` and `alternating`, conditional tags and barrier points are
  not interpreted: a reversible road is normally treated as two-way and a gate as
  open.
- Access values other than `no` and `private` (such as `destination`,
  `agricultural` or `military`) do not restrict the route.
- Ferries are not roads here, and places are read only from nodes, so a town
  mapped only as an area is not searchable.
- Roads below tertiary are absent, so a village may snap to a road some distance
  away.
