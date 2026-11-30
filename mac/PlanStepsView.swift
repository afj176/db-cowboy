import SwiftUI

/// Draws a query plan as steps in the order the engine runs them, indented under the step that contains them. Full
/// scans are marked with a hint. Every non-PostgreSQL engine's plan uses this view.
struct PlanStepsView: View {
    let steps: [PlanStep]
    var summary: [String] = []
    var rowsLabel = "rows"
    @Environment(\.trail) private var theme

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                TrailCaps("Plan · steps in the order the engine runs them").padding(.bottom, 6)
                ForEach(steps) { step in
                    HStack(alignment: .firstTextBaseline, spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(step.label).font(.trail(13.5, .semibold))
                                .foregroundStyle(step.fullScan ? theme.accent : Color.primary)
                            ForEach([step.detail, step.note,
                                     step.fullScan ? "Reads every row. An index on the filtered columns would avoid this." : ""]
                                        .filter { !$0.isEmpty }, id: \.self) { line in
                                Text(line).font(.trail(12)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                            }
                        }
                        Spacer()
                        Text(step.rows.map { "\(Int($0.rounded()).formatted()) \(rowsLabel)" } ?? "")
                            .font(.trail(12.5)).foregroundStyle(.secondary).frame(width: 100, alignment: .trailing)
                        Text(step.cost.map { String(format: "cost %.1f", $0) } ?? "")
                            .font(.trail(12.5)).foregroundStyle(.secondary).frame(width: 100, alignment: .trailing)
                    }
                    .padding(.vertical, 8).padding(.leading, 12 + CGFloat(step.depth) * 20).padding(.trailing, 12)
                    .accessibilityElement(children: .combine)
                    Divider()
                }
                if !summary.isEmpty {
                    VStack(alignment: .leading, spacing: 4) {
                        TrailCaps("Summary")
                        ForEach(summary, id: \.self) { Text($0) }
                    }
                    .font(.trail(12.5)).foregroundStyle(.secondary).padding(.top, 14)
                }
            }
            .padding(12)
        }
        .trailPanel()
        .accessibilityLabel("Query plan")
    }
}

/// The Chart button for an engine's results: opens the chart builder on the rows on screen.
struct EngineChartButton: View {
    let result: QueryResult
    @State private var charting: QueryResult?

    var body: some View {
        Button { charting = result } label: { Label("Chart", systemImage: "chart.bar.xaxis") }
            .help("Chart the rows on this page: bar, line, area, scatter, donut or a single number")
            .disabled(result.columns.isEmpty || result.rows.isEmpty)
            .sheet(item: Binding(get: { charting.map(ChartSheet.init) }, set: { if $0 == nil { charting = nil } })) { sheet in
                ResultChart(result: sheet.result)
            }
    }

    private struct ChartSheet: Identifiable {
        let result: QueryResult
        var id: UUID { result.presentationID }
    }
}
