import Foundation

enum ResultChartKind: String, CaseIterable, Identifiable, Codable {
    case bar = "Bar", stacked = "Stacked bar", line = "Line", area = "Area"
    case scatter = "Scatter", donut = "Donut", number = "Big number"

    var id: Self { self }
}

enum ResultChartAggregate: String, CaseIterable, Identifiable, Codable {
    case sum = "Sum", average = "Average", count = "Count", raw = "Raw"

    var id: Self { self }
}

enum ResultChartAxis: String, CaseIterable, Identifiable, Codable {
    case auto = "Auto", category = "Category", numeric = "Numeric", time = "Time"
    var id: Self { self }
}

enum ResultChartOrder: String, CaseIterable, Identifiable, Codable {
    case ascending = "X ascending", descending = "X descending", result = "Result order"
    var id: Self { self }
}

enum ResultChartPalette: String, Codable, CaseIterable, Identifiable {
    case cowboy = "Cowboy", ocean = "Ocean"
    var id: Self { self }
    var colors: [UInt32] {
        switch self {
        case .cowboy: return [0x0B887E, 0xCE6A24, 0x6159B1, 0x4A8A40, 0xBD477D, 0x3978AF]
        case .ocean: return [0x236D9C, 0x168477, 0x6F58AA, 0xAC526E, 0x9A7122, 0x3F7D9E]
        }
    }
}

struct ChartColumn: Codable, Hashable {
    let name: String
    var occurrence = 0

    init(name: String, occurrence: Int = 0) {
        self.name = name
        self.occurrence = occurrence
    }

    init?(_ columns: [String], _ index: Int) {
        guard columns.indices.contains(index) else { return nil }
        name = columns[index]
        occurrence = columns.prefix(index).filter { $0 == columns[index] }.count
    }

    func index(in columns: [String]) -> Int? {
        guard occurrence >= 0 else { return nil }
        return columns.indices.filter { columns[$0] == name }.dropFirst(occurrence).first
    }
}

struct ChartDefinition: Codable, Equatable, Identifiable {
    var id = UUID()
    var resultSet = 0
    var kind = ResultChartKind.bar
    var aggregate = ResultChartAggregate.sum
    var axis = ResultChartAxis.auto
    var order = ResultChartOrder.ascending
    var category: ChartColumn?
    var measures: [ChartColumn] = []
    var split: ChartColumn?
    var title = "Chart"
    var unit = ""
    var palette = ResultChartPalette.cowboy
    var legend = true

    var displayName: String { title.isEmpty ? kind.rawValue : title }
}

struct ResultChartPoint: Identifiable {
    var id: Int
    var label: String
    var series: String
    var x: Double = 0
    var value: Double
    var gap = false
}

struct ResultChartData {
    var points: [ResultChartPoint] = []
    var axis = ResultChartAxis.category
    var message = ""
}

enum ResultChartModel {
    private struct Group: Hashable {
        var label: String
        var split: String?
    }

