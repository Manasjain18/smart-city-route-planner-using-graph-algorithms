"""Drives the real router_server over sockets.

usage: server_test.py ROUTER_CLI ROUTER_SERVER EXAMPLE_TEXT_GRAPH WORK_DIR
"""
import concurrent.futures
import http.client
import json
import os
import pathlib
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

CLI, SERVER, EXAMPLE, WORK = sys.argv[1:5]
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)


def request(url, method="GET", body=None, token=None):
    headers = {"Authorization": f"Bearer {token}"} if token else {}
    try:
        prepared = urllib.request.Request(url, method=method, data=body, headers=headers)
        with urllib.request.urlopen(prepared, timeout=10) as r:
            return r.status, r.headers, r.read()
    except urllib.error.HTTPError as error:
        return error.code, error.headers, error.read()


def start(graph, *extra, token=""):
    environment = {**os.environ, "ROUTER_ADMIN_TOKEN": token}
    process = subprocess.Popen([SERVER, "--graph", graph, "--port", "0", *extra],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                               env=environment)
    line = process.stdout.readline()
    if not line.startswith("listening on "):
        process.kill()
        raise SystemExit(f"server did not start: {line}{process.stderr.read()}")
    return process, "http://127.0.0.1:" + line.rsplit(":", 1)[1].strip()


def stop(process):
    process.terminate()
    try:
        _, errors = process.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        process.kill()
        failures.append("server ignored SIGTERM")
        return ""
    check(process.returncode == 0, f"exit code {process.returncode} after SIGTERM")
    return errors


def check_chunked(base):
    """The body limit must hold for a body that does not declare its length."""
    host, port = base.removeprefix("http://").split(":")
    connection = http.client.HTTPConnection(host, int(port), timeout=10)
    try:
        connection.request("POST", "/v1/closures", body=iter([b"x" * 4096] * 64),
                           headers={"Authorization": "Bearer secret",
                                    "Content-Type": "application/json"},
                           encode_chunked=True)
        status = connection.getresponse().status
        check(status == 413, f"oversized chunked body: {status}")
    except OSError:
        pass  # the server may close the connection while the body is still arriving
    finally:
        connection.close()
    check(request(f"{base}/healthz")[0] == 200, "unhealthy after an oversized chunked body")


def check_closures(graph, work):
    seed = work / "closures.json"
    info_process, base = start(graph)
    version = json.loads(request(f"{base}/v1/info")[2])["graph_version"]
    status = request(f"{base}/v1/closures", "POST", b'{"changes":[]}', "secret")[0]
    check(status == 403, f"closures without a configured token: {status}")
    stop(info_process)

    seed.write_text(json.dumps(
        {"graph_version": version, "changes": [{"road": 0, "action": "close"}]}))
    process, base = start(graph, "--closures", str(seed), token="secret")
    url = f"{base}/v1/closures"
    listed = json.loads(request(url)[2])["closures"]
    check([c["road"] for c in listed] == [0], f"seed file not applied: {listed}")
    change = b'{"changes":[{"road":0,"action":"restore"},{"road":1,"action":"slow","factor":2}]}'
    check(request(url, "POST", change)[0] == 401, "closure change without a token")
    check(request(url, "POST", change, "wrong")[0] == 401, "closure change with a wrong token")
    status = request(url, "POST", change, "secret")[0]
    check(status == 200, f"closure change: {status}")
    listed = json.loads(request(url)[2])["closures"]
    check([c["road"] for c in listed] == [1], f"after the change: {listed}")
    check(request(url, "POST", b"x" * 20000, "secret")[0] == 413, "oversized body accepted")
    check_chunked(base)
    log = stop(process)
    check("secret" not in log, "the log contains the token")

    seed.write_text('{"graph_version":"other","changes":[{"road":0,"action":"close"}]}')
    result = subprocess.run([SERVER, "--graph", graph, "--port", "0", "--closures", str(seed)],
                            capture_output=True, timeout=10)
    check(result.returncode == 3, f"stale closures file: exit {result.returncode}")


