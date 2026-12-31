# Limitations and risks

As of 31 December 2026. Each entry says how it is known:

- **Confirmed** means it follows directly from the code or was measured.
- **Needs verification** means it is plausible and has not been tested. It is not
  a known bug.

## Mitigated

Defects found by review, reproduced by a test that failed, then fixed.

| Was | Fix | What it does not cover |
|---|---|---|
| `between()` read closure factors before checking the snapshot belonged to the graph: an out-of-bounds read if it did not | The check now comes first | The server always passed a matching snapshot, so only other callers of the library could hit it |
| A new request could take a freed search slot ahead of queued ones | Waiters are served in order of arrival | Fairness among searches, not between clients: there is still no per-client limit |
| One slow client could stop the server from ever exiting on SIGTERM | After 5 s the process exits, dropping unfinished requests | It does not stop slow clients using up workers while the server runs (below) |

## Confirmed limitations

### Slow clients can stop the whole server

**Not solved.** Eight connections that each send a header a byte every few seconds
occupy all eight workers, and then no request is answered, `/healthz` included.
This was reproduced: with seven, health answered in 0.01 s; with eight, it timed
out after 20 s. The HTTP library's read timeout applies to each read, not to the
whole request. **Do not expose the server directly**: put a reverse proxy in
front that reads the whole request before passing it on and limits connections per
client. No such proxy has been configured or tested here.

### Accuracy of routes

| Limitation | Effect |
|---|---|
| Turn restrictions are not applied (2,040 counted in the India build) | A route can make a forbidden turn, and its time can be too low |
| One assumed speed per road class; `maxspeed` ignored; no live traffic | Times are estimates of unknown accuracy |
| Only motorway to tertiary roads and their links | No door-to-door routing; a village snaps to a road some distance away |
| Only the largest strongly connected component | Disconnected areas and one-way dead ends are absent |
| `oneway=reversible`/`alternating`, conditional tags and barriers not interpreted | A closed gate or a reversible road can be routed through |
| Access values other than `no` and `private` are allowed | Restricted roads such as `destination`-only are used as through roads |
| Ferries excluded | Crossings that need one are routed the long way or not at all |
| Snapping ignores direction | Beside a divided road, the wrong carriageway can be chosen |
| No U-turn partway along a road | A route leaves a place in one direction and turns only at a junction |
| Simplified shapes move the snapped point | Partial-road cost is approximate, although whole-road costs are unchanged |
| Flat-map distance in the index, no wrap at 180 degrees | Irrelevant for India |

### Server behaviour

| Limitation | Effect |
|---|---|
| No time limit on a search | If closures make a target unreachable, the search can cover everything reachable before answering 404 |
| Only `/v1/route` takes a search slot | Place search (a linear scan) and closure listing are not rationed |
| Closures are kept in memory | A restart loses changes made through the API; only the `--closures` file returns |
| A closure by point affects one road | One carriageway of a divided road stays open |
| `graph_version` is optional in the API | A road ID from an old build could close the wrong road |
| Response geometry has no size limit | A very long route gives a very large reply |
| Place search ignores case for ASCII only, and covers towns mapped as nodes | Some places are not found |

### Security

| Limitation | Effect |
|---|---|
| No TLS | The admin token and locations travel in clear text unless a proxy adds TLS |
| One shared admin token; no rotation or audit trail | Anyone holding it can close up to 10,000 roads |
| Token length is checked before the constant-time comparison | Timing can reveal the length, not the content |
| No rate limiting | One client can keep both search slots busy |
| CRC-32 and FNV-1a, not cryptographic | A graph file is trusted input: deliberate tampering is not detected |

The server does not log query strings, so requested locations are not in its log.

### Scalability

| Limitation | Effect |
|---|---|
| Two searches at once, four waiting, set at compile time | Throughput does not grow with more cores |
| Each search slot keeps 16 bytes per node plus its queue | Memory grows with slots and graph size |
| Each closure change copies 2 bytes per road | About 1.7 MB per request on the India graph |
| Landmark tables are 8 bytes per node, landmark and metric | About 19 MB for four on the India graph |
| ALT, not contraction hierarchies | Long routes explore a large part of the graph |
| The builder holds everything in memory | About 3.2 GB peak for India |

### Portability and durability

- Linux with GCC and Clang only is tested; the server uses POSIX signals.
- The graph file is little-endian and tied to format version 1.
- A saved graph is renamed into place but not flushed to disk first, so a power
  cut could leave a damaged file. The loader rejects a truncated one; other
  damage needs `--verify full`.
- Overwriting a graph file in place while a server maps it is unsafe. Replace it
  by rename.

## Needs verification

| Risk | How to check |
|---|---|
| Latency and memory on the intended host; so far only a laptop limited to 0.1 CPU | run the gate and a load test there |
| Route lengths and times against another router (OSRM was unavailable: `osrm-extract` exited 137) | `tools/compare_osrm.py` on a machine with more memory |
| The HTTP library's own limits, such as for form-encoded bodies | send oversized requests of each content type |
| Workspaces holding their largest queue for the life of the server | measure resident memory after long queries |
| Defects in libosmium on hostile input | only build from trusted extracts, or fuzz it |
| Longer fuzzing finding parser defects | `./tools/dev.ps1 fuzz 3600` |
| A listener that fails while running exits with status 0 | inject an `accept` failure |
| Wrap of the workspace epoch after 2^32 queries | a unit test that presets the counter |
| Loader without memory mapping, MSVC, native Windows | build and test there |

## Deployment

Nothing is deployed. Before any public deployment, expect to need: TLS and rate
limiting in front, a decision about the closure API's exposure, the memory gate
passing with the real graph, and OpenStreetMap attribution in whatever shows the
routes.
