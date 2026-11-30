import Foundation

/// One mark of a drawn figure the engine views share (SQLite space, MongoDB schema, MySQL health, Redis memory,
/// Cassandra data model and tracing, the ArangoDB graph). Rect and Dot fill the box at (x, y) of size w × h; Line runs
/// from (x, y) to (x + w, y + h); Text starts at (x, y) with its top there, clipped to w when w is set; Label is Text
/// centred in w. Role names a theme colour (ink, muted, line, strong, track, accent, teal, soft, warn, ring, on, or
/// series:N), so the same figure draws in light and dark. A mark with a key can be clicked.
struct FigureMark: Sendable, Equatable {
    var kind: String
    var x: Double, y: Double, w: Double, h: Double
    var role: String
    var text = ""
    var key = ""
    var tip = ""
    var size: Double = 12
    var bold = false
}

struct Figure: Sendable, Equatable {
    var width: Double
    var height: Double
    var marks: [FigureMark]
}

struct InsightSection: Sendable, Identifiable {
    var title: String
    var note: String
    var table: QueryResult
    var id: String { title }
}

/// A report the insight sheet shows: facts, an optional figure with a caption, and tables in named sections.
struct InsightReport: Sendable {
    var facts: [ServerFact]
    var figure: Figure?
    var caption: String
    var sections: [InsightSection]
}

enum Figures {
    static func series(_ index: Int) -> String { "series:\(index)" }

    static func percent(_ share: Double) -> String {
        String(format: share >= 0.1 || share == 0 ? "%.0f%%" : "%.1f%%", share * 100)
    }

    /// "1.4 GB" from a count of bytes.
    static func bytes(_ count: Double) -> String {
        let units = ["bytes", "KB", "MB", "GB", "TB"]
        var value = count, unit = 0
        while value >= 1024 && unit < units.count - 1 { value /= 1024; unit += 1 }
        return unit == 0 ? "\(Int(value)) bytes" : String(format: "%.1f %@", value, units[unit])
    }

    /// "850 µs", "12.4 ms" or "1.20 s".
    static func micros(_ value: Double) -> String {
        if value >= 1_000_000 { return String(format: "%.2f s", value / 1_000_000) }
        if value >= 1000 { return String(format: "%.1f ms", value / 1000) }
        return String(format: "%.0f µs", value)
    }

    struct Tile: Sendable {
        var label: String
        var value: Double
        var role: String
        var key = ""
        var tip = ""
    }

    /// The tile rectangles of a squarified treemap, in the order of the (descending) items.
    static func squarify(_ items: [Tile], total: Double, x: Double, y: Double, w: Double, h: Double)
        -> [(tile: Tile, x: Double, y: Double, w: Double, h: Double)] {
        var placed: [(tile: Tile, x: Double, y: Double, w: Double, h: Double)] = []
        var x = x, y = y, w = w, h = h
        let scale = w * h / total
        var start = 0
        while start < items.count {
            let side = min(w, h)
            func worst(_ from: Int, _ to: Int) -> Double {
                var sum = 0.0, most = 0.0, least = Double.greatestFiniteMagnitude
                for i in from..<to {
                    let area = items[i].value * scale
                    sum += area; most = max(most, area); least = min(least, area)
                }
                return max(side * side * most / (sum * sum), sum * sum / (side * side * least))
            }
            var end = start + 1
            while end < items.count && worst(start, end + 1) <= worst(start, end) { end += 1 }
            let rowArea = items[start..<end].reduce(0) { $0 + $1.value * scale }
            if w >= h {
                let column = side > 0 ? rowArea / h : 0
                var top = y
                for i in start..<end {
                    let cell = column > 0 ? items[i].value * scale / column : 0
                    placed.append((items[i], x, top, column, cell))
                    top += cell
                }
                x += column; w -= column
            } else {
                let band = side > 0 ? rowArea / w : 0
                var left = x
                for i in start..<end {
                    let cell = band > 0 ? items[i].value * scale / band : 0
                    placed.append((items[i], left, y, cell, band))
                    left += cell
                }
                y += band; h -= band
            }
            start = end
        }
        return placed
    }

