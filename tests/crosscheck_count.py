"""Builds random maps and compares router_build with tools/count_tier_a.py.

The two implement the same road rules independently (C++ and Python with SciPy),
so agreement on node, arc and component counts is evidence that both are right.

Sparse maps often have several strongly connected components of the same largest
size. Either is a correct choice and the two programs need not make the same one,
so there the builder's result must match one of the tied components exactly.

usage: crosscheck_count.py ROUTER_BUILD COUNT_SCRIPT WORK_DIR
"""
import importlib.util
import json
import pathlib
import random
import subprocess
import sys

CLASSES = ["motorway", "motorway_link", "trunk", "primary", "secondary", "tertiary",
           "tertiary_link", "residential", "footway"]
OPTIONAL_TAGS = {
    "oneway": (0.25, ["yes", "-1", "no", "1", "reverse", "alternating"]),
    "junction": (0.08, ["roundabout", "circular"]),
    "access": (0.08, ["no", "private", "yes", "destination"]),
    "motorcar": (0.04, ["no", "yes"]),
    "motor_vehicle": (0.04, ["no", "private", "yes"]),
    "vehicle": (0.04, ["no", "yes"]),
    "area": (0.03, ["yes", "no"]),
}
SIDE = 25
MIXED = 25    # seeds up to here mix road classes
SPARSE = 50   # then one class, few ways: many equally large components
MAPS = 75     # then one class, many ways: one dominant component


def random_map(seed):
    rng = random.Random(seed)
    # The later half uses one road class only, so that no point is kept merely
    # because the speed changes there and merged counts must match exactly.
    classes = CLASSES if seed <= MIXED else ["primary"]
    out = ["<?xml version='1.0'?>", "<osm version='0.6'>"]
    for y in range(SIDE):
        for x in range(SIDE):
            out.append(f"<node id='{y * SIDE + x + 1}' lat='{20 + y * 0.004:.4f}' "
                       f"lon='{75 + x * 0.004:.4f}' version='1'/>")
    for way in range(1, 260 if seed <= SPARSE else 700):
        x, y = rng.randrange(SIDE), rng.randrange(SIDE)
        refs = []
        for _ in range(rng.randint(1, 8)):  # a walk, which may double back
            refs.append(y * SIDE + x + 1)
            if rng.random() < 0.05:
                refs.append(refs[-1])  # a repeated point
            dx, dy = rng.choice([(1, 0), (-1, 0), (0, 1), (0, -1)])
            x, y = min(max(x + dx, 0), SIDE - 1), min(max(y + dy, 0), SIDE - 1)
        tags = {"highway": rng.choice(classes)}
        for key, (chance, values) in OPTIONAL_TAGS.items():
            if rng.random() < chance:
                tags[key] = rng.choice(values)
        out.append(f"<way id='{way}' version='1'>")
        out += [f"<nd ref='{r}'/>" for r in refs]
        out += [f"<tag k='{k}' v='{v}'/>" for k, v in tags.items()]
        out.append("</way>")
    for relation in range(1, 60):
        out.append(f"<relation id='{relation}' version='1'>"
                   f"<member type='way' ref='{rng.randrange(1, 260)}' role='from'/>"
                   f"<member type='way' ref='{rng.randrange(1, 260)}' role='to'/>"
                   "<tag k='type' v='restriction'/><tag k='restriction' v='no_u_turn'/>"
                   "</relation>")
    out.append("</osm>")
    return "\n".join(out)


def largest_components(count, path):
    """(arcs, merged nodes, merged arcs) of every component of the largest size,
    counted with the script's own reading and merging functions."""
    import numpy as np
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components

    refs, ptr, dirs, *_ = count.read(str(path), count.TIERS["A"])
    uniq, idx = np.unique(refs, return_inverse=True)
    n = len(uniq)
    way = np.repeat(np.arange(len(dirs)), np.diff(ptr))
    same = way[1:] == way[:-1]
    a, b, d = idx[:-1][same], idx[1:][same], dirs[way[:-1][same]]
    tails = np.concatenate([a[d >= 0], b[d <= 0]])
    heads = np.concatenate([b[d >= 0], a[d <= 0]])
    graph = coo_matrix((np.ones(len(tails)), (tails, heads)), shape=(n, n)).tocsr()
    _, component = connected_components(graph, directed=True, connection="strong")
    size = np.bincount(component)
    choices = []
    for c in np.flatnonzero(size == size.max()):
        inside = (component[a] == c) & (component[b] == c)
        core = count.contracted(a[inside], b[inside], d[inside], n)
        choices.append((core["raw_directed_edges"], core["nodes"], core["directed_edges"]))
    return choices


def main():
    builder, counter, work = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
    work.mkdir(parents=True, exist_ok=True)
    sys.dont_write_bytecode = True  # leave no __pycache__ beside the script
    spec = importlib.util.spec_from_file_location("count_tier_a", counter)
    count = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(count)
    failures = 0
    tied_maps = 0
    for seed in range(1, MAPS + 1):
        path = work / f"map{seed}.osm"
        path.write_text(random_map(seed))
        built = subprocess.run(
            [builder, "--input", path, "--out", work / "g.rrg", "--landmarks", "0"],
            capture_output=True, text=True, check=True).stdout
        ours = dict(line.split(": ", 1) for line in built.splitlines())
        theirs = json.loads(subprocess.run(
            [sys.executable, counter, path], capture_output=True, text=True, check=True).stdout)
        pairs = {
            "ways": (ours["ways"], theirs["ways"]),
            "turn restrictions": (ours["turn_restrictions_ignored"],
                                  theirs["turn_restrictions_starting_on_these_roads"]),
            "total nodes": (ours["total_nodes"], theirs["whole_network"]["raw_nodes"]),
            "total arcs": (ours["total_arcs"], theirs["whole_network"]["raw_directed_edges"]),
            "components": (ours["strong_components"], theirs["strong_components"]),
            "component nodes": (ours["component_nodes"],
                                theirs["largest_component"]["raw_nodes"]),
        }
        # The script merges across speed changes; the builder does not.
        for_speed = int(ours["kept_for_speed_change"])
        got = (int(ours["component_arcs"]), int(ours["kept_nodes"]) - for_speed)
        choices = largest_components(count, path)
        tied_maps += len(choices) > 1
        if seed > MIXED:
            got += (int(ours["kept_arcs"]),)
            pairs["speed changes"] = (for_speed, 0)
        if got not in [choice[:len(got)] for choice in choices]:
            pairs["component"] = (-1, f"got {got}, largest components are {choices}")
        different = {k: v for k, v in pairs.items() if k == "component" or int(v[0]) != v[1]}
        if different:
            failures += 1
            print(f"seed {seed}: (builder, counter) differ: {different}")
        elif seed == 1:
            print(f"seed 1 agrees: {ours}")
    print(f"{MAPS - failures} of {MAPS} maps agree; {tied_maps} had tied largest components")
    if tied_maps == 0:
        print("no map exercised a tie")
        failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
