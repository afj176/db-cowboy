import SwiftUI
import AppKit

struct WorkspaceSessionEvent: Identifiable {
    let id = UUID()
    let time = Date.now
    let message: String
}

struct WorkspaceSessionLog: View {
    let events: [WorkspaceSessionEvent]
    @State private var search = ""

    var body: some View {
        let filter = search.trimmingCharacters(in: .whitespacesAndNewlines)
        let matching = events.reversed().filter { filter.isEmpty || $0.message.localizedCaseInsensitiveContains(filter) }
        VStack(alignment: .leading, spacing: 10) {
            Text("Session log").font(.headline)
            Text("Workspace messages from this run are kept in memory.").foregroundStyle(.secondary)
            TextField("Search the session log", text: $search).textFieldStyle(.roundedBorder)
            if matching.isEmpty {
                Text(events.isEmpty ? "No messages in this session yet." : "No messages match this search.")
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                List(matching) { event in
                    HStack(alignment: .top, spacing: 12) {
                        Text(event.time.formatted(date: .omitted, time: .standard)).monospacedDigit().foregroundStyle(.secondary)
                        Text(event.message).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
                        Button("Copy") {
                            NSPasteboard.general.clearContents()
                            NSPasteboard.general.setString("\(event.time.formatted())  \(event.message)", forType: .string)
                        }.accessibilityLabel("Copy log entry")
                    }
                }
            }
        }.padding(14).frame(width: 570, height: 320)
    }
}

struct ActivityView: View {
    private struct HistoryRow: Identifiable {
        let entry: SQLHistoryEntry
        let source: String
        var id: UUID { entry.id }
    }

    let endpoint: String
    let historyScope: String
    let historyWritable: Bool
    @Binding var history: [SQLHistoryEntry]
    let otherHistories: () throws -> [(source: String, entries: [SQLHistoryEntry])]
    let readSessions: (() async throws -> QueryResult)?
    let openQuery: (SQLHistoryEntry) -> Void
    let clearHistory: (Bool) throws -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var snapshot: QueryResult?
    @State private var snapshotTime: Date?
    @State private var sessionWarning = ""
    @State private var historyWarning = ""
    @State private var loading = false
    @State private var search = ""
    @State private var allConnections = false
    @State private var archived: [(source: String, entries: [SQLHistoryEntry])] = []
    @State private var allHistoryReadable = true
    @State private var confirmingClear = false
    @State private var selectedSection: Section

    enum Section: String, Hashable {
        case sessions = "Server sessions"
        case history = "Query history"
    }

