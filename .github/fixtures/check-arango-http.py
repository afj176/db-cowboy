"""Exercise the packaged macOS client against a scripted ArangoDB HTTP fixture."""

import argparse
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import subprocess
from threading import Thread


DATABASE = "cowboy_arango_fixture"
PREFIX = f"/_db/{DATABASE}/_api"
USER_PASSWORD = "cowboy_reader:cowboy-arango-fixture"
AUTHORIZATION = "Basic " + base64.b64encode(USER_PASSWORD.encode()).decode()
SHIPMENTS = [
    {
        "_key": f"{index:03}",
        "state": "received" if index == 1 else "pending",
        "detail": {"stops": ["Durango", None], "packageCount": 3} if index == 1 else {},
    }
    for index in range(1, 54)
]
WAREHOUSE = {"_key": "western", "_id": "warehouses/western", "city": "Durango"}
AUDIT = {"_key": "audit", "_from": "shipments/001", "_to": "warehouses/western"}
DANGLING = {"_key": "dangling", "_from": "shipments/001", "_to": "warehouses/missing"}
COLLECTIONS = {
    "result": [{"name": name, "type": 3 if name == "routes" else 2}
               for name in ("shipments", "warehouses", "depots", "routes")]
}
GRAPHS = {
    "graphs": [{
        "_key": "registry",
        "edgeDefinitions": [{"collection": "routes", "from": ["shipments"], "to": ["warehouses"]}],
        "orphanCollections": ["depots"],
    }]
}


def browse(collection, rows, *, offset=0, field=None, value=None):
    bindings = {"@collection": collection, "offset": offset, "limit": 51}
    clause = ""
    if field is not None:
        bindings.update(field=field, value=value)
        clause = " FILTER HAS(doc,@field) AND doc[@field] == @value"
    body = {
        "query": f"FOR doc IN @@collection{clause} SORT doc._key LIMIT @offset,@limit RETURN doc",
        "bindVars": bindings,
        "batchSize": 51,
        "ttl": 10,
        "memoryLimit": 32 * 1024 * 1024,
        "options": {"maxRuntime": 8},
    }
    return ("POST", f"{PREFIX}/cursor", body, 201, {"result": rows, "hasMore": False})


def requests(mode):
    catalogue = [
        ("GET", f"{PREFIX}/collection?excludeSystem=true", None, 200, COLLECTIONS),
        ("GET", f"{PREFIX}/gharial", None, 200, GRAPHS),
    ]
    found = browse("warehouses", [WAREHOUSE], field="_id", value="warehouses/western")
    missing = browse("warehouses", [], field="_id", value="warehouses/missing")
    first = browse("shipments", SHIPMENTS[:51])
    if mode == "startup":
        return catalogue + [
            browse("routes", [AUDIT, DANGLING]), missing, found, first,
            browse("shipments", SHIPMENTS[50:], offset=50),
            browse("shipments", SHIPMENTS[:1], field="state", value="received"),
            browse("shipments", [], field="state", value="unknown"),
        ]
    return catalogue + [
        first,
        browse("shipments", SHIPMENTS[50:], offset=50),
        browse("shipments", SHIPMENTS[:1], field="state", value="received"),
        browse("routes", [AUDIT], field="_key", value="audit"),
        browse("depots", [{"_key": "overflow", "city": "Boise"}]),
        found,
        browse("routes", [DANGLING], field="_key", value="dangling"),
        missing,
    ]


def run(mode, executable):
    expected = requests(mode)
    errors = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def send_error(self, code, message=None, explain=None):
            if code == 501:
                errors.append("The client sent an unsupported HTTP method.")
            super().send_error(code, message, explain)

        def handle_request(self):
            if self.headers.get("Authorization") != AUTHORIZATION:
                errors.append("The request did not use the fixture reader.")
                self.send_error(401)
                return
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 <= size <= 8192:
                    raise ValueError
                body = json.loads(self.rfile.read(size)) if size else None
            except (ValueError, UnicodeError):
                errors.append("The client sent an invalid fixture request body.")
                self.send_error(400)
                return
            if not expected or (self.command, self.path, body) != expected[0][:3]:
                errors.append(f"Unexpected ArangoDB request at step {total - len(expected) + 1}.")
                self.send_error(400)
                return
            _, _, _, status, payload = expected.pop(0)
            data = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        do_GET = do_POST = do_DELETE = handle_request

    total = len(expected)
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            key = "DBCOWBOY_STARTUP_ARANGO_URI" if mode == "startup" else "DBCOWBOY_TEST_ARANGO_URI"
            uri = f"http://{USER_PASSWORD}@127.0.0.1:{server.server_port}/{DATABASE}"
            command = "--startup-check" if mode == "startup" else "--check-arango"
            result = subprocess.run([executable, command], env={**os.environ, key: uri}, timeout=75, check=False)
        finally:
            server.shutdown()
            thread.join()
    if errors:
        raise SystemExit("\n".join(errors))
    if result.returncode:
        raise SystemExit(result.returncode)
    if expected:
        raise SystemExit(f"The client completed {total - len(expected)} of {total} expected ArangoDB requests.")
    print(f"ArangoDB HTTP {mode} fixture passed ({total} requests).")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("driver", "startup"))
    parser.add_argument("executable")
    options = parser.parse_args()
    run(options.mode, options.executable)
