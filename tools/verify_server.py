#!/usr/bin/env python3
"""End-to-end checks of a running server that holds an INDIA graph.

Checks the replies against each other and against geography, not just their
status codes. Changes closures, and restores them, so do not point it at a server
others are using. Needs Python 3.9+ and nothing else.

usage: python tools/verify_server.py --url http://127.0.0.1:8081 --token TOKEN
"""
import argparse
import concurrent.futures
import json
import math
import random
import statistics
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

# Approximate city centres, typed by hand.
CITIES = {
    "Delhi": (28.6139, 77.2090), "Mumbai": (19.0760, 72.8777),
    "Bengaluru": (12.9716, 77.5946), "Chennai": (13.0827, 80.2707),
    "Kolkata": (22.5726, 88.3639), "Hyderabad": (17.3850, 78.4867),
    "Pune": (18.5204, 73.8567), "Jaipur": (26.9124, 75.7873),
    "Guwahati": (26.1445, 91.7362), "Srinagar": (34.0837, 74.7973),
    "Kanyakumari": (8.0883, 77.5385), "Ahmedabad": (23.0225, 72.5714),
    "Bhopal": (23.2599, 77.4126), "Kochi": (9.9312, 76.2673),
}
PAIRS = [
    ("Delhi", "Mumbai"), ("Mumbai", "Delhi"), ("Mumbai", "Pune"), ("Delhi", "Jaipur"),
    ("Bengaluru", "Chennai"), ("Chennai", "Kanyakumari"), ("Delhi", "Kolkata"),
    ("Kolkata", "Guwahati"), ("Hyderabad", "Bengaluru"), ("Ahmedabad", "Bhopal"),
    ("Srinagar", "Kanyakumari"), ("Kochi", "Guwahati"),
]

checks = 0
failures = []


def check(condition, message):
    global checks
    checks += 1
    if not condition:
        failures.append(message)
        print("FAIL:", message, flush=True)


def metres(a, b):
    lat1, lon1, lat2, lon2 = map(math.radians, (*a, *b))
    h = (math.sin((lat2 - lat1) / 2) ** 2
         + math.cos(lat1) * math.cos(lat2) * math.sin((lon2 - lon1) / 2) ** 2)
    return 2 * 6_371_008.8 * math.asin(math.sqrt(h))


class Server:
    def __init__(self, url, token):
        self.url, self.token = url.rstrip("/"), token

    def request(self, path, method="GET", body=None, token=None):
        headers = {"Authorization": f"Bearer {token}"} if token else {}
        request = urllib.request.Request(self.url + path, method=method, data=body,
                                         headers=headers)
        start = time.perf_counter()
        try:
            with urllib.request.urlopen(request, timeout=120) as reply:
                status, payload = reply.status, reply.read()
        except urllib.error.HTTPError as error:
            status, payload = error.code, error.read()
        except OSError as error:
            return 0, {"error": str(error)}, time.perf_counter() - start
        try:
            return status, json.loads(payload), time.perf_counter() - start
        except ValueError:
            return status, None, time.perf_counter() - start

    def route(self, a, b, **extra):
        query = {"from": f"{a[0]:.7f},{a[1]:.7f}", "to": f"{b[0]:.7f},{b[1]:.7f}", **extra}
        # A 503 is the server doing its job; try again.
        while True:
            status, body, seconds = self.request("/v1/route?" + urllib.parse.urlencode(query))
            if status != 503:
                return status, body, seconds
            time.sleep(0.05)

    def change(self, changes):
        body = json.dumps({"changes": changes}).encode()
        return self.request("/v1/closures", "POST", body, self.token)


def length_km(line):
    return sum(metres(a, b) for a, b in zip(line, line[1:])) / 1000


