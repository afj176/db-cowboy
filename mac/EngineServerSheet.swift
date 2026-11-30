import SwiftUI

/// The Server button every engine workspace shares: opens what the server says about itself and what is running on it.
struct EngineServerButton: View {
    let title: String
    let load: @Sendable () async throws -> ServerOverview
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Server", systemImage: "server.rack") }
            .help("Version, uptime, connections and what is running on the server now")
            .accessibilityLabel("Show the \(title) server status and activity")
            .sheet(isPresented: $showing) { EngineServerSheet(title: title, load: load) }
    }
}

struct EngineServerSheet: View {
    let title: String
    let load: @Sendable () async throws -> ServerOverview
    @Environment(\.dismiss) private var dismiss
    @State private var overview: ServerOverview?
    @State private var problem = ""
    @State private var loading = false
    @State private var readAt: Date?
    @State private var options = ResultGridOptions()

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text(title).font(.trail(18, .semibold))
                    Text(readAt.map { "Read at \($0.formatted(date: .omitted, time: .standard))" } ?? "Reading…")
                        .font(.trail(12)).foregroundStyle(.secondary)
                }
                Spacer()
                Button("Refresh") { Task { await refresh() } }.disabled(loading)
                Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
            }
            if !problem.isEmpty {
                Text(problem).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            if let overview {
                Grid(alignment: .leading, horizontalSpacing: 24, verticalSpacing: 8) {
                    ForEach(overview.facts) { fact in
                        GridRow {
                            Text(fact.name).foregroundStyle(.secondary)
                            Text(fact.value).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                .font(.trail(13))
                .padding(14)
                .frame(maxWidth: .infinity, alignment: .leading)
                .trailPanel()
                TrailCaps("Activity")
                Text(overview.note).font(.trail(12.5)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                SqlResultTable(output: overview.activity, options: $options)
                    .frame(minHeight: 200)
                    .padding(8)
                    .trailPanel()
            } else if loading {
                ProgressView().frame(maxWidth: .infinity)
            }
        }
        .padding(20)
        .frame(minWidth: 720, minHeight: 520)
        .task { await refresh() }
    }

    private func refresh() async {
        loading = true
        defer { loading = false }
        do {
            overview = try await load()
            problem = ""
            readAt = Date()
        } catch {
            problem = error.localizedDescription
        }
    }
}
