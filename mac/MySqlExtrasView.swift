import SwiftUI

/// What the extras sheets' next read uses: the chosen column or table, the slider position or a change picked on the
/// line, and whether sleeping connections are hidden. Changed on the main actor only.
final class MySqlExtraInputs: ObservableObject, @unchecked Sendable {
    @Published var targets: [String] = []
    @Published var target = ""
    @Published var fraction = 1.0
    @Published var changes: [String] = []
    @Published var hideSleeping = true
    /// A change picked on the time travel line, used by the next read only.
    var moment = ""
}

/// Opens the MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel, replication,
/// schema objects and activity, each in an insight sheet.
struct MySqlExtrasMenu: View {
    let session: MySqlWorkspace
    enum Sheet: String, Identifiable { case histograms, travel, replication, objects, activity; var id: String { rawValue } }
    @State private var sheet: Sheet?
    @StateObject private var inputs = MySqlExtraInputs()

    var body: some View {
        Menu {
            Button("Histograms") { open(.histograms) }
            Button("Time travel") { open(.travel) }
            Button("Replication") { open(.replication) }
            Button("Objects") { open(.objects) }
            Button("Activity") { open(.activity) }
        } label: {
            Label("More", systemImage: "ellipsis.circle")
        }
        .fixedSize()
        .help("Histograms, time travel, replication, schema objects and activity")
        .accessibilityLabel("More MySQL and MariaDB views")
        .sheet(item: $sheet) { which in content(which) }
    }

    private func open(_ which: Sheet) {
        inputs.targets = []
        inputs.target = ""
        inputs.fraction = 1
        inputs.moment = ""
        inputs.changes = []
        sheet = which
    }

    @ViewBuilder private func content(_ which: Sheet) -> some View {
        switch which {
        case .histograms:
            InsightSheet(title: "Show the optimizer's column histograms", subtitle: "Column histograms",
                         load: { [session, inputs] in try await Self.histograms(session, inputs) }, figureHeight: 280,
                         tools: { [inputs] reload in AnyView(MySqlPickerTools(inputs: inputs, label: "Column with a histogram", reload: reload)) })
        case .travel:
            InsightSheet(title: "Show a system-versioned table as it was at a moment", subtitle: "Time travel",
                         load: { [session, inputs] in try await Self.travel(session, inputs) }, figureHeight: 120,
                         tools: { [inputs] reload in AnyView(MySqlTimeTravelTools(inputs: inputs, reload: reload)) },
                         expand: { [inputs] key in
                             // A tick on the line is a recorded change: show the table at exactly that moment.
                             guard key.hasPrefix("change:"), let index = Int(key.dropFirst(7)), inputs.changes.indices.contains(index) else { return }
                             inputs.moment = inputs.changes[index]
                         })
        case .replication:
            InsightSheet(title: "Show the server's replication role, channels, lag and errors", subtitle: "Replication",
                         load: { [session] in MySqlExtras.replicationReport(try await Task.detached { try session.replication() }.value) })
        case .objects:
            InsightSheet(title: "Show this database's routines, triggers, events and other schema objects", subtitle: "Routines, triggers, events and other objects",
                         load: { [session] in MySqlExtras.objectReport(try await Task.detached { try session.objects() }.value) })
        case .activity:
            InsightSheet(title: "Show what each connection is running", subtitle: "Connections and what they run",
                         load: { [session, inputs] in try await Self.activity(session, inputs) },
                         tools: { [inputs] reload in AnyView(MySqlActivityTools(inputs: inputs, reload: reload)) })
        }
    }

    @MainActor
    private static func histograms(_ session: MySqlWorkspace, _ inputs: MySqlExtraInputs) async throws -> InsightReport {
        let chosen = inputs.target
        let reading = try await Task.detached { try session.histograms(chosen: chosen) }.value
        let names = reading.histograms.map(\.name)
        inputs.targets = names
        inputs.target = names.contains(chosen) ? chosen : names.first ?? ""
        return MySqlExtras.histogramReport(reading)
    }

    @MainActor
    private static func travel(_ session: MySqlWorkspace, _ inputs: MySqlExtraInputs) async throws -> InsightReport {
        let table = inputs.target, fraction = inputs.fraction, moment = inputs.moment
        inputs.moment = ""
        let reading = try await Task.detached { try session.timeTravel(table: table, fraction: fraction, moment: moment) }.value
        inputs.targets = reading.tables
        inputs.target = reading.table
        inputs.changes = reading.changes.map(\.moment)
        if reading.rows != nil { inputs.fraction = reading.fraction }
        return MySqlExtras.timeTravelReport(reading)
    }

    @MainActor
    private static func activity(_ session: MySqlWorkspace, _ inputs: MySqlExtraInputs) async throws -> InsightReport {
        let hide = inputs.hideSleeping
        return MySqlExtras.activityReport(try await Task.detached { try session.activity(hideSleeping: hide) }.value)
    }
}

/// A column (histograms) to read; choosing another reads again.
struct MySqlPickerTools: View {
    @ObservedObject var inputs: MySqlExtraInputs
    let label: String
    let reload: () -> Void

    var body: some View {
        Picker(label, selection: Binding(get: { inputs.target }, set: { inputs.target = $0; reload() })) {
            ForEach(inputs.targets, id: \.self) { Text($0).tag($0) }
        }
        .frame(maxWidth: 360)
        .disabled(inputs.targets.isEmpty)
    }
}

/// The time travel inputs: a system-versioned table and a moment between its earliest change and now. The slider
/// reads when it is let go, not on every step of a drag.
struct MySqlTimeTravelTools: View {
    @ObservedObject var inputs: MySqlExtraInputs
    let reload: () -> Void

    var body: some View {
        HStack(spacing: 12) {
            Picker("System-versioned table", selection: Binding(get: { inputs.target }, set: { inputs.target = $0; inputs.fraction = 1; reload() })) {
                ForEach(inputs.targets, id: \.self) { Text($0).tag($0) }
            }
            .frame(maxWidth: 300)
            .disabled(inputs.targets.isEmpty)
            Slider(value: $inputs.fraction, in: 0...1, onEditingChanged: { editing in
                if !editing { reload() }
            })
            .frame(minWidth: 320)
            .disabled(inputs.changes.isEmpty)
            .accessibilityLabel("Moment to show the table at")
            .help("Moment, from the earliest change to now")
        }
    }
}

/// Whether sleeping (idle) connections are listed; changing it reads again.
struct MySqlActivityTools: View {
    @ObservedObject var inputs: MySqlExtraInputs
    let reload: () -> Void

    var body: some View {
        Toggle("Hide sleeping connections", isOn: Binding(get: { inputs.hideSleeping }, set: { inputs.hideSleeping = $0; reload() }))
    }
}
