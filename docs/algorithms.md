# Algorithms

All three are one best-first search, [search.hpp](../include/router/search.hpp),
with a different lower bound `h(v)` on the cost from `v` to the target. The queue
is ordered by `g(v) + h(v)`, where `g(v)` is the cheapest cost found so far.

## Terms

- **Admissible:** `h(v)` never exceeds the true cost from `v` to the target.
- **Consistent:** `h(u) <= w(u,v) + h(v)` for every arc `u -> v`.

## The search

One function, `search_between`, takes several possible **sources** and
**targets**, each with a cost already paid or still owed. A node-to-node query is
the case of one of each with cost 0; a query between places partway along roads
uses two of each.

1. Label each source with its cost and queue it.
2. Take the entry with the smallest key. Stop if the key is not below the best
   complete route found (or the limit given by the caller).
3. Skip the entry if the node has since been labelled more cheaply (lazy
   deletion instead of decrease-key).
4. If the node is a target, its cost plus what the target owes is a candidate
   answer.
5. For each outgoing arc that gives a cheaper cost, relabel the head, record the
   **parent arc**, and queue it.

**Why it is correct.** Suppose a route cheaper than the best found existed. Some
node on it would still be queued with its true cost so far, and because `h` never
overestimates the rest, including what the target owes, its key would be below the
best, so the search would not have stopped. This needs non-negative weights and
admissibility only.

**Consistency** additionally means a node's cost is final when first taken, so
each node is expanded once. The code does not depend on that: an improved node is
queued again, and a test uses an inconsistent bound to show the answer holds.

**Zero-weight arcs** are supported. Relabelling requires a strictly lower cost,
so zero-weight cycles end.

**Parent arcs, not parent nodes,** because with parallel arcs the pair of nodes
does not say which road was used. An arc's tail is found by binary search of the
node offsets when the path is rebuilt, which saves 4 bytes per node of workspace.

**Ties** are broken by larger `g`, then smaller node ID, so results repeat.

**Complexity.** O((n + m) log m) time and O(n + m) memory in the worst case. A
better bound shrinks the part of the graph visited, not the worst case.

## Dijkstra

`h(v) = 0`.

## Straight-line A*

`h(v) = floor(k * great_circle(v, t))`, where `k` is the smallest
`weight / great_circle(tail, head)` over all arcs whose ends differ, reduced by
one part in 10^9 against floating-point rounding.

Taking `k` from the graph instead of an assumed top speed means bad data can
weaken the bound but never break it. It is consistent: each arc's weight is at
least `k` times the distance between its ends, great-circle distance obeys the
triangle inequality, and weights are integers, so rounding down keeps the
inequality.

The weakness: one unrealistically fast or "teleporting" arc drags `k` down for
the whole graph. In an imported map this is bounded: an arc's length is never less
than the straight line between its ends and no class is faster than 80 km/h.

## ALT

For a landmark `L`, the triangle inequality gives two lower bounds:

- `d(L,t) - d(L,v)`, because `d(L,t) <= d(L,v) + d(v,t)`
- `d(v,L) - d(t,L)`, because `d(v,L) <= d(v,t) + d(t,L)`

`h(v)` is the largest of these over all landmarks, and at least 0.

**Unreachable distances** need care:

| Known | Conclusion |
|---|---|
| `L` reaches `v` but not `t` | `v` cannot reach `t`: prune |
| `t` reaches `L` but `v` does not | `v` cannot reach `t`: prune |
| any other missing distance | that term says nothing: skip it |

The pruning rules are also what keep the bound consistent when some terms are
missing at one end of an arc.

**Preprocessing.** One Dijkstra from each landmark on the graph and one on the
reversed graph. O(k (n + m) log m) time, 8kn bytes. The reversed graph is
discarded.

**Selection** is farthest-point, among nodes with an outgoing arc: each new
landmark is the node whose cost from the nearest existing landmark is greatest,
unreached nodes first, so separate
components get covered. Landmarks behind the target make the bound tight, which
is why far-apart ones work well. It uses outward distances only, so on a
strongly one-way graph it may not be the best choice.

**Safety.** A table from a different or changed graph would silently give wrong
routes, so tables carry a fingerprint. The engine always compares it with the
graph; the loader also does under full verification. The fingerprint covers
node offsets and arcs, not coordinates.
Distances that do not fit 32 bits are an error, never clipped.

**Closures.** Raising weights or removing arcs keeps both bounds admissible and
consistent, so nothing is recomputed. Lowering a weight below its preprocessed
value would not, so a factor below 1 is refused. The bounds grow weaker as more
is closed, and search does more work.