def check_route(server, name, a, b):
    """Routes a -> b every way the server offers and checks they agree."""
    status, reply, _ = server.route(a, b, geometry="true")
    check(status == 200, f"{name}: status {status} {reply}")
    if status != 200:
        return None
    km, minutes = reply["distance_km"], reply["estimated_minutes"]
    line = [tuple(p) for p in reply["geometry"]]
    straight = metres(a, b) / 1000
    speed = km / minutes * 60
    drawn = length_km(line)
    print(f"  {name:28} {km:8.1f} km {minutes / 60:6.1f} h  {speed:4.0f} km/h  "
          f"{km / straight:4.2f}x straight  snaps {reply['from_snap']['distance_m']}/"
          f"{reply['to_snap']['distance_m']} m  settled {reply['settled_nodes']}", flush=True)
    check(straight * 0.99 <= km <= straight * 2.5, f"{name}: implausible length {km}")
    check(25 <= speed <= 80, f"{name}: implausible speed {speed}")
    check(abs(drawn - km) <= 0.03 * km + 0.05, f"{name}: geometry {drawn} km, cost {km} km")
    for end, snap in ((line[0], reply["from_snap"]), (line[-1], reply["to_snap"])):
        check(metres(end, tuple(snap["point"])) < 15, f"{name}: geometry does not start at snap")
    longest = max((metres(p, q) for p, q in zip(line, line[1:])), default=0)
    check(longest < 20_000, f"{name}: geometry jumps {longest:.0f} m")

    # Points of the line must lie on roads: snapping each back finds one.
    for point in random.Random(1).sample(line, min(10, len(line))):
        status, near, _ = server.route(point, point)
        check(status == 200 and near["from_snap"]["distance_m"] <= 10,
              f"{name}: geometry point {point} is not on a road")

    for algorithm in ("dijkstra", "astar", "alt"):
        status, other, _ = server.route(a, b, algorithm=algorithm)
        check(status == 200 and other["estimated_minutes"] == minutes,
              f"{name}: {algorithm} disagrees: {other}")

    status, shortest, _ = server.route(a, b, metric="distance", algorithm="dijkstra")
    check(status == 200, f"{name}: distance metric status {status}")
    status, shortest_astar, _ = server.route(a, b, metric="distance")
    check(status == 200 and shortest_astar["distance_km"] == shortest["distance_km"],
          f"{name}: distance metric: A* and Dijkstra disagree")
    check(shortest["distance_km"] <= km + 0.001, f"{name}: shortest is longer than fastest")
    check(shortest["estimated_minutes"] >= minutes - 0.1, f"{name}: shortest is faster")
    return reply


