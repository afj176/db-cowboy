import Foundation

/// R*Tree tables in a SQLite file (README, SQLite R*Tree): virtual tables made with USING rtree or rtree_i32, their
/// dimensions read from the CREATE statement, and their entries drawn as boxes on two of the dimensions so coverage and
/// overlap show. Reading the entries needs R*Tree compiled into this SQLite build; the definitions don't.
enum SqliteRtree {
    struct Dimension: Sendable, Equatable { var min: String, max: String }

    /// A table: its id column, one min and max column per dimension, and auxiliary (+) columns.
    struct Table: Sendable, Equatable {
        var name: String, module: String, id: String
        var dimensions: [Dimension]
        var auxiliary: [String]
        var rows: Int64 = -1
        var problem = ""
    }

    struct Entry: Sendable, Equatable { var id: Int64, min: [Double], max: [Double] }

    struct Reading: Sendable {
        var compiled = false
        var tables: [Table] = []
        var chosen: Table?
        var x = 0, y = 1
        var entries: [Entry] = []
        var truncated = false
    }

    static let entryLimit = 500

    /// The arguments inside USING rtree(…), split at the top-level commas.
    static func arguments(_ sql: String) -> [String] {
        let characters = Array(sql)
        let using = sql.range(of: "USING", options: .caseInsensitive).map { sql.distance(from: sql.startIndex, to: $0.lowerBound) } ?? 0
        guard let start = characters[using...].firstIndex(of: "(") else { return [] }
        var result: [String] = []
        var depth = 0, from = start + 1
        var quote: Character? = nil
        func piece(_ to: Int) -> String { String(characters[from..<to]).trimmingCharacters(in: .whitespacesAndNewlines) }
        var i = start + 1
        while i < characters.count {
            let c = characters[i]
            if let open = quote {
                if c == open { quote = nil }
            } else if c == "\"" || c == "'" || c == "`" {
                quote = c
            } else if c == "[" {
                quote = "]"
            } else if c == "(" {
                depth += 1
            } else if c == ")" {
                if depth == 0 { result.append(piece(i)); return result }
                depth -= 1
            } else if c == "," && depth == 0 {
                result.append(piece(i)); from = i + 1
            }
            i += 1
        }
        return result
    }

    /// A column name without its quotes.
    static func unquote(_ raw: String) -> String {
        let name = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if name.count >= 2, let first = name.first, first == "\"" || first == "`" || first == "'", name.last == first {
            return String(name.dropFirst().dropLast()).replacingOccurrences(of: String(repeating: first, count: 2), with: String(first))
        }
        if name.count >= 2, name.first == "[", name.last == "]" { return String(name.dropFirst().dropLast()) }
        return name.split(whereSeparator: { $0 == " " || $0 == "\t" || $0 == "\n" || $0 == "\r" }).first.map(String.init) ?? name
    }

    /// Reads a table's columns from its CREATE VIRTUAL TABLE statement.
    static func parse(name: String, module: String, sql: String) -> Table {
        let arguments = arguments(sql)
        let plain = arguments.filter { !$0.hasPrefix("+") }.map(unquote)
        let auxiliary = arguments.filter { $0.hasPrefix("+") }.map { unquote(String($0.dropFirst())) }
        var dimensions: [Dimension] = []
        var i = 1
        while i + 1 < plain.count { dimensions.append(Dimension(min: plain[i], max: plain[i + 1])); i += 2 }
        let problem = plain.count < 3 || plain.count % 2 == 0 ? "The definition doesn't have an id and min and max pairs." : ""
        return Table(name: name, module: module, id: plain.first ?? "id", dimensions: dimensions, auxiliary: auxiliary, problem: problem)
    }

    /// The span of an axis over all entries, widened a little when every entry has the same value.
    private static func span(_ low: [Double], _ high: [Double]) -> (Double, Double) {
        var a = low.min() ?? 0, b = high.max() ?? 1
        if b - a <= 0 { let pad = abs(a) > 0 ? abs(a) * 0.05 : 1; a -= pad; b += pad }
        return (a, b)
    }

