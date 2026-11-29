import AppKit
import SwiftUI

struct ArangoView: View {
    @Environment(\.dismiss) private var dismiss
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
    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?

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
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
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
    }

    var body: some View {
        Group {
            if let session {
                HSplitView {
                    explorer(session).frame(minWidth: 180, idealWidth: 222, maxWidth: 340).disabled(operation != nil)
                    VStack(alignment: .leading, spacing: 0) {
                        pageHeader
                        DisclosureGroup("Use another URI", isExpanded: $editingConnection) {
                            connectionForm(switching: true).padding(.top, 8)
                        }.padding(.horizontal, 26).padding(.vertical, 6).disabled(operation != nil)
                        inspector(session).disabled(operation != nil)
                        statusLine
                    }.frame(minWidth: 600)
                }
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    pageHeader
                    VStack(spacing: 18) {
                        RowdyArt(pose: "03-connect", size: 96)
                        connectionForm(switching: false).frame(maxWidth: 480).disabled(operation != nil)
                    }.padding(24).frame(maxWidth: .infinity, maxHeight: .infinity)
                    statusLine
                }
            }
        }.frame(minWidth: 810, minHeight: 600)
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

    private var pageHeader: some View {
        EnginePageHeader(engine: "ArangoDB", path: (selectedCollection ?? selectedGraph) == nil ? [] : [sessionName ?? ""],
                         title: (selectedCollection ?? selectedGraph) ?? sessionName ?? "ArangoDB",
                         badge: headerBadge, closeShortcut: operation == nil, close: leave) {
            EngineConnectionMenu(engine: .arango, draft: endpoint, connected: session != nil, busy: operation != nil,
                                 report: { status = $0 }, open: { connect($0) })
            Label("Read-only", systemImage: "lock").font(.callout.weight(.semibold))
        }
    }

    private var statusLine: some View {
        HStack {
            if operation != nil { ProgressView().controlSize(.small) }
            Text(status).textSelection(.enabled)
            Spacer()
            if operation != nil {
                Button("Cancel") { operation?.cancel() }.keyboardShortcut(.cancelAction)
            }
        }.engineNote()
    }

    private func leave() {
        operation?.cancel()
        if let close { close() } else { dismiss() }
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
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                EngineSectionCaption("Collections")
                Spacer()
                Button { loadCollections(session) } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless).help("Refresh collections").accessibilityLabel("Refresh collections")
            }.padding(.top, 10)
            List(collections, selection: Binding(get: { selectedCollection }, set: { selectCollection($0, in: session) })) { item in
                Label(item.name, systemImage: item.edge ? "point.topleft.down.curvedto.point.bottomright.up" : "doc")
                    .tag(item.id).help(item.edge ? "Edge collection" : "Document collection")
            }.scrollContentBackground(.hidden)
            HStack {
                EngineSectionCaption("Graphs")
                Spacer()
                Button("Load graphs") { loadGraphs(session) }.controlSize(.small)
            }
            List(graphs, selection: $selectedGraph) { graph in Text(graph.name).tag(graph.id) }
                .scrollContentBackground(.hidden)
            Button("Disconnect", action: disconnect)
        }.padding(14).engineSidebar()
            .onChange(of: selectedGraph) { selected in
                if selected != nil { selectCollection(nil, in: session) }
            }
    }

    private func inspector(_ session: ArangoWorkspace) -> some View {
        HStack(spacing: 0) {
            browser(session).padding(.horizontal, 26).padding(.vertical, 8)
            if let collection {
                EngineInspector("Document inspector", title: document?.title ?? collection.name, facts: [
                    EngineFact("Kind", collection.edge ? "Edge collection" : "Document collection"),
                    EngineFact("Documents on this page", preview.documents.count.formatted()),
                    EngineFact("Page", (page + 1).formatted() + (preview.more ? " · more available" : ""))
                ], writeActions: ["Insert document", "Edit document", "Delete document"])
            } else if let graph {
                EngineInspector("Graph inspector", title: graph.name, facts: [
                    EngineFact("Edge definitions", graph.edges.count.formatted()),
                    EngineFact("Orphan collections", graph.orphanCollections.count.formatted())
                ], writeActions: ["Edit graph", "Delete graph"])
            }
        }
    }

    private func browser(_ session: ArangoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            if let collection {
                EngineSectionCaption(collection.edge ? "Edges" : "Documents")
                HStack {
                    TextField("Filter field", text: $field, prompt: Text("state"))
                    TextField("JSON value", text: $value, prompt: Text("\"received\""))
                    Button("Browse") { browse(session, page: 0) }.buttonStyle(.surveyTool)
                        .keyboardShortcut(.return, modifiers: .command)
                }
                HStack {
                    Text("Page \(page + 1)").foregroundStyle(.secondary)
                    Button("Previous page") { browse(session, page: page - 1) }
                        .disabled(page == 0 || !matchesFilter)
                    Button("Next page") { browse(session, page: page + 1) }
                        .disabled(!preview.more || !matchesFilter)
                    Spacer()
                    Button("Copy JSON", action: copyDocument).disabled(document == nil)
                }
                if showingPreviousRead {
                    Text("Previous read · Browse to apply the edited filter.").font(.caption).foregroundStyle(.secondary)
                }
                List(preview.documents, selection: $selectedDocument) { item in Text(item.title).lineLimit(1).tag(item.id) }
                if let document, document.from != nil || document.to != nil {
                    VStack(alignment: .leading, spacing: 4) {
                        edgeEndpoint("From", target: document.from, in: session)
                        edgeEndpoint("To", target: document.to, in: session)
                    }
                }
                Divider()
                ScrollView {
                    Text(document?.json ?? "Select a document to inspect its JSON.")
                        .font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }.frame(maxHeight: 225)
            } else if let graph {
                EngineSectionCaption("Named graph")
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
            } else {
                VStack(spacing: 10) {
                    RowdyArt(pose: "04-find-object", size: 72)
                    Text("Select a collection or a named graph.").foregroundStyle(.secondary)
                }.frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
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
        guard operation == nil, name != selectedCollection else { return }
        selectedCollection = name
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
        let source = address.trimmingCharacters(in: .whitespacesAndNewlines)
        work("Opening ArangoDB…", request: {
            let next = try ArangoWorkspace(address: source)
            return (next, try await next.collections())
        }) {
            session = $0.0
            EngineConnectionLibrary.shared.recordConnected(.arango, address: source)
            endpoint = ""
            editingConnection = false
            graphs = []
            selectedGraph = nil
            showCollections($0.1)
        }
    }

    private func loadCollections(_ session: ArangoWorkspace) {
        work("Refreshing collections…", request: { try await session.collections() }, complete: showCollections)
    }

    private func showCollections(_ data: [ArangoWorkspace.Collection]) {
        collections = data
        selectedCollection = nil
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
        session = nil
        endpoint = ""
        editingConnection = false
        collections = []
        graphs = []
        selectedCollection = nil
        selectedGraph = nil
        clearPreview()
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
