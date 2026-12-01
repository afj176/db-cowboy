import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct SqliteView: View {
    @State private var objectSearch = ""
    @Binding private var session: SqliteWorkspace?
    @Binding private var overview: SqliteWorkspace.Overview?
    @Binding private var selected: String?
    @Binding private var sql: String
    @Binding private var output: QueryResult
    @Binding private var gridOptions: ResultGridOptions
    @Binding private var heading: String
    @Binding private var status: String
    @Binding private var page: Int
    @Binding private var paging: Bool
    @Binding private var operation: Task<Void, Never>?
    /// Staged row edits (README, Row edits): the toggle and batch, and the open table's columns and key.
    @Binding private var edits: EngineChanges.Session
    @Binding private var editTable: EngineChanges.Table?
    @State private var selectedRows: Set<Int> = []
    @State private var editorRequest: EngineRowEditorRequest?
    @State private var reviewing = false
    /// The drawn plan and the result it was read from; another result hides it.
    @State private var plan: (result: UUID, steps: [PlanStep])?
    private let startup: EngineStartupProbe?

    struct WorkspaceState {
        var edits = EngineChanges.Session()
        var editTable: EngineChanges.Table?
        var session: SqliteWorkspace?
        var overview: SqliteWorkspace.Overview?
        var selected: String?
        var sql = ""
        var output = QueryResult()
        var gridOptions = ResultGridOptions()
        var heading = "Results"
        var status = "Open a local SQLite database file."
        var page = 0
        var paging = false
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
        _heading = state.heading
        _status = state.status
        _page = state.page
        _paging = state.paging
        _operation = state.operation
        _edits = state.edits
        _editTable = state.editTable
    }

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    workbench(session).disabled(operation != nil)
                } else {
                    EngineConnectPane(engine: .sqlite) {
                        VStack(alignment: .leading, spacing: 12) {
                            Text("Open a SQLite file").font(.trail(17, .bold))
                            Text("DB Cowboy opens the file read-only and checks it before showing tables.")
                                .font(.trail(13)).foregroundStyle(.secondary)
                            HStack(spacing: 8) {
                                Button("Open SQLite file…", action: openFile).disabled(operation != nil)
                                SqliteRecentMenu(busy: operation != nil, open: open)
                            }
                            Text("You can also drop a SQLite file on the window.").font(.trail(12)).foregroundStyle(.secondary)
                        }
                    }
                }
            }
            if session != nil, let relation { inspector(relation) }
        }
        .frame(minWidth: 840, minHeight: 600)
            .sheet(item: $editorRequest) { request in
                EngineRowEditor(request: request, engine: "SQLite", stage: stageEdit)
            }
            .sheet(isPresented: $reviewing) { reviewSheet }
            .onDisappear { operation?.cancel() }
            // A file dropped on the window waits here until no read is running, then opens.
            .onReceive(EngineConnectionLibrary.shared.$droppedSqliteFile) { path in
                guard let path, operation == nil else { return }
                EngineConnectionLibrary.shared.droppedSqliteFile = nil
                open(URL(fileURLWithPath: path))
            }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var sidebar: some View {
        EngineSidebar(engine: .sqlite, connected: session != nil, fallback: session?.file.lastPathComponent ?? "SQLite",
                      detail: fileDetail, busy: operation != nil, draft: "", switching: .constant(false), switchForm: nil,
                      report: { status = $0 }, open: { open(URL(fileURLWithPath: $0)) }, disconnect: disconnect) {
            if let session { explorer(session).disabled(operation != nil) }
        }
    }

    private var fileDetail: String {
        guard let session else { return "" }
        let path = (session.file.path as NSString).abbreviatingWithTildeInPath
        guard let overview else { return "SQLite · \(path)" }
        return "SQLite \(overview.version) · \(overview.journal.uppercased()) · \(path)"
    }

    private var tabs: [TrailTab] {
        if let relation {
            return [TrailTab(id: "object", title: relation.name, systemImage: relation.kind == "view" ? "eye" : "tablecells",
                             active: true, select: {}, close: { selected = nil; resetOutput() })]
        }
        if let session {
            return [TrailTab(id: "file", title: session.file.lastPathComponent, systemImage: "doc", active: true, select: {})]
        }
        return [TrailTab(id: "open", title: "Open a file", systemImage: "folder", active: true, select: {})]
    }

    private var headerBadge: String? {
        if let relation { return relation.kind.capitalized }
        return session == nil ? nil : "Database file"
    }

    private var relation: SqliteWorkspace.Object? { overview?.objects.first { $0.id == selected } }
    private var canGoPrevious: Bool { paging && page > 0 }
    private var canGoNext: Bool { paging && output.truncated }

    private enum ObjectView: Hashable { case rows, columns, indexes, foreignKeys }

    /// The object view shown by the current result, from its heading; nil for query results.
    private var currentView: ObjectView? {
        guard let relation, heading.hasPrefix(relation.name + " · ") else { return nil }
        let suffix = heading.dropFirst(relation.name.count + 3)
        if suffix.hasPrefix("Page") { return .rows }
        if suffix == "Columns" { return .columns }
        if suffix == "Indexes" { return .indexes }
        if suffix == "Foreign keys" { return .foreignKeys }
        return nil
    }

    private var objectSegments: [TrailSegment<ObjectView?>] {
        var segments = [TrailSegment("Rows", Optional(ObjectView.rows)), TrailSegment("Structure", Optional(ObjectView.columns))]
        if relation?.kind == "table" {
            segments.append(TrailSegment("Indexes", Optional(ObjectView.indexes)))
            segments.append(TrailSegment("Foreign keys", Optional(ObjectView.foreignKeys)))
        }
        return segments
    }

    private func show(_ view: ObjectView, in session: SqliteWorkspace) {

        switch view {
        case .rows: browse(session, target: 0)
        case .columns: columns(session)
        case .indexes:
            metadata("Indexes", empty: "No indexes defined for this table.", units: "index terms") { try session.indexes($0) }
        case .foreignKeys:
            metadata("Foreign keys", empty: "No foreign keys defined for this table.", units: "column mappings") { try session.foreignKeys($0) }
        }
    }

    private func explorer(_ session: SqliteWorkspace) -> some View {
        let objects = (overview?.objects ?? []).filter {
            objectSearch.isEmpty || $0.name.localizedCaseInsensitiveContains(objectSearch)
        }
        let tables = objects.filter { $0.kind != "view" }
        let views = objects.filter { $0.kind == "view" }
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
                        TrailGroupHeader(title: "Tables", count: tables.count, first: true)
                        ForEach(tables) { object in
                            TrailSidebarRow(title: object.name, selected: object.id == selected) { select(object.id, in: session) }
                        }
                    }
                    if !views.isEmpty {
                        TrailGroupHeader(title: "Views", count: views.count, first: tables.isEmpty)
                        ForEach(views) { object in
                            TrailSidebarRow(title: object.name, selected: object.id == selected) { select(object.id, in: session) }
                        }
                    }
                }
                .padding(8)
            }
            HStack(spacing: 8) {
                Button("Check integrity") { checkIntegrity(session) }
                InsightButton(label: "Capabilities", systemImage: "checklist",
                              help: "The SQLite version, the features compiled in, the file's settings and virtual tables, and the quick and foreign-key checks",
                              title: "Show what this SQLite build and file can do",
                              subtitle: "\(session.file.lastPathComponent) · what this build and file can do",
                              load: { SqliteCapabilities.report(try await Task.detached { try session.capabilities() }.value, file: session.file.lastPathComponent) })
                SearchButton(title: "Search this file's full-text tables", subtitle: "\(session.file.lastPathComponent) · full-text search",
                             help: "FTS5 tables with their tokenizer, and a full-text search ranked by bm25 with the matches marked",
                             pickerLabel: "Full-text table", prompt: "words, \"a phrase\", prefix*, a OR b",
                             load: { target, text in try await Task.detached { try session.search(target: target, text: text) }.value })
                InsightButton(label: "Space", systemImage: "square.grid.2x2",
                              help: "A treemap of every table and index by the pages it uses, and the free pages a VACUUM would give back",
                              title: "Show where the space in this SQLite file goes",
                              subtitle: "\(session.file.lastPathComponent) · where the space goes",
                              load: { SqliteSpace.report(try await Task.detached { try session.space() }.value) },
                              picked: { table in
                                  // A table's tile opens that table.
                                  guard overview?.objects.contains(where: { $0.id == table }) == true else { return false }
                                  select(table, in: session)
                                  return true
                              })
                Button("Open another…", action: openFile)
            }
            .buttonStyle(.trail)
            .controlSize(.small)
            .padding(.horizontal, 10)
            .padding(.bottom, 4)
            HStack(spacing: 8) {
                SqliteJsonButton(session: session, report: { status = $0 })
                SqliteRtreeButton(session: session)
                InsightButton(label: "Traits", systemImage: "tag",
                              help: "STRICT, WITHOUT ROWID, AUTOINCREMENT and generated columns for each table, and each index's selectivity from sqlite_stat1",
                              title: "Show each SQLite table's traits and how selective each index is",
                              subtitle: "\(session.file.lastPathComponent) · table traits",
                              load: { SqliteTraits.report(try await Task.detached { try session.traits() }.value) },
                              picked: { table in openRelation(table, in: session) })
                InsightButton(label: "Triggers and views", systemImage: "bolt",
                              help: "Each trigger's timing, event and body, and each view's definition and the tables it reads",
                              title: "Show this SQLite file's triggers and views",
                              subtitle: "\(session.file.lastPathComponent) · triggers and views",
                              load: { SqliteTriggers.report(try await Task.detached { try session.triggersAndViews() }.value) },
                              picked: { name in openRelation(name, in: session) })
                SqliteRecentMenu(busy: operation != nil, open: open)
            }
            .buttonStyle(.trail)
            .controlSize(.small)
            .padding(.horizontal, 10)
            .padding(.bottom, 8)
        }
    }

    /// A table or view clicked in a figure opens it; returning true closes the sheet.
    private func openRelation(_ name: String, in session: SqliteWorkspace) -> Bool {
        guard overview?.objects.contains(where: { $0.id == name }) == true else { return false }
        select(name, in: session)
        return true
    }

    private func select(_ id: String?, in session: SqliteWorkspace) {
        guard id != selected, operation == nil else { return }
        selected = id
        // Row edits are off whenever a table opens; a batch staged on another table stays for review.
        edits.enabled = false
        editTable = nil
        resetOutput()
        if let object = overview?.objects.first(where: { $0.id == id }) {
            browse(session, target: 0, object: object)
        }
    }

    private func inspector(_ relation: SqliteWorkspace.Object) -> some View {
        EngineInspector(engine: .sqlite, relation.kind == "view" ? "View" : "Table", title: relation.name, facts: [
            EngineFact("Kind", relation.kind.capitalized),
            EngineFact("Columns in this read", output.columns.count.formatted()),
            EngineFact("Rows in this read", output.rows.count.formatted() + (output.truncated ? "+" : "")),
            EngineFact("Journal mode", overview?.journal.uppercased() ?? "Unknown")
        ]) {
            Button("Copy definition", action: copyDefinition)
        }
    }

    private func workbench(_ session: SqliteWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: relation == nil ? "SQLite" : session.file.lastPathComponent,
                              title: relation?.name ?? session.file.lastPathComponent, type: headerBadge,
                              meta: relation == nil ? nil : "\(output.rows.count)\(output.truncated ? "+" : "") rows in this read") {
                EngineReadOnlyPill(engine: .sqlite, rowEdits: edits.enabled)
            }
            TrailViewBar {
                if relation != nil {
                    TrailSegmented("Table view", selection: Binding(get: { currentView }, set: { view in
                        if let view { show(view, in: session) }
                    }), segments: objectSegments)
                }
            } tools: {
                Button { browse(session, target: page - 1) } label: { Image(systemName: "chevron.left") }
                    .accessibilityLabel("Previous page").help("Previous page").disabled(!canGoPrevious)
                Button { browse(session, target: page + 1) } label: { Image(systemName: "chevron.right") }
                    .accessibilityLabel("Next page").help("Next page").disabled(!canGoNext)
                EngineChartButton(result: gridOptions.projected(output))
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.trailMenu().disabled(output.rows.isEmpty)
            }
            VStack(alignment: .leading, spacing: 10) {
                VStack(alignment: .leading, spacing: 6) {
                    HStack {
                        TrailCaps("SQLite query")
                        Spacer()
                        Button("Run") { query(session, explain: false) }.keyboardShortcut(.return, modifiers: .command)
                            .buttonStyle(.trailPrimary)
                        Button("Explain plan") { query(session, explain: true) }.buttonStyle(.trail)
                    }
                    .disabled(sql.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    EngineQueryBox(engine: .sqlite, identity: session.file.path, language: .sqlite, text: $sql,
                                   editable: operation == nil, report: { status = $0 },
                                   catalog: (overview?.objects ?? []).map { .init(label: $0.name, insertion: $0.name, kind: $0.kind == "view" ? "View" : "Table") })
                }
                TrailCaps(heading)
                if currentView == .rows || !edits.isEmpty { editsBar(session) }
                if let plan, plan.result == output.presentationID {
                    PlanStepsView(steps: plan.steps, summary: PlanSteps.summary(plan.steps))
                } else {
                    SqlResultTable(output: output, options: $gridOptions, selection: $selectedRows)
                        .padding(8)
                        .trailPanel()
                }
            }
            .padding(.horizontal, 24)
            .padding(.vertical, 12)
        }
    }

    private func openFile() {
        let panel = NSOpenPanel()
        panel.title = "Open SQLite file"
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let file = panel.url else { return }
        open(file)
    }

    private func open(_ file: URL) {
        run("Reading SQLite file…", work: {
            let next = try SqliteWorkspace(file: file)
            return (next, try next.discover())
        }) {
            session = $0.0
            edits.reset()
            editTable = nil
            EngineConnectionLibrary.shared.recordConnected(.sqlite, address: file.path)
            EngineConnectionLibrary.shared.rememberSqliteFile(file.path, bytes: Int64($0.1.bytes))
            selected = nil
            sql = ""
            showSchema($0.1)
        }
    }

    private func refresh(_ session: SqliteWorkspace) {
        run("Refreshing SQLite schema…", work: { try session.discover() }, complete: showSchema)
    }

    private func showSchema(_ schema: SqliteWorkspace.Overview) {
        overview = schema
        if relation == nil { selected = nil }
        editTable = nil
        edits.enabled = false
        resetOutput()
        status = "\(schema.objects.count) tables and views · \(schema.bytes.formatted()) bytes"
    }

    private func browse(_ session: SqliteWorkspace, target: Int, object: SqliteWorkspace.Object? = nil) {
        guard let relation = object ?? relation else { return }
        run("Reading rows…", work: { try session.browse(relation, page: target) }) {
            output = $0
            paging = true
            page = target
            heading = "\(relation.name) · Page \(target + 1)"
            status = "\($0.rows.count) rows on this page" + ($0.truncated ? " · More rows available" : "")
        }
    }

    private func columns(_ session: SqliteWorkspace) {
        guard let relation else { return }
        run("Reading columns…", work: { try session.structure(relation) }) {
            output = $0
            paging = false
            heading = "\(relation.name) · Columns"
            status = "\($0.rows.count) columns"
        }
    }

    private func metadata(_ title: String, empty: String, units: String,
                          read: @escaping @Sendable (SqliteWorkspace.Object) throws -> QueryResult) {
        guard let relation, relation.kind == "table" else { return }
        run("Reading \(title.lowercased())…", work: { try read(relation) }) {
            output = $0
            paging = false
            heading = "\(relation.name) · \(title)"
            status = $0.rows.isEmpty ? empty : "\($0.rows.count) \(units)" + ($0.truncated ? " · Preview limited" : "")
        }
    }

    private func query(_ session: SqliteWorkspace, explain: Bool) {
        let source = sql
        let started = Date()
        run(explain ? "Planning SQLite query…" : "Running SQLite query…", work: { try session.query(source, explain: explain) }) {
            if !explain {
                _ = EngineConnectionLibrary.shared.record(.sqlite, identity: session.file.path, text: source, parameters: "",
                                                          rows: $0.rows.count, milliseconds: Int64(Date().timeIntervalSince(started) * 1000))
            }
            output = $0
            paging = false
            heading = explain ? "SQLite query plan" : "SQLite query results"
            status = "\($0.rows.count) rows" + ($0.truncated ? " · Preview limited" : "")
            if explain {
                let steps = PlanSteps.sqlite($0)
                if !steps.isEmpty {
                    plan = ($0.presentationID, steps)
                    status = "Plan with \(steps.count) steps" + (steps.contains(where: \.fullScan) ? " · includes a full table scan" : "")
                }
            }
        }
    }

    private func copyDefinition() {
        guard let relation else { return }
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(relation.definition, forType: .string) { status = "Definition copied." }
    }

    private func export(as type: UTType) {
        guard let source = session else { return }
        let visible = gridOptions.projected(output)
        let panel = NSSavePanel()
        panel.allowedContentTypes = [type]
        panel.nameFieldStringValue = "sqlite-results"
        guard panel.runModal() == .OK, let destination = panel.url else { return }
        if source.protectsExportDestination(destination) ||
            (session?.file != source.file && session?.protectsExportDestination(destination) == true) {
            status = "Choose a separate file for the export."
            return
        }
        do {
            let data = type == .json ? try visible.json() : Data(visible.csv.utf8)
            try data.write(to: destination, options: .atomic)
            status = "Results exported."
        } catch { status = error.localizedDescription }
    }

    // MARK: Row edits (README, Row edits)

    /// The open table's columns and key, once read for row edits.
    private var currentEditTable: EngineChanges.Table? {
        guard let editTable, editTable.name == relation?.name else { return nil }
        return editTable
    }

    private var pageHasKeys: Bool { currentView == .rows && !output.rows.isEmpty && output.rowKeys.count == output.rows.count }
    private var canInsertRow: Bool { edits.enabled && currentView == .rows && currentEditTable?.canInsert == true }
    private var canEditRow: Bool { edits.enabled && currentEditTable?.canChangeRows == true && pageHasKeys && selectedRows.count == 1 }
    private var canDeleteRows: Bool { edits.enabled && currentEditTable?.canChangeRows == true && pageHasKeys && !selectedRows.isEmpty }

    /// Why a staging button is off, in plain words.
    private var editNote: String? {
        guard edits.enabled else { return currentView == .rows ? "Turn on Enable row edits to stage inserts, edits and deletes." : nil }
        guard currentView == .rows else { return "Open the table's rows to stage more changes." }
        guard let table = currentEditTable else { return "Reading the table's columns and key…" }
        if let reason = table.readOnly { return reason }
        if let reason = table.keyNote { return reason }
        if !output.rows.isEmpty && !pageHasKeys { return "This page was read without row keys. Reload it to edit or delete rows." }
        if selectedRows.isEmpty { return "Select a row to edit it, or rows to delete them. \(table.keyLabel) finds each row." }
        if selectedRows.count > 1 { return "Select one row to edit it." }
        return nil
    }

    private func editsBar(_ session: SqliteWorkspace) -> some View {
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

    private func setRowEdits(_ on: Bool, session: SqliteWorkspace) {
        edits.enabled = on
        guard on, let relation else { return }
        if let table = currentEditTable {
            status = EngineChanges.enabledStatus(table)
            return
        }
        run("Reading the table's columns and key…", work: { try session.editTable(relation) }) { table in
            editTable = table
            status = EngineChanges.enabledStatus(table)
        }
    }

    private func beginInsert() {
        guard canInsertRow, let table = currentEditTable else { return }
        editorRequest = EngineRowEditorRequest(table: table, kind: .insert)
    }

    private func beginEdit(_ session: SqliteWorkspace) {
        guard canEditRow, let table = currentEditTable, let row = selectedRows.first, output.rowKeys.indices.contains(row) else { return }
        let key = output.rowKeys[row]
        run("Reading the row…", work: { try session.originalRow(table, key: key) }) { found in
            if edits.isPending(table: table.name, key: found.key) {
                status = "This row already has a pending change."
                return
            }
            editorRequest = EngineRowEditorRequest(table: table, kind: .update, original: found.fields, key: found.key)
            status = "Review the column values before staging."
        }
    }

    private func beginDelete(_ session: SqliteWorkspace) {
        guard canDeleteRows, let table = currentEditTable else { return }
        let keys = selectedRows.sorted().filter { output.rowKeys.indices.contains($0) }.map { output.rowKeys[$0] }
        run("Reading the rows…", work: { try keys.map { try session.originalRow(table, key: $0) } }) { rows in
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
        do { try edits.stage(change, in: table) } catch { return error.localizedDescription }
        status = "Changes staged locally · review and apply to commit"
        return nil
    }

    @ViewBuilder private var reviewSheet: some View {
        if let session {
            EngineChangeReview(session: $edits, connection: session.file.path, production: EngineConnectionLibrary.shared.isProduction(.sqlite),
                               engine: "SQLite", statements: { try SqliteWorkspace.statements($0, table: $1) },
                               apply: { applyEdits(session) })
        }
    }

    /// Applies the batch in one transaction, then clears it and rereads the page; on failure the batch stays staged.
    private func applyEdits(_ session: SqliteWorkspace) {
        let batch = edits
        if let note = batch.applyNote {
            status = note
            return
        }
        let relation = currentView == .rows ? self.relation : nil
        let target = page
        run("Applying \(batch.changes.count) changes…", work: { () -> (Int, QueryResult?) in
            let count = try session.apply(batch)
            guard let relation else { return (count, nil) }
            return (count, try? session.browse(relation, page: target))
        }) { result in
            edits.discard()
            selectedRows = []
            let committed = EngineChanges.Session.committed(result.0)
            if let relation, let reloaded = result.1 {
                output = reloaded
                paging = true
                heading = "\(relation.name) · Page \(target + 1)"
            }
            status = relation != nil && result.1 == nil ? committed + ". Reload the table to see the changes." : committed
        }
    }

    private func resetOutput() {
        selectedRows = []
        heading = "Results"
        paging = false
        page = 0
        output = QueryResult()
    }

    private func checkIntegrity(_ session: SqliteWorkspace) {
        run("Checking SQLite file integrity…", work: { try session.checkIntegrity() }) { result in
            output = result
            heading = "SQLite file integrity"
            paging = false
            page = 0
            status = result.rows == [["ok"]] ? "SQLite reported no integrity errors."
                : "SQLite reported integrity errors · \(result.rows.count) messages shown" +
                    (result.truncated ? " · Check stopped at the report limit." : "")
        }
    }

    private func disconnect() {
        session = nil
        edits.reset()
        editTable = nil
        overview = nil
        selected = nil
        sql = ""
        resetOutput()
        status = "Open a local SQLite database file."
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        guard let faultyPath = ProcessInfo.processInfo.environment["DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE"],
              probe.address.hasPrefix("/"), faultyPath.hasPrefix("/") else {
            throw EngineStartupProbe.Failure("SQLite startup requires absolute paths to both disposable fixture files.")
        }
        open(URL(fileURLWithPath: probe.address))
        await operation?.value
        guard let session, let objects = overview?.objects, objects.count == 4,
              let table = objects.first(where: { $0.name == "ship\"ments" }) else {
            throw EngineStartupProbe.Failure("The SQLite file did not open its fixture schema.")
        }
        guard let recent = EngineConnectionLibrary.shared.recentSqliteFiles.first, recent.path == probe.address, recent.bytes > 0 else {
            throw EngineStartupProbe.Failure("The opened SQLite file was not remembered as recent.")
        }
        let traits: SqliteTraits.Reading = try await Task.detached { try session.traits() }.value
        let logic: SqliteTriggers.Reading = try await Task.detached { try session.triggersAndViews() }.value
        let json: SqliteJson.Reading = try await Task.detached { try session.json(table: nil, column: nil, position: 0) }.value
        let rtree: SqliteRtree.Reading = try await Task.detached { try session.rtree(table: nil, x: 0, y: 1) }.value
        guard !traits.analyzed, SqliteTraits.report(traits).figure != nil, logic.views.map(\.name) == ["outbound"],
              !json.columns.contains(where: SqliteJson.isJson), rtree.tables.isEmpty else {
            throw EngineStartupProbe.Failure("The SQLite JSON, R*Tree, traits or triggers and views reads were wrong for the fixture.")
        }
        select(table.id, in: session)
        await operation?.value
        guard paging, page == 0, !canGoPrevious, canGoNext, output.rows.count == 100,
              output.isNull(row: 0, column: 1), !edits.enabled, !canInsertRow, output.rowKeys.count == 100 else {
            throw EngineStartupProbe.Failure("The first SQLite page did not show the expected rows or paging controls.")
        }
        browse(session, target: page + 1)
        await operation?.value
        guard page == 1, canGoPrevious, !canGoNext, output.rows.count == 21,
              output.rows.first?.first == "101", output.rows.last?.first == "121" else {
            throw EngineStartupProbe.Failure("SQLite did not open the final 21 rows in order.")
        }
        sql = "DELETE FROM \"ship\"\"ments\""
        query(session, explain: false)
        await operation?.value
        guard status.contains("read-only"), page == 1, canGoPrevious, output.rows.first?.first == "101" else {
            throw EngineStartupProbe.Failure("A blocked SQLite write did not retain the last page.")
        }
        sql = "SELECT 1 AS marker"
        query(session, explain: false)
        await operation?.value
        let first = output
        query(session, explain: false)
        await operation?.value
        guard first.rows == [["1"]], output.rows == first.rows, output.presentationID != first.presentationID else {
            throw EngineStartupProbe.Failure("Equal results from separate SQLite reads shared a selection identity.")
        }
        checkIntegrity(session)
        await operation?.value
        guard heading == "SQLite file integrity", output.rows == [["ok"]], !canGoPrevious, !canGoNext else {
            throw EngineStartupProbe.Failure("The healthy SQLite file did not report a clean integrity check.")
        }
        open(URL(fileURLWithPath: faultyPath))
        await operation?.value
        guard let faultySession = self.session, faultySession.file != session.file, selected == nil, sql.isEmpty else {
            throw EngineStartupProbe.Failure("Opening the faulty SQLite fixture did not replace the previous file.")
        }
        checkIntegrity(faultySession)
        await operation?.value
        guard heading == "SQLite file integrity", output.truncated, output.rows.count == 20,
              status.contains("report limit"), !canGoPrevious, !canGoNext else {
            throw EngineStartupProbe.Failure("The faulty SQLite file did not show the bounded integrity report.")
        }
        disconnect()
        guard self.session == nil, overview == nil, output.rows.isEmpty else {
            throw EngineStartupProbe.Failure("Closing the SQLite file did not clear its workspace.")
        }
    }

    private func run<Result: Sendable>(_ message: String, work: @escaping @Sendable () throws -> Result,
                                       complete: @escaping (Result) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            let worker = Task.detached(priority: .userInitiated, operation: work)
            do {
                let result = try await withTaskCancellationHandler {
                    try await worker.value
                } onCancel: {
                    worker.cancel()
                }
                try Task.checkCancellation()
                complete(result)
            } catch {
                status = Task.isCancelled ? "SQLite operation stopped." : error.localizedDescription
            }
        }
    }
}