    /// On the two drawn dimensions: pairs of entries whose boxes overlap, the share of the bounding box the boxes cover,
    /// and the share of that covered area where two or more boxes overlap (counted on a 200 × 200 grid).
    static func overlap(_ entries: [Entry], x: Int, y: Int) -> (pairs: Int, coverage: Double, overlapped: Double) {
        guard !entries.isEmpty else { return (0, 0, 0) }
        var pairs = 0
        for i in 0..<entries.count {
            for j in (i + 1)..<max(i + 1, entries.count) {
                let a = entries[i], b = entries[j]
                if a.min[x] < b.max[x] && b.min[x] < a.max[x] && a.min[y] < b.max[y] && b.min[y] < a.max[y] { pairs += 1 }
            }
        }
        let cells = 200
        let (x0, x1) = span(entries.map { $0.min[x] }, entries.map { $0.max[x] })
        let (y0, y1) = span(entries.map { $0.min[y] }, entries.map { $0.max[y] })
        var count = [UInt8](repeating: 0, count: cells * cells)
        func cell(_ value: Double, _ low: Double, _ high: Double) -> Int { min(cells - 1, max(0, Int(((value - low) / (high - low) * Double(cells)).rounded(.down)))) }
        for e in entries {
            // A cell counts when its centre lies inside the box.
            for i in cell(e.min[x], x0, x1)...cell(e.max[x], x0, x1) {
                let cx = x0 + (Double(i) + 0.5) / Double(cells) * (x1 - x0)
                guard cx >= e.min[x], cx <= e.max[x] else { continue }
                for j in cell(e.min[y], y0, y1)...cell(e.max[y], y0, y1) {
                    let cy = y0 + (Double(j) + 0.5) / Double(cells) * (y1 - y0)
                    if cy >= e.min[y], cy <= e.max[y], count[i * cells + j] < 2 { count[i * cells + j] += 1 }
                }
            }
        }
        let covered = count.filter { $0 > 0 }.count, overlapped = count.filter { $0 > 1 }.count
        return (pairs, Double(covered) / Double(cells * cells), covered > 0 ? Double(overlapped) / Double(covered) : 0)
    }

    static func number(_ value: Double) -> String {
        if value == value.rounded() && abs(value) < 1e15 { return String(Int64(value)) }
        var text = String(format: abs(value) >= 1000 ? "%.2f" : "%.4f", value)
        while text.hasSuffix("0") { text.removeLast() }
        if text.hasSuffix(".") { text.removeLast() }
        return text
    }

