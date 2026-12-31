#!/usr/bin/env python3
"""Count the real routing graph before fixing the memory design.

    pip install osmium numpy scipy
    python count_tier_a.py india-latest.osm.pbf            # Tier A
    python count_tier_a.py india-latest.osm.pbf --tier B   # A + unclassified

Counts only: it builds no routing graph and needs no coordinates.
Expect a few GB of RAM: 3.2 GB in a test with 20 million road points.
"""
import argparse, json, time
from array import array
from collections import Counter

import numpy as np
import osmium
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

TIER_A = {"motorway", "trunk", "primary", "secondary", "tertiary"}
TIER_A |= {c + "_link" for c in TIER_A}
TIERS = {"A": TIER_A, "B": TIER_A | {"unclassified"}}


def usable(t):
    """False if ordinary cars may not use the way (most specific tag wins)."""
    for k in ("motorcar", "motor_vehicle", "vehicle", "access"):
        if k in t:
            return t[k] not in ("no", "private")
    return True


def direction(t):
    """1 = along the way only, -1 = against it only, 0 = both."""
    o = t.get("oneway", "")
    if o in ("yes", "true", "1"):
        return 1
    if o in ("-1", "reverse"):
        return -1
    if o in ("no", "false", "0"):
        return 0
    if t.get("junction") in ("roundabout", "circular") or t.get("highway") == "motorway":
        return 1
    return 0


def read(path, classes):
    refs, ptr, dirs = array("q"), array("q", [0]), array("b")
    way_ids, by_class, tags = set(), Counter(), Counter()
    restr_from = []
    fp = osmium.FileProcessor(path, osmium.osm.WAY | osmium.osm.RELATION)
    fp = fp.with_filter(osmium.filter.KeyFilter("highway", "restriction"))
    for o in fp:
        if o.is_relation():
            if o.tags.get("type") == "restriction":
                restr_from.append([m.ref for m in o.members if m.role == "from"])
            continue
        t = dict((x.k, x.v) for x in o.tags)
        if t.get("highway") not in classes or not usable(t) or t.get("area") == "yes":
            continue
        nodes, last = [], None
        for nd in o.nodes:
            if nd.ref != last:
                nodes.append(nd.ref)
                last = nd.ref
        if len(nodes) < 2:
            continue
        refs.extend(nodes)
        ptr.append(len(refs))
        dirs.append(direction(t))
        way_ids.add(o.id)
        by_class[t["highway"]] += 1
        tags["maxspeed"] += "maxspeed" in t
        tags["toll=yes"] += t.get("toll") == "yes"
    restr = sum(any(w in way_ids for w in f) for f in restr_from)
    return (np.frombuffer(refs, np.int64), np.frombuffer(ptr, np.int64),
            np.frombuffer(dirs, np.int8), by_class, tags, restr)


def contracted(a, b, d, n):
    """Counts after merging degree-2 nodes. a-b are undirected segments, d their direction."""
    deg = np.bincount(a, minlength=n) + np.bincount(b, minlength=n)
    fwd, bwd = d >= 0, d <= 0
    out = np.bincount(a[fwd], minlength=n) + np.bincount(b[bwd], minlength=n)
    inn = np.bincount(b[fwd], minlength=n) + np.bincount(a[bwd], minlength=n)
    # A node merges only if it is a plain pass-through: two-way/two-way or one-way/one-way.
    passes = (deg == 2) & (((out == 2) & (inn == 2)) | ((out == 1) & (inn == 1)))
    keep = (deg > 0) & ~passes
    return dict(raw_nodes=int((deg > 0).sum()), raw_directed_edges=int(out.sum()),
                nodes=int(keep.sum()), directed_edges=int(out[keep].sum()),
                undirected_edges=int(deg[keep].sum() // 2), shape_points=int(passes.sum()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pbf")
    ap.add_argument("--tier", choices=TIERS, default="A")
    args = ap.parse_args()
    t0 = time.time()
    refs, ptr, dirs, by_class, tags, restr = read(args.pbf, TIERS[args.tier])
    ways = len(dirs)
    if not ways:
        raise SystemExit("No matching ways found.")
    uniq, idx = np.unique(refs, return_inverse=True)
    n = len(uniq)
    way = np.repeat(np.arange(ways), np.diff(ptr))
    same = way[1:] == way[:-1]
    a, b, d = idx[:-1][same], idx[1:][same], dirs[way[:-1][same]]

    src = np.concatenate([a[d >= 0], b[d <= 0]])
    dst = np.concatenate([b[d >= 0], a[d <= 0]])
    g = coo_matrix((np.ones(len(src), np.int8), (src, dst)), shape=(n, n)).tocsr()
    ncomp, comp = connected_components(g, directed=True, connection="strong")
    size = np.bincount(comp)
    main_c = comp == size.argmax()
    inside = main_c[a] & main_c[b]
    core = contracted(a[inside], b[inside], d[inside], n)

    N, M, E, P = core["nodes"], core["directed_edges"], core["undirected_edges"], core["shape_points"]
    mb = lambda x: round(x / 2**20, 1)
    # A rough estimate made before the file format existed, not its real sizes.
    memory = {
        "graph": mb(12 * N + 16 * M),
        "landmarks": mb(32 * N),
        "geometry": mb(4 * P + 4 * E),
        "road index and snap grid": mb(11 * E),
        "private memory (workspaces, closures, server)": mb(40 * N),
    }
    total = round(sum(memory.values()), 1)
    memory["total"] = total
    verdict = ("GO: 300 MB or less" if total <= 300 else
               "SHRINK: 300-450 MB, simplify geometry and re-measure" if total <= 450 else
               "CUT SCOPE: above 450 MB")
    print(json.dumps({
        "file": args.pbf, "tier": args.tier, "ways": ways, "ways_by_class": dict(by_class.most_common()),
        "whole_network": contracted(a, b, d, n),
        "largest_component": core,
        "strong_components": int(ncomp),
        "nodes_in_largest_component_pct": round(100 * size.max() / n, 2),
        "turn_restrictions_starting_on_these_roads": restr,
        "ways_with_maxspeed_pct": round(100 * tags["maxspeed"] / ways, 1),
        "ways_with_toll_yes": tags["toll=yes"],
        "estimated_MB": memory, "verdict": verdict, "seconds": round(time.time() - t0, 1),
    }, indent=2))


if __name__ == "__main__":
    main()
