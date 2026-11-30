import SwiftUI

/// The inputs of the graph explorer sheet: what the next read draws. Changed on the main actor only.
final class ArangoExploration: ObservableObject, @unchecked Sendable {
    @Published var start = ""
    @Published var depth = 1
    @Published var direction = "ANY"
    @Published var target = ""
    let explorer = ArangoGraph()
    /// The next read: a fresh drawing from the inputs, or the neighbours of a clicked document.
    var expanding: String?
}

/// Opens the graph explorer for a named graph (README, ArangoDB graph).
struct ArangoExploreButton: View {
    let session: ArangoWorkspace
    let graph: ArangoWorkspace.Graph
    @StateObject private var exploration = ArangoExploration()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Explore", systemImage: "point.3.connected.trianglepath.dotted") }
            .help("Draw a document's neighbours, expand them by clicking, or find the shortest path between two documents")
            .accessibilityLabel("Explore this named graph from a document")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Explore this named graph from a document", subtitle: "\(graph.name) · explore from a document",
                             load: { [session, graph, exploration] in try await Self.read(session, graph, exploration) },
                             figureHeight: 470,
                             tools: { reload in AnyView(ArangoExploreTools(exploration: exploration, reload: reload)) },
                             expand: { id in exploration.expanding = id })
            }
    }

    @MainActor
    private static func read(_ session: ArangoWorkspace, _ graph: ArangoWorkspace.Graph, _ exploration: ArangoExploration) async throws -> InsightReport {
        let explorer = exploration.explorer
        if let id = exploration.expanding {
            exploration.expanding = nil
            let request = try ArangoGraph.traversal(graph: graph.name, from: id, depth: 1, direction: "ANY")
            for row in try await session.runAql(request.query, parameters: request.parameters).rows { try explorer.merge(row.json, select: false) }
            explorer.select(id)
            return explorer.report()
        }
        if exploration.start.trimmingCharacters(in: .whitespaces).isEmpty {
            // Start from the first document of the graph's first vertex collection.
            for name in graph.edges.flatMap(\.from) + graph.orphanCollections {
                let first = try await session.runAql("FOR d IN @@source LIMIT 1 RETURN d._id", parameters: "{\"@source\": \(Self.quoted(name))}")
                if let row = first.rows.first, let id = (try? JSONSerialization.jsonObject(with: Data(row.json.utf8), options: .fragmentsAllowed)) as? String {
                    exploration.start = id
                    break
                }
            }
        }
        explorer.graph = graph.name
        explorer.start = exploration.start.trimmingCharacters(in: .whitespaces)
        explorer.depth = exploration.depth
        explorer.direction = exploration.direction
        explorer.target = exploration.target.trimmingCharacters(in: .whitespaces)
        let request = explorer.target.isEmpty
            ? try ArangoGraph.traversal(graph: graph.name, from: explorer.start, depth: explorer.depth, direction: explorer.direction)
            : ArangoGraph.shortestPath(graph: graph.name, from: explorer.start, to: explorer.target)
        let rows = try await session.runAql(request.query, parameters: request.parameters).rows
        explorer.clear()
        for row in rows { try explorer.merge(row.json) }
        return explorer.report()
    }

    private static func quoted(_ text: String) -> String {
        String(decoding: (try? JSONSerialization.data(withJSONObject: text, options: .fragmentsAllowed)) ?? Data("\"\"".utf8), as: UTF8.self)
    }
}

struct ArangoExploreTools: View {
    @ObservedObject var exploration: ArangoExploration
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            TextField("Start document", text: $exploration.start, prompt: Text("collection/key"))
                .trailField().frame(minWidth: 200)
                .accessibilityLabel("Start document")
            Picker("Depth", selection: $exploration.depth) {
                ForEach(1...3, id: \.self) { Text($0 == 1 ? "1 step" : "\($0) steps").tag($0) }
            }.fixedSize()
            Picker("Direction", selection: $exploration.direction) {
                Text("Any direction").tag("ANY"); Text("Outbound").tag("OUTBOUND"); Text("Inbound").tag("INBOUND")
            }.fixedSize()
            TextField("Shortest path to", text: $exploration.target, prompt: Text("Shortest path to (optional)"))
                .trailField().frame(minWidth: 200)
                .accessibilityLabel("Shortest path to")
            Button("Draw") { exploration.expanding = nil; reload() }.buttonStyle(.trailPrimary)
        }
    }
}
