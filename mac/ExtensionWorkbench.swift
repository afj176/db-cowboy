import SwiftUI

struct ExtensionWorkbench: View {
    let name: String
    let page: ExtensionInsight
    let address: String
    let password: String
    let endpoint: String
    let back: () -> Void
    let openSQL: (String) -> Void
    let updateInstalled: ([String]) -> Void
    @State private var section = 0
    @State private var selected: Int?
    @State private var first = "postgres"
    @State private var second = "postgers"
    @State private var result = QueryResult()
    @State private var showChart = true
    @State private var points: [CGPoint] = []
    @State private var busy = false
    @State private var error = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Button("Back", action: back)
                Text(page.title).font(.title2.bold())
                Spacer()
                Text(endpoint).foregroundStyle(.secondary)
                Label("Read-only", systemImage: "lock")
            }
            Text(page.note).foregroundStyle(.secondary)
            HStack {
                if page.sections.count > 1 {
                    Picker("View", selection: $section) {
                        ForEach(page.sections.indices, id: \.self) { Text(page.sections[$0].title).tag($0) }
                    }.pickerStyle(.segmented)
                }
                if name == "pg_trgm" {
                    TextField("First text", text: $first)
                    TextField("Second text", text: $second)
                }
                Button(name == "pg_trgm" ? "Compare" : "Refresh") { Task { await load() } }
                if name == "postgis" {
                    Button("Plot sample") { Task { await plot() } }.disabled(selected == nil)
                }
                if name == "pg_stat_statements" && section == 0 {
                    Button("Open as SQL draft") {
                        if let sql = selectedStatement { openSQL(sql) }
                    }.disabled(selectedStatement == nil)
                }
            }.disabled(busy)
            if busy { ProgressView().controlSize(.small) }
            if !error.isEmpty { Text(error).foregroundStyle(.secondary).textSelection(.enabled) }
            if name == "pg_trgm", let row = result.rows.first {
                trigramResult(row)
            } else if !points.isEmpty {
                spatialPlot
                table
            } else if result.columns.isEmpty {
                Spacer()
            } else {
                if let definition = page.sections[section].chart {
                    chart(definition)
                }
                table
            }
        }
        .padding(16).frame(minWidth: 760, minHeight: 480)
        .task(id: section) { await load() }
    }

    @ViewBuilder
    private func chart(_ definition: ExtensionInsight.Chart) -> some View {
        let bars = definition.bars(result.rows)
        if !bars.isEmpty {
            let maximum = max(1e-9, bars.map(\.value).max() ?? 0)
            DisclosureGroup(definition.title, isExpanded: $showChart) {
                ScrollView {
                    VStack(alignment: .leading, spacing: 10) {
                        ForEach(bars.indices, id: \.self) { index in
                            let bar = bars[index]
                            ProgressView(value: bar.value, total: maximum) {
                                HStack {
                                    Text(bar.label).lineLimit(1).help(bar.label)
                                    Spacer()
                                    Text(bar.display).monospacedDigit()
                                }
                            }.accessibilityValue(Text(bar.display))
                        }
                    }.padding(.vertical, 4)
                }.frame(maxHeight: 200)
            }
        }
    }

    private var selectedStatement: String? {
        guard let selected, result.rows.indices.contains(selected), let sql = result.rows[selected].first,
              sql != "NULL", sql != "<insufficient privilege>", !sql.isEmpty else { return nil }
        return sql
    }

    private var table: some View {
        VStack(alignment: .leading) {
            if result.rows.isEmpty { Text("No rows visible in this view.").foregroundStyle(.secondary) }
            ScrollView([.horizontal, .vertical]) {
                Grid(alignment: .topLeading, horizontalSpacing: 14, verticalSpacing: 6) {
                    GridRow {
                        if name == "postgis" || (name == "pg_stat_statements" && section == 0) { Text("Row").bold() }
                        ForEach(result.columns.indices, id: \.self) { Text(result.columns[$0]).bold() }
                    }
                    ForEach(result.rows.indices, id: \.self) { index in
                        GridRow {
                            if name == "postgis" || (name == "pg_stat_statements" && section == 0) {
                                Button(selected == index ? "Selected" : "Select") {
                                    selected = index
                                    points = []
                                }.accessibilityLabel("Select row \(index + 1)")
                            }
                            ForEach(result.rows[index].indices, id: \.self) { column in
                                Text(result.rows[index][column]).font(.system(.caption, design: .monospaced))
                                    .textSelection(.enabled).lineLimit(4).frame(maxWidth: column == 0 ? 360 : 230, alignment: .leading)
                            }
                        }
                    }
                }
            }
        }
    }

    private func trigramResult(_ row: [String]) -> some View {
        let left = decodeTrigrams(row[4]), right = decodeTrigrams(row[5])
        let shared = Set(left).intersection(right)
        return ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                Text("Similarity \(row[0]) · Word similarity \(row[1]) · \(row[6]) shared trigrams").font(.headline)
                if row[2] != "NULL" {
                    Text(row[3] == "t" ? "Meets the match threshold of \(row[2])." : "Below the match threshold of \(row[2]).")
                }
                trigramChips("First text", values: left, shared: shared)
                trigramChips("Second text", values: right, shared: shared)
            }.frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private func decodeTrigrams(_ text: String) -> [String] {
        text.split(separator: "\u{1F}").map(String.init)
    }

    private func trigramChips(_ heading: String, values: [String], shared: Set<String>) -> some View {
        VStack(alignment: .leading) {
            Text(heading).font(.caption.bold())
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 52))], alignment: .leading) {
                ForEach(values, id: \.self) { value in
                    Text(value.replacingOccurrences(of: " ", with: "·"))
                        .font(.system(.caption, design: .monospaced)).padding(5)
                        .background(shared.contains(value) ? Color.teal.opacity(0.3) : Color.secondary.opacity(0.12), in: Capsule())
                        .accessibilityAddTraits(shared.contains(value) ? .isSelected : [])
                }
            }
        }
    }

    private var spatialPlot: some View {
        let minX = points.map(\.x).min() ?? 0, maxX = points.map(\.x).max() ?? 0
        let minY = points.map(\.y).min() ?? 0, maxY = points.map(\.y).max() ?? 0
        let srid = selected.map { result.rows[$0][4] } ?? "—"
        return VStack(alignment: .leading) {
            Text("\(points.count) centroids · SRID \(srid) · first 1,000 non-NULL rows").font(.caption)
            Canvas { context, size in
                let width = max(1e-12, maxX - minX), height = max(1e-12, maxY - minY)
                let scale = min(max(1, size.width - 24) / width, max(1, size.height - 24) / height)
                var dots = Path()
                for point in points {
                    let x = size.width / 2 + (point.x - (minX + maxX) / 2) * scale
                    let y = size.height / 2 - (point.y - (minY + maxY) / 2) * scale
                    dots.addEllipse(in: CGRect(x: x - 2.5, y: y - 2.5, width: 5, height: 5))
                }
                context.fill(dots, with: .color(.teal))
            }.frame(height: 180).background(Color.secondary.opacity(0.08))
                .accessibilityLabel("Spatial sample, X \(minX) to \(maxX), Y \(minY) to \(maxY)")
        }
    }

    private func load() async {
        guard !busy else { return }
        busy = true
        selected = nil
        points = []
        result = QueryResult()
        error = ""
        let selectedSection = section, a = String(first.prefix(200)), b = String(second.prefix(200))
        defer { busy = false }
        do {
            let snapshot = try await Task.detached {
                try Database.refreshExtensionInsight(name, section: selectedSection, uri: address, password: password, first: a, second: b)
            }.value
            guard !Task.isCancelled else { return }
            updateInstalled(snapshot.installed)
            if let response = snapshot.result { result = try response.get() }
        } catch {
            if !Task.isCancelled { self.error = error.localizedDescription }
        }
    }

    private func plot() async {
        guard !busy, let selected, result.rows.indices.contains(selected) else { return }
        busy = true
        error = ""
        points = []
        let layer = result.rows[selected]
        defer { busy = false }
        do {
            let sample = try await Task.detached { try Database.spatialSample(layer, uri: address, password: password) }.value
            points = sample.rows.compactMap { row in
                guard let x = Double(row[0]), let y = Double(row[1]), x.isFinite, y.isFinite else { return nil }
                return CGPoint(x: x, y: y)
            }
            if points.isEmpty { error = "No non-empty geometries in this sample." }
        } catch { self.error = error.localizedDescription }
    }
}
