import AppKit
import SwiftUI
import UniformTypeIdentifiers

/// The inputs of the JSON sheet: the file's JSON columns, the one shown and which of its values. Changed on the main
/// actor only.
final class SqliteJsonInputs: ObservableObject, @unchecked Sendable {
    @Published var columns: [String] = []
    @Published var column = ""
    @Published var position: Int64 = 0
    @Published var more = false
    var known: [SqliteJson.Column] = []
}

/// Opens the JSON sheet (README, SQLite JSON): the JSON columns and one value drawn as a tree; clicking a node copies
/// its ->> expression.
struct SqliteJsonButton: View {
    let session: SqliteWorkspace
    let report: (String) -> Void
    @StateObject private var inputs = SqliteJsonInputs()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("JSON", systemImage: "curlybraces") }
            .help("Columns that hold JSON, found with json_valid over a sample, and one value drawn as a tree with each node's ->> path")
            .accessibilityLabel("Show the JSON columns in this SQLite file")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Show the JSON columns in this SQLite file", subtitle: "\(session.file.lastPathComponent) · JSON columns",
                             load: { [session, inputs] in try await Self.read(session, inputs) },
                             picked: { path in
                                 copy(path)
                                 return false
                             },
                             figureHeight: 420,
                             tools: { [inputs] reload in AnyView(SqliteJsonTools(inputs: inputs, reload: reload)) })
            }
    }

    private func copy(_ path: String) {
        guard let column = inputs.known.first(where: { $0.label == inputs.column }) else { return }
        let expression = SqliteJson.extract(column.name, path)
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(expression, forType: .string) { report("Copied \(expression)") }
    }

    @MainActor
    private static func read(_ session: SqliteWorkspace, _ inputs: SqliteJsonInputs) async throws -> InsightReport {
        let chosen = inputs.known.first { $0.label == inputs.column }
        let position = inputs.position
        let reading = try await Task.detached { () throws -> SqliteJson.Reading in
            let read = try session.json(table: chosen?.table, column: chosen?.name, position: position)
            if read.chosen == nil, let first = read.columns.first(where: SqliteJson.isJson) {
                return try session.json(table: first.table, column: first.name, position: 0)
            }
            return read
        }.value
        inputs.known = reading.columns.filter(SqliteJson.isJson)
        inputs.columns = inputs.known.map(\.label)
        inputs.column = reading.chosen?.label ?? ""
        inputs.position = reading.position
        inputs.more = reading.moreValues
        return SqliteJson.report(reading)
    }
}

struct SqliteJsonTools: View {
    @ObservedObject var inputs: SqliteJsonInputs
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            Picker("JSON column", selection: Binding(get: { inputs.column }, set: { column in
                guard column != inputs.column else { return }
                inputs.column = column
                inputs.position = 0
                reload()
            })) {
                ForEach(inputs.columns, id: \.self) { Text($0).tag($0) }
            }
            .frame(minWidth: 260)
            .disabled(inputs.columns.isEmpty)
            .accessibilityLabel("SQLite JSON column")
            Button("Previous value") { inputs.position = max(0, inputs.position - 1); reload() }
                .disabled(inputs.column.isEmpty || inputs.position == 0)
            Button("Next value") { inputs.position += 1; reload() }
                .disabled(inputs.column.isEmpty || !inputs.more)
        }
    }
}

/// The inputs of the R*Tree sheet: the tables, the one drawn and the pair of dimensions drawn. Changed on the main
/// actor only.
final class SqliteRtreeInputs: ObservableObject, @unchecked Sendable {
    @Published var tables: [String] = []
    @Published var table = ""
    @Published var pairs: [String] = []
    @Published var pair = 0
    var axes: [(x: Int, y: Int)] = []
}

