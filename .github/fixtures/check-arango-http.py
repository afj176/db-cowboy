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


def parse(query, collections, parameters, write=None):
    """The parser's answer: a read-only tree, or one holding the named write operation."""
    tree = [{"type": "for", "subNodes": [{"type": "collection", "name": name} for name in collections]}]
    tree.append({"type": write, "subNodes": []} if write else {"type": "return", "subNodes": []})
    return ("POST", f"{PREFIX}/query", {"query": query}, 200,
            {"parsed": True, "collections": collections, "bindVars": parameters,
             "ast": [{"type": "root", "subNodes": tree}], "warnings": []})


def cursor(query, bindings, rows, *, more=False):
    body = {"query": query, "bindVars": bindings, "batchSize": 101, "ttl": 10,
            "memoryLimit": 64 * 1024 * 1024, "options": {"maxRuntime": 12}}
    payload = {"result": rows, "hasMore": more,
               "extra": {"stats": {"scannedFull": 53 if "shipments" in query else 0, "scannedIndex": 0,
                                   "executionTime": 0.0004}, "warnings": []}}
    if more:
        payload["id"] = "77"
    return ("POST", f"{PREFIX}/cursor", body, 201, payload)


def explain(query, bindings, index):
    scan = ({"type": "IndexNode", "collection": "shipments", "estimatedCost": 2, "estimatedNrItems": 1,
             "indexes": [{"name": "primary", "type": "primary"}]} if index else
            {"type": "EnumerateCollectionNode", "collection": "shipments", "estimatedCost": 55, "estimatedNrItems": 53})
    nodes = [{"type": "SingletonNode", "estimatedCost": 1, "estimatedNrItems": 1}, scan,
             {"type": "ReturnNode", "estimatedCost": 60, "estimatedNrItems": 53}]
    return ("POST", f"{PREFIX}/explain", {"query": query, "bindVars": bindings}, 200,
            {"plan": {"nodes": nodes, "rules": ["use-indexes"] if index else [], "estimatedCost": 60}, "warnings": []})


RECEIVED = "FOR s IN shipments FILTER s.state == @state RETURN s._key"


def project(name):
    """The vertex projection the graph explorer asks for."""
    return (f"{{ id: {name}._id, label: TO_STRING({name}.name || {name}.title || {name}.label || {name}._key), "
            f"doc: UNSET({name}, \"_rev\") }}")


WALK = ("LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : " + project("start") +
        ",\n  hops: (FOR v, e IN 1..@depth ANY @start GRAPH @graph LIMIT 300\n         RETURN { v: v == null ? null : " +
        project("v") + ", e: { id: e._id, from: e._from, to: e._to } })\n}")
PATH = ("LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : " + project("start") +
        ",\n  hops: (FOR v, e IN ANY SHORTEST_PATH @start TO @target GRAPH @graph\n         RETURN { v: v == null ? null : " +
        project("v") + ", e: e == null ? null : { id: e._id, from: e._from, to: e._to } })\n}")
SHIPMENT_VERTEX = {"id": "shipments/001", "label": "001", "doc": {"_key": "001", "_id": "shipments/001", "state": "received"}}
WAREHOUSE_VERTEX = {"id": "warehouses/western", "label": "western", "doc": WAREHOUSE}
AUDIT_EDGE = {"id": "routes/audit", "from": "shipments/001", "to": "warehouses/western"}
DANGLING_EDGE = {"id": "routes/dangling", "from": "shipments/001", "to": "warehouses/missing"}
SCAN = "FOR s IN shipments FILTER s.state == 'received' RETURN s"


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
            # AQL view: a query with a bind parameter, a refused write, and a plan.
            parse(RECEIVED, ["shipments"], ["state"]), cursor(RECEIVED, {"state": "received"}, ["001"]),
            parse("FOR s IN shipments REMOVE s IN shipments", ["shipments"], [], write="remove"),
            parse(SCAN, ["shipments"], []), explain(SCAN, {}, index=False),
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
        # AQL: ArangoDB's parser decides what writes; a syntax error carries the server's message.
        parse("FOR s IN shipments FILTER s.state == @state RETURN s", ["shipments"], ["state"]),
        parse("FOR s IN shipments UPDATE s WITH { seen: true } IN shipments", ["shipments"], [], write="update"),
        parse("LET gone = (FOR s IN shipments REMOVE s IN shipments RETURN 1) RETURN gone", ["shipments"], [], write="remove"),
        parse("/* RETURN 1 */ INSERT { _key: 'x' } INTO shipments", ["shipments"], [], write="insert"),
        ("POST", f"{PREFIX}/query", {"query": "FOR s IN shipments RETRN s"}, 400,
         {"code": 400, "error": True, "errorNum": 1501,
          "errorMessage": "unexpected qualifier 'RETRN', expecting 'SEARCH' or 'OPTIONS' near 's' at position 1:26"}),
        parse("FOR s IN shipments FILTER s.state == @state RETURN s", ["shipments"], ["state"]),
        parse(RECEIVED, ["shipments"], ["state"]), cursor(RECEIVED, {"state": "received"}, ["001"]),
        parse("FOR i IN 1..250 RETURN { i }", [], []),
        cursor("FOR i IN 1..250 RETURN { i }", {}, [{"i": i} for i in range(1, 102)], more=True),
        ("DELETE", f"{PREFIX}/cursor/77", None, 202, {"id": "77", "error": False, "code": 202}),
        parse(SCAN, ["shipments"], []), explain(SCAN, {}, index=False),
        parse("FOR s IN shipments FILTER s._key == @key RETURN s", ["shipments"], ["key"]),
        explain("FOR s IN shipments FILTER s._key == @key RETURN s", {"key": "001"}, index=True),
        # Server status: the version, then the running and slow query lists.
        ("GET", f"{PREFIX}/version?details=true", None, 200,
         {"server": "arango", "version": "3.12.4", "license": "community",
          "details": {"mode": "server", "role": "SINGLE", "engine": "rocksdb"}}),
        ("GET", f"{PREFIX}/query/current", None, 200, []),
        ("GET", f"{PREFIX}/query/slow", None, 200,
         [{"id": "41", "query": "FOR s IN shipments RETURN s", "runTime": 1.25, "state": "finished",
           "user": "cowboy_reader", "started": "2026-01-01T00:00:00Z"}]),
        # Services: no Foxx services beyond the system ones, and one user-defined AQL function.
        ("GET", f"{PREFIX}/foxx?excludeSystem=true", None, 200, []),
        ("GET", f"{PREFIX}/aqlfunction", None, 200,
         {"error": False, "code": 200, "result": [{"name": "COWBOY::DOUBLE", "code": "function (value) { return value * 2; }",
                                                    "isDeterministic": True}]}),
        # Graph explorer: one hop from a shipment (with the dangling edge), then the shortest path to the warehouse.
        parse(WALK, [], ["start", "depth", "graph"]),
        cursor(WALK, {"start": "shipments/001", "depth": 1, "graph": "registry"},
               [{"start": SHIPMENT_VERTEX, "hops": [{"v": WAREHOUSE_VERTEX, "e": AUDIT_EDGE}, {"v": None, "e": DANGLING_EDGE}]}]),
        parse(PATH, [], ["start", "target", "graph"]),
        cursor(PATH, {"start": "shipments/001", "target": "warehouses/western", "graph": "registry"},
               [{"start": SHIPMENT_VERTEX, "hops": [{"v": SHIPMENT_VERTEX, "e": None}, {"v": WAREHOUSE_VERTEX, "e": AUDIT_EDGE}]}]),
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
