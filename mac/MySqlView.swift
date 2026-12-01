import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct MySqlView: View {
    private let startup: EngineStartupProbe?
    @State private var endpoint = ""
    @State private var objectSearch = ""
    @State private var editingConnection = false
    /// The last health reading, so a click on a statement can copy it into the editor.
    @State private var healthDigests: [MySqlHealth.Digest] = []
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
    /// The drawn plan and the result it was read from; another result hides it.
    @State private var plan: (result: UUID, steps: [PlanStep])?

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

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil) {
        self.startup = startup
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
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    workbench(session).disabled(operation != nil)
                } else {
                    EngineConnectPane(engine: .mysql) { connectionForm(switching: false) }
                }
            }
            if session != nil, let relation { inspector(relation) }
        }
        .frame(minWidth: 830, minHeight: 600)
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

    private var productName: String { overview?.engine ?? "MySQL and MariaDB" }

    private var sidebar: some View {
        EngineSidebar(engine: .mysql, connected: session != nil, fallback: sessionName ?? productName,
                      detail: session.map { "\(productName) · \($0.identity)" } ?? "", busy: operation != nil, draft: endpoint,
                      switching: $editingConnection, switchForm: AnyView(connectionForm(switching: true)),
                      report: { status = $0 }, open: { endpoint = $0; connect() }, disconnect: disconnect) {
            if let session { explorer(session).disabled(operation != nil) }
        }
    }

    private var tabs: [TrailTab] {
        if let relation {
            return [TrailTab(id: "relation", title: relation.name, systemImage: relation.kind == "VIEW" ? "eye" : "tablecells",
                             active: true, select: {}, close: { selected = nil; clearResult() })]
        }
        if session != nil {
            return [TrailTab(id: "database", title: sessionName ?? productName, systemImage: "cylinder", active: true, select: {})]
        }
        return [TrailTab(id: "connect", title: "Connect", systemImage: "bolt.horizontal", active: true, select: {})]
    }

    private var relation: MySqlWorkspace.Relation? { overview?.relations.first { $0.id == selected } }

    private var headerBadge: String? {
        guard let relation else { return session == nil ? nil : "Database" }
        return Self.kindTitle(relation.kind)
    }

    private static func kindTitle(_ kind: String) -> String {
        switch kind {
        case "BASE TABLE": return "Table"
        case "SYSTEM VERSIONED": return "Versioned table"
        default: return kind.capitalized
        }
    }
    private var canGoPrevious: Bool { paging && page > 0 }
    private var canGoNext: Bool { paging && output.truncated }

    private enum ObjectView: Hashable { case rows, columns, indexes, foreignKeys, history }

    /// The object view shown by the current result, from its heading; nil for query results and digests.
    private var currentView: ObjectView? {
        guard let relation, heading.hasPrefix(relation.name + " · ") else { return nil }
        let suffix = heading.dropFirst(relation.name.count + 3)
        if suffix.hasPrefix("Page") { return .rows }
        if suffix == "Columns" { return .columns }
        if suffix == "Indexes" { return .indexes }
        if suffix == "Foreign keys" { return .foreignKeys }
        if suffix == "Version history" { return .history }
        return nil
    }

    private var objectSegments: [TrailSegment<ObjectView?>] {
        var segments = [TrailSegment("Rows", Optional(ObjectView.rows)), TrailSegment("Structure", Optional(ObjectView.columns))]
        if relation?.hasTableMetadata == true {
            segments.append(TrailSegment("Indexes", Optional(ObjectView.indexes)))
            segments.append(TrailSegment("Foreign keys", Optional(ObjectView.foreignKeys)))
        }
        if relation?.hasVersionHistory == true {
            segments.append(TrailSegment("Version history", Optional(ObjectView.history)))
        }
        return segments
    }

    private func show(_ view: ObjectView, in session: MySqlWorkspace) {
        switch view {
        case .rows: readTable(session, target: 0, structure: false)
        case .columns: readTable(session, target: 0, structure: true)
        case .indexes: indexes(session)
        case .foreignKeys: foreignKeys(session)
        case .history:
            if let relation { history(session, relation: relation) }
        }
    }

    private func explorer(_ session: MySqlWorkspace) -> some View {
        let items = (overview?.relations ?? []).filter {
            objectSearch.isEmpty || $0.name.localizedCaseInsensitiveContains(objectSearch)
        }
        let tables = items.filter { $0.kind != "VIEW" }
        let views = items.filter { $0.kind == "VIEW" }
        return VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .bottom, spacing: 4) {
                TrailFindField(label: "Find", prompt: "Tables and views…", text: $objectSearch)
                Button { refresh(session) } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless).help("Refresh schema").accessibilityLabel("Refresh schema")
                    .padding(.bottom, 14).padding(.trailing, 10)
            }
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 1) {
                    if !tables.isEmpty {
                        TrailGroupHeader(title: "\(sessionName ?? "Database") · Tables", count: tables.count, first: true)
                        ForEach(tables) { item in
                            TrailSidebarRow(title: item.name, detail: item.engine.isEmpty ? nil : item.engine,
                                            selected: item.id == selected) { selectRelation(item.id, session: session) }
                        }
                    }
                    if !views.isEmpty {
                        TrailGroupHeader(title: "Views", count: views.count, first: tables.isEmpty)
                        ForEach(views) { item in
                            TrailSidebarRow(title: item.name, selected: item.id == selected) { selectRelation(item.id, session: session) }
                        }
                    }
                }
                .padding(8)
            }
            HStack(spacing: 8) {
                Button("Statement digests") { digests(session) }
            }
            .buttonStyle(.trail)
            .controlSize(.small)
            .padding(.horizontal, 10)
            .padding(.bottom, 8)
        }
    }

    private func selectRelation(_ value: String?, session: MySqlWorkspace) {
        guard operation == nil, selected != value else { return }
        selected = value
        clearResult()
        if let item = overview?.relations.first(where: { $0.id == value }) {
            readTable(session, target: 0, structure: false, selectedRelation: item)
        }
    }

    private func inspector(_ relation: MySqlWorkspace.Relation) -> some View {
        EngineInspector(engine: .mysql, relation.kind == "VIEW" ? "View" : "Table", title: relation.name, facts: [
            EngineFact("Kind", Self.kindTitle(relation.kind)),
            EngineFact("Storage engine", relation.engine.isEmpty ? "None" : relation.engine),
            EngineFact("Columns in this read", output.columns.count.formatted()),
            EngineFact("Rows in this read", output.rows.count.formatted() + (output.truncated ? "+" : ""))
        ])
    }

    private func workbench(_ session: MySqlWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: relation == nil ? productName : (sessionName ?? productName),
                              title: relation?.name ?? sessionName ?? productName, type: headerBadge,
                              meta: relation == nil ? nil : "\(output.rows.count)\(output.truncated ? "+" : "") rows in this read") {
                EngineServerButton(title: "MySQL and MariaDB", load: { [session] in try await Task.detached { try session.serverStatus() }.value })
                InsightButton(label: "Plugins", systemImage: "puzzlepiece.extension",
                              help: "Every plugin with its type and status; on MariaDB also the plugins available to install",
                              title: "Show the MySQL or MariaDB server's plugins, storage engines and components", subtitle: "Plugins, storage engines and components",
                              load: { [session] in MySqlPlugins.report(try await Task.detached { try session.plugins() }.value) })
                SearchButton(title: "Search this database's FULLTEXT indexes and vector columns", subtitle: "Full-text indexes and vector columns",
                             help: "FULLTEXT indexes searched with MATCH … AGAINST, and VECTOR columns with their nearest rows on MariaDB",
                             pickerLabel: "Full-text index or vector column", prompt: "parcel shipment   or   [0.1, 0.2, 0.3]",
                             load: { [session] target, text in try await Task.detached { try session.search(target: target, text: text) }.value })
                InsightButton(label: "Health", systemImage: "stethoscope",
                              help: "The slowest statements, full scans, unused and redundant indexes, lock waits and the latest deadlock",
                              title: "Show the MySQL or MariaDB server's health", subtitle: "Health of this database",
                              load: { [session] in
                                  let reading = try await Task.detached { try session.health() }.value
                                  await MainActor.run { healthDigests = reading.digests ?? [] }
                                  return MySqlHealth.report(reading)
                              },
                              picked: { key in
                                  // A statement's bar copies its digest into the editor, with ? where its values were.
                                  guard let index = Int(key), healthDigests.indices.contains(index) else { return false }
                                  sql = healthDigests[index].text
                                  status = "Statement copied into the editor. Replace each ? with a value before running or explaining it."
                                  return true
                              })
                // Histograms, time travel, replication, schema objects and activity (README, MySQL and MariaDB extras).
                MySqlExtrasMenu(session: session)
                EngineReadOnlyPill(engine: .mysql)
            }
            TrailViewBar {
                if relation != nil {
                    TrailSegmented("Table view", selection: Binding(get: { currentView }, set: { view in
                        if let view { show(view, in: session) }
                    }), segments: objectSegments)
                }
            } tools: {
                Button { readTable(session, target: page - 1, structure: false) } label: { Image(systemName: "chevron.left") }
                    .accessibilityLabel("Previous page").help("Previous page").disabled(!canGoPrevious)
                Button { readTable(session, target: page + 1, structure: false) } label: { Image(systemName: "chevron.right") }
                    .accessibilityLabel("Next page").help("Next page").disabled(!canGoNext)
                EngineChartButton(result: gridOptions.projected(output))
                Button("Copy CSV", action: copyResults).disabled(output.columns.isEmpty)
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.trailMenu().disabled(output.columns.isEmpty)
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    VStack(alignment: .leading, spacing: 6) {
                        HStack {
                            TrailCaps("SQL query")
                            Spacer()
                            Button("Run") { query(session, plan: false) }.keyboardShortcut(.return, modifiers: .command)
                                .buttonStyle(.trailPrimary)
                            Button("Explain plan") { query(session, plan: true) }.buttonStyle(.trail)
                        }
                        .disabled(sql.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                        EngineQueryBox(engine: .mysql, identity: session.identity, language: .mysql, text: $sql,
                                       editable: operation == nil, report: { status = $0 },
                                       catalog: (overview?.relations ?? []).map { .init(label: $0.name, insertion: $0.name, kind: $0.kind == "VIEW" ? "View" : "Table") })
                    }
                    TrailCaps(heading)
                    if let plan, plan.result == output.presentationID {
                        PlanStepsView(steps: plan.steps, summary: PlanSteps.summary(plan.steps)).frame(minHeight: 260)
                    } else {
                        SqlResultTable(output: output, options: $gridOptions)
                            .frame(minHeight: 260)
                            .padding(8)
                            .trailPanel()
                    }
                    if let historySnapshot { comparison(historySnapshot) }
                }
                .padding(.horizontal, 24)
                .padding(.vertical, 12)
            }
        }
    }

    private func comparison(_ history: MySqlWorkspace.History) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            TrailCaps("Row comparison")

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
        let started = Date()
        work(plan ? "Planning query…" : "Running query…", operation: { try session.query(source, explain: plan) }) {
            if !plan {
                _ = EngineConnectionLibrary.shared.record(.mysql, identity: session.identity, text: source, parameters: "",
                                                          rows: $0.rows.count, milliseconds: Int64(Date().timeIntervalSince(started) * 1000))
            }
            historySnapshot = nil
            output = $0
            paging = false
            heading = plan ? "Query plan" : "Query results"
            status = "\($0.rows.count) rows" + ($0.truncated ? " · Preview limited" : "")
            if plan, let json = $0.rows.first?.first {
                let steps = PlanSteps.mySql(json)
                if !steps.isEmpty {
                    self.plan = ($0.presentationID, steps)
                    status = "Plan with \(steps.count) steps" + (steps.contains(where: \.fullScan) ? " · includes a full table scan" : "")
                }
            }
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