    /// A squarified treemap: each tile's area is its share of the total, largest first. Small tiles keep a tooltip.
    static func treemap(_ tiles: [Tile], width: Double, height: Double) -> Figure {
        let items = tiles.filter { $0.value > 0 }.enumerated().sorted {
            $0.element.value != $1.element.value ? $0.element.value > $1.element.value : $0.offset < $1.offset
        }.map(\.element)
        let total = items.reduce(0) { $0 + $1.value }
        guard total > 0 else { return Figure(width: width, height: height, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "Nothing to draw.")]) }
        var marks: [FigureMark] = []
        for placed in squarify(items, total: total, x: 0, y: 0, w: width, h: height) {
            let share = placed.tile.value / total
            let tip = (placed.tile.tip.isEmpty ? placed.tile.label : placed.tile.tip) + " · " + percent(share)
            marks.append(FigureMark(kind: "Rect", x: placed.x + 1, y: placed.y + 1, w: max(0, placed.w - 2), h: max(0, placed.h - 2),
                                    role: placed.tile.role, key: placed.tile.key, tip: tip))
            if placed.w >= 64 && placed.h >= 34 {
                marks.append(FigureMark(kind: "Text", x: placed.x + 8, y: placed.y + 6, w: placed.w - 16, h: 0, role: "on",
                                        text: placed.tile.label, key: placed.tile.key, tip: tip, size: 12, bold: true))
                marks.append(FigureMark(kind: "Text", x: placed.x + 8, y: placed.y + 22, w: placed.w - 16, h: 0, role: "on",
                                        text: percent(share), key: placed.tile.key, tip: tip, size: 11))
            } else if placed.w >= 40 && placed.h >= 18 {
                marks.append(FigureMark(kind: "Text", x: placed.x + 4, y: placed.y + 3, w: placed.w - 8, h: 0, role: "on",
                                        text: placed.tile.label, key: placed.tile.key, tip: tip, size: 10))
            }
        }
        return Figure(width: width, height: height, marks: marks)
    }

    struct Segment: Sendable { var share: Double; var role: String; var tip = "" }
    struct BarRow: Sendable { var label: String; var segments: [Segment]; var right: String; var key = ""; var tip = "" }

    /// One row per item: its label, a bar split into segments (each a share of the full width), and a figure at the right.
    static func bars(_ rows: [BarRow], width: Double, labelWidth: Double = 200, rightWidth: Double = 110) -> Figure {
        let rowHeight = 26.0, top = 6.0
        let barLeft = labelWidth + 12, barWidth = max(60, width - barLeft - rightWidth - 12)
        var marks: [FigureMark] = []
        for (i, row) in rows.enumerated() {
            let y = top + Double(i) * rowHeight
            let tip = row.tip.isEmpty ? row.label : row.tip
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 4, w: labelWidth, h: 0, role: "ink", text: row.label, key: row.key, tip: tip))
            marks.append(FigureMark(kind: "Rect", x: barLeft, y: y + 6, w: barWidth, h: 12, role: "track", key: row.key, tip: tip))
            var x = barLeft
            for segment in row.segments {
                let w = min(1, max(0, segment.share)) * barWidth
                guard w > 0 else { continue }
                marks.append(FigureMark(kind: "Rect", x: x, y: y + 6, w: w, h: 12, role: segment.role, key: row.key,
                                        tip: segment.tip.isEmpty ? tip : segment.tip))
                x += w
            }
            marks.append(FigureMark(kind: "Text", x: barLeft + barWidth + 12, y: y + 4, w: rightWidth, h: 0, role: "muted", text: row.right, key: row.key, tip: tip))
        }
        return Figure(width: width, height: top * 2 + Double(rows.count) * rowHeight, marks: marks)
    }

    struct TimelineEvent: Sendable { var lane: String; var start: Double; var end: Double; var label: String; var role = "teal"; var key = "" }

    /// Events on lanes against one time axis in microseconds, one lane per source; each event is a bar from start to end.
    static func timeline(_ events: [TimelineEvent], width: Double, labelWidth: Double = 150) -> Figure {
        let laneHeight = 26.0, axis = 24.0
        var lanes: [String] = []
        for event in events where !lanes.contains(event.lane) { lanes.append(event.lane) }
        let end = max(1, events.map { max($0.start, $0.end) }.max() ?? 1)
        let left = labelWidth + 12, span = max(60, width - left - 16)
        func at(_ t: Double) -> Double { left + t / end * span }
        var marks: [FigureMark] = []
        for tick in 0...4 {
            let t = end * Double(tick) / 4, x = at(t)
            marks.append(FigureMark(kind: "Line", x: x, y: axis - 4, w: 0, h: Double(lanes.count) * laneHeight + 6, role: "line"))
            marks.append(FigureMark(kind: "Text", x: min(x, width - 60), y: 0, w: 60, h: 0, role: "muted", text: micros(t), size: 11))
        }
        for (i, lane) in lanes.enumerated() {
            let y = axis + Double(i) * laneHeight
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 5, w: labelWidth, h: 0, role: "ink", text: lane))
            for event in events where event.lane == lane {
                let x = at(event.start), w = max(3, at(event.end) - x)
                marks.append(FigureMark(kind: "Rect", x: x, y: y + 6, w: w, h: 14, role: event.role, key: event.key,
                                        tip: "\(event.label) · at \(micros(event.start))" + (event.end > event.start ? ", \(micros(event.end - event.start))" : "")))
            }
        }
        return Figure(width: width, height: axis + Double(lanes.count) * laneHeight + 8, marks: marks)
    }

    struct GraphNode: Sendable { var id: String; var label: String; var group: Int; var center = false }
    struct GraphEdge: Sendable { var from: String; var to: String; var label: String }

    /// Places a graph with a fixed number of force-directed steps from a deterministic start (rings by distance from
    /// the centre node), so the same graph always draws the same way. Positions are in a unit square.
    static func graphLayout(_ nodes: [GraphNode], _ edges: [GraphEdge]) -> [String: (x: Double, y: Double)] {
        var position: [String: (x: Double, y: Double)] = [:]
        guard !nodes.isEmpty else { return position }
        var neighbors = Dictionary(uniqueKeysWithValues: nodes.map { ($0.id, [String]()) })
        let links = edges.filter { $0.from != $0.to && neighbors[$0.from] != nil && neighbors[$0.to] != nil }
        for edge in links { neighbors[edge.from]!.append(edge.to); neighbors[edge.to]!.append(edge.from) }
        let center = nodes.first(where: \.center)?.id ?? nodes[0].id
        var depth = [center: 0]
        var queue = [center]
        while !queue.isEmpty {
            let id = queue.removeFirst()
            for next in neighbors[id]! where depth[next] == nil { depth[next] = depth[id]! + 1; queue.append(next) }
        }
        let outer = (depth.values.max() ?? 0) + 1
        for node in nodes where depth[node.id] == nil { depth[node.id] = outer }
        var rings: [Int: [String]] = [:]
        for node in nodes { rings[depth[node.id]!, default: []].append(node.id) }
        for (ring, members) in rings {
            for (i, id) in members.enumerated() {
                let angle = 2 * Double.pi * Double(i) / Double(members.count) + Double(ring) * 0.5, radius = Double(ring) * 0.18
                position[id] = (0.5 + radius * cos(angle), 0.5 + radius * sin(angle))
            }
        }
        let k = (1.0 / Double(nodes.count)).squareRoot() * 0.6
        for step in 0..<220 {
            let temperature = 0.08 * (1 - Double(step) / 220) + 0.002
            var move = Dictionary(uniqueKeysWithValues: nodes.map { ($0.id, (x: 0.0, y: 0.0)) })
            for i in 0..<nodes.count {
                for j in (i + 1)..<max(i + 1, nodes.count) {
                    let a = position[nodes[i].id]!, b = position[nodes[j].id]!
                    let dx = a.x - b.x, dy = a.y - b.y, d = max(0.01, (dx * dx + dy * dy).squareRoot()), f = k * k / d
                    move[nodes[i].id]!.x += dx / d * f; move[nodes[i].id]!.y += dy / d * f
                    move[nodes[j].id]!.x -= dx / d * f; move[nodes[j].id]!.y -= dy / d * f
                }
            }
            for edge in links {
                let a = position[edge.from]!, b = position[edge.to]!
                let dx = a.x - b.x, dy = a.y - b.y, d = max(0.01, (dx * dx + dy * dy).squareRoot()), f = d * d / k
                move[edge.from]!.x -= dx / d * f; move[edge.from]!.y -= dy / d * f
                move[edge.to]!.x += dx / d * f; move[edge.to]!.y += dy / d * f
            }
            for node in nodes where node.id != center {
                let m = move[node.id]!
                let length = max(1e-9, (m.x * m.x + m.y * m.y).squareRoot()), limit = min(length, temperature)
                let p = position[node.id]!
                position[node.id] = (min(1, max(0, p.x + m.x / length * limit)), min(1, max(0, p.y + m.y / length * limit)))
            }
            position[center] = (0.5, 0.5)
        }
        return position
    }

    /// A graph drawn from graphLayout: edges as lines, nodes as dots coloured by group, the centre in the accent colour.
    static func graph(_ nodes: [GraphNode], _ edges: [GraphEdge], width: Double, height: Double, selected: String = "") -> Figure {
        let at = graphLayout(nodes, edges)
        let pad = 60.0
        func point(_ id: String) -> (Double, Double) {
            let p = at[id]!
            return (pad + p.x * (width - 2 * pad), pad / 2 + p.y * (height - pad * 1.5))
        }
        var marks: [FigureMark] = []
        for edge in edges where at[edge.from] != nil && at[edge.to] != nil && edge.from != edge.to {
            let (x1, y1) = point(edge.from), (x2, y2) = point(edge.to)
            marks.append(FigureMark(kind: "Line", x: x1, y: y1, w: x2 - x1, h: y2 - y1, role: "strong", tip: edge.label))
        }
        for node in nodes {
            let (x, y) = point(node.id)
            let r = node.center ? 11.0 : 8.0
            if node.id == selected {
                marks.append(FigureMark(kind: "Dot", x: x - r - 4, y: y - r - 4, w: 2 * r + 8, h: 2 * r + 8, role: "ring", key: node.id, tip: node.id))
            }
            marks.append(FigureMark(kind: "Dot", x: x - r, y: y - r, w: 2 * r, h: 2 * r, role: node.center ? "accent" : series(node.group), key: node.id, tip: node.id))
            marks.append(FigureMark(kind: "Label", x: x - 60, y: y + r + 3, w: 120, h: 0, role: "ink", text: node.label, key: node.id, tip: node.id,
                                    size: 11, bold: node.center))
        }
        return Figure(width: width, height: height, marks: marks)
    }

    /// The Trail Map colour for a role, light or dark, as 0xRRGGBB.
    static func roleColor(_ role: String, dark: Bool) -> UInt32 {
        if role.hasPrefix("series:"), let index = Int(role.dropFirst(7)) {
            let darkSeries: [UInt32] = [0x4FC3A1, 0x8FB3D6, 0xF0A27A, 0xED8293, 0x91C46D, 0x65AFE6, 0xE9C971, 0xC49AB9]
            let lightSeries: [UInt32] = [0x1F7A6A, 0x6E8FB0, 0xE59A64, 0xB7415C, 0x4D792D, 0x176EA8, 0x82631B, 0x87517B]
            return (dark ? darkSeries : lightSeries)[max(0, index) % 8]
        }
        let roles: [String: (UInt32, UInt32)] = [
            "ink": (0x17221D, 0xE8EFEA), "muted": (0x5B6A62, 0x93A59C), "line": (0xE2DED3, 0x1C2B25),
            "strong": (0xCFCAB9, 0x2E433A), "track": (0xEFEDE5, 0x18271F), "accent": (0xC2461B, 0xF0A27A),
            "teal": (0x1F7A6A, 0x4FC3A1), "soft": (0xBFD9CF, 0x2D5446), "warn": (0x82631B, 0xE9C971),
            "ring": (0xF2B48F, 0xF2B48F), "on": (0xFFFFFF, 0x0F1915)
        ]
        guard let pair = roles[role] else { return dark ? 0xA9B8B0 : 0x4B5A52 }
        return dark ? pair.1 : pair.0
    }

    /// The topmost mark with a key or tip under a point, for clicks and help tags.
    static func hit(_ figure: Figure, x: Double, y: Double) -> FigureMark? {
        figure.marks.reversed().first { mark in
            guard !(mark.key.isEmpty && mark.tip.isEmpty), mark.kind != "Line" else { return false }
            let height = mark.kind == "Text" || mark.kind == "Label" ? mark.size * 1.4 : mark.h
            let width = mark.w > 0 ? mark.w : 80
            return x >= mark.x && x <= mark.x + width && y >= mark.y && y <= mark.y + height
        }
    }

    static func table(_ columns: [String]) -> QueryResult { QueryResult(columns: columns) }
}
