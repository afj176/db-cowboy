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

# Search (arango-search.js): its own database with an ArangoSearch view on a custom analyzer and a search-alias view
# on an inverted index. The packaged check has no vector index, so it sees the --vector-index note.
SEARCH = "/_db/cowboy_search/_api"
NOTES_INDEXES = {"indexes": [{"name": "primary", "type": "primary", "fields": ["_key"]},
                             {"name": "notes_inverted", "type": "inverted", "fields": [{"name": "title"}, {"name": "body"}],
                              "analyzer": "text_en"}]}
TEXT_EN = {"name": "text_en", "type": "text", "features": ["frequency", "norm", "position"],
           "properties": {"locale": "en", "case": "lower", "stemming": True, "stopwords": []}}
CARGO_WORDS = {"name": "cowboy_search::cargo_words", "type": "text", "features": ["frequency", "norm", "position"],
               "properties": {"locale": "en", "case": "lower", "stemming": True, "stopwords": []}}
STEMMED = ("FOR d IN @@view SEARCH ANALYZER(d.`body` IN TOKENS(@words, @a0), @a0) OR ANALYZER(d.`title` IN TOKENS(@words, @a0), @a0) "
           "LET __score = BM25(d) SORT __score DESC LIMIT @limit RETURN MERGE(d, { __score })")
ALIASED = ("FOR d IN @@view SEARCH d.`title` IN TOKENS(@words, @a0) OR d.`body` IN TOKENS(@words, @a0) "
           "LET __score = BM25(d) SORT __score DESC LIMIT @limit RETURN MERGE(d, { __score })")
TOKENS = "RETURN TOKENS(@text, @analyzer)"


def note(key, title, body, score):
    return {"_key": key, "_id": f"notes/{key}", "_rev": "_r", "title": title, "body": body, "__score": score}


CUSTOMS = ("customs", "Customs", "Customs cleared the parcel shipment after a shipment check and a parcel check.")
HARBOUR = ("harbour", "Harbour delay", "The parcel shipment waits at the harbour for customs.")
RAIL = ("rail", "Rail freight", "A shipment of parcels left by rail; the parcel count matched.")


def search_cursor(query, bindings, rows):
    request = cursor(query, bindings, rows)
    return (request[0], request[1].replace(PREFIX, SEARCH), *request[2:])


def search_parse(query, parameters):
    request = parse(query, ["notes"] if "@@view" in query else [], parameters)
    return (request[0], request[1].replace(PREFIX, SEARCH), *request[2:])


SEARCH_REQUESTS = [
    ("GET", f"{SEARCH}/view", None, 200, {"error": False, "code": 200, "result": [
        {"name": "notes_view", "type": "arangosearch", "id": "101"}, {"name": "notes_alias", "type": "search-alias", "id": "102"}]}),
    ("GET", f"{SEARCH}/view/notes_view/properties", None, 200,
     {"name": "notes_view", "type": "arangosearch", "links": {"notes": {
         "analyzers": ["identity"], "includeAllFields": False,
         "fields": {"body": {"analyzers": ["cargo_words"]}, "title": {"analyzers": ["cargo_words"]}}}}}),
    ("GET", f"{SEARCH}/view/notes_alias/properties", None, 200,
     {"name": "notes_alias", "type": "search-alias", "indexes": [{"collection": "notes", "index": "notes_inverted"}]}),
    ("GET", f"{SEARCH}/index?collection=notes", None, 200, NOTES_INDEXES),
    ("GET", f"{SEARCH}/analyzer", None, 200, {"error": False, "code": 200, "result": [TEXT_EN, CARGO_WORDS]}),
    ("GET", f"{SEARCH}/collection?excludeSystem=true", None, 200,
     {"result": [{"name": "notes", "type": 2}, {"name": "cargo", "type": 2}]}),
    ("GET", f"{SEARCH}/index?collection=cargo", None, 200, {"indexes": [{"name": "primary", "type": "primary", "fields": ["_key"]}]}),
    ("GET", f"{SEARCH}/index?collection=notes", None, 200, NOTES_INDEXES),
    search_parse(STEMMED, ["@view", "words", "a0", "limit"]),
    search_cursor(STEMMED, {"@view": "notes_view", "words": "parcel shipment", "a0": "cargo_words", "limit": 10},
                  [note(*CUSTOMS, 1.9), note(*RAIL, 1.2), note(*HARBOUR, 0.9)]),
    search_parse(ALIASED, ["@view", "words", "a0", "limit"]),
    search_cursor(ALIASED, {"@view": "notes_alias", "words": "customs", "a0": "text_en", "limit": 10},
                  [note(*CUSTOMS, 1.1), note(*HARBOUR, 0.6)]),
    search_parse(TOKENS, ["text", "analyzer"]),
    search_cursor(TOKENS, {"text": "Parcels Shipped", "analyzer": "text_en"}, [["parcel", "ship"]]),
]


# Indexes, figures, schema rules and query tracking (arango-extras.js): its own database with one index of each kind on
# parcels and a JSON Schema rule on manifests. The packaged check has no vector index. A sleeping read runs on a second
# connection while the check reads the running list, then finds it in the slow list.
EXTRAS = "/_db/cowboy_extras/_api"


