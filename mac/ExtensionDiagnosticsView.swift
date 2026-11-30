import SwiftUI

struct ExtensionDiagnosticsView: View {
    let name, address, password: String
    let back: () -> Void

    @State private var footprint: ExtensionFootprint?
    @State private var settings: QueryResult?
    @State private var footprintError = ""
    @State private var settingsError = ""
    @State private var busy = true
    @State private var request = UUID()

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Button("Back", action: back).keyboardShortcut(.cancelAction)
                Text("\(name) · Footprint and settings").font(.title2.bold())
                Spacer()
                Label("Read only", systemImage: "lock")
                Button { request = UUID() } label: { Image(systemName: "arrow.clockwise") }
                    .accessibilityLabel("Refresh footprint and settings").disabled(busy)
            }
            if busy {
                ProgressView("Reading PostgreSQL…").frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                TabView {
                    section(footprint?.counts, error: footprintError, empty: "No objects are recorded for this extension.")
                        .tabItem { Text("Objects") }
                    section(footprint?.columns, error: footprintError, empty: "No readable columns use this extension’s types.")
                        .tabItem { Text("Columns") }
                    section(footprint?.indexes, error: footprintError, empty: "No readable tables have an index that uses this extension.")
                        .tabItem { Text("Indexes") }
                    if name == "vector" || name == "vectorscale" {
                        indexSizes.tabItem { Text("Index size") }
                    }
                    section(settings, error: settingsError, empty: "There are no registered settings for this extension in this session.")
                        .tabItem { Text("Settings") }
                }
            }
        }.padding(16).frame(minWidth: 700, minHeight: 470)
            .task(id: request) { await load() }
    }

    @ViewBuilder
    private var indexSizes: some View {
        let rows = Array((footprint?.indexes.rows ?? []).filter { ["hnsw", "ivfflat", "diskann"].contains($0[2]) }.prefix(15))
        if !footprintError.isEmpty || rows.isEmpty {
            section(nil, error: footprintError, empty: "No readable tables have an approximate vector index.")
        } else {
            let largest = max(1, Double(rows[0][4]) ?? 0)
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    Text("Largest approximate vector indexes").font(.headline)
                    ForEach(rows.indices, id: \.self) { index in
                        let row = rows[index]
                        ProgressView(value: Double(row[4]) ?? 0, total: largest) {
                            HStack {
                                Text("\(row[1]) · \(row[0])")
                                Spacer()
                                Text(row[3]).monospacedDigit()
                            }
                        }.accessibilityValue(Text(row[3]))
                        Text([row[2], row[5], row[6], row[7], "\(row[8]) scans"].joined(separator: " · "))
                            .font(.caption).foregroundStyle(.secondary)
                    }
                }.padding(8)
            }
        }
    }

    @ViewBuilder
    private func section(_ rows: QueryResult?, error: String, empty: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            if !error.isEmpty {
                Text(error).textSelection(.enabled).frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if let rows, !rows.rows.isEmpty {
                SqlResultTable(output: rows)
                if rows.truncated { Text("Showing the first \(rows.rows.count) rows.").foregroundStyle(.secondary) }
            } else {
                Text(empty).foregroundStyle(.secondary).frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }.padding(8)
    }

    @MainActor
    private func load() async {
        busy = true
        let name = name, address = address, password = password
        let worker = Task.detached {
            let footprint = Result { try Database.extensionFootprint(name, uri: address, password: password) }
            let settings = Result { try Database.extensionSettings(name, uri: address, password: password) }
            return (footprint, settings)
        }
        let (objects, configuration) = await worker.value
        guard !Task.isCancelled else { return }
        switch objects {
        case .success(let value): footprint = value; footprintError = ""
        case .failure(let error): footprint = nil; footprintError = error.localizedDescription
        }
        switch configuration {
        case .success(let value): settings = value; settingsError = ""
        case .failure(let error): settings = nil; settingsError = error.localizedDescription
        }
        busy = false
    }
}
