import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct CqlView: View {
    private enum PageMove { case first, previous, next }
    private let startup: EngineStartupProbe?

    @State private var address = ""
    @State private var objectSearch = ""
    @State private var editingConnection = false
    /// The last data model shown, so a click on the partition can put a one-partition query in the editor.
    @State private var modelShown: CqlModel.Model?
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
    /// Staged row edits (README, Cassandra and ScyllaDB row edits): the toggle and batch, and the open table's columns and key.
    @Binding private var edits: EngineChanges.Session
    @Binding private var editTable: EngineChanges.Table?
    @State private var selectedRows: Set<Int> = []
    @State private var editorRequest: EngineRowEditorRequest?
    @State private var reviewing = false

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
        var edits = EngineChanges.Session()
        var editTable: EngineChanges.Table?
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil) {
        self.startup = startup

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
        _edits = state.edits
        _editTable = state.editTable
    }

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    workspace(session).disabled(operation != nil)
                } else {
                    EngineConnectPane(engine: .cql) { connectionForm(switching: false) }
                }
            }
            if let session, let table = selectedTable { inspector(table, session: session) }
        }
        .frame(minWidth: 810, minHeight: 560)
            .sheet(item: $editorRequest) { request in
                EngineRowEditor(request: request, engine: productName, note: CqlEdits.valueNote, omitsOptional: true, stage: stageEdit)
            }
            .sheet(isPresented: $reviewing) { reviewSheet }
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
            .onChange(of: selection) { _ in
                // Row edits are off whenever a table opens; a batch staged on another table stays for review.
                edits.enabled = false
                editTable = nil
                selectedRows = []
                if activeMode != .query && !activeSource.isEmpty {
                    resetResults()
                    status = "Choose Rows or Structure."
                }
            }
    }

    /// The database or keyspace named at the end of the connection identity.
    private var sessionName: String? {
        guard let identity = session?.identity else { return nil }
        return identity.split(separator: "/").last.map(String.init) ?? identity
    }

    private var productName: String { session?.engine ?? "Cassandra and ScyllaDB" }

    private var sidebar: some View {
        EngineSidebar(engine: .cql, connected: session != nil, fallback: sessionName ?? productName,
                      detail: session.map { "\(productName) · \($0.identity)" } ?? "", busy: operation != nil, draft: address,
                      switching: $editingConnection, switchForm: AnyView(connectionForm(switching: true)),
                      report: { status = $0 }, open: { address = $0; connect() }, disconnect: disconnect) {
            if let session { tableList(session).disabled(operation != nil) }
        }
    }

    private var tabs: [TrailTab] {
        if let selection {
            return [TrailTab(id: "table", title: selection, systemImage: "tablecells", active: true, select: {},
                             close: { self.selection = nil })]
        }
        if session != nil {
            return [TrailTab(id: "keyspace", title: sessionName ?? productName, systemImage: "cylinder", active: true, select: {})]
        }
        return [TrailTab(id: "connect", title: "Connect", systemImage: "bolt.horizontal", active: true, select: {})]
    }

    private var headerBadge: String? {
        if selection != nil { return "Table" }
        return session == nil ? nil : "Keyspace"
    }

    private var selectedTable: CqlWorkspace.Table? { tables.first { $0.id == selection } }

    private func disconnect() {
        session = nil
        edits.reset()
        editTable = nil
        address = ""
        editingConnection = false
        tables = []
        selection = nil
        query = ""
        resetResults()
        status = "Enter a CQL connection URI, including its keyspace."
    }

    private func tableList(_ session: CqlWorkspace) -> some View {
        let visible = tables.filter { objectSearch.isEmpty || $0.name.localizedCaseInsensitiveContains(objectSearch) }
        return VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .bottom, spacing: 4) {
                TrailFindField(label: "Find", prompt: "Tables…", text: $objectSearch)
                Button { refresh(session) } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless)
                    .accessibilityLabel("Refresh schema")
                    .help("Refresh schema")
                    .padding(.bottom, 14).padding(.trailing, 10)
            }
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 1) {
                    TrailGroupHeader(title: "\(sessionName ?? "Keyspace") · Tables", count: visible.count, first: true)
                    ForEach(visible) { table in
                        TrailSidebarRow(title: table.name, detail: table.ttl == "0" ? nil : "TTL \(table.ttl) s",
                                        selected: table.id == selection) { selection = table.id }
                            .help("\(table.ttl == "0" ? "No default TTL" : "TTL \(table.ttl) s") · GC grace \(table.graceSeconds) s")
                    }
                }
                .padding(8)
            }
        }
    }

    private func inspector(_ table: CqlWorkspace.Table, session: CqlWorkspace) -> some View {
        EngineInspector(engine: .cql, "Table", title: table.name, facts: [
            EngineFact("Default TTL", table.ttl == "0" ? "None" : "\(table.ttl) s"),
            EngineFact("GC grace", "\(table.graceSeconds) s"),
            EngineFact("Rows in this read", result.rows.rows.count.formatted())
        ]) {
            // Write time and TTL (README, Cassandra cells): a row of this page read again by its primary key.
            if let source = resultTable, !result.rows.rows.isEmpty {
                CqlCellTimesButton(session: session, table: source, rows: result.rows)
            }
        }
    }

    /// The table the current rows came from: the browsed table, or the one a SELECT on this keyspace reads.
    private var resultTable: String? {
        guard !activeSource.isEmpty, let session else { return nil }
        if activeMode == .rows { return activeSource }
        guard activeMode == .query else { return nil }
        let target = CqlModel.target(activeSource)
        guard !target.table.isEmpty, target.keyspace.isEmpty || target.keyspace == session.keyspaceName else { return nil }
        return target.table
    }

    /// The read consistency for rows, queries, traces and write times (README, Cassandra consistency).
    private var readConsistency: Binding<String> {
        Binding(get: { session?.readConsistency ?? "LOCAL_ONE" }, set: { level in
            session?.readConsistency = level
            status = "Reads at \(level). \(CqlCells.explain(level))" + (level == "LOCAL_ONE" ? "" : " Vector searches stay at LOCAL_ONE.")
        })
    }

    /// The table view of the current result; nil for a CQL query or before the first read.
    private var currentMode: CqlWorkspace.Mode? {
        activeSource.isEmpty || activeMode == .query ? nil : activeMode
    }

    private func workspace(_ session: CqlWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: selection == nil ? productName : (sessionName ?? productName),
                              title: selection ?? sessionName ?? productName, type: headerBadge,
                              meta: activeSource.isEmpty ? nil : "\(result.rows.rows.count) rows · page \(page + 1)") {
                EngineServerButton(title: "Cassandra and ScyllaDB", load: { [session] in try await Task.detached { try session.serverStatus() }.value })
                SearchButton(title: "Show this keyspace's indexes and vector columns, and find the nearest rows", subtitle: "Indexes and vector columns",
                             help: "Secondary and storage-attached indexes, vector columns, and nearest neighbours with ANN OF on Cassandra 5",
                             pickerLabel: "Vector column", prompt: "[0.1, 0.2, 0.3]",
                             load: { [session] target, text in try await Task.detached { try session.search(target: target, text: text) }.value })
                // The cluster card, hot spots and node health (README, Cassandra cluster), and the keyspace's types, views
                // and functions (README, Cassandra schema).
                InsightButton(label: "Cluster", systemImage: "circle.grid.3x3",
                              help: "Each node's data center, rack, release, tokens and schema version, and on ScyllaDB 6 each table's tablets by node",
                              title: "Show every node, whether they agree on the schema, and where tablets live", subtitle: "Nodes, schema agreement and tablets",
                              load: { [session] in CqlCluster.report(try await Task.detached { try session.topology() }.value) })
                InsightButton(label: "Hot spots", systemImage: "flame",
                              help: "ScyllaDB's system.large_partitions, large_rows and large_cells for this keyspace",
                              title: "Show the large partitions, rows and cells ScyllaDB has recorded", subtitle: "\(session.keyspaceName) · large partitions, rows and cells",
                              load: { [session] in CqlCluster.hotSpots(try await Task.detached { try session.hotSpots() }.value) })
                InsightButton(label: "Node health", systemImage: "heart.text.square",
                              help: "Pending and blocked work, cache hit rates, running compactions and connected clients from the node's virtual tables",
                              title: "Show this node's thread pools, caches, compactions and clients", subtitle: "Thread pools, caches, compactions and clients",
                              load: { [session] in CqlCluster.nodeHealth(try await Task.detached { try session.health() }.value) })
                InsightButton(label: "Types and views", systemImage: "square.stack",
                              help: "User-defined types, materialized views with their base tables, functions and aggregates, and the server's DESCRIBE KEYSPACE",
                              title: "Show this keyspace's types, materialized views, functions and DESCRIBE output",
                              subtitle: "\(session.keyspaceName) · types, views, functions and DESCRIBE",
                              load: { [session] in CqlSchema.objectsReport(try await Task.detached { try session.objects() }.value) })
                if let table = tables.first(where: { $0.name == selection }) {
                    InsightButton(label: "Table options", systemImage: "slider.horizontal.3",
                                  help: "Every option the server stores for the table, each with what it does",
                                  title: "Show this table's compaction, compression, caching and other options",
                                  subtitle: "\(table.name) · compaction, compression, caching and more",
                                  load: { [session] in CqlSchema.optionsReport(try await Task.detached { try session.options(table.name) }.value) })
                    InsightButton(label: "Data model", systemImage: "square.stack.3d.down.right",
                                  help: "The partition key, the clustering order, and the queries this table can answer",
                                  title: "Show how this table's rows are partitioned and sorted",
                                  subtitle: "\(table.name) · how its rows are partitioned and sorted",
                                  load: { [session] in
                                      let model = try await Task.detached { try session.model(table.name) }.value
                                      await MainActor.run { modelShown = model }
                                      return CqlModel.report(model, defaultTtl: Int(table.ttl) ?? 0, graceSeconds: Int(table.graceSeconds) ?? 0)
                                  },
                                  picked: { key in
                                      guard key == "query", let model = modelShown, model.table == table.name else { return false }
                                      query = CqlModel.partitionQuery(model)
                                      status = "A one-partition query is in the editor. Replace each ? with a value and run it."
                                      return true
                                  })
                }
                if !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    InsightButton(label: "Trace", systemImage: "point.topleft.down.to.point.bottomright.curvepath",
                                  help: "Runs the query once with tracing on and draws every step the coordinator and replicas recorded",
                                  title: "Run the query with tracing and show each step on a timeline", subtitle: "How the query travelled",
                                  load: { [session, query] in CqlTrace.report(try await Task.detached { try session.trace(query) }.value) })
                }
                EngineReadOnlyPill(engine: .cql, rowEdits: edits.enabled, editingNote: CqlEdits.editingNote)
            }
            TrailViewBar {
                if selection != nil {
                    TrailSegmented("Table view", selection: Binding(get: { currentMode }, set: { mode in
                        if let mode { fetch(session, mode) }
                    }), segments: [
                        TrailSegment("Rows", Optional(CqlWorkspace.Mode.rows)),
                        TrailSegment("Structure", Optional(CqlWorkspace.Mode.columns)),
                        TrailSegment("Indexes", Optional(CqlWorkspace.Mode.indexes))
                    ])
                }
            } tools: {
                Button { fetch(session, activeMode, move: .previous) } label: { Image(systemName: "chevron.left") }
                    .accessibilityLabel("Previous page").help("Previous page").disabled(!canGoPrevious)
                Button { fetch(session, activeMode, move: .next) } label: { Image(systemName: "chevron.right") }
                    .accessibilityLabel("Next page").help("Next page").disabled(!canGoNext)
                EngineChartButton(result: gridOptions.projected(result.rows))
                Button("Copy CSV") {
                    NSPasteboard.general.clearContents()
                    if NSPasteboard.general.setString(gridOptions.projected(result.rows).csv, forType: .string) { status = "Results copied as CSV." }
                }.disabled(result.rows.columns.isEmpty)
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.trailMenu().disabled(result.rows.columns.isEmpty)
            }
            VStack(alignment: .leading, spacing: 10) {
                VStack(alignment: .leading, spacing: 6) {
                    HStack {
                        TrailCaps("CQL query")
                        Spacer()
                        Picker("Read consistency", selection: readConsistency) {
                            ForEach(CqlCells.levels, id: \.name) { level in Text(level.name).tag(level.name) }
                        }
                        .labelsHidden()
                        .fixedSize()
                        .help("Read consistency: \(CqlCells.explain(session.readConsistency)) \(CqlCells.vectorNote)")
                        .accessibilityLabel("Read consistency")
                        Button("Run SELECT") { fetch(session, .query) }.buttonStyle(.trailPrimary)
                            .keyboardShortcut(.return, modifiers: .command)
                            .disabled(query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    }
                    EngineQueryBox(engine: .cql, identity: session.identity, language: .cql, text: $query,
                                   editable: operation == nil, report: { status = $0 },
                                   catalog: tables.map { .init(label: $0.name, insertion: $0.name, kind: "Table") })
                }
                if !activeSource.isEmpty { TrailCaps(resultTitle) }
                if selection != nil && (currentMode == .rows || !edits.isEmpty) { editsBar(session) }
                SqlResultTable(output: result.rows, options: $gridOptions, selection: $selectedRows)
                    .padding(8)
                    .trailPanel()
            }
            .padding(.horizontal, 24)
            .padding(.vertical, 12)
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
            edits.reset()
            editTable = nil
            EngineConnectionLibrary.shared.recordConnected(.cql, address: source)
            address = ""
            editingConnection = false
            query = ""
            selection = nil
            showCatalogue(opened.1)
        }
    }
    private func resetResults() {
        selectedRows = []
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

        // Row edits: off on the open table, on and off again without staging anything (README, Cassandra row edits).
        fetch(session, .rows)
        await operation?.value
        guard showingTableRows, !edits.enabled, !canInsertRow, !result.rows.rows.isEmpty, result.rows.rowKeys.count == result.rows.rows.count else {
            throw EngineStartupProbe.Failure("The CQL table opened with row edits on, or without its row keys.")
        }
        setRowEdits(true, session: session)
        await operation?.value
        guard edits.enabled, canInsertRow, status.hasPrefix("Row edits on for shipments") else {
            throw EngineStartupProbe.Failure("Turning on CQL row edits did not read the table's columns and key.")
        }
        setRowEdits(false, session: session)
        guard !edits.enabled, !canInsertRow, edits.isEmpty else {
            throw EngineStartupProbe.Failure("CQL row edits did not turn off.")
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
        let started = Date()
        let known = Set(tables.map(\.name))
        work("Reading CQL…") {
            if mode == .query, move == .first {
                // Check the WHERE clause against the table's keys first, and explain what the server would refuse.
                let target = CqlModel.target(source)
                if !target.table.isEmpty, target.keyspace.isEmpty || target.keyspace == session.keyspaceName, known.contains(target.table) {
                    let problem = CqlModel.check(try session.model(target.table), source)
                    if !problem.isEmpty { throw CqlWorkspace.Failure(problem + " Add ALLOW FILTERING to run it anyway.") }
                }
            }
            return try session.read(mode, source: source, token: token)
        } show: { response in
            if mode == .query, move == .first {
                _ = EngineConnectionLibrary.shared.record(.cql, identity: session.identity, text: source, parameters: "",
                                                          rows: response.rows.rows.count,
                                                          milliseconds: Int64(Date().timeIntervalSince(started) * 1000))
            }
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

    /// always: show runs even when the operation was cancelled (an apply says what it wrote before it stopped).
    private func work<T: Sendable>(_ message: String, run: @escaping @Sendable () throws -> T, always: Bool = false, show: @escaping (T) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            let worker = Task.detached(priority: .userInitiated, operation: run)
            do {
                let result = try await withTaskCancellationHandler { try await worker.value } onCancel: { worker.cancel() }
                if !always { try Task.checkCancellation() }
                show(result)
            } catch {
                status = Task.isCancelled || error is CancellationError ? "CQL request cancelled." : error.localizedDescription
            }
        }
    }
}

// MARK: Row edits (README, Cassandra and ScyllaDB row edits)

extension CqlView {
    /// The open table's columns and key, once read for row edits.
    private var currentEditTable: EngineChanges.Table? {
        guard let editTable, editTable.name == selection else { return nil }
        return editTable
    }

    /// The grid shows the open table's rows (not a query, its structure or its indexes).
    private var showingTableRows: Bool { activeMode == .rows && !activeSource.isEmpty && activeSource == selection }
    private var pageHasKeys: Bool { showingTableRows && !result.rows.rows.isEmpty && result.rows.rowKeys.count == result.rows.rows.count }
    private var canInsertRow: Bool { edits.enabled && showingTableRows && currentEditTable?.canInsert == true }
    private var canEditRow: Bool { edits.enabled && currentEditTable?.canChangeRows == true && pageHasKeys && selectedRows.count == 1 }
    private var canDeleteRows: Bool { edits.enabled && currentEditTable?.canChangeRows == true && pageHasKeys && !selectedRows.isEmpty }

    /// Why a staging button is off, in plain words.
    private var editNote: String? {
        guard edits.enabled else { return showingTableRows ? "Turn on Enable row edits to stage inserts, edits and deletes." : nil }
        guard showingTableRows else { return "Open the table's rows to stage more changes." }
        guard let table = currentEditTable else { return "Reading the table's columns and key…" }
        if let reason = table.readOnly { return reason }
        if let reason = table.keyNote { return reason }
        if !result.rows.rows.isEmpty && !pageHasKeys { return "This page was read without row keys. Reload it to edit or delete rows." }
        if selectedRows.isEmpty { return "Select a row to edit it, or rows to delete them. \(table.keyLabel) finds each row." }
        if selectedRows.count > 1 { return "Select one row to edit it." }
        return nil
    }

    private func editsBar(_ session: CqlWorkspace) -> some View {
        EngineChangesBar(enabled: Binding(get: { edits.enabled }, set: { setRowEdits($0, session: session) }),
                         summary: edits.summary, note: editNote, pending: edits.changes.count,
                         canInsert: canInsertRow, canEdit: canEditRow, canDelete: canDeleteRows, busy: operation != nil,
                         insert: beginInsert, edit: { beginEdit(session) }, delete: { beginDelete(session) },
                         discard: {
                             edits.discard()
                             status = "Changes discarded"
                         },
                         review: { reviewing = true })
    }

    private func setRowEdits(_ on: Bool, session: CqlWorkspace) {
        edits.enabled = on
        guard on, let name = selection else { return }
        if let table = currentEditTable {
            status = EngineChanges.enabledStatus(table)
            return
        }
        work("Reading the table's columns and key…", run: { try session.editTable(name) }) { table in
            editTable = table
            status = EngineChanges.enabledStatus(table)
        }
    }

    private func beginInsert() {
        guard canInsertRow, let table = currentEditTable else { return }
        editorRequest = EngineRowEditorRequest(table: table, kind: .insert)
    }

    private func beginEdit(_ session: CqlWorkspace) {
        guard canEditRow, let table = currentEditTable, let row = selectedRows.first, result.rows.rowKeys.indices.contains(row) else { return }
        let key = result.rows.rowKeys[row]
        work("Reading the row…", run: { try session.originalRow(table, key: key) }) { found in
            if edits.isPending(table: table.name, key: found.key) {
                status = "This row already has a pending change."
                return
            }
            editorRequest = EngineRowEditorRequest(table: table, kind: .update, original: found.fields, key: found.key)
            status = "Review the column values before staging."
        }
    }

    private func beginDelete(_ session: CqlWorkspace) {
        guard canDeleteRows, let table = currentEditTable else { return }
        let keys = selectedRows.sorted().filter { result.rows.rowKeys.indices.contains($0) }.map { result.rows.rowKeys[$0] }
        work("Reading the rows…", run: { try keys.map { try session.originalRow(table, key: $0) } }) { rows in
            var staged = 0, skipped = 0
            var problem: String?
            for row in rows {
                if edits.isPending(table: table.name, key: row.key) {
                    skipped += 1
                    continue
                }
                do {
                    try edits.stage(EngineChanges.Change(table: table.name, kind: .delete, original: row.fields, key: row.key), in: table)
                    staged += 1
                } catch {
                    problem = error.localizedDescription
                    break
                }
            }
            selectedRows = []
            let skippedNote = skipped == 0 ? "" : " · \(skipped) already had pending changes"
            status = problem ?? ((staged == 1 ? "One deletion staged for review" : "\(staged) deletions staged for review") + skippedNote)
        }
    }

    private func stageEdit(_ change: EngineChanges.Change) -> String? {
        guard let table = currentEditTable, table.name == change.table else { return "The table changed. Close this and open it again." }
        if let session, let problem = session.checkChange(change, table: table) { return problem }
        do { try edits.stage(change, in: table) } catch { return error.localizedDescription }
        status = "Changes staged locally · review and apply to commit"
        return nil
    }

    @ViewBuilder private var reviewSheet: some View {
        if let session {
            EngineChangeReview(session: $edits, connection: session.identity, production: EngineConnectionLibrary.shared.isProduction(.cql),
                               engine: productName, statements: { try session.statements($0, table: $1) },
                               apply: { applyEdits(session) }, guidance: CqlEdits.guidance(productName),
                               describeValues: { session.reviewValues($0, table: $1) },
                               describeOriginal: { session.reviewOriginal($0, table: $1) })
        }
    }

    /// Applies the batch change by change; the changes it wrote leave the batch, the rest stay staged, and the rows are read again.
    private func applyEdits(_ session: CqlWorkspace) {
        let batch = edits
        if let note = batch.applyNote {
            status = note
            return
        }
        let changes = batch.changes
        let reread: String? = showingTableRows ? selection : nil
        work("Applying \(changes.count) changes…", run: { () -> (CqlEdits.Outcome, CqlWorkspace.Page?) in
            let outcome = session.apply(changes)
            guard outcome.applied > 0, let reread else { return (outcome, nil) }
            return (outcome, try? session.read(.rows, source: reread))
        }, always: true) { done in
            let outcome = done.0
            for change in changes.prefix(outcome.applied) { edits.remove(change.id) }
            selectedRows = []
            if let reread, let reloaded = done.1 {
                result = reloaded
                activeMode = .rows
                activeSource = reread
                page = 1
                pageStart = nil
                previousStarts.removeAll()
            }
            status = outcome.failure ?? EngineChanges.Session.committed(outcome.applied)
        }
    }
}

/// The row a Write time and TTL sheet reads, chosen from the current page.
final class CqlRowChoice: ObservableObject {
    @Published var row = 0
}

/// Write time and TTL (README, Cassandra cells): a row of the current page read again by its primary key with
/// WRITETIME() and TTL() for each cell.
struct CqlCellTimesButton: View {
    let session: CqlWorkspace
    let table: String
    let rows: QueryResult
    @StateObject private var choice = CqlRowChoice()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Write time and TTL", systemImage: "clock") }
            .help("Reads a row again by its primary key with WRITETIME() and TTL() for each cell")
            .accessibilityLabel("Read a row's write times and TTLs")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Write time and TTL", subtitle: "\(table) · when each cell was written and when it expires",
                             load: { [session, table, rows, choice] in try await Self.read(session, table, rows, choice) },
                             tools: { [rows, choice] reload in AnyView(CqlRowPicker(rows: rows, choice: choice, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: CqlWorkspace, _ table: String, _ rows: QueryResult, _ choice: CqlRowChoice) async throws -> InsightReport {
        let index = min(max(choice.row, 0), rows.rows.count - 1)
        guard index >= 0 else { throw CqlWorkspace.Failure("There are no rows on this page.") }
        let columns = rows.columns
        let values = rows.rows[index]
        let nulls = index < rows.nullColumns.count ? rows.nullColumns[index] : []
        let read = try await Task.detached {
            try session.cellTimes(table) { column in
                guard let c = columns.firstIndex(of: column) else { return nil }
                return nulls.contains(c) ? "NULL" : values[c]
            }
        }.value
        return CqlCells.report(table: table, key: read.key, cells: read.cells, now: CqlCells.now())
    }
}

private struct CqlRowPicker: View {
    let rows: QueryResult
    @ObservedObject var choice: CqlRowChoice
    let reload: () -> Void

    var body: some View {
        HStack(spacing: 8) {
            Picker("Row", selection: $choice.row) {
                ForEach(Array(rows.rows.indices.prefix(100)), id: \.self) { index in Text(label(index)).tag(index) }
            }
            .frame(maxWidth: 460)
            Button("Read") { reload() }
        }
    }

    private func label(_ index: Int) -> String {
        "Row \(index + 1): " + rows.rows[index].prefix(3).joined(separator: " · ")
    }
}