    static func plot(_ result: QueryResult, kind: ResultChartKind, category: Int, measures: [Int], split: Int,
                     aggregate: ResultChartAggregate, axis: ResultChartAxis = .auto,
                     order: ResultChartOrder = .ascending) -> ResultChartData {
        func error(_ message: String) -> ResultChartData { ResultChartData(message: message) }
        guard !measures.isEmpty, measures.allSatisfy(result.columns.indices.contains) else {
            return error("Choose at least one value column.")
        }
        guard kind == .number || result.columns.indices.contains(category) else {
            return error("Choose an X column.")
        }
        if kind == .donut && (measures.count != 1 || split >= 0 || aggregate == .raw) {
            return error("Donut requires one aggregated measure and no series split.")
        }
        if kind == .number && aggregate == .raw { return error("Big number requires an aggregation.") }
        if kind == .scatter && aggregate != .raw { return error("Scatter requires Raw aggregation.") }

        func value(_ row: Int, _ column: Int) -> String? {
            result.isNull(row: row, column: column) ? nil : result.rows[row][column]
        }
        let indices = result.rows.indices.filter { kind == .number || value($0, category) != nil }
        var seen: Set<String> = []
        var labels = kind == .number ? ["Total"] : indices.compactMap { value($0, category) }.filter { seen.insert($0).inserted }
        let xValues = labels.map(number)
        let dates = labels.map(timestamp)
        let resolved: ResultChartAxis = kind == .number ? .category :
            axis != .auto ? axis : xValues.allSatisfy { $0 != nil } && !labels.isEmpty ? .numeric :
            dates.allSatisfy { $0 != nil } && !labels.isEmpty ? .time : .category
        if kind == .scatter && resolved != .numeric { return error("Scatter requires a numeric X axis.") }
        let positions = resolved == .numeric ? xValues : resolved == .time ? dates : labels.indices.map { Optional(Double($0)) }
        guard positions.allSatisfy({ $0 != nil }) else {
            return error("X contains values incompatible with the selected axis.")
        }
        var coordinates = Dictionary(uniqueKeysWithValues: zip(labels, positions.compactMap { $0 }))
        if order != .result {
            labels.sort {
                if resolved == .category { return order == .ascending ? $0 < $1 : $0 > $1 }
                let left = coordinates[$0, default: 0], right = coordinates[$1, default: 0]
                if left == right { return $0 < $1 }
                return order == .ascending ? left < right : left > right
            }
        }
        if resolved == .category {
            coordinates = Dictionary(uniqueKeysWithValues: labels.enumerated().map { ($0.element, Double($0.offset)) })
        }
        let splitEnabled = result.columns.indices.contains(split) && kind != .number
        var splits: [String?] = splitEnabled ? [] : [nil]
        var groups: [Group: [Int]] = [:]
        var seenSplits: Set<String?> = []
        var rowSplits: [String?: [Int]] = [:]
        for index in indices {
            let series = splitEnabled ? value(index, split) : nil
            if splitEnabled && seenSplits.insert(series).inserted { splits.append(series) }
            let label = kind == .number ? "Total" : result.rows[index][category]
            groups[Group(label: label, split: series), default: []].append(index)
            rowSplits[series, default: []].append(index)
        }
        guard splits.count * measures.count <= 24 else {
            return error("More than 24 series. Filter the results or choose a different series column.")
        }
        let marks = aggregate == .raw ? indices.count * measures.count : labels.count * splits.count * measures.count
        guard marks <= 12_000 else { return error("More than 12,000 plotted values. Aggregate or filter the results.") }
        var points: [ResultChartPoint] = []
        var titles: Set<String> = []
        for series in splits {
            for measure in measures {
                let name = result.columns[measure]
                let base = splitEnabled ? "\(name) · \(series ?? "∅")" : name
                var title = base
                var suffix = 2
                while !titles.insert(title).inserted {
                    title = "\(base) (\(suffix))"
                    suffix += 1
                }
                let observations: [(String, [Int])]
                if aggregate == .raw {
                    var source = rowSplits[series, default: []]
                    if order != .result {
                        source.sort {
                            let a = coordinates[result.rows[$0][category], default: 0]
                            let b = coordinates[result.rows[$1][category], default: 0]
                            return a == b ? $0 < $1 : resolved == .category || order == .ascending ? a < b : a > b
                        }
                    }
                    observations = source.map { (result.rows[$0][category], [$0]) }
                } else {
                    observations = labels.map { ($0, groups[Group(label: $0, split: series), default: []]) }
                }
                for (label, rows) in observations {
                    let values = rows.compactMap { value($0, measure).flatMap(number) }
                    let divisor = aggregate == .average ? Double(max(values.count, 1)) : 1
                    let amount = aggregate == .count ? Double(rows.count) : values.reduce(0) { $0 + $1 / divisor }
                    let gap = rows.isEmpty || (aggregate != .count && values.isEmpty) || !amount.isFinite
                    points.append(ResultChartPoint(id: points.count, label: kind == .number ? name : label,
                        series: title, x: coordinates[label, default: 0], value: gap ? 0 : amount, gap: gap))
                }
            }
        }
        guard points.contains(where: { !$0.gap }) else {
            return error("No plottable values. Choose numeric measures or Count rows.")
        }
        if kind == .donut && (points.contains { !$0.gap && $0.value < 0 } || !points.contains { !$0.gap && $0.value > 0 }) {
            return error("Donut requires nonnegative values and a positive total.")
        }
        return ResultChartData(points: points, axis: resolved)
    }

