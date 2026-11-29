import Foundation
#if canImport(FoundationXML)
import FoundationXML
#endif

enum ResultChartSVG {
    private static let text = "#172A24"
    private static let muted = "#486059"
    private static let grid = "#D7E0DC"

    static func render(_ points: [ResultChartPoint], kind: ResultChartKind, showSeries: Bool,
                       axis: ResultChartAxis = .category, reverseX: Bool = false, title: String = "",
                       unit: String = "", palette: ResultChartPalette = .cowboy) -> String {
        let colors = palette.colors.map { String(format: "#%06X", $0) }
        var body = [
            "<title>\(escape(title.isEmpty ? "DB Cowboy \(kind.rawValue) chart" : title))</title>",
            "<rect width=\"1048\" height=\"548\" fill=\"#FCFAF5\"/>"
        ]
        if !title.isEmpty { body.append(label(short(title, to: 75), at: (46, 33), size: 19)) }
        if !unit.isEmpty { body.append(label(short(unit, to: 24), at: (1000, 33), anchor: "end", fill: muted)) }
        if points.isEmpty {
            body.append(label("Choose columns with data for this chart.", at: (524, 280), anchor: "middle"))
        } else if kind == .number {
            let columns = min(4, points.count)
            let rows = (points.count + columns - 1) / columns
            let height = 460.0 / Double(rows)
            let width = 1000.0 / Double(columns)
            for (index, point) in points.enumerated() {
                let x = 24 + (Double(index % columns) + 0.5) * width
                let y = 42 + (Double(index / columns) + 0.5) * height
                body.append(label(short(point.label, to: 23), at: (x, y - 14), anchor: "middle", fill: muted))
                body.append(label(point.gap ? "∅" : value(point.value), at: (x, y + 22), anchor: "middle",
                                  size: points.count == 1 ? 66 : 32))
            }
        } else if kind == .donut {
            body.append(contentsOf: donut(points.filter { !$0.gap }, colors: colors, showSeries: showSeries))
        } else {
            body.append(contentsOf: cartesian(points, kind: kind, showSeries: showSeries,
                                             axis: kind == .scatter ? .numeric : axis, reverseX: reverseX, colors: colors))
        }
        return """
            <?xml version="1.0" encoding="UTF-8"?>
            <svg xmlns="http://www.w3.org/2000/svg" width="1048" height="548" viewBox="0 0 1048 548" role="img">
            <g font-family="system-ui, sans-serif" fill="\(text)">
            \(body.joined(separator: "\n"))
            </g>
            </svg>
            """
    }

    private static func donut(_ points: [ResultChartPoint], colors: [String], showSeries: Bool) -> [String] {
        let maximum = points.map(\.value).max() ?? 0
        guard maximum > 0, points.allSatisfy({ $0.value >= 0 }) else {
            return [label("A donut requires nonnegative values and a positive total.", at: (524, 280), anchor: "middle")]
        }
        let total = points.reduce(0) { $0 + $1.value / maximum }
        let radius = 145.0
        let circumference = 2 * Double.pi * radius
        var offset = 0.0
        var shapes = [
            "<circle cx=\"295\" cy=\"274\" r=\"145\" fill=\"none\" stroke=\"\(grid)\" stroke-width=\"47\"/>"
        ]
        for (index, point) in points.enumerated() {
            let length = circumference * (point.value / maximum) / total
            if length > 0 {
                let color = colors[index % colors.count]
                shapes.append("""
                    <circle cx="295" cy="274" r="145" fill="none" stroke="\(color)" stroke-width="47" stroke-dasharray="\(coordinate(length)) \(coordinate(circumference))" stroke-dashoffset="\(coordinate(-offset))" transform="rotate(-90 295 274)"><title>\(escape(point.label)) · \(escape(value(point.value)))</title></circle>
                    """)
            }
            offset += length
        }
        guard showSeries else { return shapes }
        let visible = 16
        for (index, point) in points.prefix(visible).enumerated() {
            let y = 80 + Double(index) * 25
            shapes.append(rect(x: 542, y: y - 10, width: 10, height: 10, fill: colors[index % colors.count]))
            shapes.append(label("\(short(point.label, to: 34)) · \(value(point.value))", at: (562, y)))
        }
        if points.count > visible {
            shapes.append(label("+\(points.count - visible) more", at: (562, 80 + Double(visible) * 25), fill: muted))
        }
        return shapes
    }

