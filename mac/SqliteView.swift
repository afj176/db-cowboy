import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct SqliteView: View {
    @Environment(\.dismiss) private var dismiss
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
    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?

    struct WorkspaceState {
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

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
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
    }

    var body: some View {
        Group {
            if let session {
                HSplitView {
                    explorer(session).frame(minWidth: 184, idealWidth: 222, maxWidth: 340).disabled(operation != nil)
                    VStack(alignment: .leading, spacing: 0) {
                        pageHeader
                        fileActions
                        workbench(session).disabled(operation != nil)
                        statusLine
                    }.frame(minWidth: 600)
                }
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    pageHeader
                    fileActions
                    VStack(spacing: 12) {
                        RowdyArt(pose: "03-connect", size: 96)
                        Text("No file open").font(.headline).foregroundStyle(.secondary)
                    }.frame(maxWidth: .infinity, maxHeight: .infinity)
                    statusLine
                }
            }
        }.frame(minWidth: 840, minHeight: 630)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var pageHeader: some View {
        EnginePageHeader(engine: "SQLite", path: selected == nil ? [] : [session?.file.lastPathComponent ?? ""],
                         title: selected ?? session?.file.lastPathComponent ?? "SQLite",
                         badge: headerBadge,
                         closeShortcut: operation == nil, close: leave) {
            EngineConnectionMenu(engine: .sqlite, draft: "", connected: session != nil, busy: operation != nil,
                                 report: { status = $0 }, open: { open(URL(fileURLWithPath: $0)) })
            Label("Read-only", systemImage: "lock").font(.callout.weight(.semibold))
        }
    }

    private var headerBadge: String? {
        if let relation { return relation.kind.capitalized }
        return session == nil ? nil : "Database file"
    }

    private var fileActions: some View {
        HStack(spacing: 8) {
            Button("Open SQLite file…", action: openFile).buttonStyle(.borderedProminent)
            if let session {
                Group {
                    Button("Close file", action: disconnect)
                    Button("Check file integrity") { checkIntegrity(session) }
                }.buttonStyle(.surveyTool)
            }
            Spacer()
            if let session, let overview {
                Text("\(session.file.lastPathComponent) · SQLite \(overview.version) · \(overview.journal.uppercased())")
                    .font(.system(size: 12)).foregroundStyle(.secondary).lineLimit(1)
            }
        }.disabled(operation != nil).padding(.horizontal, 26).padding(.vertical, 8)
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

    private var relation: SqliteWorkspace.Object? { overview?.objects.first { $0.id == selected } }
    private var canGoPrevious: Bool { paging && page > 0 }
    private var canGoNext: Bool { paging && output.truncated }

    private func explorer(_ session: SqliteWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                EngineSectionCaption("Tables and views")
                Spacer()
                Button { refresh(session) } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless).help("Refresh schema").accessibilityLabel("Refresh schema")
            }.padding(.top, 10)
            List(overview?.objects ?? [], selection: Binding(get: { selected }, set: { select($0, in: session) })) { object in
                VStack(alignment: .leading) {
                    Text(object.name).fontWeight(object.id == selected ? .semibold : .regular).lineLimit(1)
                    Text(object.kind.capitalized).font(.caption).foregroundStyle(.secondary)
                }.tag(object.id)
            }.scrollContentBackground(.hidden)
        }.padding(14).engineSidebar()
    }

    private func select(_ id: String?, in session: SqliteWorkspace) {
        guard id != selected, operation == nil else { return }
        selected = id
        resetOutput()
        if let object = overview?.objects.first(where: { $0.id == id }) {
            browse(session, target: 0, object: object)
        }
    }

    private func workbench(_ session: SqliteWorkspace) -> some View {
        HStack(spacing: 0) {
            workbenchContent(session).padding(.horizontal, 26).padding(.vertical, 8)
            if let relation {
                EngineInspector(relation.kind == "view" ? "View inspector" : "Table inspector", title: relation.name, facts: [
                    EngineFact("Kind", relation.kind.capitalized),
                    EngineFact("Columns in this read", output.columns.count.formatted()),
                    EngineFact("Rows in this read", output.rows.count.formatted() + (output.truncated ? "+" : "")),
                    EngineFact("Journal mode", overview?.journal.uppercased() ?? "Unknown")
                ], writeActions: ["Insert row", "Update row", "Delete row"])
            }
        }
    }

    private func workbenchContent(_ session: SqliteWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Button("Rows") { browse(session, target: 0) }
                Button("Columns") { columns(session) }
                Button("Indexes") {
                    metadata("Indexes", empty: "No indexes defined for this table.", units: "index terms") { try session.indexes($0) }
                }.disabled(relation?.kind != "table")
                Button("Foreign keys") {
                    metadata("Foreign keys", empty: "No foreign keys defined for this table.", units: "column mappings") { try session.foreignKeys($0) }
                }.disabled(relation?.kind != "table")
                Button("Copy definition", action: copyDefinition)
            }.buttonStyle(.surveyTool).disabled(relation == nil)
            EngineSectionCaption("SQLite query").padding(.top, 6)
            TextEditor(text: $sql).font(.system(.body, design: .monospaced)).frame(height: 80)
                .border(Color.secondary.opacity(0.25)).accessibilityLabel("SQLite query")
            HStack {
                Button("Run") { query(session, explain: false) }.keyboardShortcut(.return, modifiers: .command)
                Button("Explain plan") { query(session, explain: true) }
            }.buttonStyle(.surveyTool).disabled(sql.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
            Divider()
            HStack {
                Text(heading).font(.headline)
                Spacer()
                Button("Previous page") { browse(session, target: page - 1) }.disabled(!canGoPrevious)
                Button("Next page") { browse(session, target: page + 1) }.disabled(!canGoNext)
                Menu("Export") {
                    Button("CSV") { export(as: .commaSeparatedText) }
                    Button("JSON") { export(as: .json) }
                }.disabled(output.rows.isEmpty)
            }
            SqlResultTable(output: output, options: $gridOptions)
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
            EngineConnectionLibrary.shared.recordConnected(.sqlite, address: file.path)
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
        run(explain ? "Planning SQLite query…" : "Running SQLite query…", work: { try session.query(source, explain: explain) }) {
            output = $0
            paging = false
            heading = explain ? "SQLite query plan" : "SQLite query results"
            status = "\($0.rows.count) rows" + ($0.truncated ? " · Preview limited" : "")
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

    private func resetOutput() {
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
        select(table.id, in: session)
        await operation?.value
        guard paging, page == 0, !canGoPrevious, canGoNext, output.rows.count == 100,
              output.isNull(row: 0, column: 1) else {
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
