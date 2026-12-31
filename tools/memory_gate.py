#!/usr/bin/env python3
"""Run the deployable image under hosting limits and check it survives.

Starts the container with 512 MB (no swap) and a tenth of a CPU, times its
start, sends requests one at a time and then in a burst, reads its memory and
stops it. Local only: nothing is deployed. Needs Docker and Python 3.9+.

With --graph-dir, the image serves DIR/graph.rrg instead of the synthetic grid,
and requests go between the cities and towns named in the graph.

usage: python tools/memory_gate.py [--image NAME] [--no-build] [--graph-dir DIR]
"""
import argparse
import concurrent.futures
import json
import pathlib
import random
import statistics
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
PASS_PEAK_MB = 300  # the architecture's total-memory target
PASS_PRIVATE_MB = 100  # and its target for memory that cannot be given back
CONTAINER = "route-planner-gate"


def docker(*args, check=True):
    result = subprocess.run(["docker", *args], capture_output=True, text=True)
    if check and result.returncode != 0:
        raise SystemExit(f"docker {args[0]} failed:\n{result.stderr}")
    return result.stdout.strip()


def get(url, timeout=60):
    """Returns (status, body, seconds); status 0 means no HTTP reply."""
    start = time.monotonic()
    try:
        with urllib.request.urlopen(url, timeout=timeout) as reply:
            status, body = reply.status, reply.read()
    except urllib.error.HTTPError as error:
        status, body = error.code, error.read()
    except OSError:
        status, body = 0, b""
    return status, body, time.monotonic() - start


def memory_mb():
    """Resident memory of the server process, in MB of 1024 kB."""
    fields = {}
    for line in docker("exec", CONTAINER, "cat", "/proc/1/status").splitlines():
        name, _, value = line.partition(":")
        if name in ("VmRSS", "VmHWM", "RssAnon", "RssFile"):
            fields[name] = int(value.split()[0]) / 1024
    return fields


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--image", default="smart-city-route-planner")
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--graph-dir")
    args = parser.parse_args()
    if not args.no_build:
        print("building image...", flush=True)
        extra = []
        if args.graph_dir:
            extra = ["--build-context", f"graphs={args.graph_dir}", "--build-arg", "GRAPH=prebuilt"]
        docker("build", "-f", str(ROOT / "docker" / "Dockerfile"), "-t", args.image, *extra,
               str(ROOT))

    docker("rm", "-f", CONTAINER, check=False)
    started = time.monotonic()
    docker("run", "-d", "--name", CONTAINER, "--memory=512m", "--memory-swap=512m",
           "--cpus=0.1", "-p", "127.0.0.1::8080", args.image)
    failures = []
    try:
        base = "http://" + docker("port", CONTAINER, "8080/tcp").splitlines()[0]
        while get(base + "/healthz", timeout=2)[0] != 200:
            if time.monotonic() - started > 120:
                raise SystemExit("server not healthy after 120 s:\n" + docker("logs", CONTAINER))
            time.sleep(0.2)
        print(f"ready after        {time.monotonic() - started:.1f} s")

        info = json.loads(get(base + "/v1/info")[1])
        side = round(info["nodes"] ** 0.5)  # a synthetic image holds a square grid
        print(f"graph              {info['nodes']} nodes, {info['arcs']} arcs, "
              f"build {info['graph_version']}, synthetic={info['synthetic']}")
        places = []
        if not info["synthetic"]:
            found = {}
            for letter in "abcdefghijklmnopqrstuvwxyz":
                body = json.loads(get(f"{base}/v1/places?q={letter}")[1])
                for place in body["places"]:
                    found[place["name"]] = (place["latitude"], place["longitude"])
            places = [found[name] for name in sorted(found)]
            print(f"request points     {len(places)} named places")
        idle = memory_mb()

        rng = random.Random(1)

        def route_url():
            def point():
                if places:
                    lat, lon = rng.choice(places)
                    return f"{lat:.5f},{lon:.5f}"
                return (f"{20 + rng.random() * side * 0.0045:.5f},"
                        f"{75 + rng.random() * side * 0.0045:.5f}")
            return f"{base}/v1/route?from={point()}&to={point()}"

        single = [get(route_url()) for _ in range(40)]
        times = sorted(s for _, _, s in single)
        print(f"one at a time      median {statistics.median(times) * 1000:.0f} ms, "
              f"p95 {times[int(0.95 * len(times)) - 1] * 1000:.0f} ms, "
              f"max {times[-1] * 1000:.0f} ms (40 requests, random pairs)")

        health, done = [], threading.Event()

        def watch_health():
            while not done.is_set():
                health.append(get(base + "/healthz"))
                time.sleep(0.1)

        watcher = threading.Thread(target=watch_health)
        watcher.start()
        # Half ask for the route's line, which costs the most memory.
        urls = [route_url() + ("&geometry=true" if i % 2 else "") for i in range(80)]
        with concurrent.futures.ThreadPoolExecutor(20) as pool:
            burst = list(pool.map(get, urls))
        done.set()
        watcher.join()

        statuses = {}
        for status, _, _ in single + burst:
            statuses[status] = statuses.get(status, 0) + 1
        print(f"statuses           {dict(sorted(statuses.items()))} (0 = no reply)")
        print(f"health in a burst  slowest {max(s for _, _, s in health):.2f} s, "
              f"{sum(st != 200 for st, _, _ in health)} failures of {len(health)}")

        loaded = memory_mb()
        for label, m in (("memory idle", idle), ("memory after load", loaded)):
            print(f"{label:18} resident {m['VmRSS']:.0f} MB "
                  f"(private {m['RssAnon']:.0f}, file {m['RssFile']:.0f}), "
                  f"peak {m['VmHWM']:.0f} MB")

        if set(statuses) - {200, 404, 422, 503}:
            failures.append("unexpected statuses")
        if 200 not in statuses:
            failures.append("no successful route")
        if any(st != 200 for st, _, _ in health):
            failures.append("a health check failed")
        if loaded["VmHWM"] > PASS_PEAK_MB:
            failures.append(f"peak memory above {PASS_PEAK_MB} MB")
        if loaded["RssAnon"] > PASS_PRIVATE_MB:
            failures.append(f"private memory above {PASS_PRIVATE_MB} MB")

        docker("stop", "--time", "30", CONTAINER)
        state = json.loads(docker("inspect", "--format", "{{json .State}}", CONTAINER))
        print(f"stopped            exit code {state['ExitCode']}, OOM killed {state['OOMKilled']}")
        if state["ExitCode"] != 0 or state["OOMKilled"]:
            failures.append("did not stop cleanly")
    finally:
        docker("rm", "-f", CONTAINER, check=False)

    print("RESULT             " + ("FAIL: " + "; ".join(failures) if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