    private static func cartesian(_ points: [ResultChartPoint], kind: ResultChartKind, showSeries: Bool,
                                  axis: ResultChartAxis, reverseX: Bool, colors: [String]) -> [String] {
        let left = 92.0, right = 1000.0, top = 52.0, bottom = 449.0
        let series = unique(points.map(\.series))
        let seriesIndex = Dictionary(uniqueKeysWithValues: series.enumerated().map { ($0.element, $0.offset) })
        let categories = unique(points.map(\.label))
        let categoryIndex = Dictionary(uniqueKeysWithValues: categories.enumerated().map { ($0.element, $0.offset) })
        let width = right - left
        let band = width / Double(max(categories.count, 1))
        let largestY = points.map { abs($0.value) }.max() ?? 0
        let largestX = points.map { abs($0.x) }.max() ?? 0
        let yScale = largestY > 0 ? largestY : 1
        let xScale = largestX > 0 ? largestX : 1
        let normalizedX = points.map { $0.x / xScale }
        let minX = normalizedX.min() ?? 0
        let maxX = normalizedX.max() ?? 0
        let stacked = kind == .stacked
        var positive: [String: Double] = [:]
        var negative: [String: Double] = [:]
        var segments: [(start: Double, end: Double)] = []
        for point in points {
            let amount = point.value / yScale
            let start = stacked ? (amount < 0 ? negative[point.label, default: 0] : positive[point.label, default: 0]) : 0
            let end = start + amount
            if stacked {
                if amount < 0 { negative[point.label] = end }
                else { positive[point.label] = end }
            }
            segments.append((start, end))
        }
        let drawable = points.indices.filter { !points[$0].gap }
        let ends = drawable.map { segments[$0].end }
        let baseline = kind == .line || kind == .scatter ? ends.first ?? 0 : 0
        var minY = min(baseline, ends.min() ?? 0)
        var maxY = max(baseline, ends.max() ?? 0)
        if minY == maxY {
            minY -= 0.5
            maxY += 0.5
        }

        func y(_ normalized: Double) -> Double { bottom - (normalized - minY) / (maxY - minY) * (bottom - top) }
        func x(_ point: ResultChartPoint) -> Double {
            if axis != .category {
                let border = kind == .bar || kind == .stacked ? band / 2 : 0
                let ratio = maxX == minX ? 0.5 : (point.x / xScale - minX) / (maxX - minX)
                return left + border + (reverseX ? 1 - ratio : ratio) * (width - 2 * border)
            }
            return left + (Double(categoryIndex[point.label] ?? 0) + 0.5) * band
        }
        var shapes: [String] = []
        for i in 0...4 {
            let tick = minY + Double(i) * (maxY - minY) / 4
            let pos = y(tick)
            shapes.append(line((left, pos), (right, pos), stroke: grid))
            shapes.append(label(scaledValue(tick, by: yScale), at: (left - 9, pos + 4), anchor: "end", size: 12, fill: muted))
        }
        if axis == .numeric && kind == .scatter {
            for i in 0...(maxX == minX ? 0 : 4) {
                let tick = minX + Double(i) * (maxX - minX) / 4
                let direction = reverseX ? 4 - i : i
                let pos = minX == maxX ? (left + right) / 2 : left + Double(direction) * width / 4
                shapes.append(line((pos, top), (pos, bottom), stroke: grid))
                shapes.append(label(scaledValue(tick, by: xScale), at: (pos, bottom + 23), anchor: "middle", size: 12, fill: muted))
            }
        } else if axis == .category {
            let strideLength = max(1, (categories.count + 8) / 9)
            for (index, name) in categories.enumerated() where index % strideLength == 0 {
                let pos = left + (Double(index) + 0.5) * band
                shapes.append(label(short(name, to: 14), at: (pos, bottom + 23), anchor: "middle", size: 12, fill: muted))
            }
        } else {
            var seen: Set<Double> = []
            let ticks = points.sorted { $0.x < $1.x }.filter { seen.insert($0.x).inserted }
            let strideLength = max(1, (ticks.count + 8) / 9)
            let datesOnly = axis == .time && Set(ticks.map { $0.label.prefix(10) }).count == ticks.count
            for (index, point) in ticks.enumerated() where index % strideLength == 0 {
                let title = datesOnly ? String(point.label.prefix(10)) : short(point.label, to: 17)
                shapes.append(label(title, at: (x(point), bottom + 23), anchor: "middle", size: 12, fill: muted))
            }
        }
        shapes.append(line((left, top), (left, bottom), stroke: muted))
        shapes.append(line((left, bottom), (right, bottom), stroke: muted))
        if minY < 0 && maxY > 0 && kind != .line && kind != .scatter {
            shapes.append(line((left, y(0)), (right, y(0)), stroke: muted))
        }

        switch kind {
        case .bar, .stacked:
            let count = kind == .bar ? Double(series.count) : 1
            let groupWidth = min(band * 0.8, 90)
            let barWidth = groupWidth / count
            for (index, point) in points.enumerated() where !point.gap {
                let group = seriesIndex[point.series] ?? 0
                let offset = kind == .bar ? Double(group) * barWidth : 0
                let start = y(segments[index].start), end = y(segments[index].end)
                shapes.append(rect(x: x(point) - groupWidth / 2 + offset, y: min(start, end),
                                   width: barWidth * 0.92, height: abs(end - start),
                                   fill: colors[group % colors.count], title: "\(point.label) · \(value(point.value))"))
            }
        case .line, .area:
            let grouped = Dictionary(grouping: points, by: \.series)
            for (index, name) in series.enumerated() {
                let color = colors[index % colors.count]
                for values in (grouped[name] ?? []).split(whereSeparator: \.gap) {
                    guard let first = values.first, let last = values.last else { continue }
                    let path = values.map { "\(coordinate(x($0))),\(coordinate(y($0.value / yScale)))" }.joined(separator: " ")
                    if kind == .area {
                        let base = coordinate(y(0))
                        shapes.append("""
                            <polygon points="\(coordinate(x(first))),\(base) \(path) \(coordinate(x(last))),\(base)" fill="\(color)" fill-opacity="0.25"/>
                            """)
                    }
                    shapes.append("""
                        <polyline fill="none" stroke="\(color)" stroke-width="2.5" stroke-linejoin="round" points="\(path)"/>
                        """)
                    if values.count == 1 {
                        shapes.append(circle(at: (x(first), y(first.value / yScale)), fill: color, title: value(first.value)))
                    }
                }
            }
        case .scatter:
            for point in points where !point.gap {
                let index = seriesIndex[point.series] ?? 0
                shapes.append(circle(at: (x(point), y(point.value / yScale)), fill: colors[index % colors.count],
                                     title: "\(value(point.x)) · \(value(point.value))"))
            }
        case .donut, .number:
            break
        }
        if showSeries {
            let visible = series.filter { !$0.isEmpty }
            for (index, name) in visible.prefix(6).enumerated() {
                let pos = left + Double(index) * 142
                let colorIndex = seriesIndex[name] ?? 0
                shapes.append(rect(x: pos, y: 506, width: 12, height: 12, fill: colors[colorIndex % colors.count]))
                shapes.append(label(short(name, to: 14), at: (pos + 18, 517), size: 12))
            }
            if visible.count > 6 { shapes.append(label("+\(visible.count - 6)", at: (right, 517), anchor: "end", size: 12)) }
        }
        return shapes
    }