    init(endpoint: String, historyScope: String, historyWritable: Bool, history: Binding<[SQLHistoryEntry]>, section: Section,
         otherHistories: @escaping () throws -> [(source: String, entries: [SQLHistoryEntry])],
         readSessions: (() async throws -> QueryResult)?, openQuery: @escaping (SQLHistoryEntry) -> Void,
         clearHistory: @escaping (Bool) throws -> Void) {
        self.endpoint = endpoint
        self.historyScope = historyScope
        self.historyWritable = historyWritable
        _history = history
        self.otherHistories = otherHistories
        self.readSessions = readSessions
        self.openQuery = openQuery
        self.clearHistory = clearHistory
        _selectedSection = State(initialValue: section)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text("Activity").font(.title2.bold())
                if !endpoint.isEmpty { Text(endpoint).foregroundStyle(.secondary).lineLimit(1) }
                Spacer()
                Button("Done") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            Picker("Activity view", selection: $selectedSection) {
                Text(Section.sessions.rawValue).tag(Section.sessions)
                Text(Section.history.rawValue).tag(Section.history)
            }.pickerStyle(.segmented).labelsHidden()
            if selectedSection == .sessions { sessions } else { queryHistory }
        }.padding(18).frame(minWidth: 740, minHeight: 490)
            .task {
                if selectedSection == .sessions { await refresh() }
            }
            .alert("Clear query history?", isPresented: $confirmingClear) {
                Button("Cancel", role: .cancel) {}
                Button("Clear history", role: .destructive) {
                    historyWarning = ""
                    do { try clearHistory(allConnections) }
                    catch { historyWarning = error.localizedDescription }
                    if allConnections { reloadHistory() }
                }
            } message: {
                Text(allConnections ? "Clear query history from all connections and the scratch workspace?" :
                        "Remove \(history.count.formatted()) entries from the history for \(historyScope)?")
            }
    }

    private func reloadHistory() {
        do {
            archived = try otherHistories()
            allHistoryReadable = true
        } catch {
            archived = []
            allHistoryReadable = false
            if historyWarning.isEmpty { historyWarning = error.localizedDescription }
        }
    }

    private var sessions: some View {
        VStack(alignment: .leading, spacing: 9) {
            HStack {
                Text("Server sessions").font(.headline)
                Spacer()
                if loading { ProgressView().controlSize(.small) }
                Button("Refresh sessions") { Task { await refresh() } }
                    .disabled(loading || readSessions == nil)
            }
            if let snapshot, let snapshotTime {
                let counts = snapshot.sessionCounts
                HStack(spacing: 20) {
                    Text("\(counts.total.formatted()) sessions")
                    Text("\(counts.active.formatted()) active")
                    Text("\(counts.idle.formatted()) idle")
                    Text("\(counts.waiting.formatted()) waiting on locks")
                }.font(.callout.monospacedDigit())
                Text("Snapshot at \(snapshotTime.formatted(date: .omitted, time: .standard)) · Visibility follows your database role.\(snapshot.truncated ? " Only the first 200 rows are shown." : "")")
                    .font(.caption).foregroundStyle(.secondary)
                if snapshot.rows.isEmpty {
                    Text("No other sessions are visible to this role.").foregroundStyle(.secondary)
                    Spacer()
                } else {
                    sessionTable(snapshot)
                }
            } else {
                Text(readSessions == nil ? "Connect to PostgreSQL to inspect its sessions." :
                        "Refresh to take a snapshot of visible PostgreSQL sessions.")
                    .foregroundStyle(.secondary)
                Spacer()
            }
            if !sessionWarning.isEmpty { Text(sessionWarning).textSelection(.enabled).foregroundStyle(.secondary) }
        }
    }

    private func sessionTable(_ result: QueryResult) -> some View {
        ScrollView([.horizontal, .vertical]) {
            Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 8) {
                GridRow {
                    ForEach(result.columns.indices, id: \.self) { column in
                        Text(result.columns[column]).font(.headline)
                    }
                }
                ForEach(result.rows.indices, id: \.self) { row in
                    GridRow {
                        ForEach(result.rows[row].indices, id: \.self) { column in
                            let value = result.isNull(row: row, column: column) ? "—" : result.rows[row][column]
                            Text(value).lineLimit(2).help(value).textSelection(.enabled)
                                .frame(maxWidth: 440, alignment: .leading)
                        }
                    }
                }
            }.padding(8)
        }.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }

    private var queryHistory: some View {
        let filter = search.trimmingCharacters(in: .whitespacesAndNewlines)
        let current = history.map { HistoryRow(entry: $0, source: historyScope) }
        let entries = allConnections ? (current + archived.flatMap { group in
            group.entries.map { HistoryRow(entry: $0, source: group.source) }
        }).sorted { $0.entry.timestamp > $1.entry.timestamp } : current
        let matches = entries.filter { filter.isEmpty || $0.entry.sql.localizedCaseInsensitiveContains(filter) ||
            (allConnections && $0.source.localizedCaseInsensitiveContains(filter)) }
        return VStack(alignment: .leading, spacing: 9) {
            HStack {
                Picker("History scope", selection: $allConnections) {
                    Text("Current connection").tag(false)
                    Text("All connections").tag(true)
                }.labelsHidden().accessibilityLabel("History scope")
                    .onChange(of: allConnections) { all in
                        historyWarning = ""
                        if all { reloadHistory() }
                    }
                TextField("Search query history", text: $search).textFieldStyle(.roundedBorder)
                Button("Clear history…", role: .destructive) { confirmingClear = true }
                    .disabled(entries.isEmpty || !historyWritable || (allConnections && !allHistoryReadable))
            }
            Text("\(allConnections ? "All connections" : historyScope) · \(matches.count.formatted()) of \(entries.count.formatted()) entries")
                .font(.caption).foregroundStyle(.secondary)
            if matches.isEmpty {
                Text(entries.isEmpty ? "Run a query to start your history." : "No queries match this search.")
                    .foregroundStyle(.secondary)
                Spacer()
            } else {
                List(matches) { match in
                    let entry = match.entry
                    HStack {
                        VStack(alignment: .leading) {
                            Text(entry.sql).font(.system(.body, design: .monospaced)).lineLimit(2).help(entry.sql)
                            Text(allConnections ? "\(match.source) · \(historyDetail(entry))" : historyDetail(entry))
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                        Button("Open in new tab") {
                            openQuery(entry)
                            dismiss()
                        }
                    }
                }
            }
            if !historyWarning.isEmpty { Text(historyWarning).textSelection(.enabled).foregroundStyle(.secondary) }
        }
    }

    private func historyDetail(_ entry: SQLHistoryEntry) -> String {
        let result = entry.explained ? "Estimated plan" : "\(entry.rows.formatted()) rows"
        let detail = "\(result) · \(entry.timestamp.formatted())"
        guard let milliseconds = entry.elapsedMilliseconds else { return detail }
        return "\(detail) · \(milliseconds.formatted()) ms"
    }

    @MainActor private func refresh() async {
        guard let readSessions, !loading else { return }
        loading = true
        sessionWarning = ""
        defer { loading = false }
        do {
            let result = try await readSessions()
            guard !Task.isCancelled else { return }
            snapshot = result
            snapshotTime = Date()
        } catch {
            if !Task.isCancelled { sessionWarning = error.localizedDescription }
        }
    }
}
