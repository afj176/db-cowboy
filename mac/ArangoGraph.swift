import Foundation

/// The graph explorer for an ArangoDB named graph (README, ArangoDB graph): start from a document, draw its neighbours
/// to a chosen depth and direction, click a document to draw its neighbours too, or find the shortest path to another
/// document. Every read is one AQL traversal sent through the workspace's read-only AQL path. The explorer is only
/// changed on the main actor.
final class ArangoGraph: @unchecked Sendable {
    static let nodeLimit = 300
    static let directions = ["ANY", "OUTBOUND", "INBOUND"]

    struct Node { var id: String, label: String, collection: String, document: [String: Any] }
    struct Edge: Sendable { var id: String, from: String, to: String, collection: String }

    var graph = ""
    var start = ""
    var depth = 1
    var direction = "ANY"
    var target = ""
    private(set) var selected = ""
    private(set) var capped = false
    private(set) var missing: [String] = []
    private(set) var nodes: [String: Node] = [:]
    private(set) var edges: [String: Edge] = [:]

    static func project(_ name: String) -> String {
        "{ id: \(name)._id, label: TO_STRING(\(name).name || \(name).title || \(name).label || \(name)._key), doc: UNSET(\(name), \"_rev\") }"
    }

    private static func json(_ object: [String: Any]) -> String {
        let data = (try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])) ?? Data("{}".utf8)
        return String(decoding: data, as: UTF8.self)
    }

    /// The AQL for a traversal from a document, and its bind parameters as JSON.
    static func traversal(graph: String, from: String, depth: Int, direction: String) throws -> (query: String, parameters: String) {
        guard directions.contains(direction) else { throw ArangoWorkspace.Failure("Choose ANY, OUTBOUND or INBOUND.") }
        let query = "LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : \(project("start")),\n  hops: (FOR v, e IN 1..@depth \(direction) @start GRAPH @graph LIMIT \(nodeLimit)\n         RETURN { v: v == null ? null : \(project("v")), e: { id: e._id, from: e._from, to: e._to } })\n}"
        return (query, json(["start": from, "graph": graph, "depth": min(3, max(1, depth))]))
    }

    /// The AQL for the shortest path between two documents, and its bind parameters as JSON.
    static func shortestPath(graph: String, from: String, to: String) -> (query: String, parameters: String) {
        let query = "LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : \(project("start")),\n  hops: (FOR v, e IN ANY SHORTEST_PATH @start TO @target GRAPH @graph\n         RETURN { v: v == null ? null : \(project("v")), e: e == null ? null : { id: e._id, from: e._from, to: e._to } })\n}"
        return (query, json(["start": from, "target": to, "graph": graph]))
    }

    private static func collectionOf(_ id: String) -> String { id.firstIndex(of: "/").map { String(id[..<$0]) } ?? "" }

    func clear() { nodes = [:]; edges = [:]; missing = []; capped = false; selected = "" }

    /// Adds the documents and edges of one traversal result (a row's JSON); the start becomes selected.
    func merge(_ rowJson: String, select: Bool = true) throws {
        guard let row = (try? JSONSerialization.jsonObject(with: Data(rowJson.utf8))) as? [String: Any] else {
            throw ArangoWorkspace.Failure("ArangoDB returned an unexpected traversal.")
        }
        func add(_ vertex: [String: Any]) {
            guard let id = vertex["id"] as? String, !id.isEmpty, nodes[id] == nil else { return }
            guard nodes.count < Self.nodeLimit else { capped = true; return }
            let label = vertex["label"] as? String ?? ""
            nodes[id] = Node(id: id, label: label.isEmpty ? id : label, collection: Self.collectionOf(id), document: vertex["doc"] as? [String: Any] ?? [:])
        }
        if let start = row["start"] as? [String: Any] {
            add(start)
            if select { selected = start["id"] as? String ?? "" }
        }
        for hop in row["hops"] as? [[String: Any]] ?? [] {
            let vertex = hop["v"] as? [String: Any]
            if let vertex { add(vertex) }
            guard let e = hop["e"] as? [String: Any] else { continue }
            let id = e["id"] as? String ?? ""
            let edge = Edge(id: id, from: e["from"] as? String ?? "", to: e["to"] as? String ?? "", collection: Self.collectionOf(id))
            guard vertex != nil else {
                // A dangling edge: its far end is gone.
                let gone = nodes[edge.from] != nil ? edge.to : edge.from
                if !missing.contains(gone) { missing.append(gone) }
                continue
            }
            if edges[id] == nil { edges[id] = edge }
        }
    }

    func select(_ id: String) { if nodes[id] != nil { selected = id } }

    private static func before(_ a: String, _ b: String) -> Bool { a.utf8.lexicographicallyPrecedes(b.utf8) }

    func report() -> InsightReport {
        let collections = Set(nodes.values.map(\.collection)).sorted(by: Self.before)
        func linked(_ id: String) -> Int { edges.values.filter { $0.from == id || $0.to == id }.count }
        let ordered = nodes.values.sorted { Self.before($0.id, $1.id) }
        var shown = ordered.filter { linked($0.id) > 0 || $0.id == start || $0.id == selected }
        if shown.isEmpty { shown = ordered }
        let figureNodes = shown.map { Figures.GraphNode(id: $0.id, label: $0.label, group: collections.firstIndex(of: $0.collection) ?? 0, center: $0.id == start) }
        let figureEdges = edges.values.sorted { Self.before($0.id, $1.id) }.map { Figures.GraphEdge(from: $0.from, to: $0.to, label: "\($0.id): \($0.from) → \($0.to)") }
        let facts = ServerFacts.kept([
            ("Graph", graph), ("Started from", start),
            ("Reach", target.isEmpty ? "\(depth) \(depth == 1 ? "step" : "steps") · \(direction.lowercased())" : "Shortest path to \(target)"),
            ("Documents", "\(nodes.count)" + (capped ? " (stopped at \(Self.nodeLimit))" : "")),
            ("Edges", "\(edges.count)"),
            ("Collections", collections.map { c in "\(c) \(nodes.values.filter { $0.collection == c }.count)" }.joined(separator: ", ")),
            ("Selected", selected), ("Missing documents", missing.joined(separator: ", "))
        ])
        let caption = nodes.isEmpty ? "\(start) wasn't found. Enter a document id such as collection/key."
            : "The copper dot is where you started; other colours are collections. Click a document to select it and draw its neighbours." +
              (missing.isEmpty ? "" : " \(missing.count) \(missing.count == 1 ? "edge points" : "edges point") to a document that no longer exists.")
        var chosen = Figures.table(["Field", "Value"])
        if let node = nodes[selected] {
            for key in node.document.keys.sorted(by: Self.before).prefix(200) {
                let value = node.document[key]!
                var text = value as? String
                    ?? String(decoding: (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed, .sortedKeys])) ?? Data(), as: UTF8.self)
                if text.count > 400 { text = String(text.prefix(400)) + "…" }
                chosen.rows.append([key, text]); chosen.nullColumns.append([])
            }
        }
        var documents = Figures.table(["Document", "Label", "Collection", "Edges"])
        for node in ordered { documents.rows.append([node.id, node.label, node.collection, "\(linked(node.id))"]); documents.nullColumns.append([]) }
        var edgeTable = Figures.table(["Edge", "From", "To"])
        for edge in edges.values.sorted(by: { Self.before($0.id, $1.id) }) { edgeTable.rows.append([edge.id, edge.from, edge.to]); edgeTable.nullColumns.append([]) }
        return InsightReport(facts: facts, figure: figureNodes.isEmpty ? nil : Figures.graph(figureNodes, figureEdges, width: 860, height: 440, selected: selected),
                             caption: caption, sections: [
                                InsightSection(title: "Selected document", note: nodes[selected] != nil ? selected : "Click a document to see its fields.", table: chosen),
                                InsightSection(title: "Documents", note: "Every document drawn so far.", table: documents),
                                InsightSection(title: "Edges", note: "", table: edgeTable)
                             ])
    }
}