    private static func number(_ text: String) -> Double? {
        guard let value = Double(text.trimmingCharacters(in: .whitespacesAndNewlines)), value.isFinite else { return nil }
        return value
    }

    private static func timestamp(_ text: String) -> Double? {
        guard text.count >= 10, text.prefix(10).range(of: #"^\d{4}-\d{2}-\d{2}$"#, options: .regularExpression) != nil else { return nil }
        var iso = text
        if iso.count == 10 { iso += "T00:00:00Z" }
        else {
            let separator = iso.index(iso.startIndex, offsetBy: 10)
            if iso[separator] == " " { iso.replaceSubrange(separator...separator, with: "T") }
            let time = iso.dropFirst(11)
            if let zone = time.firstIndex(where: { $0 == "+" || $0 == "-" }) {
                if iso[zone...].count == 3 { iso += ":00" }
                else if iso[zone...].count == 5 {
                    iso.insert(":", at: iso.index(zone, offsetBy: 3))
                }
            } else if !iso.hasSuffix("Z") { iso += "Z" }
        }
        let formatter = ISO8601DateFormatter()
        if iso.contains(".") { formatter.formatOptions.insert(.withFractionalSeconds) }
        return formatter.date(from: iso)?.timeIntervalSince1970
    }

    static func check() throws {
        let fixture = QueryResult(columns: ["id", "state", "size"], rows: [
            ["1", "CO", "5"], ["2", "CO", "7"], ["3", "AZ", "NULL"]
        ])
        let totals = plot(fixture, kind: .bar, category: 1, measures: [2], split: -1, aggregate: .sum)
        let count = plot(fixture, kind: .number, category: 1, measures: [2], split: -1, aggregate: .count)
        let points = plot(fixture, kind: .scatter, category: 0, measures: [2], split: -1, aggregate: .raw)
        guard totals.points.filter({ !$0.gap }).map(\.value) == [12], count.points.map(\.value) == [3],
              points.points.filter({ !$0.gap }).map(\.x) == [1,2], points.points.filter({ !$0.gap }).map(\.value) == [5,7] else {
            throw DatabaseError(message: "Result chart fixture did not match.")
        }
        let time = QueryResult(columns: ["date", "a", "b"], rows: [
            ["2026-01-10", "3", "8"], ["2026-01-01 00:00:00+00", "1", "5"], ["2026-01-02", "NULL", "7"]
        ])
        let dataset = plot(time, kind: .line, category: 0, measures: [1, 2], split: -1, aggregate: .sum)
        guard dataset.axis == .time, dataset.points.count == 6, dataset.points[1].gap,
              dataset.points[1].x - dataset.points[0].x == 86_400,
              dataset.points[2].x - dataset.points[1].x == 691_200,
              dataset.points[3...].map(\.series) == ["b", "b", "b"],
              plot(time, kind: .line, category: 0, measures: [1], split: -1, aggregate: .sum, axis: .numeric).points.isEmpty else {
            throw DatabaseError(message: "Chart mapping lost time spacing, multiple measures, NULL gaps, or axis validation.")
        }
        let split = QueryResult(columns: ["x", "y", "tag"], rows: [
            ["1", "8", "∅"], ["1", "9", "NULL"], ["2", "10", "∅"], ["3", "10", "NULL"]
        ], nullColumns: [[], [2], [], [0, 2]])
        let raw = plot(split, kind: .scatter, category: 0, measures: [1], split: 2, aggregate: .raw,
                       axis: .numeric, order: .descending).points
        guard raw.map(\.x) == [2, 1, 1], raw.map(\.value) == [10, 8, 9], raw[1].series != raw[2].series else {
            throw DatabaseError(message: "Chart mapping merged series or discarded repeated raw coordinates.")
        }
    }
}