    /// The entries as boxes on dimensions x and y (an entry of a one-dimensional table gets its own row): each box
    /// filled lightly, the parts where boxes overlap filled copper, and every box outlined, so coverage and overlap show.
    static func boxes(_ entries: [Entry], table: Table, x: Int, y: Int, width: Double, height: Double) -> Figure {
        guard !entries.isEmpty else {
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "This R*Tree table has no entries.")])
        }
        let single = table.dimensions.count == 1
        let yAxis = single ? 1 : y
        func low(_ e: Entry, _ axis: Int, _ index: Int) -> Double { single && axis == 1 ? Double(index) : e.min[axis] }
        func high(_ e: Entry, _ axis: Int, _ index: Int) -> Double { single && axis == 1 ? Double(index) + 0.7 : e.max[axis] }
        let indexed = Array(entries.enumerated())
        var x0 = indexed.map { low($0.element, x, $0.offset) }.min()!, x1 = indexed.map { high($0.element, x, $0.offset) }.max()!
        var y0 = indexed.map { low($0.element, yAxis, $0.offset) }.min()!, y1 = indexed.map { high($0.element, yAxis, $0.offset) }.max()!
        if x1 - x0 <= 0 { x0 -= 1; x1 += 1 }
        if y1 - y0 <= 0 { y0 -= 1; y1 += 1 }
        let left = 70.0, top = 8.0, bottom = 26.0, right = 12.0
        let plotWidth = width - left - right, plotHeight = height - top - bottom
        func px(_ v: Double) -> Double { left + (v - x0) / (x1 - x0) * plotWidth }
        func py(_ v: Double) -> Double { top + plotHeight - (v - y0) / (y1 - y0) * plotHeight }
        func box(_ e: Entry, _ i: Int) -> (x: Double, y: Double, w: Double, h: Double) {
            let ax = px(low(e, x, i)), bx = px(high(e, x, i)), ay = py(high(e, yAxis, i)), by = py(low(e, yAxis, i))
            let w = max(3, bx - ax), h = max(3, by - ay)
            return (min(ax, left + plotWidth - w), min(ay, top + plotHeight - h), w, h)
        }
        func tip(_ e: Entry) -> String {
            "id \(e.id) · " + table.dimensions.enumerated().map { k, d in "\(d.min)–\(d.max) \(number(e.min[k])) to \(number(e.max[k]))" }.joined(separator: " · ")
        }
        var marks = [FigureMark(kind: "Rect", x: left, y: top, w: plotWidth, h: plotHeight, role: "track")]
        for (i, e) in indexed {
            let b = box(e, i)
            marks.append(FigureMark(kind: "Rect", x: b.x, y: b.y, w: b.w, h: b.h, role: "soft", key: String(e.id), tip: tip(e)))
        }
        // Overlaps, at most 400 of them, drawn over the fills.
        var drawn = 0
        outer: for i in 0..<indexed.count {
            for j in (i + 1)..<max(i + 1, indexed.count) {
                if drawn >= 400 { break outer }
                let a = box(entries[i], i), c = box(entries[j], j)
                let note = "ids \(entries[i].id) and \(entries[j].id) overlap"
                let ox = max(a.x, c.x), ow = min(a.x + a.w, c.x + c.w) - ox
                if single {
                    // Ranges on their own rows: mark the shared stretch on both rows.
                    if entries[i].min[x] >= entries[j].max[x] || entries[j].min[x] >= entries[i].max[x] || ow <= 0 { continue }
                    marks.append(FigureMark(kind: "Rect", x: ox, y: a.y, w: ow, h: a.h, role: "accent", tip: note))
                    marks.append(FigureMark(kind: "Rect", x: ox, y: c.y, w: ow, h: c.h, role: "accent", tip: note))
                    drawn += 1
                    continue
                }
                let oy = max(a.y, c.y), oh = min(a.y + a.h, c.y + c.h) - oy
                if ow <= 0 || oh <= 0 { continue }
                marks.append(FigureMark(kind: "Rect", x: ox, y: oy, w: ow, h: oh, role: "accent", tip: note))
                drawn += 1
            }
        }
        for (i, e) in indexed {
            let b = box(e, i), role = Figures.series(Int(abs(e.id) % 6))
            marks.append(FigureMark(kind: "Line", x: b.x, y: b.y, w: b.w, h: 0, role: role))
            marks.append(FigureMark(kind: "Line", x: b.x, y: b.y + b.h, w: b.w, h: 0, role: role))
            marks.append(FigureMark(kind: "Line", x: b.x, y: b.y, w: 0, h: b.h, role: role))
            marks.append(FigureMark(kind: "Line", x: b.x + b.w, y: b.y, w: 0, h: b.h, role: role))
        }
        let across = table.dimensions[x]
        marks.append(FigureMark(kind: "Text", x: left, y: top + plotHeight + 6, w: 120, h: 0, role: "muted", text: number(x0), size: 11))
        marks.append(FigureMark(kind: "Text", x: left + plotWidth - 120, y: top + plotHeight + 6, w: 120, h: 0, role: "muted", text: number(x1), size: 11))
        marks.append(FigureMark(kind: "Label", x: left + plotWidth / 2 - 150, y: top + plotHeight + 6, w: 300, h: 0, role: "ink", text: "\(across.min) – \(across.max)", size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: top, w: left - 6, h: 0, role: "muted", text: single ? "" : number(y1), size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: top + plotHeight - 14, w: left - 6, h: 0, role: "muted", text: single ? "" : number(y0), size: 11))
        marks.append(FigureMark(kind: "Text", x: 0, y: top + plotHeight / 2 - 7, w: left - 6, h: 0, role: "ink",
                                text: single ? "entries" : "\(table.dimensions[y].min)–\(table.dimensions[y].max)", size: 11))
        return Figure(width: width, height: height, marks: marks)
    }

    static func report(_ reading: Reading) -> InsightReport {
        let chosen = reading.chosen
        var measured: (pairs: Int, coverage: Double, overlapped: Double)?
        if let chosen, !reading.entries.isEmpty, chosen.dimensions.count >= 2 { measured = overlap(reading.entries, x: reading.x, y: reading.y) }
        var drawnOn = ""
        if let chosen, chosen.dimensions.count >= 2 {
            let a = chosen.dimensions[reading.x], b = chosen.dimensions[reading.y]
            drawnOn = "\(a.min)–\(a.max) across, \(b.min)–\(b.max) up"
        }
        var coverage = ""
        if let measured {
            coverage = Figures.percent(measured.coverage) + " of the bounding box" + (measured.coverage > 0 ? ", \(Figures.percent(measured.overlapped)) of that overlapped" : "")
        }
        let facts = ServerFacts.kept([
            ("R*Tree tables", "\(reading.tables.count)"),
            ("R*Tree in this build", reading.compiled ? "Yes" : "No"),
            ("Shown", chosen?.name ?? ""),
            ("Dimensions", chosen.map { "\($0.dimensions.count)" + ($0.module == "rtree_i32" ? " (32-bit integers)" : " (32-bit floats)") } ?? ""),
            ("Drawn on", drawnOn),
            ("Entries", chosen.map { $0.rows < 0 ? "" : "\($0.rows)" + (reading.truncated ? " (the first \(entryLimit) drawn)" : "") } ?? ""),
            ("Overlapping pairs", measured.map { "\($0.pairs)" } ?? ""),
            ("Coverage", coverage)
        ])
        let tables = SearchHits.table(["Table", "Module", "Dimensions", "Columns", "Auxiliary columns", "Entries", "Note"], reading.tables.map { t in
            [t.name, t.module, "\(t.dimensions.count)", ([t.id] + t.dimensions.flatMap { [$0.min, $0.max] }).joined(separator: ", "),
             t.auxiliary.joined(separator: ", "), t.rows < 0 ? "" : "\(t.rows)", t.problem]
        })
        let entries = SearchHits.table(["Id"] + (chosen?.dimensions.flatMap { [$0.min, $0.max] } ?? []), reading.entries.map { e in
            ["\(e.id)"] + zip(e.min, e.max).flatMap { [number($0.0), number($0.1)] }
        })
        let caption: String
        if reading.tables.isEmpty { caption = "This file has no R*Tree tables. They are made with CREATE VIRTUAL TABLE … USING rtree(id, minX, maxX, minY, maxY)." }
        else if !reading.compiled { caption = "This SQLite build has no R*Tree module, so the entries can't be read here. The definitions are listed." }
        else if let chosen {
            if !chosen.problem.isEmpty { caption = chosen.problem }
            else if chosen.dimensions.count == 1 { caption = "Each entry is a range on its own row. Where ranges overlap the boxes are copper." }
            else {
                caption = "Each entry is a box on the two dimensions drawn. Light fill shows what the boxes cover; copper shows where two or more overlap." +
                    (chosen.dimensions.count > 2 ? " Choose other dimensions to see the rest." : "")
            }
        } else { caption = "Choose an R*Tree table." }
        var figure: Figure?
        if let chosen, reading.compiled, chosen.problem.isEmpty {
            figure = boxes(reading.entries, table: chosen, x: reading.x, y: reading.y, width: 860, height: 320)
        }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Entries", note: chosen == nil ? "Choose an R*Tree table."
                           : "Entries in id order, the first \(entryLimit) at most. R*Tree keeps 32-bit values, so stored bounds can be slightly wider than what was inserted.", table: entries),
            InsightSection(title: "R*Tree tables", note: "R*Tree tables and their columns, from their CREATE VIRTUAL TABLE statements.", table: tables)
        ])
    }
}