def extras(request):
    return (request[0], request[1].replace(PREFIX, EXTRAS), *request[2:])


def figures(name, count, size, indexes, schema=None):
    engine = [{"type": kind, "id": number, "count": entries} for kind, number, entries in indexes]
    return {"error": False, "code": 200, "figures": {
        "indexes": {"count": len(indexes), "size": size}, "documentsSize": count * 870, "cacheInUse": False, "cacheSize": 0, "cacheUsage": 0,
        "engine": {"documents": count, "indexes": engine}},
        "writeConcern": 1, "waitForSync": False, "statusString": "loaded", "id": "3020", "schema": schema, "name": name, "type": 2,
        "status": 3, "count": count, "cacheEnabled": False, "isSystem": False, "keyOptions": {"allowUserKeys": True, "type": "traditional"},
        "computedValues": None}


def cache(memory):
    return {"memory": memory, "cacheInUse": False, "cacheSize": 0, "cacheUsage": 0}


MANIFEST_SCHEMA = {"message": "A manifest needs a code like M1 and a weight of at least 0.", "level": "moderate", "type": "json",
                   "rule": {"type": "object", "properties": {"code": {"type": "string", "pattern": "^M[0-9]+$"},
                                                             "weight": {"type": "number", "minimum": 0},
                                                             "tags": {"type": "array", "items": {"type": "string"}}},
                            "required": ["code"], "additionalProperties": False}}
PARCEL_INDEXES = [
    {"fields": ["_key"], "figures": cache(960), "id": "parcels/0", "name": "primary", "selectivityEstimate": 1, "sparse": False,
     "type": "primary", "unique": True},
    {"cacheEnabled": False, "deduplicate": True, "estimates": True, "fields": ["state", "created"], "figures": cache(740),
     "id": "parcels/16650", "name": "by_state_created", "selectivityEstimate": 1, "sparse": False, "storedValues": ["code"],
     "type": "persistent", "unique": False},
    {"cacheEnabled": False, "deduplicate": True, "estimates": True, "fields": ["code"], "figures": cache(481), "id": "parcels/16654",
     "name": "by_code", "selectivityEstimate": 1, "sparse": True, "type": "persistent", "unique": True},
    {"estimates": False, "expireAfter": 3600, "fields": ["expiresAt"], "figures": cache(407), "id": "parcels/16658", "name": "expiry",
     "sparse": True, "type": "ttl", "unique": False},
    {"bestIndexedLevel": 17, "fields": ["location"], "figures": cache(696), "geoJson": True, "id": "parcels/16662",
     "legacyPolygons": False, "maxNumCoverCells": 8, "name": "where", "sparse": True, "type": "geo", "unique": False,
     "worstIndexedLevel": 4},
    {"fields": ["note"], "figures": cache(1344), "id": "parcels/16666", "minLength": 3, "name": "note_words", "sparse": True,
     "type": "fulltext", "unique": False},
    {"estimates": False, "fieldValueTypes": "double", "fields": ["x", "y"], "figures": cache(540), "id": "parcels/16670",
     "name": "grid", "sparse": False, "type": "mdi", "unique": False},
    {"estimates": True, "fieldValueTypes": "double", "fields": ["x", "y"], "figures": cache(648), "id": "parcels/16674",
     "name": "grid_by_state", "prefixFields": ["state"], "selectivityEstimate": 0.16666666666666666, "sparse": False,
     "type": "mdi-prefixed", "unique": False},
    {"analyzer": "text_en", "features": ["frequency", "position", "norm"], "fields": [{"name": "note"}],
     "figures": {"numDocs": 12, "numPrimaryDocs": 12, "numLiveDocs": 12, "numSegments": 1, "numFiles": 7, "indexSize": 1171},
     "id": "parcels/16678", "includeAllFields": False, "name": "note_search", "primarySort": {"fields": [], "compression": "lz4"},
     "sparse": True, "storedValues": [], "type": "inverted", "unique": False},
]
SLEEPY = "FOR p IN parcels FILTER p.state == @state LIMIT 1 RETURN SLEEP(1.5)"
TRACKING = {"error": False, "code": 200, "enabled": True, "trackSlowQueries": True, "trackBindVars": True, "maxSlowQueries": 64,
            "slowQueryThreshold": 1, "slowStreamingQueryThreshold": 10, "maxQueryStringLength": 4096}


def sleeper(state, seconds):
    entry = {"id": "16504", "database": "cowboy_extras", "user": "cowboy_reader", "query": SLEEPY, "bindVars": {"state": "held"},
             "started": "2026-12-01T01:00:02Z", "runTime": seconds, "peakMemoryUsage": 0, "state": state, "stream": False,
             "modificationQuery": False, "warnings": 0}
    if state == "finished":
        entry["exitCode"] = 0
    return entry


