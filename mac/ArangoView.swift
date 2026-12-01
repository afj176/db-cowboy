import AppKit
import SwiftUI

struct ArangoView: View {
    @State private var endpoint = ""
    @State private var editingConnection = false
    @Binding private var session: ArangoWorkspace?
    @Binding private var collections: [ArangoWorkspace.Collection]
    @Binding private var graphs: [ArangoWorkspace.Graph]
    @Binding private var selectedCollection: String?
    @Binding private var selectedGraph: String?
    @Binding private var selectedDocument: Int?
    @Binding private var preview: ArangoWorkspace.Page
    @Binding private var field: String
    @Binding private var value: String
    @Binding private var activeField: String?
    @Binding private var activeValue: String
    @Binding private var page: Int
    @Binding private var status: String
    @Binding private var operation: Task<Void, Never>?
    @Binding private var aql: AqlState
    /// Reviewed document edits (README, ArangoDB): the toggle, the staged batch and the inspected collection.
    @Binding private var edits: DocumentEdits.Session
    @Environment(\.trail) private var theme
    private let startup: EngineStartupProbe?

    /// The AQL view: the query, its bind parameters, and the last result or plan.
    struct AqlState {
        var active = false
        var text = ""
        var parameters = ""
        var result: ArangoWorkspace.AqlResult?
        var plan: ArangoWorkspace.AqlPlan?
        var profile: ArangoQueries.Profile?
        var selected: Int?
        var summary = "Run a query to see its results here. ArangoDB checks each query, and one that would change data is refused."
        var recent: [EngineQuery] = []
    }

