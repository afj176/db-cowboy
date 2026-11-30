import AppKit
import Charts
import SwiftUI
import UniformTypeIdentifiers

struct ResultChart: View {
    let result: QueryResult
    let onSave: ((ChartDefinition) -> Void)?
    @Environment(\.dismiss) private var dismiss
    @State private var settings: ChartDefinition
    @State private var exportError = ""
    private var kind: ResultChartKind { settings.kind }
    private var palette: [Color] {
        settings.palette.colors.map { rgb in
            Color(red: Double(rgb >> 16) / 255, green: Double(rgb >> 8 & 255) / 255, blue: Double(rgb & 255) / 255)
        }
    }

    init(result: QueryResult, initial: ChartDefinition? = nil, resultSet: Int = 0, save: ((ChartDefinition) -> Void)? = nil) {
        self.result = result
        self.onSave = save
        var suggested = ChartDefinition(resultSet: resultSet, category: ChartColumn(result.columns, 0))
        if initial == nil {
            let candidates = result.columns.indices.filter { column in
                let values = result.rows.indices.filter { !result.isNull(row: $0, column: column) }
                return !values.isEmpty && values.allSatisfy {
                    Double(result.rows[$0][column]).map(\.isFinite) == true
                }
            }
            if let index = candidates.first(where: { $0 != 0 }) ?? candidates.first,
               let column = ChartColumn(result.columns, index) { suggested.measures = [column] }
        }
        _settings = State(initialValue: initial ?? suggested)
    }

    private var dataset: ResultChartData {
        let usesSplit = kind != .donut && kind != .number
        var references = settings.measures
        if kind != .number, let category = settings.category { references.append(category) }
        if usesSplit, let split = settings.split { references.append(split) }
        let missing = references.filter { $0.index(in: result.columns) == nil }
        guard missing.isEmpty else {
            return ResultChartData(message: "Missing columns: " + missing.map(\.name).joined(separator: ", ") + ". Update the mappings.")
        }
        return ResultChartModel.plot(result, kind: kind, category: settings.category?.index(in: result.columns) ?? -1,
                              measures: settings.measures.compactMap { $0.index(in: result.columns) },
                              split: usesSplit ? settings.split?.index(in: result.columns) ?? -1 : -1,
                              aggregate: settings.aggregate, axis: settings.axis, order: settings.order)
    }

