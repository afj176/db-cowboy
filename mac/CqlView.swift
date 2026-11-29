import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct CqlView: View {
    private enum PageMove { case first, previous, next }
    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?

    @Environment(\.dismiss) private var dismiss
    @State private var address = ""
    @State private var editingConnection = false
    @Binding private var session: CqlWorkspace?
    @Binding private var tables: [CqlWorkspace.Table]
    @Binding private var selection: String?
    @Binding private var query: String
    @Binding private var result: CqlWorkspace.Page
    @Binding private var gridOptions: ResultGridOptions
    @Binding private var activeMode: CqlWorkspace.Mode
    @Binding private var activeSource: String
    @Binding private var page: Int
    @Binding private var pageStart: Data?
    @Binding private var previousStarts: [Data?]
    @Binding private var status: String
    @Binding private var operation: Task<Void, Never>?

    struct WorkspaceState {
        var session: CqlWorkspace?
        var tables: [CqlWorkspace.Table] = []
        var selection: String?
        var query = ""
        var result = CqlWorkspace.Page()
        var gridOptions = ResultGridOptions()
        var activeMode = CqlWorkspace.Mode.rows
        var activeSource = ""
        var page = 0
        var pageStart: Data?
        var previousStarts: [Data?] = []
        var status = "Enter a CQL connection URI, including its keyspace."
        var operation: Task<Void, Never>?
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
        _session = state.session
        _tables = state.tables
        _selection = state.selection
        _query = state.query
        _result = state.result
        _gridOptions = state.gridOptions
        _activeMode = state.activeMode
        _activeSource = state.activeSource
        _page = state.page
        _pageStart = state.pageStart
        _previousStarts = state.previousStarts
        _status = state.status
        _operation = state.operation
    }

    var body: some View {
        Group {
            if let session {
                HSplitView {
                    tableList(session).frame(minWidth: 175, idealWidth: 222, maxWidth: 340).disabled(operation != nil)
                    VStack(alignment: .leading, spacing: 0) {
                        pageHeader
                        DisclosureGroup("Use another URI", isExpanded: $editingConnection) {
                            connectionForm(switching: true).padding(.top, 8)
                        }.padding(.horizontal, 26).padding(.vertical, 6).disabled(operation != nil)
                        workspace(session).disabled(operation != nil)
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
        }.frame(minWidth: 810, minHeight: 560)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
            .onChange(of: selection) { _ in
                if activeMode != .query && !activeSource.isEmpty {
                    resetResults()
                    status = "Choose Browse rows or Columns and keys."
                }
            }
    }

    /// The database or keyspace named at the end of the connection identity.
    private var sessionName: String? {
        guard let identity = session?.identity else { return nil }
        return identity.split(separator: "/").last.map(String.init) ?? identity
    }

    private var pageHeader: some View {
        EnginePageHeader(engine: (session?.engine ?? "Cassandra and ScyllaDB"), path: selection == nil ? [] : [sessionName ?? ""],
                         title: selection ?? sessionName ?? (session?.engine ?? "Cassandra and ScyllaDB"),
                         badge: headerBadge, closeShortcut: operation == nil, close: leave) {
            EngineConnectionMenu(engine: .cql, draft: address, connected: session != nil, busy: operation != nil,
                                 report: { status = $0 }, open: { address = $0; connect() })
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

    private var headerBadge: String? {
        if selection != nil { return "Table" }
        return session == nil ? nil : "Keyspace"
    }

    private var selectedTable: CqlWorkspace.Table? { tables.first { $0.id == selection } }

    private func tableList(_ session: CqlWorkspace) -> some View {
        VStack(alignment: .leading) {
            HStack {
                EngineSectionCaption("Tables")
                Spacer()
                Button { refresh(session) } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless)
                    .accessibilityLabel("Refresh schema")
                    .help("Refresh schema")
            }.padding(.top, 10)
            List(tables, selection: $selection) { table in
                VStack(alignment: .leading) {
                    Text(table.name).fontWeight(table.id == selection ? .semibold : .regular)
                    Text(table.ttl == "0" ? "No default TTL" : "TTL \(table.ttl) s")
                        .font(.caption).foregroundStyle(.secondary)
                    Text("GC grace \(table.graceSeconds) s").font(.caption).foregroundStyle(.secondary)
                }.tag(table.id)
            }.scrollContentBackground(.hidden)
            Button("Disconnect") {
                self.session = nil
                address = ""
                editingConnection = false
                tables = []
                selection = nil
                query = ""
                resetResults()
                status = "Enter a CQL connection URI, including its keyspace."
            }
        }.padding(14).engineSidebar()
    }

    private func workspace(_ session: CqlWorkspace) -> some View {
        HStack(spacing: 0) {
            queryPane(session).padding(.horizontal, 26).padding(.vertical, 8)
            if let table = selectedTable {
                EngineInspector("Table inspector", title: table.name, facts: [
                    EngineFact("Default TTL", table.ttl == "0" ? "None" : "\(table.ttl) s"),
                    EngineFact("GC grace", "\(table.graceSeconds) s"),
                    EngineFact("Rows in this read", result.rows.rows.count.formatted())
                ], writeActions: ["Insert row", "Update row", "Delete row"])
            }
        }
    }

    private func queryPane(_ session: CqlWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Button("Browse rows") { fetch(session, .rows) }.disabled(selection == nil)
                Button("Columns and keys") { fetch(session, .columns) }.disabled(selection == nil)
                Button("Indexes") { fetch(session, .indexes) }.disabled(selection == nil)
                Spacer()
            }.buttonStyle(.surveyTool)
            EngineSectionCaption("CQL query").padding(.top, 6)
            TextEditor(text: $query).font(.system(.body, design: .monospaced)).frame(height: 90)
                .overlay(RoundedRectangle(cornerRadius: 3).strokeBorder(.secondary.opacity(0.3)))
                .accessibilityLabel("Read-only CQL query")
            HStack {
                Button("Run SELECT") { fetch(session, .query) }.buttonStyle(.surveyTool)
                    .keyboardShortcut(.return, modifiers: .command)
                    .disabled(query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                Button("Previous page") { fetch(session, activeMode, move: .previous) }
                    .disabled(!canGoPrevious)
                Button("Next page") { fetch(session, activeMode, move: .next) }
                    .disabled(!canGoNext)
                Spacer()
                Button("Copy CSV") {
                    NSPasteboard.general.clearContents()
                    if NSPasteboard.general.setString(gridOptions.projected(result.rows).csv, forType: .string) { status = "Results copied as CSV." }
                }.disabled(result.rows.columns.isEmpty)
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.disabled(result.rows.columns.isEmpty)
            }
            if !activeSource.isEmpty {
                Text(resultTitle)
                    .font(.headline).lineLimit(1)
            }
            SqlResultTable(output: result.rows, options: $gridOptions)
        }
    }

    private func connectionForm(switching: Bool) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            if !switching { Text("Open a CQL keyspace").font(.headline) }
            SecureField("CQL connection URI", text: $address)
            Text("Use cassandra:// or scylla://. Remote endpoints require verified TLS.").foregroundStyle(.secondary)
            Button(switching ? "Switch connection" : "Connect", action: connect).keyboardShortcut(.defaultAction)
                .disabled(address.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }
    }

    private func connect() {
        let source = address
        work("Discovering tables…") {
            let workspace = try CqlWorkspace(source)
            return (workspace, try workspace.discover())
        } show: { opened in
            session = opened.0
            EngineConnectionLibrary.shared.recordConnected(.cql, address: source)
            address = ""
            editingConnection = false
            query = ""
            selection = nil
            showCatalogue(opened.1)
        }
    }
    private func resetResults() {
        activeSource = ""
        result = CqlWorkspace.Page()
        page = 0
        pageStart = nil
        previousStarts.removeAll()
    }
    private func showCatalogue(_ catalogue: CqlWorkspace.Catalogue) {
        resetResults()
        tables = catalogue.tables
        if !tables.contains(where: { $0.id == selection }) { selection = tables.first?.id }
        status = ["\(tables.count) tables", catalogue.cluster, catalogue.version].filter { !$0.isEmpty }.joined(separator: " · ")
    }
    private func refresh(_ session: CqlWorkspace) {
        work("Refreshing CQL schema…", run: { try session.discover() }, show: showCatalogue)
    }
    private func export(as type: UTType) {
        let visible = gridOptions.projected(result.rows)
        let panel = NSSavePanel()
        panel.allowedContentTypes = [type]
        panel.nameFieldStringValue = "cql-results"
        guard panel.runModal() == .OK, let destination = panel.url else { return }
        do {
            let data = type == .json ? try visible.json() : Data(visible.csv.utf8)
            try data.write(to: destination, options: .atomic)
            status = "Results exported."
        } catch { status = error.localizedDescription }
    }

    private var sameResultSource: Bool {
        activeSource == (activeMode == .query ? query : selection)
    }

    private var canGoPrevious: Bool { !previousStarts.isEmpty && sameResultSource }
    private var canGoNext: Bool { result.next != nil && sameResultSource }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        address = probe.address
        connect()
        await operation?.value
        guard let session, tables.map(\.name) == ["shipments", "warehouses"] else {
            throw EngineStartupProbe.Failure("The fixture keyspace did not load its tables.")
        }
        let statement = "SELECT sequence FROM shipments WHERE depot = 'western'"
        func requirePage(_ number: Int, first: String, count: Int) throws {
            guard page == number, result.rows.rows.count == count,
                  result.rows.rows.first?.first == first, activeSource == statement else {
                throw EngineStartupProbe.Failure("CQL page \(number) did not retain the expected query and rows.")
            }
        }

        query = statement
        fetch(session, .query)
        await operation?.value
        try requirePage(1, first: "1", count: 100)
        guard !canGoPrevious, canGoNext else {
            throw EngineStartupProbe.Failure("The first CQL page exposed incorrect paging controls.")
        }
        fetch(session, .query, move: .next)
        await operation?.value
        try requirePage(2, first: "101", count: 5)
        guard canGoPrevious, !canGoNext else {
            throw EngineStartupProbe.Failure("The last CQL page exposed incorrect paging controls.")
        }

        query = "SELECT unknown_column FROM shipments"
        guard !canGoPrevious, !canGoNext else {
            throw EngineStartupProbe.Failure("Paging stayed enabled after editing the CQL query.")
        }
        fetch(session, .query)
        await operation?.value
        try requirePage(2, first: "101", count: 5)
        guard status.contains("unknown_column") else {
            throw EngineStartupProbe.Failure("A failed CQL read did not report the unknown column.")
        }

        query = statement
        fetch(session, .query, move: .previous)
        guard let pending = operation else {
            throw EngineStartupProbe.Failure("The previous CQL page could not be requested.")
        }
        pending.cancel()
        await pending.value
        try requirePage(2, first: "101", count: 5)
        guard status == "CQL request cancelled." else {
            throw EngineStartupProbe.Failure("A cancelled CQL read did not report its outcome.")
        }
        fetch(session, .query, move: .previous)
        await operation?.value
        try requirePage(1, first: "1", count: 100)
        fetch(session, .query, move: .next)
        await operation?.value
        try requirePage(2, first: "101", count: 5)

        selection = "shipments"
        fetch(session, .indexes)
        await operation?.value
        guard resultTitle == "shipments · Indexes", page == 1, !canGoPrevious, !canGoNext,
              result.rows.rows.count == 1, let index = result.rows.rows.first, index.count == 3,
              index[0] == "shipment_note_idx", index[2].contains("target: note") else {
            throw EngineStartupProbe.Failure("The CQL index inspector did not replace the query with index metadata.")
        }
    }

    private var resultTitle: String {
        switch activeMode {
        case .query: "CQL results"
        case .columns: "\(activeSource) · Columns and keys"
        case .indexes: "\(activeSource) · Indexes"
        case .rows: activeSource
        }
    }

    private func fetch(_ session: CqlWorkspace, _ mode: CqlWorkspace.Mode, move: PageMove = .first) {
        guard let source = mode == .query ? query : selection else { return }
        let token: Data?
        switch move {
        case .first:
            token = nil
        case .previous:
            guard mode == activeMode, sameResultSource, let previous = previousStarts.last else { return }
            token = previous
        case .next:
            guard mode == activeMode, sameResultSource, let next = result.next else { return }
            token = next
        }
        work("Reading CQL…") {
            try session.read(mode, source: source, token: token)
        } show: { response in
            switch move {
            case .first:
                previousStarts.removeAll()
                page = 1
            case .previous:
                previousStarts.removeLast()
                page -= 1
            case .next:
                if previousStarts.count == 100 { previousStarts.removeFirst() }
                previousStarts.append(pageStart)
                page += 1
            }
            pageStart = token
            activeMode = mode
            activeSource = source
            result = response
            let units = mode == .columns ? "columns" : mode == .indexes ? "indexes" : "rows"
            status = mode == .indexes && page == 1 && response.rows.rows.isEmpty && response.next == nil
                ? "No secondary indexes are visible for this table."
                : "Page \(page) · \(result.rows.rows.count) \(units)"
        }
    }

    private func work<T: Sendable>(_ message: String, run: @escaping @Sendable () throws -> T, show: @escaping (T) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            let worker = Task.detached(priority: .userInitiated, operation: run)
            do {
                let result = try await withTaskCancellationHandler { try await worker.value } onCancel: { worker.cancel() }
                try Task.checkCancellation()
                show(result)
            } catch {
                status = Task.isCancelled || error is CancellationError ? "CQL request cancelled." : error.localizedDescription
            }
        }
    }
}