**Alternatives to ALT.** Contraction hierarchies answer in well under a
millisecond but bake the weights into shortcuts, so closures need
re-contraction or the more complex customisable variant. Bidirectional search
would roughly halve the work but complicates the stopping rule. Neither was
built. `router_build` makes landmarks for travel time only, so distance queries
on a built map use straight-line A*, which needs no memory.

## Merging pass-through points

[road_network.cpp](../src/road_network.cpp), `merge_pass_through`.

OpenStreetMap draws a curve with many points, and almost none is a junction. A
point is removed if exactly two road pieces meet there, they are different
pieces, traffic can only continue (both two-way, or one-way in and one-way out)
and they have the **same road class**. The pieces become one road: times and
lengths are summed, the removed points are kept as its shape.

- **Why the class rule.** Position along a road is turned into cost by
  proportion of length. That is exact only if speed is constant along the road.
  The price is some extra nodes, which the builder counts.
- **How.** Count the pieces at each node, mark the removable ones, then walk from
  every remaining node along removable ones. Nodes still unvisited form rings
  with no junction; one node of each is kept and the ring becomes a loop road.
- **Cost.** O(n + m) time and memory.
- **Correctness.** A removed node has no choice to offer, so every path through
  it goes on through the merged road at the same summed cost. Tested against
  Bellman-Ford on the unmerged graph for every pair of kept nodes on random maps,
  and the builder repeats a sampled comparison on the map it is given.
- **Alternative.** Contracting any node whose removal keeps distances (adding
  shortcuts) removes more but is the start of contraction hierarchies.

## Finding the nearest road

[road_index.cpp](../src/road_index.cpp). Every road's line is cut into runs of up
to 8 segments. The runs are sorted by the Hilbert position of their box centre
and grouped 16 at a time; each group keeps one bounding box, and so on upwards.
This is a static, bulk-loaded ("packed Hilbert") R-tree stored as two flat
arrays.

A query keeps a priority queue of boxes ordered by distance from the point, opens
the closest, measures the segments in its leaves, and stops when the closest box
left is farther than the best segment. That makes it exact. Typical cost is
O(log n) boxes; the worst case is O(n), for example far from every road with a
huge search radius. Memory is 8 bytes per run plus 16 per group.

- **Why not a grid over nodes** (the earlier version): merged roads have long
  stretches with no node, so the nearest node can be far from the nearest road.
- **Why not a grid over segments:** dense cities and empty deserts want different
  cell sizes, and long segments land in many cells.
- **Why not a k-d tree:** it indexes points, not segments.
- **Limitations.** Distances use a flat map centred on the query, fine at snapping
  range; nothing wraps at 180 degrees. Tested against checking every segment.

## Routing between places partway along roads

[engine.cpp](../src/engine.cpp), `RoutingEngine::between`.

A place is a road and a fraction of its length. No node is added to the graph.
The fraction is measured on the stored shape, and the cost is that share of the
road's full weight; with simplified shapes this is a close approximation.

1. **Start.** The search is seeded with each end of the road that may legally be
   driven to from the place, at the cost of getting there.
2. **Finish.** Each end from which the place may be driven to is a target that
   still owes the remaining cost.
3. **Bound.** The minimum over targets of `h_t(v) + owed_t`. A minimum of
   consistent bounds is consistent.
4. **Stop** when the smallest queue key is at least the best complete route.
5. **Same road.** Driving straight along it is computed first and used as the
   limit the search must beat.

A place within a metre of a road's end is the junction itself, so that all roads
there are available. Partial costs round up. The test cuts the roads at both
places into new nodes, runs Bellman-Ford, and requires the same cost, with and
without closures.

U-turns partway along a road are not offered: a route leaves a place in one
direction and may turn back only at a junction.

## Closures

[closures.cpp](../src/closures.cpp). A closure state is an immutable array of one
16-bit factor per road (0 closed, 100 normal, 250 meaning 2.5 times slower).
Changes copy the array, edit the copy and swap a shared pointer under a mutex
held only for the swap. Each query takes one reference and uses it throughout, so
it sees all of an update or none, and old arrays are freed when the last query
drops them. An update costs O(roads); a query pays one array read per arc, and
nothing when no road is affected.

- A slowdown changes travel time only; a closure removes the road for both
  metrics. Both directions of a road change together; a divided road is two roads,
  one per carriageway.
- **Alternatives.** A lock held for each whole query would make updates wait for
  long searches. Editing weights in place would need that lock and would make the
  mapped file private memory. A hash map of affected roads saves memory but costs
  a lookup on every arc.