def check_shutdown_with_slow_client(graph):
    """A client that never finishes its request must not stop the server exiting."""
    process, base = start(graph)
    host, port = base.removeprefix("http://").split(":")
    client = socket.create_connection((host, int(port)), timeout=10)
    done = threading.Event()

    def trickle():
        try:
            client.sendall(b"GET /healthz HTTP/1.1\r\nX-Slow: ")
            while not done.wait(1):  # often enough that no single read times out
                client.sendall(b"a")
        except OSError:
            pass  # the server went away

    sender = threading.Thread(target=trickle)
    sender.start()
    time.sleep(1)  # let a worker pick the connection up
    stop(process)
    done.set()
    sender.join()
    client.close()


def main():
    work = pathlib.Path(WORK)
    work.mkdir(parents=True, exist_ok=True)
    graph = str(work / "town.rrg")
    # The example town plus a road on its island, which can be snapped to but not reached.
    text = work / "town.txt"
    text.write_text(pathlib.Path(EXAMPLE).read_text().replace("nodes 6", "nodes 7")
                    + "coord 6 28.5 77.51\nroad 5 6 1000 9800\n")
    subprocess.run([CLI, "import", "--text", text, "--out", graph], check=True,
                   capture_output=True)

    process, base = start(graph)
    route = f"{base}/v1/route?from=28.6,77.2&to=28.6,77.22"
    for url, method, expected in [
            (f"{base}/healthz", "GET", 200),
            (f"{base}/v1/info", "GET", 200),
            (route, "GET", 200),
            (route + "&geometry=true&metric=distance", "GET", 200),
            (f"{base}/v1/route?from=28.6,77.2&to=28.5,77.5", "GET", 404),
            (f"{base}/v1/route?from=0,0&to=28.6,77.22", "GET", 422),
            (f"{base}/v1/route?from=x&to=y", "GET", 400),
            (f"{base}/v1/route", "GET", 400),
            (route + "&from=28.6,77.21", "GET", 400),  # two different values of one parameter
            (f"{base}/v1/places?q=a", "GET", 200),
            (f"{base}/v1/places", "GET", 400),
            (f"{base}/nope", "GET", 404),
            (f"{base}/v1/route", "POST", 404),
            (f"{base}/v1/places?q=" + "a" * 20000, "GET", 414),
    ]:
        status, headers, body = request(url, method)
        label = f"{method} {url[len(base):][:60]}"
        check(status == expected, f"{label}: {status}, expected {expected}")
        try:
            json.loads(body)
        except ValueError:
            failures.append(f"{label}: body is not JSON: {body[:80]!r}")
        check(headers.get("X-Content-Type-Options") == "nosniff", f"{label}: no nosniff")

    with concurrent.futures.ThreadPoolExecutor(32) as pool:
        statuses = list(pool.map(lambda _: request(route)[0], range(400)))
    check(set(statuses) <= {200, 503} and 200 in statuses, f"burst: {set(statuses)}")
    log = stop(process)
    check("200 /v1/route" in log, "no request log")
    check("28.6" not in log, "the log contains coordinates")

    check_closures(graph, work)
    check_shutdown_with_slow_client(graph)

    # A signal straight after start-up must still stop the server.
    for _ in range(50):
        stop(start(graph)[0])

    for arguments, code in [(["--graph", str(work / "missing.rrg")], 3),
                            (["--graph", graph, "--port", "70000"], 2),
                            (["--graph", graph, "--verify", "none"], 2)]:
        result = subprocess.run([SERVER, *arguments], capture_output=True, timeout=10)
        check(result.returncode == code, f"{arguments[-2:]}: exit {result.returncode}")

    stop(start(graph, "--verify", "full")[0])

    for failure in failures:
        print("FAIL:", failure)
    print("ok" if not failures else f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