    private static func unique(_ values: [String]) -> [String] {
        var seen: Set<String> = []
        return values.filter { seen.insert($0).inserted }
    }

    private static func coordinate(_ number: Double) -> String { String(format: "%.3f", number) }
    private static func value(_ number: Double) -> String { String(format: "%.6g", number) }

    private static func scaledValue(_ number: Double, by scale: Double) -> String {
        let product = number * scale
        return product.isFinite ? value(product) : "\(value(number)) × \(value(scale))"
    }

    private static func short(_ content: String, to count: Int) -> String {
        content.count > count ? String(content.prefix(count - 1)) + "…" : content
    }

    private static func escape(_ content: String) -> String {
        var result = ""
        for scalar in content.unicodeScalars {
            switch scalar {
            case "&": result += "&amp;"
            case "<": result += "&lt;"
            case ">": result += "&gt;"
            case "\u{0000}"..."\u{0008}", "\u{000B}"..."\u{000C}", "\u{000E}"..."\u{001F}", "\u{FFFE}", "\u{FFFF}":
                result += "�"
            default: result.unicodeScalars.append(scalar)
            }
        }
        return result
    }

    private static func label(_ content: String, at p: (Double, Double), anchor: String = "start",
                              size: Int = 14, fill: String = text) -> String {
        "<text x=\"\(coordinate(p.0))\" y=\"\(coordinate(p.1))\" text-anchor=\"\(anchor)\" font-size=\"\(size)\" fill=\"\(fill)\">\(escape(content))</text>"
    }