def check_closures(server, a, b):
    print("closures")
    status, before, _ = server.route(a, b, geometry="true")
    check(status == 200, "closures: no baseline route")
    line = before["geometry"]
    middle = line[len(line) // 2]
    at = f"{middle[0]:.7f},{middle[1]:.7f}"

    status, reply, _ = server.change([{"at": at, "action": "slow", "factor": 100}])
    check(status == 200, f"slow: {status} {reply}")
    status, listed, _ = server.request("/v1/closures")
    check(len(listed["closures"]) == 1 and listed["closures"][0]["factor"] == 100.0,
          f"listing after slow: {listed}")
    road = listed["closures"][0]["road"]
    status, slowed, _ = server.route(a, b)
    check(status == 200 and slowed["estimated_minutes"] >= before["estimated_minutes"],
          "slowing a road made the route faster")

    status, reply, _ = server.change([{"road": road, "action": "close"}])
    check(status == 200, f"close: {status} {reply}")
    status, closed, _ = server.route(a, b, geometry="true")
    check(status == 200, f"route with the road closed: {status}")
    if status == 200:
        check(closed["estimated_minutes"] >= before["estimated_minutes"], "closure sped it up")
        check(closed["geometry"] != line, "the route still uses the closed road")
        _, now, _ = server.request("/v1/closures")
        check([(c["road"], c["action"]) for c in now["closures"]] == [(road, "close")],
              f"listing after close: {now}")
        for algorithm in ("dijkstra", "astar", "alt"):
            _, other, _ = server.route(a, b, algorithm=algorithm)
            check(other.get("estimated_minutes") == closed["estimated_minutes"],
                  f"closed: {algorithm} disagrees: {other}")
        print(f"  closing one road: {before['estimated_minutes']} -> "
              f"{closed['estimated_minutes']} min")

    server.change([{"road": road, "action": "restore"}])
    status, after, _ = server.route(a, b, geometry="true")
    check(after["geometry"] == line and after["estimated_minutes"] == before["estimated_minutes"],
          "restoring did not give the original route")

    # Queries while the road flips: every answer must be one of the two states.
    allowed = {before["estimated_minutes"], closed.get("estimated_minutes")}
    stop, odd = threading.Event(), []

    def flip():
        closed_now = False
        while not stop.is_set():
            closed_now = not closed_now
            server.change([{"road": road, "action": "close" if closed_now else "restore"}])
            time.sleep(0.005)

    writer = threading.Thread(target=flip)
    writer.start()
    try:
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            for status, reply, _ in pool.map(lambda _: server.route(a, b), range(200)):
                if status != 200 or reply["estimated_minutes"] not in allowed:
                    odd.append((status, reply))
    finally:
        stop.set()
        writer.join()
        server.change([{"road": road, "action": "restore"}])
    check(not odd, f"inconsistent answers under changing closures: {odd[:3]}")
    status, listed, _ = server.request("/v1/closures")
    check(listed["closures"] == [], f"closures left behind: {listed}")


def check_errors(server):
    print("errors")
    delhi = "28.6139,77.2090"
    cases = [
        ("/v1/route", 400), (f"/v1/route?from={delhi}", 400),
        (f"/v1/route?from={delhi}&to=abc", 400), (f"/v1/route?from={delhi}&to=91,0", 400),
        (f"/v1/route?from={delhi}&to={delhi}&metric=cheapest", 400),
        (f"/v1/route?from={delhi}&to={delhi}&extra=1", 400),
        (f"/v1/route?from={delhi}&from=19.0,72.8&to={delhi}", 400),
        (f"/v1/route?from={delhi}&to={delhi}&metric=distance&algorithm=alt", 400),
        (f"/v1/route?from={delhi}&to=15.0,65.0", 422),   # Arabian Sea
        (f"/v1/route?from={delhi}&to=11.6234,92.7265", 422),  # Port Blair: no land link
        ("/v1/places", 400), ("/v1/places?q=" + "a" * 101, 400), ("/nothing", 404),
    ]
    for path, expected in cases:
        status, body, _ = server.request(path)
        check(status == expected, f"{path[:70]}: {status}, expected {expected}: {body}")
        check(isinstance(body, dict), f"{path[:70]}: reply is not JSON")
    one = b'{"changes":[{"road":0,"action":"close"}]}'
    for token, body, expected in [
            (None, one, 401), ("wrong", one, 401), (server.token, b"{", 400),
            (server.token, b'{"changes":[{"road":4000000000,"action":"close"}]}', 400),
            (server.token, b'{"changes":[{"road":0,"action":"slow","factor":0.5}]}', 400),
            (server.token, b'{"changes":[{"at":"15.0,65.0","action":"close"}]}', 422),
            (server.token, b"[" * 8_000, 400), (server.token, b"\xff\xfe{", 400),
            (server.token, b'{"changes":[{"road":0,"action":"close","action":"restore"}]}', 400),
            (server.token, b"x" * 20_000, 413)]:
        status, reply, _ = server.request("/v1/closures", "POST", body, token)
        check(status == expected, f"POST {body[:40]}: {status}, expected {expected}: {reply}")


def check_load(server):
    print("load")
    rng = random.Random(2)
    names = sorted(CITIES)
    jobs = [rng.sample(names, 2) for _ in range(200)]
    for clients in (1, 2, 4, 16):
        def one(job):
            a, b = CITIES[job[0]], CITIES[job[1]]
            query = urllib.parse.urlencode({"from": f"{a[0]},{a[1]}", "to": f"{b[0]},{b[1]}"})
            return server.request("/v1/route?" + query)

        start = time.perf_counter()
        with concurrent.futures.ThreadPoolExecutor(clients) as pool:
            results = list(pool.map(one, jobs))
        elapsed = time.perf_counter() - start
        statuses = {}
        for status, _, _ in results:
            statuses[status] = statuses.get(status, 0) + 1
        served = sorted(s for status, _, s in results if status == 200)
        print(f"  {clients:2} clients: statuses {statuses}, {statuses.get(200, 0) / elapsed:.0f} "
              f"routes/s, median {statistics.median(served) * 1000:.0f} ms, "
              f"p95 {served[int(0.95 * len(served)) - 1] * 1000:.0f} ms")
        check(set(statuses) <= ({200} if clients <= 4 else {200, 503}),
              f"{clients} clients: statuses {statuses}")
        if clients == 16:
            check(503 in statuses, "16 clients never filled the queue")
    status, _, seconds = server.request("/healthz")
    check(status == 200 and seconds < 1, "health check after load")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", default="http://127.0.0.1:8081")
    parser.add_argument("--token", required=True)
    args = parser.parse_args()
    server = Server(args.url, args.token)

    status, health, _ = server.request("/healthz")
    check(status == 200 and health == {"status": "ok"}, f"health: {status} {health}")
    status, info, _ = server.request("/v1/info")
    print("info:", json.dumps(info))
    check(status == 200 and not info["synthetic"] and info["closures_in_force"] == 0, "info")
    check(info["nodes"] > 500_000 and info["roads"] > 800_000, "this is not an India graph")

    print("places")
    for name, at in CITIES.items():
        status, found, _ = server.request("/v1/places?" + urllib.parse.urlencode({"q": name}))
        places = found.get("places", [])
        near = [p for p in places if metres(at, (p["latitude"], p["longitude"])) < 25_000]
        # Some cities are tagged under another spelling; report rather than fail.
        if not near:
            print(f"  no place called {name!r} near its centre: {[p['name'] for p in places][:3]}")
    check(status == 200, "places")

    print("routes")
    for a, b in PAIRS:
        check_route(server, f"{a} to {b}", CITIES[a], CITIES[b])
    print("short routes")
    for name, (lat, lon) in list(CITIES.items())[:8]:
        check_route(server, f"across {name}", (lat - 0.02, lon - 0.02), (lat + 0.02, lon + 0.02))

    check_closures(server, CITIES["Mumbai"], CITIES["Pune"])
    check_errors(server)
    check_load(server)

    print(f"{checks} checks, {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