/// Opens the R*Tree sheet (README, SQLite R*Tree): entries drawn as boxes on two dimensions.
struct SqliteRtreeButton: View {
    let session: SqliteWorkspace
    @StateObject private var inputs = SqliteRtreeInputs()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("R*Tree", systemImage: "square.on.square.dashed") }
            .help("R*Tree tables with their entries drawn as boxes, so coverage and overlap show")
            .accessibilityLabel("Show this SQLite file's R*Tree tables")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Show this SQLite file's R*Tree tables", subtitle: "\(session.file.lastPathComponent) · R*Tree",
                             load: { [session, inputs] in try await Self.read(session, inputs) },
                             figureHeight: 360,
                             tools: { [inputs] reload in AnyView(SqliteRtreeTools(inputs: inputs, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: SqliteWorkspace, _ inputs: SqliteRtreeInputs) async throws -> InsightReport {
        let table = inputs.table.isEmpty ? nil : inputs.table
        let axis = inputs.pair < inputs.axes.count ? inputs.axes[inputs.pair] : (x: 0, y: 1)
        let reading = try await Task.detached { try session.rtree(table: table, x: axis.x, y: axis.y) }.value
        let dimensions = reading.chosen?.dimensions ?? []
        var axes: [(x: Int, y: Int)] = []
        for i in 0..<dimensions.count { for j in (i + 1)..<max(i + 1, dimensions.count) { axes.append((i, j)) } }
        inputs.tables = reading.tables.map(\.name)
        inputs.table = reading.chosen?.name ?? ""
        inputs.axes = axes
        inputs.pairs = axes.map { "\(dimensions[$0.x].min)–\(dimensions[$0.x].max) across, \(dimensions[$0.y].min)–\(dimensions[$0.y].max) up" }
        inputs.pair = axes.firstIndex { $0.x == min(reading.x, reading.y) && $0.y == max(reading.x, reading.y) } ?? 0
        return SqliteRtree.report(reading)
    }
}

struct SqliteRtreeTools: View {
    @ObservedObject var inputs: SqliteRtreeInputs
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            Picker("R*Tree table", selection: Binding(get: { inputs.table }, set: { table in
                guard table != inputs.table else { return }
                inputs.table = table
                inputs.pair = 0
                inputs.axes = []
                reload()
            })) {
                ForEach(inputs.tables, id: \.self) { Text($0).tag($0) }
            }
            .frame(minWidth: 220)
            .disabled(inputs.tables.isEmpty)
            .accessibilityLabel("SQLite R*Tree table")
            Picker("Dimensions drawn", selection: Binding(get: { inputs.pair }, set: { pair in
                guard pair != inputs.pair else { return }
                inputs.pair = pair
                reload()
            })) {
                ForEach(Array(inputs.pairs.enumerated()), id: \.offset) { Text($0.element).tag($0.offset) }
            }
            .frame(minWidth: 300)
            .disabled(inputs.pairs.count < 2)
            .accessibilityLabel("R*Tree dimensions drawn")
        }
    }
}

/// The recent SQLite files menu (README, SQLite recent files): newest first, with size and when each was opened.
struct SqliteRecentMenu: View {
    @ObservedObject var library = EngineConnectionLibrary.shared
    let busy: Bool
    let open: (URL) -> Void

    var body: some View {
        Menu("Recent files") {
            if library.recentSqliteFiles.isEmpty {
                Text("No recent files yet")
            } else {
                ForEach(library.recentSqliteFiles) { file in
                    let exists = FileManager.default.fileExists(atPath: file.path)
                    Button(SqliteRecent.label(file, now: Date(), savedName: library.savedName(.sqlite, address: file.path)) + (exists ? "" : " · missing")) {
                        open(URL(fileURLWithPath: file.path))
                    }
                    .disabled(!exists || busy)
                    .help(file.path)
                }
                Divider()
                Button("Clear recent files") { library.clearRecentSqliteFiles() }
            }
        }
        .trailMenu()
        .fixedSize()
        .accessibilityLabel("Recent SQLite files")
        .help("SQLite files opened recently. You can also drop a file on the window to open it.")
    }
}

/// A file dropped on the window: its path is handed to the SQLite workspace, which opens it read-only.
enum SqliteDrop {
    private final class Collected: @unchecked Sendable {
        let lock = NSLock()
        var paths: [Int: String] = [:]
    }

    /// Reads the dropped file URLs and calls `open` on the main actor with the first that is a file. False when
    /// nothing dropped is a file URL.
    static func accept(_ providers: [NSItemProvider], open: @escaping @MainActor (String) -> Void) -> Bool {
        let files = providers.filter { $0.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier) }
        guard !files.isEmpty else { return false }
        let collected = Collected()
        let group = DispatchGroup()
        for (index, provider) in files.enumerated() {
            group.enter()
            _ = provider.loadObject(ofClass: URL.self) { url, _ in
                if let url, url.isFileURL {
                    collected.lock.lock()
                    collected.paths[index] = url.path
                    collected.lock.unlock()
                }
                group.leave()
            }
        }
        group.notify(queue: .main) {
            collected.lock.lock()
            let paths = collected.paths.keys.sorted().compactMap { collected.paths[$0] }
            collected.lock.unlock()
            guard let path = SqliteRecent.dropped(paths) else { return }
            Task { @MainActor in open(path) }
        }
        return true
    }
}