    var body: some View {
        let data = dataset
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text("Result chart").font(.title2.bold())
                Spacer()
                Button("Export PNG", action: exportPNG).disabled(data.points.isEmpty)
                Button("Export SVG", action: exportSVG).disabled(data.points.isEmpty)
                if let onSave {
                    Button("Save chart") { onSave(settings); dismiss() }
                }
                Button("Done") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            HStack {
                Picker("Type", selection: $settings.kind) {
                    ForEach(ResultChartKind.allCases) { Text($0.rawValue).tag($0) }
                }
                Picker("Aggregate", selection: $settings.aggregate) {
                    ForEach(ResultChartAggregate.allCases) { option in
                        Text(option.rawValue).tag(option)
                    }
                }.disabled(kind == .scatter)
                Picker("Axis", selection: $settings.axis) {
                    ForEach(ResultChartAxis.allCases) { Text($0.rawValue).tag($0) }
                }.disabled(kind == .number)
                Picker("Order", selection: $settings.order) {
                    ForEach(ResultChartOrder.allCases) { Text($0.rawValue).tag($0) }
                }.disabled(kind == .number)
            }
            HStack {
                Picker("X", selection: $settings.category) {
                    Text("Choose").tag(ChartColumn?.none)
                    if let selected = settings.category, selected.index(in: result.columns) == nil {
                        Text("Missing · \(selected.name)").tag(Optional(selected))
                    }
                    columns
                }.disabled(kind == .number)
                Menu(settings.measures.isEmpty ? "Values" : "\(settings.measures.count) values") {
                    ForEach(result.columns.indices, id: \.self) { index in
                        if let column = ChartColumn(result.columns, index) {
                            Toggle(columnLabel(column), isOn: Binding(get: { settings.measures.contains(column) }, set: { enabled in
                                if enabled { settings.measures.append(column) }
                                else { settings.measures.removeAll { $0 == column } }
                            }))
                        }
                    }
                    ForEach(Array(settings.measures.enumerated()), id: \.offset) { _, column in
                        if column.index(in: result.columns) == nil {
                            Button("Remove missing · \(column.name)") {
                                settings.measures.removeAll { $0 == column }
                            }
                        }
                    }
                }
                Picker("Series", selection: $settings.split) {
                    Text("None").tag(ChartColumn?.none)
                    if let selected = settings.split, selected.index(in: result.columns) == nil {
                        Text("Missing · \(selected.name)").tag(Optional(selected))
                    }
                    columns
                }.disabled(kind == .number || kind == .donut)
            }
            HStack {
                TextField("Chart title", text: $settings.title).textFieldStyle(.roundedBorder)
                TextField("Unit", text: $settings.unit).textFieldStyle(.roundedBorder).frame(maxWidth: 135)
                Picker("Colors", selection: $settings.palette) {
                    ForEach(ResultChartPalette.allCases) { Text($0.rawValue).tag($0) }
                }
                Toggle("Legend", isOn: $settings.legend)
            }
            titledPlot(data).frame(maxWidth: .infinity, maxHeight: .infinity)
            Text("\(result.rows.count) loaded rows\(result.truncated ? " · preview limited" : "")")
                .foregroundStyle(.secondary)
            if !exportError.isEmpty { Text(exportError).foregroundStyle(.red) }
        }
        .padding(20).frame(minWidth: 680, minHeight: 460)
        .onChange(of: kind) { next in
            if next == .scatter { settings.aggregate = .raw }
            else if settings.aggregate == .raw && (next == .donut || next == .number) { settings.aggregate = .sum }
        }
    }

    private var columns: some View {
        ForEach(result.columns.indices, id: \.self) { index in
            if let column = ChartColumn(result.columns, index) {
                Text(columnLabel(column)).tag(Optional(column))
            }
        }
    }

    private func columnLabel(_ column: ChartColumn) -> String {
        column.occurrence == 0 ? column.name : "\(column.name) (\(column.occurrence + 1))"
    }

    private func titledPlot(_ data: ResultChartData) -> some View {
        VStack(alignment: .leading) {
            if !settings.title.isEmpty { Text(settings.title).font(.headline).lineLimit(1) }
            if !settings.unit.isEmpty { Text(settings.unit).font(.caption).foregroundStyle(.secondary) }
            plot(data).frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }

    private struct Mark: Identifiable {
        let point: ResultChartPoint
        let path: Int
        var id: Int { point.id }
    }

    private func marks(_ points: [ResultChartPoint]) -> [Mark] {
        var path = 0
        var prior: String?
        return points.compactMap { point in
            if prior != point.series || point.gap { path += 1 }
            prior = point.series
            return point.gap ? nil : Mark(point: point, path: path)
        }
    }

    @ViewBuilder private func plot(_ dataset: ResultChartData) -> some View {
        let data = dataset.points
        if data.isEmpty {
            Text(dataset.message).foregroundStyle(.secondary)
        } else if kind == .number {
            ScrollView {
                LazyVGrid(columns: [GridItem(.adaptive(minimum: 184))], spacing: 16) {
                    ForEach(data) { point in
                        VStack {
                            Text(point.label).foregroundStyle(.secondary)
                            Text(point.gap ? "∅" : point.value.formatted())
                                .font(.system(size: 38, weight: .semibold, design: .rounded))
                        }.padding(12)
                    }
                }
            }
        } else if kind == .donut {
            donut(data.filter { !$0.gap })
        } else {
            let ticks = axisTicks(data, axis: dataset.axis)
            Chart(marks(data)) { mark in
                let point = mark.point
                switch kind {
                case .scatter:
                    PointMark(x: .value("X", point.x), y: .value("Value", point.value))
                        .foregroundStyle(by: .value("Series", point.series))
                case .line:
                    LineMark(x: .value("X", point.x), y: .value("Value", point.value), series: .value("Segment", mark.path))
                        .foregroundStyle(by: .value("Series", point.series))
                        .symbol(.circle)
                case .area:
                    AreaMark(x: .value("X", point.x), y: .value("Value", point.value),
                             series: .value("Segment", mark.path), stacking: .unstacked)
                        .foregroundStyle(by: .value("Series", point.series))
                    PointMark(x: .value("X", point.x), y: .value("Value", point.value))
                        .foregroundStyle(by: .value("Series", point.series)).symbolSize(20)
                case .bar:
                    BarMark(x: .value("X", point.x), y: .value("Value", point.value))
                        .position(by: .value("Series", point.series))
                        .foregroundStyle(by: .value("Series", point.series))
                case .stacked:
                    BarMark(x: .value("X", point.x), y: .value("Value", point.value))
                        .foregroundStyle(by: .value("Series", point.series))
                case .donut, .number:
                    PointMark(x: .value("X", point.label), y: .value("Value", point.value))
                }
            }
            .chartXScale(domain: .automatic(includesZero: false,
                                            reversed: dataset.axis != .category && settings.order == .descending))
            .chartXAxis {
                if dataset.axis == .numeric {
                    AxisMarks()
                } else {
                    AxisMarks(values: ticks.map(\.x)) { tick in
                        AxisGridLine()
                        AxisTick()
                        AxisValueLabel {
                            if let x = tick.as(Double.self), let label = ticks.first(where: { $0.x == x })?.label {
                                Text(label)
                            }
                        }
                    }
                }
            }
            .chartForegroundStyleScale(range: palette)
            .chartLegend(settings.legend ? .visible : .hidden)
        }
    }

    private func axisTicks(_ points: [ResultChartPoint], axis: ResultChartAxis) -> [ResultChartPoint] {
        var visited: Set<Double> = []
        var ticks = points.sorted { $0.x < $1.x }.filter { visited.insert($0.x).inserted }
        if axis == .time && Set(ticks.map { $0.label.prefix(10) }).count == ticks.count {
            for index in ticks.indices { ticks[index].label = String(ticks[index].label.prefix(10)) }
        }
        let strideLength = max(1, (ticks.count + 7) / 8)
        return ticks.enumerated().filter { $0.offset % strideLength == 0 }.map(\.element)
    }

    @ViewBuilder private func donut(_ data: [ResultChartPoint]) -> some View {
        let total = data.reduce(0) { $0 + $1.value }
        if !total.isFinite || total <= 0 || data.contains(where: { $0.value < 0 }) {
            Text("A donut requires nonnegative values and a positive total.").foregroundStyle(.secondary)
        } else {
            HStack(spacing: 24) {
                ZStack {
                    ForEach(data.indices, id: \.self) { index in
                        let start = data.prefix(index).reduce(0) { $0 + $1.value } / total
                        Circle().trim(from: start, to: min(1, start + data[index].value / total))
                            .stroke(palette[index % palette.count], lineWidth: 34)
                            .rotationEffect(.degrees(-90))
                    }
                }.padding(20).aspectRatio(1, contentMode: .fit).accessibilityHidden(true)
                if settings.legend {
                    ScrollView {
                        VStack(alignment: .leading) {
                            ForEach(Array(data.enumerated()), id: \.element.id) { index, point in
                                Label("\(point.label) · \(point.value.formatted())", systemImage: "circle.fill")
                                    .foregroundStyle(palette[index % palette.count])
                            }
                        }
                    }.frame(minWidth: 150)
                }
            }
        }
    }

    @MainActor private func exportPNG() {
        let renderer = ImageRenderer(content: titledPlot(dataset).frame(width: 1000, height: 500).padding(24)
            .background(Color(nsColor: .windowBackgroundColor)))
        renderer.scale = 2
        guard let image = renderer.cgImage, let data = NSBitmapImageRep(cgImage: image)
            .representation(using: .png, properties: [:]) else {
            exportError = "Could not render the chart."
            return
        }
        save(data, as: .png, filename: "chart.png")
    }

    @MainActor private func exportSVG() {
        let data = dataset
        let svg = ResultChartSVG.render(data.points, kind: kind, showSeries: settings.legend,
                                        axis: data.axis, reverseX: data.axis != .category && settings.order == .descending,
                                        title: settings.title, unit: settings.unit, palette: settings.palette)
        save(Data(svg.utf8), as: .svg, filename: "chart.svg")
    }

    @MainActor private func save(_ data: Data, as type: UTType, filename: String) {
        let panel = NSSavePanel()
        panel.allowedContentTypes = [type]
        panel.nameFieldStringValue = filename
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try data.write(to: url, options: .atomic)
            exportError = ""
        } catch {
            exportError = error.localizedDescription
        }
    }
}