    struct WorkspaceState {
        var session: ArangoWorkspace?
        var collections: [ArangoWorkspace.Collection] = []
        var graphs: [ArangoWorkspace.Graph] = []
        var selectedCollection: String?
        var selectedGraph: String?
        var selectedDocument: Int?
        var preview = ArangoWorkspace.Page()
        var field = ""
        var value = ""
        var activeField: String?
        var activeValue = ""
        var page = 0
        var status = "Enter an ArangoDB connection URI."
        var operation: Task<Void, Never>?
        var aql = AqlState()
        var edits = DocumentEdits.Session()
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil) {
        self.startup = startup

        _session = state.session
        _collections = state.collections
        _graphs = state.graphs
        _selectedCollection = state.selectedCollection
        _selectedGraph = state.selectedGraph
        _selectedDocument = state.selectedDocument
        _preview = state.preview
        _field = state.field
        _value = state.value
        _activeField = state.activeField
        _activeValue = state.activeValue
        _page = state.page
        _status = state.status
        _operation = state.operation
        _aql = state.aql
        _edits = state.edits
    }

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    content(session).disabled(operation != nil)
                } else {
                    EngineConnectPane(engine: .arango) { connectionForm(switching: false).disabled(operation != nil) }
                }
            }
            if session != nil { inspector }
        }
        .frame(minWidth: 810, minHeight: 600)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    /// The database or keyspace named at the end of the connection identity.
    private var sessionName: String? {
        guard let identity = session?.identity else { return nil }
        return identity.split(separator: "/").last.map(String.init) ?? identity
    }

    private var sidebar: some View {
        EngineSidebar(engine: .arango, connected: session != nil, fallback: sessionName ?? "ArangoDB",
                      detail: session.map { "ArangoDB · \($0.identity)" } ?? "", busy: operation != nil, draft: endpoint,
                      switching: $editingConnection, switchForm: AnyView(connectionForm(switching: true)),
                      report: { status = $0 }, open: { connect($0) }, disconnect: disconnect) {
            if let session { explorer(session).disabled(operation != nil) }
        }
    }

    private var tabs: [TrailTab] {
        let query = TrailTab(id: "aql", title: "AQL", systemImage: "chevron.left.forwardslash.chevron.right", active: aql.active,
                             select: { aql.active = true })
        if let session, let name = selectedCollection ?? selectedGraph {
            return [TrailTab(id: "object", title: name, systemImage: graph != nil ? "point.3.connected.trianglepath.dotted" : "doc.on.doc",
                             active: !aql.active, select: { aql.active = false }, close: {
                                 if selectedGraph != nil { selectedGraph = nil } else { selectCollection(nil, in: session) }
                             }), query]
        }
        if session != nil {
            return [TrailTab(id: "database", title: sessionName ?? "ArangoDB", systemImage: "cylinder", active: !aql.active,
                             select: { aql.active = false }), query]
        }
        return [TrailTab(id: "connect", title: "Connect", systemImage: "bolt.horizontal", active: true, select: {})]
    }

    private var collection: ArangoWorkspace.Collection? { collections.first { $0.id == selectedCollection } }
    private var graph: ArangoWorkspace.Graph? { graphs.first { $0.id == selectedGraph } }

    private var headerBadge: String? {
        if let collection { return collection.edge ? "Edge collection" : "Collection" }
        if graph != nil { return "Named graph" }
        return session == nil ? nil : "Database"
    }
    private var document: ArangoWorkspace.Document? { preview.documents.first { $0.id == selectedDocument } }
    private var matchesFilter: Bool { activeField == field && activeValue == value }
    private var showingPreviousRead: Bool { activeField != nil && !matchesFilter }

    private func explorer(_ session: ArangoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 1) {
                    HStack {
                        TrailGroupHeader(title: "Collections", count: collections.count, first: true)
                        Spacer()
                        Button { loadCollections(session) } label: { Image(systemName: "arrow.clockwise") }
                            .buttonStyle(.borderless).help("Refresh collections").accessibilityLabel("Refresh collections")
                    }
                    ForEach(collections) { item in
                        TrailSidebarRow(title: item.name, detail: item.edge ? "EDGE" : nil,
                                        systemImage: item.edge ? "point.topleft.down.curvedto.point.bottomright.up" : "doc",
                                        selected: item.id == selectedCollection) { selectCollection(item.id, in: session) }
                            .help(item.edge ? "Edge collection" : "Document collection")
                    }
                    HStack {
                        TrailGroupHeader(title: "Graphs", count: graphs.isEmpty ? nil : graphs.count)
                        Spacer()
                        Button("Load graphs") { loadGraphs(session) }.buttonStyle(.link).controlSize(.small)
                    }
                    ForEach(graphs) { item in
                        TrailSidebarRow(title: item.name, systemImage: "point.3.connected.trianglepath.dotted",
                                        selected: item.id == selectedGraph) { selectedGraph = item.id }
                    }
                }
                .padding(8)
            }
        }
            .onChange(of: selectedGraph) { selected in
                if selected != nil {
                    aql.active = false
                    selectCollection(nil, in: session)
                }
            }
    }

    private var aqlRow: ArangoWorkspace.AqlRow? { aql.result?.rows.first { $0.id == aql.selected } }

    @ViewBuilder private var inspector: some View {
        if aql.active {
            if let result = aql.result {
                EngineInspector(engine: .arango, "Result", title: aqlRow?.title ?? "AQL query", facts: [
                    EngineFact("Rows shown", result.rows.count.formatted() + (result.more ? " · more available" : "")),
                    EngineFact("Server time", String(format: "%.1f ms", result.seconds * 1000)),
                    EngineFact("Documents scanned", (result.scannedFull + result.scannedIndex).formatted()),
                    EngineFact("By full scan", result.scannedFull.formatted())
                ]) {
                    Button("Copy JSON", action: copyRow).disabled(aqlRow == nil)
                }
            } else if let profile = aql.profile {
                EngineInspector(engine: .arango, "Profile", title: "Profiled plan", facts: [
                    EngineFact("Steps", profile.steps.count.formatted()),
                    EngineFact("Run time", String(format: "%.2f ms", profile.seconds * 1000)),
                    EngineFact("Rows", profile.rows.formatted() + (profile.more ? " · more available" : "")),
                    EngineFact("Documents scanned", (profile.scannedFull + profile.scannedIndex).formatted())
                ])
            } else if let plan = aql.plan {
                EngineInspector(engine: .arango, "Plan", title: "Execution plan", facts: [
                    EngineFact("Steps", plan.steps.count.formatted()),
                    EngineFact("Estimated cost", String(format: "%.1f", plan.cost)),
                    EngineFact("Indexes used", plan.indexes.isEmpty ? "None" : plan.indexes.joined(separator: ", "))
                ])
            }
        } else if let collection {
            EngineInspector(engine: .arango, collection.edge ? "Edge" : "Document", title: document?.title ?? collection.name,
                            facts: [
                                EngineFact("Kind", collection.edge ? "Edge collection" : "Document collection"),
                                EngineFact("Documents on this page", preview.documents.count.formatted()),
                                EngineFact("Page", (page + 1).formatted() + (preview.more ? " · more available" : ""))
                            ]) {
                Button("Copy JSON", action: copyDocument).disabled(document == nil)
            }
        } else if let graph {
            EngineInspector(engine: .arango, "Graph", title: graph.name, facts: [
                EngineFact("Edge definitions", graph.edges.count.formatted()),
                EngineFact("Orphan collections", graph.orphanCollections.count.formatted())
            ])
        }
    }

    @ViewBuilder private func content(_ session: ArangoWorkspace) -> some View {
        if aql.active { aqlContent(session) } else { browserContent(session) }
    }

    private func aqlContent(_ session: ArangoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: sessionName ?? "ArangoDB", title: "AQL query", type: "Read-only",
                              meta: "\(collections.count) collections") {
                EngineServerButton(title: "ArangoDB", load: { [session] in try await session.serverStatus() })
                EngineReadOnlyPill(engine: .arango)
            }
            VStack(alignment: .leading, spacing: 10) {
                EngineQueryBox(engine: .arango, identity: session.identity, language: .aql, text: $aql.text,
                               parameters: $aql.parameters, height: 160, editable: operation == nil, report: { status = $0 },
                               catalog: collections.map { .init(label: $0.name, insertion: $0.name, kind: $0.edge ? "Edge collection" : "Collection") })
                TextField("Bind parameters (JSON)", text: $aql.parameters, prompt: Text(#"{"state": "received"}"#))
                    .trailField(mono: true)
                    .accessibilityLabel("AQL bind parameters")
                HStack(spacing: 8) {
                    Button("Run") { runAql(session, explain: false) }.buttonStyle(.trailPrimary)
                        .keyboardShortcut(.return, modifiers: .command)
                        .disabled(aql.text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    Button("Explain") { runAql(session, explain: true) }
                        .disabled(aql.text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    Button("Profile") { profileAql(session) }
                        .help("Run the query with profiling and show each plan step's own time and row counts")
                        .disabled(aql.text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    Spacer()
                }
                Text(aql.summary).font(.trail(12)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                if let profile = aql.profile {
                    profileView(profile)
                } else if let plan = aql.plan {
                    planView(plan)
                } else if let result = aql.result {
                    HSplitView {
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 6) {
                                ForEach(result.rows) { row in rowCard(row) }
                            }
                        }
                        .frame(minWidth: 200, idealWidth: 260)
                        ScrollView {
                            Text(aqlRow?.json ?? "Select a result to inspect its JSON.")
                                .font(.trailMono(12.5)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .padding(12)
                        }
                        .trailPanel()
                        .frame(minWidth: 260)
                    }
                } else {
                    TrailEmptyState(text: "Write a query and choose Run, or Explain to see how ArangoDB would run it.")
                }
            }
            .padding(.horizontal, 24).padding(.vertical, 12)
        }
    }

    private func rowCard(_ row: ArangoWorkspace.AqlRow) -> some View {
        let active = row.id == aql.selected
        return Button { aql.selected = row.id } label: {
            Text(row.title).font(.trailMono(12)).lineLimit(1)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(10)
                .background(RoundedRectangle(cornerRadius: 10).fill(active ? Color.accentColor.opacity(0.10) : Color.clear))
                .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(Color.secondary.opacity(active ? 0.45 : 0.2), lineWidth: 1))
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
    }

    private func planView(_ plan: ArangoWorkspace.AqlPlan) -> some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                TrailCaps("Execution plan · steps in the order the server runs them").padding(.bottom, 6)
                ForEach(plan.steps) { step in
                    HStack(alignment: .firstTextBaseline, spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(step.label).font(.trail(13.5, .semibold))
                                .foregroundStyle(step.fullScan ? theme.accent : Color.primary)
                            if !step.detail.isEmpty { Text(step.detail).font(.trail(12)).foregroundStyle(.secondary) }
                            if step.fullScan {
                                Text("Reads every document. An index on the filtered fields would avoid this.")
                                    .font(.trail(12)).foregroundStyle(.secondary)
                            }
                        }
                        Spacer()
                        Text("\(Int(step.items.rounded()).formatted()) items").font(.trail(12.5)).foregroundStyle(.secondary)
                            .frame(width: 100, alignment: .trailing)
                        Text(String(format: "cost %.1f", step.cost)).font(.trail(12.5)).foregroundStyle(.secondary)
                            .frame(width: 100, alignment: .trailing)
                    }
                    .padding(.vertical, 8).padding(.leading, 12 + CGFloat(step.depth) * 20).padding(.trailing, 12)
                    .accessibilityElement(children: .combine)
                    Divider()
                }
                VStack(alignment: .leading, spacing: 4) {
                    TrailCaps("Summary")
                    Text(String(format: "Estimated cost %.1f", plan.cost))
                    Text(plan.indexes.isEmpty ? "No index is used." : "Indexes used: " + plan.indexes.joined(separator: ", "))
                    Text(plan.rules.isEmpty ? "No optimizer rules applied." : "Optimizer rules: " + plan.rules.joined(separator: ", "))
                    ForEach(plan.warnings, id: \.self) { Text("Warning: " + $0) }
                }
                .font(.trail(12.5)).foregroundStyle(.secondary).padding(.top, 14)
            }
            .padding(12)
        }
        .trailPanel()
    }

    /// A profiled run (README, ArangoDB queries): each plan step with its own time, rows out against the estimate, and calls.
    private func profileView(_ profile: ArangoQueries.Profile) -> some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                TrailCaps("Profiled plan · steps in the order the server ran them").padding(.bottom, 6)
                ForEach(profile.steps) { profiled in
                    HStack(alignment: .firstTextBaseline, spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(profiled.step.label).font(.trail(13.5, .semibold))
                                .foregroundStyle(profiled.step.fullScan ? theme.accent : Color.primary)
                            if !profiled.step.detail.isEmpty { Text(profiled.step.detail).font(.trail(12)).foregroundStyle(.secondary) }
                            Text(ArangoQueries.stepNote(profiled)).font(.trail(12)).foregroundStyle(.secondary)
                        }
                        Spacer()
                        Text(profiled.calls == 0 ? "" : "\(profiled.items.formatted()) out").font(.trail(12.5)).foregroundStyle(.secondary)
                            .frame(width: 100, alignment: .trailing)
                        Text(String(format: "%.0f%%", profiled.share * 100)).font(.trail(12.5)).foregroundStyle(.secondary)
                            .frame(width: 60, alignment: .trailing)
                    }
                    .padding(.vertical, 8).padding(.leading, 12 + CGFloat(profiled.step.depth) * 20).padding(.trailing, 12)
                    .accessibilityElement(children: .combine)
                    Divider()
                }
                VStack(alignment: .leading, spacing: 4) {
                    TrailCaps("Summary")
                    ForEach(ArangoQueries.summary(profile).filter { !$0.isEmpty }, id: \.self) { Text($0) }
                }
                .font(.trail(12.5)).foregroundStyle(.secondary).padding(.top, 14)
            }
            .padding(12)
        }
        .trailPanel()
    }

    private func profileAql(_ session: ArangoWorkspace) {
        let text = aql.text
        let parameters = aql.parameters
        work("Profiling the AQL query…", request: { try await session.profileAql(text, parameters: parameters) }) { profile in
            aql.profile = profile
            aql.plan = nil
            aql.result = nil
            let slowest = profile.steps.max(by: { $0.seconds < $1.seconds })
            aql.summary = "Profiled in \(String(format: "%.2f", profile.seconds * 1000)) ms · \(profile.rows) rows" + (profile.more ? " and more" : "") +
                (slowest.map { $0.seconds > 0 ? " · most time in \($0.step.label.lowercased()) (\(String(format: "%.0f", $0.share * 100))%)" : "" } ?? "")
            status = "Profile ready."
        }
    }

    private func runAql(_ session: ArangoWorkspace, explain: Bool) {
        let text = aql.text
        let parameters = aql.parameters
        let started = Date()
        if explain {
            work("Explaining the AQL query…", request: { try await session.explainAql(text, parameters: parameters) }) { plan in
                aql.profile = nil
                aql.plan = plan
                aql.result = nil
                aql.summary = "Plan with \(plan.steps.count) steps · estimated cost \(String(format: "%.1f", plan.cost))" +
                    (plan.steps.contains(where: \.fullScan) ? " · includes a full collection scan" : "")
                status = "Plan ready."
            }
            return
        }
        work("Running the AQL query…", request: { try await session.runAql(text, parameters: parameters) }) { result in
            aql.result = result
            aql.plan = nil
            aql.profile = nil
            aql.selected = result.rows.first?.id
            let scanned = result.scannedFull + result.scannedIndex
            aql.summary = (result.rows.isEmpty ? "No results" : "\(result.rows.count) results") +
                (result.more ? " · showing the first \(ArangoWorkspace.aqlRowLimit)" : "") +
                " · \(String(format: "%.1f", result.seconds * 1000)) ms on the server · \(scanned) documents scanned" +
                (result.scannedFull > 0 ? " (\(result.scannedFull) by full scan)" : "") +
                result.warnings.map { " · Warning: \($0)" }.joined()
            status = "Query finished."
            aql.recent = EngineConnectionLibrary.shared.record(.arango, identity: session.identity, text: text,
                                                               parameters: parameters.trimmingCharacters(in: .whitespacesAndNewlines),
                                                               rows: result.rows.count,
                                                               milliseconds: Int64(Date().timeIntervalSince(started) * 1000))
        }
    }

    private func copyRow() {
        guard let aqlRow else { return }
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(aqlRow.json, forType: .string) { status = "Result copied." }
    }

    private func browserContent(_ session: ArangoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: (selectedCollection ?? selectedGraph) == nil ? "ArangoDB" : (sessionName ?? "ArangoDB"),
                              title: (selectedCollection ?? selectedGraph) ?? sessionName ?? "ArangoDB", type: headerBadge,
                              meta: collection == nil ? nil : "Page \(page + 1) · \(preview.documents.count) documents") {
                if let graph { ArangoExploreButton(session: session, graph: graph) }
                InsightButton(label: "Services", systemImage: "shippingbox",
                              help: "Foxx microservices mounted in this database and user-defined AQL functions",
                              title: "Show this database's Foxx services and AQL functions", subtitle: "Foxx services and AQL functions",
                              load: { [session] in ArangoServices.report(try await session.services()) })
                SearchButton(title: "Search this database's views and vector indexes, or try an analyzer", subtitle: "Views, vector indexes and analyzers",
                             help: "ArangoSearch and search-alias views ranked by BM25, vector indexes by their metric, and how an analyzer splits text",
                             pickerLabel: "View, vector index or analyzer", prompt: "parcel shipment   or   [0.1, 0.2, 0.3]",
                             load: { [session] target, text in try await session.search(target: target, text: text) })
                InsightButton(label: "Collections", systemImage: "list.bullet.indent",
                              help: "Indexes of every type with their options and memory, document counts and sizes, and JSON Schema rules",
                              title: "Show every collection's indexes, figures and schema rules", subtitle: "Indexes, figures and schema rules",
                              load: { [session] in ArangoCollections.report(try await session.collectionDetails()) })
                InsightButton(label: "Queries", systemImage: "clock",
                              help: "AQL queries running now and recent slow ones with their bind variables, and the query tracking settings",
                              title: "Show running and slow AQL queries", subtitle: "Running and slow AQL queries",
                              load: { [session] in ArangoQueries.report(try await session.queries()) })
                EngineServerButton(title: "ArangoDB", load: { [session] in try await session.serverStatus() })
                EngineReadOnlyPill(engine: .arango)
            }
            if collection != nil {
                TrailViewBar {
                    HStack(spacing: 8) {
                        TextField("Filter field", text: $field, prompt: Text("state")).trailField(mono: true).frame(width: 160)
                        TextField("JSON value", text: $value, prompt: Text("\"received\"")).trailField(mono: true).frame(width: 200)
                    }
                } tools: {
                    Button { browse(session, page: page - 1) } label: { Image(systemName: "chevron.left") }
                        .accessibilityLabel("Previous page").help("Previous page")
                        .disabled(page == 0 || !matchesFilter)
                    Button { browse(session, page: page + 1) } label: { Image(systemName: "chevron.right") }
                        .accessibilityLabel("Next page").help("Next page")
                        .disabled(!preview.more || !matchesFilter)
                    Button("Find") { browse(session, page: 0) }.buttonStyle(.trailPrimary)
                        .keyboardShortcut(.return, modifiers: .command)
                }
            }
            if collection != nil || !edits.batch.isEmpty {
                DocumentEditsBar(edits: $edits, operation: $operation, status: $status, editor: session,
                                 collection: aql.active ? nil : collection?.name, selectedKey: documentKey,
                                 production: EngineConnectionLibrary.shared.isProduction(.arango),
                                 reload: { browse(session, page: page) })
                    .padding(.horizontal, 24).padding(.top, 12)
            }
            browser(session).padding(.horizontal, 24).padding(.vertical, 12)
        }
    }

    /// The selected document's _key, for document edits.
    private var documentKey: String? {
        guard let document else { return nil }
        return (try? DocumentEdits.JSON.parse(document.json))?.member("_key")?.stringValue
    }

    /// Document edits are off whenever a collection opens; a staged batch stays for review.
    private func turnOffEdits() {
        edits.enabled = false
        edits.collection = nil
    }

    private func browser(_ session: ArangoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            if let collection {
                if showingPreviousRead {
                    Text("Previous read · Find to apply the edited filter.").font(.trail(12)).foregroundStyle(.secondary)
                }
                HSplitView {
                    VStack(alignment: .leading, spacing: 6) {
                        TrailCaps(collection.edge ? "Edges" : "Documents")
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 6) {
                                ForEach(preview.documents) { item in documentCard(item) }
                            }
                        }
                    }
                    .frame(minWidth: 200, idealWidth: 260)
                    VStack(alignment: .leading, spacing: 8) {
                        if let document, document.from != nil || document.to != nil {
                            VStack(alignment: .leading, spacing: 4) {
                                edgeEndpoint("From", target: document.from, in: session)
                                edgeEndpoint("To", target: document.to, in: session)
                            }
                        }
                        ScrollView {
                            Text(document?.json ?? "Select a document to inspect its JSON.")
                                .font(.trailMono(12.5)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .padding(12)
                        }
                        .trailPanel()
                    }
                    .frame(minWidth: 260)
                }
            } else if let graph {
                TrailCaps("Named graph")
                List {
                    ForEach(graph.edges) { edge in
                        Section("Edge collection") {
                            graphCollections("Edge collection", names: [edge.collection], in: session)
                            graphCollections("From", names: edge.from, in: session)
                            graphCollections("To", names: edge.to, in: session)
                        }
                    }
                    if !graph.orphanCollections.isEmpty {
                        Section("Orphan vertex collections") {
                            graphCollections("Orphan vertex", names: graph.orphanCollections, in: session)
                        }
                    }
                    if graph.edges.isEmpty && graph.orphanCollections.isEmpty {
                        Text("No collections are declared for this graph.").foregroundStyle(.secondary)
                    }
                }
                .scrollContentBackground(.hidden)
                .trailPanel()
            } else {
                TrailEmptyState(text: "Select a collection or a named graph.")
            }
        }
    }

    private func documentCard(_ item: ArangoWorkspace.Document) -> some View {
        let active = item.id == selectedDocument
        return Button { selectedDocument = item.id } label: {
            VStack(alignment: .leading, spacing: 3) {
                Text(item.title).font(.trailMono(11.5)).foregroundStyle(.secondary).lineLimit(1)
                Text(item.json.replacingOccurrences(of: "\n", with: " ")).font(.trail(12.5)).lineLimit(2)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(10)
            .background(RoundedRectangle(cornerRadius: 10).fill(active ? Color.accentColor.opacity(0.10) : Color.clear))
            .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(Color.secondary.opacity(active ? 0.45 : 0.2), lineWidth: 1))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
    }

    private func graphCollections(_ role: String, names: [String], in session: ArangoWorkspace) -> some View {
        ForEach(names, id: \.self) { name in
            let available = collections.contains(where: { $0.name == name })
            LabeledContent(role) {
                Button(name) { selectCollection(name, in: session) }
                    .buttonStyle(.link)
                    .disabled(!available)
                    .help(available ? "Browse collection" : "Collection unavailable on this connection.")
            }
        }
    }

    @ViewBuilder private func edgeEndpoint(_ role: String, target: ArangoWorkspace.EdgeEndpoint?, in session: ArangoWorkspace) -> some View {
        if let target {
            let available = collections.contains { $0.name == target.collection }
            LabeledContent(role) {
                Button(target.identifier) { followEdge(target, in: session) }
                    .buttonStyle(.link).disabled(!available)
                    .help(available ? "Open document" : "Collection unavailable on this connection.")
            }
        }
    }

    private func selectCollection(_ name: String?, in session: ArangoWorkspace) {
        if name != nil { aql.active = false }
        guard operation == nil, name != selectedCollection else { return }
        selectedCollection = name
        turnOffEdits()
        clearPreview()
        guard let chosen = collections.first(where: { $0.id == name }) else { return }
        selectedGraph = nil
        field = ""
        value = ""
        browse(session, collection: chosen, page: 0, field: "", value: "")
    }

    private func followEdge(_ endpoint: ArangoWorkspace.EdgeEndpoint, in session: ArangoWorkspace) {
        guard let target = collections.first(where: { $0.name == endpoint.collection }) else { return }
        let filter = endpoint.filterValue
        work("Opening ArangoDB document…", request: {
            try await session.browse(target, page: 0, field: "_id", value: filter)
        }) { result in
            guard !result.documents.isEmpty else {
                status = "Document \(endpoint.identifier) is unavailable. The edge is still open."
                return
            }
            if selectedCollection != target.name { turnOffEdits() }
            selectedCollection = target.name
            selectedGraph = nil
            field = "_id"
            value = filter
            present(result, page: 0, field: "_id", value: filter)
        }
    }

    private func connectionForm(switching: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            if !switching { Text("Open an ArangoDB database").font(.headline) }
            SecureField("ArangoDB connection URI", text: $endpoint)
            Text("Enter your username and database in the URI. Remote endpoints use HTTPS.").foregroundStyle(.secondary)
            Button(switching ? "Switch connection" : "Connect") { connect(endpoint) }.keyboardShortcut(.defaultAction)
                .disabled(endpoint.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }.disabled(operation != nil)
    }

    private func connect(_ address: String) {
        guard edits.batch.isEmpty else {
            status = "Apply or discard staged changes before switching or reconnecting."
            return
        }
        let source = address.trimmingCharacters(in: .whitespacesAndNewlines)
        work("Opening ArangoDB…", request: {
            let next = try ArangoWorkspace(address: source)
            return (next, try await next.collections())
        }) {
            session = $0.0
            edits = DocumentEdits.Session()
            EngineConnectionLibrary.shared.recordConnected(.arango, address: source)
            endpoint = ""
            editingConnection = false
            graphs = []
            selectedGraph = nil
            showCollections($0.1)
            if aql.text.isEmpty, let starter = $0.1.first(where: { !$0.edge }) {
                aql.text = "FOR doc IN \(starter.name)\n  SORT doc._key\n  LIMIT 20\n  RETURN doc"
            }
            aql.recent = EngineConnectionLibrary.shared.history(.arango, identity: $0.0.identity)
        }
    }

    private func loadCollections(_ session: ArangoWorkspace) {
        work("Refreshing collections…", request: { try await session.collections() }, complete: showCollections)
    }

    private func showCollections(_ data: [ArangoWorkspace.Collection]) {
        collections = data
        selectedCollection = nil
        turnOffEdits()
        clearPreview()
        status = "\(data.count) collections."
    }

    private func loadGraphs(_ session: ArangoWorkspace) {
        work("Reading named graphs…", request: { try await session.graphs() }) {
            graphs = $0
            if graph == nil { selectedGraph = nil }
            status = "\($0.count) named graphs."
        }
    }

    private func browse(_ session: ArangoWorkspace, page target: Int) {
        guard let collection else { return }
        browse(session, collection: collection, page: target, field: field, value: value)
    }

    private func browse(_ session: ArangoWorkspace, collection: ArangoWorkspace.Collection, page target: Int,
                        field key: String, value filter: String) {
        work("Reading documents…", request: {
            try await session.browse(collection, page: target, field: key, value: filter)
        }) {
            present($0, page: target, field: key, value: filter)
        }
    }

    private func present(_ result: ArangoWorkspace.Page, page target: Int, field key: String, value filter: String) {
        page = target
        activeField = key
        activeValue = filter
        preview = result
        selectedDocument = result.documents.first?.id
        status = "\(result.documents.count) documents on this page" + (result.more ? " · More documents available" : "")
    }

    private func clearPreview() {
        activeField = nil
        preview = ArangoWorkspace.Page()
        selectedDocument = nil
        page = 0
    }

    private func copyDocument() {
        guard let document else { return }
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(document.json, forType: .string) { status = "Document copied." }
    }

    private func disconnect() {
        guard edits.batch.isEmpty else {
            status = "Apply or discard staged changes before switching or reconnecting."
            return
        }
        session = nil
        edits = DocumentEdits.Session()
        endpoint = ""
        editingConnection = false
        collections = []
        graphs = []
        selectedCollection = nil
        selectedGraph = nil
        clearPreview()
        aql = AqlState()
        status = "Enter an ArangoDB connection URI."
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        connect(probe.address)
        await operation?.value
        guard let session, collections.contains(where: { $0.name == "routes" && $0.edge }) else {
            throw EngineStartupProbe.Failure("The ArangoDB fixture did not open its routes collection.")
        }
        loadGraphs(session)
        await operation?.value
        guard graphs.count == 1, graphs.first?.name == "registry", graphs.first?.edges.first?.collection == "routes" else {
            throw EngineStartupProbe.Failure("The ArangoDB named graph did not show its edge collection.")
        }
        selectCollection("routes", in: session)
        await operation?.value
        guard preview.documents.count == 2,
              let dangling = preview.documents.first(where: { $0.to?.identifier == "warehouses/missing" }), let missing = dangling.to,
              let edge = preview.documents.first(where: { $0.to?.identifier == "warehouses/western" }), let destination = edge.to else {
            throw EngineStartupProbe.Failure("The ArangoDB edges did not show their endpoints.")
        }
        selectedDocument = dangling.id
        followEdge(missing, in: session)
        await operation?.value
        guard selectedCollection == "routes", selectedDocument == dangling.id, field.isEmpty, preview.documents.count == 2,
              status == "Document warehouses/missing is unavailable. The edge is still open." else {
            throw EngineStartupProbe.Failure("The unavailable ArangoDB endpoint did not retain the open edge.")
        }
        selectedDocument = edge.id
        followEdge(destination, in: session)
        await operation?.value
        guard selectedCollection == "warehouses", field == "_id", value == destination.filterValue,
              preview.documents.map(\.title) == ["western"], selectedDocument == preview.documents.first?.id else {
            throw EngineStartupProbe.Failure("Following the ArangoDB edge did not open its exact destination.")
        }
        selectCollection("shipments", in: session)
        await operation?.value
        guard selectedCollection == "shipments", field.isEmpty, value.isEmpty, preview.more, preview.documents.count == 50 else {
            throw EngineStartupProbe.Failure("The next ArangoDB collection retained the previous edge filter.")
        }
        browse(session, page: 1)
        await operation?.value
        guard page == 1, preview.documents.map(\.title) == ["051", "052", "053"], matchesFilter else {
            throw EngineStartupProbe.Failure("The second ArangoDB page did not show its three fixture documents.")
        }
        field = "state"
        value = "["
        guard showingPreviousRead else { throw EngineStartupProbe.Failure("The edited ArangoDB filter did not mark the previous read.") }
        browse(session, page: 0)
        await operation?.value
        guard page == 1, preview.documents.map(\.title) == ["051", "052", "053"], showingPreviousRead,
              status == "Enter a valid JSON filter value." else {
            throw EngineStartupProbe.Failure("An invalid ArangoDB filter discarded the previous page.")
        }
        value = #""received""#
        browse(session, page: 0)
        await operation?.value
        guard page == 0, matchesFilter, !showingPreviousRead, preview.documents.map(\.title) == ["001"] else {
            throw EngineStartupProbe.Failure("The successful ArangoDB filter did not replace the previous read.")
        }
        value = #""unknown""#
        browse(session, page: 0)
        await operation?.value
        guard preview.documents.isEmpty, !showingPreviousRead else {
            throw EngineStartupProbe.Failure("The ArangoDB filter did not record an empty result.")
        }
        value = #""received""#
        guard showingPreviousRead else { throw EngineStartupProbe.Failure("The empty result lost its previous-read state.") }

        aql.active = true
        aql.text = "FOR s IN shipments FILTER s.state == @state RETURN s._key"
        aql.parameters = #"{"state": "received"}"#
        runAql(session, explain: false)
        await operation?.value
        guard aql.result?.rows.map(\.title) == ["001"], aql.recent.first?.text == aql.text else {
            throw EngineStartupProbe.Failure("The AQL query with a bind parameter did not return its row or record it.")
        }
        aql.text = "FOR s IN shipments REMOVE s IN shipments"
        runAql(session, explain: false)
        await operation?.value
        guard status.hasPrefix("This query changes data."), aql.result?.rows.map(\.title) == ["001"] else {
            throw EngineStartupProbe.Failure("The AQL view did not refuse a query that writes.")
        }
        aql.text = "FOR s IN shipments FILTER s.state == 'received' RETURN s"
        aql.parameters = ""
        runAql(session, explain: true)
        await operation?.value
        guard aql.plan?.steps.contains(where: { $0.fullScan && $0.detail == "shipments" }) == true, aql.result == nil else {
            throw EngineStartupProbe.Failure("The AQL plan did not show the full collection scan.")
        }
        disconnect()
    }

    private func work<T: Sendable>(_ message: String, request: @escaping @Sendable () async throws -> T,
                                   complete: @escaping (T) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            do {
                let answer = try await request()
                try Task.checkCancellation()
                complete(answer)
            } catch {
                status = Task.isCancelled ? "ArangoDB operation stopped." : error.localizedDescription
            }
        }
    }
}
