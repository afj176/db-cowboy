import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct MySqlView: View {
    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?
    @Environment(\.dismiss) private var dismiss
    @State private var endpoint = ""
    @State private var editingConnection = false
    @Binding private var session: MySqlWorkspace?
    @Binding private var overview: MySqlWorkspace.Overview?
    @Binding private var selected: String?
    @Binding private var sql: String
    @Binding private var output: QueryResult
    @Binding private var gridOptions: ResultGridOptions
    @Binding private var comparisonOptions: ResultGridOptions
    @Binding private var historySnapshot: MySqlWorkspace.History?
    @Binding private var selectedPair: Int
    @Binding private var page: Int
    @Binding private var paging: Bool
    @Binding private var heading: String
    @Binding private var status: String
    @Binding private var operation: Task<Void, Never>?

    struct WorkspaceState {
        var session: MySqlWorkspace?
        var overview: MySqlWorkspace.Overview?
        var selected: String?
        var sql = ""
        var output = QueryResult()
        var gridOptions = ResultGridOptions()
        var comparisonOptions = ResultGridOptions()
        var historySnapshot: MySqlWorkspace.History?
        var selectedPair = 0
        var page = 0
        var paging = false
        var heading = "Results"
        var status = "Enter a MySQL or MariaDB connection URI."
        var operation: Task<Void, Never>?
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
        _session = state.session
        _overview = state.overview
        _selected = state.selected
        _sql = state.sql
        _output = state.output
        _gridOptions = state.gridOptions
        _comparisonOptions = state.comparisonOptions
        _historySnapshot = state.historySnapshot
        _selectedPair = state.selectedPair
        _page = state.page
        _paging = state.paging
        _heading = state.heading
        _status = state.status
        _operation = state.operation
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                if let url = Bundle.main.url(forResource: "Rowdy", withExtension: "png"),
                   let image = NSImage(contentsOf: url) {
                    Image(nsImage: image).resizable().scaledToFit().frame(width: 40, height: 40)
                        .accessibilityHidden(true)
                }
                VStack(alignment: .leading) {
                    Text(overview?.engine ?? "MySQL and MariaDB").font(.title2.bold())
                    Text(session?.identity ?? "Survey Office").foregroundStyle(.secondary).lineLimit(1)
                }
                Spacer()
                EngineConnectionMenu(engine: .mysql, draft: endpoint, connected: session != nil, busy: operation != nil,
                                     report: { status = $0 }, open: { endpoint = $0; connect() })
                Label("Read only", systemImage: "lock").font(.callout.weight(.semibold))
                Button("Done") { operation?.cancel(); if let close { close() } else { dismiss() } }
                    .keyboardShortcut(operation == nil ? .cancelAction : nil)
            }.padding(16)
            Divider()
            if let session {
                DisclosureGroup("Use another URI", isExpanded: $editingConnection) {
                    connectionForm(switching: true).padding(.top, 8)
                }.padding(12).disabled(operation != nil)
                HSplitView {
                    explorer(session).frame(minWidth: 190, idealWidth: 220)
                    workbench(session).frame(minWidth: 485)
                }.disabled(operation != nil)
            } else {
                connectionForm(switching: false).frame(maxWidth: 480).padding(24)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            Divider()
            HStack {
                if operation != nil { ProgressView().controlSize(.small) }
                Text(status).foregroundStyle(.secondary).textSelection(.enabled)
                Spacer()
                if operation != nil {
                    Button("Cancel") { operation?.cancel() }.keyboardShortcut(.cancelAction)
                }
            }.padding(12)
        }.frame(minWidth: 830, minHeight: 610)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var relation: MySqlWorkspace.Relation? { overview?.relations.first { $0.id == selected } }
    private var canGoPrevious: Bool { paging && page > 0 }
    private var canGoNext: Bool { paging && output.truncated }

    private func explorer(_ session: MySqlWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Tables and views").font(.headline)
                Spacer()
                Button { refresh(session) } label: { Image(systemName: "arrow.clockwise") }
                    .help("Refresh schema").accessibilityLabel("Refresh schema")
            }
            List(overview?.relations ?? [], selection: Binding(
                get: { selected }, set: { selectRelation($0, session: session) }
            )) { item in
                VStack(alignment: .leading) {
                    Text(item.name).lineLimit(1)
                    Text(item.engine.isEmpty ? item.kind.capitalized : item.engine).font(.caption).foregroundStyle(.secondary)
                }.tag(item.id)
            }
            Button("Disconnect", action: disconnect)
        }.padding(12)
    }

    private func selectRelation(_ value: String?, session: MySqlWorkspace) {
        guard operation == nil, selected != value else { return }
        selected = value
        clearResult()
        if let item = overview?.relations.first(where: { $0.id == value }) {
            readTable(session, target: 0, structure: false, selectedRelation: item)
        }
    }

    private func workbench(_ session: MySqlWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Button("Rows") { readTable(session, target: 0, structure: false) }
                Button("Columns") { readTable(session, target: 0, structure: true) }
                Button("Indexes") { indexes(session) }.disabled(relation?.hasTableMetadata != true)
                Button("Foreign keys") { foreignKeys(session) }.disabled(relation?.hasTableMetadata != true)
                if let relation, relation.hasVersionHistory {
                    Button("Version history") { history(session, relation: relation) }
                }
            }.disabled(relation == nil)
            Text("SQL query").font(.headline)
            TextEditor(text: $sql).font(.system(.body, design: .monospaced)).frame(height: 80)
                .border(Color.secondary.opacity(0.25)).accessibilityLabel("SQL query")
            HStack {
                Group {
                    Button("Run") { query(session, plan: false) }.keyboardShortcut(.return, modifiers: .command)
                    Button("Explain plan") { query(session, plan: true) }
                }.disabled(sql.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                Button("Statement digests") { digests(session) }
            }
            Divider()
            HStack {
                Text(heading).font(.headline)
                Spacer()
                Button("Previous page") { readTable(session, target: page - 1, structure: false) }.disabled(!canGoPrevious)
                Button("Next page") { readTable(session, target: page + 1, structure: false) }.disabled(!canGoNext)
                Button("Copy CSV", action: copyResults).disabled(output.columns.isEmpty)
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.disabled(output.columns.isEmpty)
            }
            SqlResultTable(output: output, options: $gridOptions)
            if let historySnapshot { comparison(historySnapshot) }
        }.padding(12)
    }

    private func comparison(_ history: MySqlWorkspace.History) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Row comparison").font(.headline)
            if history.pairs.isEmpty {
                Text("No adjacent versions of the same row in this preview.").foregroundStyle(.secondary)
            } else {
                Picker("Versions", selection: $selectedPair) {
                    ForEach(history.pairs) { pair in
                        let period = history.preview.rows[pair.newer][history.preview.columns.count - 2]
                        Text("Version \(pair.older + 1) → \(pair.newer + 1) · \(period)").tag(pair.id)
                    }
                }
                if let pair = history.pairs.first(where: { $0.id == selectedPair }) {
                    let changed = history.difference(pair)
                    if changed.rows.isEmpty {
                        Text("No data columns changed.").foregroundStyle(.secondary)
                    } else {
                        SqlResultTable(output: changed, options: $comparisonOptions).frame(height: 190)
                    }
                }
            }
        }
    }

    private func connectionForm(switching: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            if !switching { Text("Open a database").font(.headline) }
            SecureField("MySQL or MariaDB connection URI", text: $endpoint)
            Text("Use mysql:// or mariadb:// with your username and a database name.").foregroundStyle(.secondary)
            Button(switching ? "Switch connection" : "Connect", action: connect).keyboardShortcut(.defaultAction)
                .disabled(endpoint.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }.disabled(operation != nil)
    }

    private func connect() {
        let address = endpoint.trimmingCharacters(in: .whitespacesAndNewlines)
        work("Opening connection…", operation: {
            let session = try MySqlWorkspace(address: address)
            return (session, try session.discover())
        }) { result in
            session = result.0
            EngineConnectionLibrary.shared.recordConnected(.mysql, address: address)
            endpoint = ""
            editingConnection = false
            sql = ""
            selected = nil
            showSchema(result.1)
        }
    }

    private func refresh(_ session: MySqlWorkspace) {
        work("Refreshing schema…", operation: { try session.discover() }, complete: showSchema)
    }

    private func showSchema(_ schema: MySqlWorkspace.Overview) {
        overview = schema
        if relation == nil { selected = nil }
        clearResult()
        status = "\(schema.relations.count) tables and views · \(schema.version)"
    }

    private func readTable(_ session: MySqlWorkspace, target: Int, structure: Bool,
                           selectedRelation: MySqlWorkspace.Relation? = nil) {
        guard let relation = selectedRelation ?? self.relation else { return }
        work(structure ? "Reading columns…" : "Reading rows…", operation: {
            try structure ? session.structure(relation) : session.browse(relation, page: target)
        }) {
            historySnapshot = nil
            output = $0
            page = target
            paging = !structure
            heading = structure ? "\(relation.name) · Columns" : "\(relation.name) · Page \(target + 1)"
            status = "\($0.rows.count) \(structure ? "columns" : "rows")" + ($0.truncated ? " · More rows available" : "")
        }
    }

    private func metadata(_ title: String, empty: String, units: String,
                          read: @escaping @Sendable (MySqlWorkspace.Relation) throws -> QueryResult) {
        guard let relation, relation.hasTableMetadata else { return }
        work("Reading \(title.lowercased())…", operation: { try read(relation) }) {
            historySnapshot = nil
            output = $0
            paging = false
            heading = "\(relation.name) · \(title)"
            status = $0.rows.isEmpty ? empty : "\($0.rows.count) \(units)" + ($0.truncated ? " · Preview limited" : "")
        }
    }

    private func indexes(_ session: MySqlWorkspace) {
        metadata("Indexes", empty: "No indexes are visible for this table.", units: "index terms") { try session.indexes($0) }
    }

    private func foreignKeys(_ session: MySqlWorkspace) {
        metadata("Foreign keys", empty: "No foreign keys are visible for this table.", units: "column mappings") { try session.foreignKeys($0) }
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        endpoint = probe.address
        connect()
        await operation?.value
        guard let session, let overview, overview.relations.contains(where: { $0.id == "shipments" }) else {
            throw EngineStartupProbe.Failure("The fixture schema did not load its shipments table.")
        }

        selectRelation("shipments", session: session)
        await operation?.value
        guard heading == "shipments · Page 1", output.rows.count == 100, !canGoPrevious, canGoNext else {
            throw EngineStartupProbe.Failure("The first shipments page did not offer correct paging controls.")
        }
        readTable(session, target: page + 1, structure: false)
        await operation?.value
        guard heading == "shipments · Page 2", canGoPrevious, !canGoNext,
              output.rows.count == 21, output.rows.first?.first == "101", output.rows.last?.first == "121" else {
            throw EngineStartupProbe.Failure("Paging did not open the final 21 shipments in order.")
        }
        sql = "UPDATE shipments SET note = 'blocked'"
        query(session, plan: false)
        await operation?.value
        guard status.contains("read-only"), heading == "shipments · Page 2", output.rows.first?.first == "101" else {
            throw EngineStartupProbe.Failure("A blocked write did not retain the previous page.")
        }
        sql = "SELECT note FROM shipments WHERE id = 0"
        query(session, plan: false)
        await operation?.value
        let empty = gridOptions.projected(output)
        guard heading == "Query results", empty.columns == ["note"], empty.rows.isEmpty, empty.csv == "\"note\"\r\n" else {
            throw EngineStartupProbe.Failure("An empty MySQL result lost its CSV headers.")
        }

        indexes(session)
        await operation?.value
        guard heading == "shipments · Indexes", !canGoNext, !canGoPrevious, let key = output.columns.firstIndex(of: "Key_name"),
              output.rows.filter({ $0[key] == "shipment_prefix" }).count == 2 else {
            throw EngineStartupProbe.Failure("The index view did not show the two ordered prefix terms.")
        }
        selectRelation("lane`notes", session: session)
        await operation?.value
        guard heading == "lane`notes · Page 1" else {
            throw EngineStartupProbe.Failure("The related table did not open.")
        }
        foreignKeys(session)
        await operation?.value
        guard heading == "lane`notes · Foreign keys", let column = output.columns.firstIndex(of: "Column"),
              output.rows.map({ $0[column] }) == ["zone", "code"] else {
            throw EngineStartupProbe.Failure("The foreign-key view did not show both column mappings in order.")
        }

        if overview.engine == "MariaDB" {
            selectRelation("temporal`orders", session: session)
            await operation?.value
            guard let relation, relation.hasVersionHistory, heading == "temporal`orders · Page 1" else {
                throw EngineStartupProbe.Failure("The versioned table did not offer history.")
            }
            history(session, relation: relation)
            await operation?.value
            guard heading == "temporal`orders · Version history", let snapshot = historySnapshot, output.rows.count == 3,
                  let pair = snapshot.pairs.first, selectedPair == pair.id else {
                throw EngineStartupProbe.Failure("The version-history view did not load its adjacent row versions.")
            }
            let difference = snapshot.difference(pair)
            guard difference.rows.count == 3, difference.rows[0][1] == "Before update",
                  difference.rows[0][2] == "After update", difference.rows[1][3] == "Changed beyond this preview",
                  difference.isNull(row: 2, column: 1), difference.rows[2][2] == "NULL" else {
                throw EngineStartupProbe.Failure("The row comparison lost a changed value or SQL NULL.")
            }
        } else {
            digests(session)
            await operation?.value
            guard heading == "Statement digests by total time", output.columns.first == "Normalized statement",
                  output.rows.contains(where: { $0[0].contains("shipments") && $0[0].contains("?") }) else {
                throw EngineStartupProbe.Failure("The statement digest view did not display normalized fixture statements.")
            }
        }
    }

    private func query(_ session: MySqlWorkspace, plan: Bool) {
        let source = sql
        work(plan ? "Planning query…" : "Running query…", operation: { try session.query(source, explain: plan) }) {
            historySnapshot = nil
            output = $0
            paging = false
            heading = plan ? "Query plan" : "Query results"
            status = "\($0.rows.count) rows" + ($0.truncated ? " · Preview limited" : "")
        }
    }

    private func copyResults() {
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(gridOptions.projected(output).csv, forType: .string) { status = "Results copied as CSV." }
    }

    private func export(as type: UTType) {
        let visible = gridOptions.projected(output)
        let panel = NSSavePanel()
        panel.allowedContentTypes = [type]
        panel.nameFieldStringValue = "mysql-results"
        guard panel.runModal() == .OK, let destination = panel.url else { return }
        do {
            let data = type == .json ? try visible.json() : Data(visible.csv.utf8)
            try data.write(to: destination, options: .atomic)
            status = "Results exported."
        } catch { status = error.localizedDescription }
    }

    private func digests(_ session: MySqlWorkspace) {
        work("Reading statement digests…", operation: { try session.statementDigests() }) { result in
            historySnapshot = nil
            output = result
            paging = false
            heading = "Statement digests by total time"
            status = result.rows.isEmpty ? "No statement digests have been collected for this database."
                : "Showing \(result.rows.count) statement digests" + (result.truncated ? " · Preview limited" : "")
        }
    }

    private func history(_ session: MySqlWorkspace, relation: MySqlWorkspace.Relation) {
        work("Reading row versions…", operation: { try session.versionHistory(relation) }) { result in
            output = result.preview
            historySnapshot = result
            comparisonOptions = ResultGridOptions()
            selectedPair = result.pairs.first?.id ?? 0
            paging = false
            heading = relation.name + " · Version history"
            status = "Showing \(result.preview.rows.count) row versions" + (result.preview.truncated ? " · Preview limited" : "")
        }
    }

    private func clearResult() {
        historySnapshot = nil
        comparisonOptions = ResultGridOptions()
        page = 0
        paging = false
        heading = "Results"
        output = QueryResult()
    }

    private func disconnect() {
        session = nil
        endpoint = ""
        editingConnection = false
        overview = nil
        selected = nil
        sql = ""
        clearResult()
        status = "Enter a MySQL or MariaDB connection URI."
    }

    private func work<Result: Sendable>(_ message: String, operation job: @escaping @Sendable () throws -> Result,
                                        complete: @escaping (Result) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            let worker = Task.detached(priority: .userInitiated, operation: job)
            do {
                let result = try await withTaskCancellationHandler {
                    try await worker.value
                } onCancel: {
                    worker.cancel()
                }
                try Task.checkCancellation()
                complete(result)
            } catch {
                status = Task.isCancelled ? "SQL operation stopped." : error.localizedDescription
            }
        }
    }
}
