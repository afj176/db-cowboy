import Foundation

/// The figure layouts only the Redis views draw: sparklines for the live server card, a line chart for latency
/// history, a histogram of sorted set scores, a scatter of geo set coordinates (plain axes, no map tiles), a grid of
/// bitmap bits and the cluster's slot map. Pure layout, drawn by the shared figure canvas.
enum RedisFigures {
    /// A number with at most `decimals` decimals (trailing zeros dropped), grouped by thousands when asked.
    static func format(_ value: Double, decimals: Int, grouped: Bool = true) -> String {
        guard value.isFinite else { return "" }
        var text = String(format: "%.\(decimals)f", value)
        if text.contains(".") {
            while text.hasSuffix("0") { text.removeLast() }
            if text.hasSuffix(".") { text.removeLast() }
        }
        if text == "-0" { text = "0" }
        guard grouped else { return text }
        let negative = text.hasPrefix("-")
        if negative { text.removeFirst() }
        let parts = text.split(separator: ".", maxSplits: 1, omittingEmptySubsequences: false)
        var whole = String(parts[0])
        var index = whole.count - 3
        while index > 0 { whole.insert(",", at: whole.index(whole.startIndex, offsetBy: index)); index -= 3 }
        return (negative ? "-" : "") + whole + (parts.count > 1 ? "." + parts[1] : "")
    }

    /// "1,234" from a whole number.
    static func grouped(_ value: Int64) -> String { format(Double(value), decimals: 0) }
    static func grouped(_ value: Int) -> String { format(Double(value), decimals: 0) }

    static func number(_ value: Double) -> String {
        guard !value.isNaN else { return "" }
        return abs(value) >= 100 || value == value.rounded(.down) ? format(value, decimals: 2) : format(value, decimals: 3, grouped: false)
    }

    /// A Unix time as local text in this pattern, such as "HH:mm:ss".
    static func clock(_ seconds: Double, _ pattern: String) -> String {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = pattern
        return formatter.string(from: Date(timeIntervalSince1970: seconds))
    }

    static func add(_ table: inout QueryResult, _ row: [String]) {
        table.rows.append(row)
    }

    struct Spark: Sendable {
        var label: String
        var values: [Double]
        var now: String
        var role: String
        var tip = ""
    }