EXTRAS_REQUESTS = [
    ("GET", f"{EXTRAS}/collection?excludeSystem=true", None, 200,
     {"result": [{"name": "parcels", "type": 2}, {"name": "manifests", "type": 2}]}),
    ("GET", f"{EXTRAS}/collection/manifests/figures?details=true", None, 200,
     figures("manifests", 2, 68, [("primary", 0, 2)], MANIFEST_SCHEMA)),
    ("GET", f"{EXTRAS}/index?collection=manifests&withStats=true", None, 200,
     {"error": False, "code": 200, "indexes": [{"fields": ["_key"], "figures": cache(390), "id": "manifests/0", "name": "primary",
                                                "selectivityEstimate": 1, "sparse": False, "type": "primary", "unique": True}]}),
    ("GET", f"{EXTRAS}/collection/parcels/figures?details=true", None, 200,
     figures("parcels", 12, 6950, [("primary", 0, 12), ("rocksdb-persistent", 16650, 12), ("rocksdb-persistent", 16654, 12),
                                   ("rocksdb-ttl", 16658, 12), ("geo", 16662, 12), ("fulltext", 16666, 42), ("mdi", 16670, 12),
                                   ("mdi-prefixed", 16674, 12), ("inverted", 16678, 12)])),
    ("GET", f"{EXTRAS}/index?collection=parcels&withStats=true", None, 200, {"error": False, "code": 200, "indexes": PARCEL_INDEXES}),
    extras(parse(SLEEPY, ["parcels"], ["state"])),
    extras(cursor(SLEEPY, {"state": "held"}, [None])),
    ("GET", f"{EXTRAS}/query/properties", None, 200, TRACKING),
    ("GET", f"{EXTRAS}/query/current", None, 200, [sleeper("executing", 0.31)]),
    ("GET", f"{EXTRAS}/query/slow", None, 200, []),
    ("GET", f"{EXTRAS}/query/properties", None, 200, TRACKING),
    ("GET", f"{EXTRAS}/query/current", None, 200, []),
    ("GET", f"{EXTRAS}/query/slow", None, 200, [sleeper("finished", 1.5023)]),
]

# Profile: the read-only check, then the cursor with profile 2; the answer is ArangoDB 3.12's, trimmed to what's read.
PROFILED = "FOR s IN shipments FILTER s.state == @state RETURN s._key"
PROFILE_BODY = {"query": PROFILED, "bindVars": {"state": "received"}, "batchSize": 101, "ttl": 10, "memoryLimit": 64 * 1024 * 1024,
                "options": {"maxRuntime": 12, "profile": 2}}
PROFILE_ANSWER = {
    "result": ["001"], "hasMore": False, "cached": False, "error": False, "code": 201,
    "extra": {
        "warnings": [],
        "stats": {"writesExecuted": 0, "writesIgnored": 0, "documentLookups": 0, "seeks": 0, "scannedFull": 53, "scannedIndex": 0,
                  "cursorsCreated": 0, "cursorsRearmed": 0, "cacheHits": 0, "cacheMisses": 0, "filtered": 52, "httpRequests": 0,
                  "executionTime": 0.0003094450003118254, "peakMemoryUsage": 32768, "intermediateCommits": 0,
                  "nodes": [{"id": 1, "calls": 1, "parallel": 0, "items": 1, "filtered": 0, "runtime": 3.244e-06, "fetching": 8.4e-07},
                            {"id": 2, "calls": 1, "parallel": 0, "items": 1, "filtered": 52, "runtime": 5.6913e-05, "fetching": 4.809e-06},
                            {"id": 6, "calls": 1, "parallel": 0, "items": 1, "filtered": 0, "runtime": 6.0594e-05, "fetching": 5.8192e-05}]},
        "plan": {"nodes": [{"type": "SingletonNode", "dependencies": [], "id": 1, "estimatedCost": 1, "estimatedNrItems": 1},
                           {"type": "EnumerateCollectionNode", "dependencies": [1], "id": 2, "estimatedCost": 68.25, "estimatedNrItems": 53,
                            "random": False, "producesResult": True, "collection": "shipments"},
                           {"type": "ReturnNode", "dependencies": [2], "id": 6, "estimatedCost": 121.25, "estimatedNrItems": 53}],
                 "rules": ["move-calculations-up", "move-filters-up", "move-calculations-up-2", "move-filters-up-2",
                           "move-filters-into-enumerate", "reduce-extraction-to-projection", "optimize-projections",
                           "remove-unnecessary-calculations-4", "async-prefetch"],
                 "estimatedCost": 121.25, "estimatedNrItems": 53},
        "profile": {"initializing": 7.89e-07, "parsing": 4.4366e-05, "optimizing ast": 4.144e-06, "loading collections": 1.7546e-05,
                    "instantiating plan": 1.4467e-05, "optimizing plan": 0.000116772, "instantiating executors": 3.0056e-05,
                    "executing": 0.000114187, "finalizing": 1.419e-05}}}
PROFILE_REQUESTS = [
    parse(PROFILED, ["shipments"], ["state"]),
    ("POST", f"{PREFIX}/cursor", PROFILE_BODY, 201, PROFILE_ANSWER),
    parse("FOR s IN shipments REMOVE s IN shipments", ["shipments"], [], write="remove"),
]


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
    ] + SEARCH_REQUESTS + EXTRAS_REQUESTS + PROFILE_REQUESTS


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
