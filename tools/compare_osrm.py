#!/usr/bin/env python3
"""Compare this server's fastest routes with OSRM's on random city pairs.

OSRM is an independent router with its own import, speeds and turn handling. Give
it the same roads (tools/filter_main_roads.py) so that differences come from those
and not from extra streets. Both servers must be local.

usage: python compare_osrm.py --ours http://... --osrm http://... [--pairs 200]
"""
import argparse
import json
import math
import random
import statistics
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


def get(url):
    while True:
        try:
            with urllib.request.urlopen(url, timeout=120) as reply:
                return reply.status, json.loads(reply.read())
        except urllib.error.HTTPError as error:
            if error.code != 503:
                return error.code, json.loads(error.read() or b"{}")
            time.sleep(0.05)


def metres(a, b):
    lat1, lon1, lat2, lon2 = map(math.radians, (*a, *b))
    h = (math.sin((lat2 - lat1) / 2) ** 2
         + math.cos(lat1) * math.cos(lat2) * math.sin((lon2 - lon1) / 2) ** 2)
    return 2 * 6_371_008.8 * math.asin(math.sqrt(h))


def cities(ours):
    found = {}
    letters = "abcdefghijklmnopqrstuvwxyz"
    for query in [a + b for a in letters for b in letters]:
        status, body = get(f"{ours}/v1/places?q={query}")
        for place in body.get("places", []):
            if place["kind"] == "city":
                found[(place["name"], place["latitude"], place["longitude"])] = None
    return sorted(found)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ours", required=True)
    parser.add_argument("--osrm", required=True)
    parser.add_argument("--pairs", type=int, default=200)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    places = cities(args.ours)
    print(f"{len(places)} cities found through /v1/places")
    rng = random.Random(args.seed)
    rows, skipped = [], {}
    while len(rows) < args.pairs:
        a, b = rng.sample(places, 2)
        status, ours = get(f"{args.ours}/v1/route?from={a[1]},{a[2]}&to={b[1]},{b[2]}")
        code, theirs = get(f"{args.osrm}/route/v1/driving/{a[2]},{a[1]};{b[2]},{b[1]}"
                           "?overview=false")
        if status != 200 or code != 200 or theirs.get("code") != "Ok":
            key = f"ours {status}, osrm {theirs.get('code', code)}"
            skipped[key] = skipped.get(key, 0) + 1
            if sum(skipped.values()) > args.pairs:
                break
            continue
        route = theirs["routes"][0]
        # How far apart the two programs put each end, after their own snapping.
        moved = [metres((w["location"][1], w["location"][0]), tuple(ours[key]["point"]))
                 for w, key in zip(theirs["waypoints"], ("from_snap", "to_snap"))]
        rows.append({"from": a[0], "to": b[0], "ours_km": ours["distance_km"],
                     "osrm_km": route["distance"] / 1000, "ours_min": ours["estimated_minutes"],
                     "osrm_min": route["duration"] / 60, "snap_gap_m": max(moved),
                     "from_at": a[1:], "to_at": b[1:]})

    def spread(values):
        ordered = sorted(values)
        pick = lambda p: ordered[min(len(ordered) - 1, int(p * len(ordered)))]
        return (f"median {statistics.median(ordered):.3f}, 5th {pick(0.05):.3f}, "
                f"95th {pick(0.95):.3f}, min {ordered[0]:.3f}, max {ordered[-1]:.3f}")

    print(f"pairs compared: {len(rows)}; skipped: {skipped or 'none'}")
    distance = [r["ours_km"] / r["osrm_km"] for r in rows if r["osrm_km"] > 1]
    duration = [r["ours_min"] / r["osrm_min"] for r in rows if r["osrm_min"] > 1]
    print(f"distance ours/osrm: {spread(distance)}")
    print(f"time     ours/osrm: {spread(duration)}")
    for limit in (0.05, 0.15):
        within = sum(abs(d - 1) <= limit for d in distance)
        print(f"distance within {limit:.0%}: {within} of {len(distance)}")
    different = sorted((r for r in rows if abs(r["ours_km"] / max(r["osrm_km"], 1) - 1) > 0.15),
                       key=lambda r: -abs(r["ours_km"] / max(r["osrm_km"], 1) - 1))
    print(f"\n{len(different)} pairs differ by more than 15% in distance:")
    for r in different[:30]:
        print(json.dumps(r))
    return 0


if __name__ == "__main__":
    sys.exit(main())