    /// One row per measure: its name, a line through its recent values scaled to the row's own range, and the latest
    /// value at the right. A row with one value draws a dot.
    static func sparklines(_ rows: [Spark], width: Double, labelWidth: Double = 170, nowWidth: Double = 150) -> Figure {
        let rowHeight = 40.0, top = 4.0
        var marks: [FigureMark] = []
        let left = labelWidth + 12, span = max(80, width - left - nowWidth - 12)
        for (r, row) in rows.enumerated() {
            let y = top + Double(r) * rowHeight, bottom = y + rowHeight - 10, height = rowHeight - 16
            let tip = row.tip.isEmpty ? "\(row.label): \(row.now)" : row.tip
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 10, w: labelWidth, h: 0, role: "ink", text: row.label, tip: tip, size: 12))
            marks.append(FigureMark(kind: "Line", x: left, y: bottom, w: span, h: 0, role: "line"))
            let values = row.values.filter { $0.isFinite }
            if !values.isEmpty {
                var low = values.min()!, high = values.max()!
                if high - low < 1e-9 { low -= 1; high += 1 }
                let count = values.count
                func x(_ i: Int) -> Double { left + (count == 1 ? span : span * Double(i) / Double(count - 1)) }
                func yOf(_ v: Double) -> Double { bottom - (v - low) / (high - low) * height }
                if count > 1 {
                    for i in 1..<count {
                        marks.append(FigureMark(kind: "Line", x: x(i - 1), y: yOf(values[i - 1]), w: x(i) - x(i - 1), h: yOf(values[i]) - yOf(values[i - 1]), role: row.role))
                    }
                }
                marks.append(FigureMark(kind: "Dot", x: x(count - 1) - 3, y: yOf(values[count - 1]) - 3, w: 6, h: 6, role: row.role, tip: tip))
            }
            marks.append(FigureMark(kind: "Text", x: left + span + 12, y: y + 10, w: nowWidth, h: 0, role: "ink", text: row.now, tip: tip, size: 12, bold: true))
        }
        return Figure(width: width, height: top * 2 + Double(rows.count) * rowHeight, marks: marks)
    }

    struct Series: Sendable {
        var name: String
        var points: [(x: Double, y: Double)]
        var role: String
    }

    /// Lines against a shared time axis (x in Unix seconds) and value axis from zero, one per series, with a dot on
    /// each sample and a legend under the plot.
    static func lines(_ series: [Series], width: Double, height: Double, unit: String) -> Figure {
        var marks: [FigureMark] = []
        let left = 64.0, right = 16.0, top = 10.0, legend = 26.0
        let bottom = height - legend - 22, plotWidth = max(60, width - left - right)
        let points = series.flatMap(\.points)
        guard !points.isEmpty else {
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "Nothing to draw.")])
        }
        var x0 = points.map(\.x).min()!, x1 = points.map(\.x).max()!
        let y1 = max(1, points.map(\.y).max()!)
        if x1 - x0 < 1 { x0 -= 30; x1 += 30 }
        func xOf(_ x: Double) -> Double { left + (x - x0) / (x1 - x0) * plotWidth }
        func yOf(_ y: Double) -> Double { bottom - y / y1 * (bottom - top) }
        for tick in 0...4 {
            let value = y1 * Double(tick) / 4, y = yOf(value)
            marks.append(FigureMark(kind: "Line", x: left, y: y, w: plotWidth, h: 0, role: tick == 0 ? "strong" : "line"))
            marks.append(FigureMark(kind: "Text", x: 0, y: y - 8, w: left - 8, h: 0, role: "muted", text: number(value) + " " + unit, size: 11))
        }
        for (at, align) in [(x0, 0.0), (x1, 1.0)] {
            marks.append(FigureMark(kind: "Text", x: max(0, xOf(at) - align * 110), y: bottom + 4, w: 110, h: 0, role: "muted",
                                    text: clock(at.rounded(.down), "HH:mm:ss"), size: 11))
        }
        var legendX = left
        for s in series {
            let ordered = s.points.sorted { $0.x < $1.x }
            if ordered.count > 1 {
                for i in 1..<ordered.count {
                    let a = ordered[i - 1], b = ordered[i]
                    marks.append(FigureMark(kind: "Line", x: xOf(a.x), y: yOf(a.y), w: xOf(b.x) - xOf(a.x), h: yOf(b.y) - yOf(a.y), role: s.role))
                }
            }
            for p in ordered {
                marks.append(FigureMark(kind: "Dot", x: xOf(p.x) - 3.5, y: yOf(p.y) - 3.5, w: 7, h: 7, role: s.role, key: s.name,
                                        tip: "\(s.name) · \(number(p.y)) \(unit) at \(clock(p.x.rounded(.down), "HH:mm:ss"))"))
            }
            marks.append(FigureMark(kind: "Rect", x: legendX, y: height - legend + 6, w: 10, h: 10, role: s.role, key: s.name, tip: s.name))
            marks.append(FigureMark(kind: "Text", x: legendX + 16, y: height - legend + 3, w: 150, h: 0, role: "ink", text: s.name, key: s.name, tip: s.name, size: 12))
            legendX += 170
        }
        return Figure(width: width, height: height, marks: marks)
    }

    struct Bin: Sendable, Equatable {
        var low: Double
        var high: Double
        var count: Int64
    }

    /// Equal-width bins from the lowest to the highest value; one bin when every value is the same.
    static func bins(_ values: [Double], count: Int = 20) -> [Bin] {
        let finite = values.filter { $0.isFinite }
        guard let low = finite.min(), let high = finite.max() else { return [] }
        if high - low < 1e-12 { return [Bin(low: low, high: high, count: Int64(finite.count))] }
        var counts = [Int64](repeating: 0, count: count)
        for v in finite { counts[min(count - 1, Int((v - low) / (high - low) * Double(count)))] += 1 }
        return (0..<count).map { i in
            Bin(low: low + (high - low) * Double(i) / Double(count), high: low + (high - low) * Double(i + 1) / Double(count), count: counts[i])
        }
    }

    /// A histogram: one bar per bin, its height the bin's count, with the value range under it.
    static func histogram(_ bins: [Bin], width: Double, height: Double, what: String) -> Figure {
        guard let first = bins.first, let last = bins.last else {
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "Nothing to draw.")])
        }
        var marks: [FigureMark] = []
        let left = 52.0, top = 8.0
        let bottom = height - 24, plotWidth = max(60, width - left - 12)
        let most = max(1, Double(bins.map(\.count).max() ?? 1))
        let barWidth = plotWidth / Double(bins.count)
        marks.append(FigureMark(kind: "Line", x: left, y: bottom, w: plotWidth, h: 0, role: "strong"))
        marks.append(FigureMark(kind: "Text", x: 0, y: top - 2, w: left - 8, h: 0, role: "muted", text: format(most, decimals: 0), size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: bottom - 14, w: left - 8, h: 0, role: "muted", text: "0", size: 11))
        for (i, bin) in bins.enumerated() {
            let h = Double(bin.count) / most * (bottom - top), x = left + Double(i) * barWidth
            let tip = "\(number(bin.low)) to \(number(bin.high)): \(grouped(bin.count)) \(what)"
            marks.append(FigureMark(kind: "Rect", x: x + 1, y: bottom - h, w: max(1, barWidth - 2), h: h, role: "teal", key: String(i), tip: tip))
            if h < 2 { marks.append(FigureMark(kind: "Rect", x: x + 1, y: bottom - 2, w: max(1, barWidth - 2), h: 2, role: "track", tip: tip)) }
        }
        marks.append(FigureMark(kind: "Text", x: left, y: bottom + 4, w: 120, h: 0, role: "muted", text: number(first.low), size: 11))
        marks.append(FigureMark(kind: "Text", x: left + plotWidth - 120, y: bottom + 4, w: 120, h: 0, role: "muted", text: number(last.high), size: 11))
        return Figure(width: width, height: height, marks: marks)
    }

    struct Place: Sendable, Equatable {
        var label: String
        var longitude: Double
        var latitude: Double
    }

    private static func degrees(_ value: Double, _ positive: String, _ negative: String) -> String {
        format(abs(value), decimals: 2, grouped: false) + "° " + (value >= 0 ? positive : negative)
    }

    /// Coordinates on plain longitude and latitude axes, one degree the same length both ways, with each point named
    /// when there are few. No map is drawn and nothing is fetched.
    static func scatter(_ places: [Place], width: Double, height: Double) -> Figure {
        guard !places.isEmpty else {
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "Nothing to draw.")])
        }
        var marks: [FigureMark] = []
        let left = 60.0, top = 10.0, right = 16.0
        let bottom = height - 26, plotWidth = width - left - right, plotHeight = bottom - top
        let lons = places.map(\.longitude), lats = places.map(\.latitude)
        let lon0 = lons.min()!, lon1 = lons.max()!, lat0 = lats.min()!, lat1 = lats.max()!
        let spanLon = max(0.01, lon1 - lon0) * 1.15, spanLat = max(0.01, lat1 - lat0) * 1.15
        let scale = min(plotWidth / spanLon, plotHeight / spanLat)
        let midLon = (lon0 + lon1) / 2, midLat = (lat0 + lat1) / 2
        func xOf(_ lon: Double) -> Double { left + plotWidth / 2 + (lon - midLon) * scale }
        func yOf(_ lat: Double) -> Double { top + plotHeight / 2 - (lat - midLat) * scale }
        marks.append(FigureMark(kind: "Line", x: left, y: bottom, w: plotWidth, h: 0, role: "strong"))
        marks.append(FigureMark(kind: "Line", x: left, y: top, w: 0, h: plotHeight, role: "strong"))
        let viewLon0 = midLon - plotWidth / 2 / scale, viewLon1 = midLon + plotWidth / 2 / scale
        let viewLat0 = midLat - plotHeight / 2 / scale, viewLat1 = midLat + plotHeight / 2 / scale
        marks.append(FigureMark(kind: "Text", x: left, y: bottom + 4, w: 110, h: 0, role: "muted", text: degrees(viewLon0, "E", "W"), size: 11))
        marks.append(FigureMark(kind: "Text", x: left + plotWidth - 110, y: bottom + 4, w: 110, h: 0, role: "muted", text: degrees(viewLon1, "E", "W"), size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: bottom - 14, w: left - 6, h: 0, role: "muted", text: degrees(viewLat0, "N", "S"), size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: top, w: left - 6, h: 0, role: "muted", text: degrees(viewLat1, "N", "S"), size: 11))
        let named = places.count <= 30
        for place in places {
            let x = xOf(place.longitude), y = yOf(place.latitude)
            let tip = "\(place.label) · \(format(place.longitude, decimals: 5, grouped: false)), \(format(place.latitude, decimals: 5, grouped: false))"
            marks.append(FigureMark(kind: "Dot", x: x - 4.5, y: y - 4.5, w: 9, h: 9, role: "accent", key: place.label, tip: tip))
            if named { marks.append(FigureMark(kind: "Text", x: x + 8, y: y - 8, w: 160, h: 0, role: "ink", text: place.label, key: place.label, tip: tip, size: 11)) }
        }
        return Figure(width: width, height: height, marks: marks)
    }

    /// The first bits of a bitmap as a grid of cells, 64 to a row; set bits are filled.
    static func bits(_ set: Set<Int64>, shown: Int64, width: Double) -> Figure {
        let perRow: Int64 = 64
        var marks: [FigureMark] = []
        let cell = max(6, ((width - 60) / Double(perRow)).rounded(.down))
        let rows = max(1, (shown + perRow - 1) / perRow)
        for row in 0..<rows {
            marks.append(FigureMark(kind: "Text", x: 0, y: Double(row) * cell + 2, w: 52, h: 0, role: "muted", text: grouped(row * perRow), size: 10))
            var column: Int64 = 0
            while column < perRow && row * perRow + column < shown {
                let bit = row * perRow + column
                let on = set.contains(bit)
                marks.append(FigureMark(kind: "Rect", x: 56 + Double(column) * cell, y: Double(row) * cell, w: cell - 1, h: cell - 1, role: on ? "accent" : "track",
                                        tip: "Bit \(grouped(bit)) is \(on ? "1" : "0")"))
                column += 1
            }
        }
        return Figure(width: width, height: Double(rows) * cell + 4, marks: marks)
    }

    struct SlotRange: Sendable {
        var start: Int
        var end: Int
        var role: String
        var label: String
        var key = ""
    }

    /// The 16,384 hash slots as one band, each assigned range filled in its shard's colour and unassigned slots left
    /// as track, with a legend row per shard.
    static func slotMap(_ ranges: [SlotRange], width: Double) -> Figure {
        let band = 26.0, left = 0.0
        var marks: [FigureMark] = []
        let span = width - left
        func xOf(_ slot: Int) -> Double { left + Double(slot) / 16384 * span }
        marks.append(FigureMark(kind: "Rect", x: left, y: 0, w: span, h: band, role: "track", tip: "Unassigned slots"))
        for range in ranges {
            marks.append(FigureMark(kind: "Rect", x: xOf(range.start), y: 0, w: max(1.5, xOf(range.end + 1) - xOf(range.start)), h: band, role: range.role,
                                    key: range.key, tip: "Slots \(grouped(range.start))–\(grouped(range.end)) · \(range.label)"))
        }
        for slot in [0, 4096, 8192, 12288, 16383] {
            marks.append(FigureMark(kind: "Text", x: min(xOf(slot), width - 50), y: band + 4, w: 50, h: 0, role: "muted", text: grouped(slot), size: 11))
        }
        struct Legend { var label: String; var role: String; var key: String; var slots: Int }
        var legend: [Legend] = []
        for range in ranges {
            if let at = legend.firstIndex(where: { $0.label == range.label && $0.role == range.role }) {
                legend[at].slots += range.end - range.start + 1
            } else {
                legend.append(Legend(label: range.label, role: range.role, key: range.key, slots: range.end - range.start + 1))
            }
        }
        for (i, item) in legend.enumerated() {
            let y = band + 26 + Double(i) * 22
            marks.append(FigureMark(kind: "Rect", x: left, y: y + 3, w: 12, h: 12, role: item.role, key: item.key, tip: item.label))
            marks.append(FigureMark(kind: "Text", x: left + 20, y: y, w: width - 20, h: 0, role: "ink", text: "\(item.label) · \(grouped(item.slots)) slots",
                                    key: item.key, tip: item.label, size: 12))
        }
        return Figure(width: width, height: band + 30 + Double(legend.count) * 22, marks: marks)
    }
}