    private static func line(_ a: (Double, Double), _ b: (Double, Double), stroke: String) -> String {
        "<line x1=\"\(coordinate(a.0))\" y1=\"\(coordinate(a.1))\" x2=\"\(coordinate(b.0))\" y2=\"\(coordinate(b.1))\" stroke=\"\(stroke)\"/>"
    }

    private static func rect(x: Double, y: Double, width: Double, height: Double, fill: String, title: String? = nil) -> String {
        let info = title.map { "<title>\(escape($0))</title>" } ?? ""
        return "<rect x=\"\(coordinate(x))\" y=\"\(coordinate(y))\" width=\"\(coordinate(width))\" height=\"\(coordinate(height))\" fill=\"\(fill)\">\(info)</rect>"
    }

    private static func circle(at p: (Double, Double), fill: String, title: String) -> String {
        "<circle cx=\"\(coordinate(p.0))\" cy=\"\(coordinate(p.1))\" r=\"4\" fill=\"\(fill)\"><title>\(escape(title))</title></circle>"
    }

    static func check() throws {
        let points = [
            ResultChartPoint(id: 0, label: "A<&\u{001B}", series: "West", x: -3, value: 5),
            ResultChartPoint(id: 1, label: "B", series: "West", x: 2, value: 2),
            ResultChartPoint(id: 2, label: "A<&\u{001B}", series: "East", x: 4, value: 3)
        ]
        let shapes: [ResultChartKind: String] = [
            .bar: "<rect x=", .stacked: "<rect x=", .line: "<polyline", .area: "<polygon",
            .scatter: "<circle", .donut: "stroke-dasharray", .number: "font-size=\"32\""
        ]
        for kind in ResultChartKind.allCases {
            let source = render(points, kind: kind, showSeries: true)
            guard let shape = shapes[kind], source.contains(shape),
                  XMLParser(data: Data(source.utf8)).parse(), !source.contains("NaN") else {
                throw DatabaseError(message: "SVG export failed for \(kind.rawValue).")
            }
        }
        let stacked = render(points + [ResultChartPoint(id: 3, label: "B", series: "East", value: -7)],
                             kind: .stacked, showSeries: true)
        guard stacked.contains("A&lt;&amp;�"), stacked.contains("East"), stacked.contains("B · -7") else {
            throw DatabaseError(message: "SVG export lost escaped labels, series, or signed values.")
        }
        let gap = [
            ResultChartPoint(id: 1, label: "Jan 1", series: "Value", x: 0, value: 8),
            ResultChartPoint(id: 2, label: "Jan 2", series: "Value", x: 1, value: 0, gap: true),
            ResultChartPoint(id: 3, label: "Jan 10", series: "Value", x: 9, value: 12)
        ]
        let line = render(gap, kind: .line, showSeries: false, axis: .time, title: "March & April", unit: "USD", palette: .ocean)
        guard line.components(separatedBy: "<polyline").count == 3,
              line.contains("192.889"), !line.contains("<title>0</title>"),
              line.contains("March &amp; April"), line.contains("USD"), line.contains("#236D9C") else {
            throw DatabaseError(message: "SVG export lost elapsed-time spacing or connected across a missing value.")
        }
    }
}
