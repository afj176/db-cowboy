import Foundation

/// A Cassandra or ScyllaDB table's data model (README, Cassandra data model): how rows are grouped into partitions by
/// the partition key and sorted inside them by the clustering columns, drawn as a card, with the queries the table can
/// answer. check() reads a SELECT's WHERE clause against the keys and explains what the server would refuse before it
/// does.
enum CqlModel {
    struct Column: Sendable, Equatable { var name: String, kind: String, position: Int, type: String, order: String }

    struct Model: Sendable {
        var table: String
        var columns: [Column]
        var indexed: [String]

        private func of(_ kind: String, byPosition: Bool) -> [Column] {
            columns.enumerated().filter { $0.element.kind == kind }.sorted {
                if byPosition { return $0.element.position != $1.element.position ? $0.element.position < $1.element.position : $0.offset < $1.offset }
                return $0.element.name != $1.element.name ? $0.element.name.utf8.lexicographicallyPrecedes($1.element.name.utf8) : $0.offset < $1.offset
            }.map(\.element)
        }
        var partition: [Column] { of("partition_key", byPosition: true) }
        var clustering: [Column] { of("clustering", byPosition: true) }
        var statics: [Column] { of("static", byPosition: false) }
        var regular: [Column] { of("regular", byPosition: false) }
    }

    private static func regex(_ pattern: String, _ options: NSRegularExpression.Options = [.caseInsensitive]) -> NSRegularExpression {
        try! NSRegularExpression(pattern: pattern, options: options)
    }
    private static func groups(_ expression: NSRegularExpression, _ text: String) -> [String]? {
        let ns = text as NSString
        guard let match = expression.firstMatch(in: text, range: NSRange(location: 0, length: ns.length)) else { return nil }
        return (0..<match.numberOfRanges).map { match.range(at: $0).location == NSNotFound ? "" : ns.substring(with: match.range(at: $0)) }
    }

    static func unquote(_ name: String) -> String {
        guard name.count > 1, name.hasPrefix("\""), name.hasSuffix("\"") else { return name }
        return String(name.dropFirst().dropLast()).replacingOccurrences(of: "\"\"", with: "\"")
    }

    /// An identifier as Cassandra stores it: unquoted names fold to lower case.
    static func normalize(_ name: String) -> String {
        let trimmed = name.trimmingCharacters(in: .whitespaces)
        return trimmed.count > 1 && trimmed.hasPrefix("\"") && trimmed.hasSuffix("\"") ? unquote(trimmed) : trimmed.lowercased()
    }

    /// The column an index covers, from its target option: values(tags), keys(m), full(f) or a plain name.
    static func indexTarget(_ target: String) -> String {
        let trimmed = target.trimmingCharacters(in: .whitespaces)
        if let match = groups(regex(#"^(?:values|keys|entries|full)\((.+)\)$"#), trimmed) { return unquote(match[1]) }
        return unquote(trimmed)
    }

    static func quote(_ name: String) -> String {
        if groups(regex("^[a-z][a-z0-9_]*$", []), name) != nil { return name }
        return "\"" + name.replacingOccurrences(of: "\"", with: "\"\"") + "\""
    }

    static func arrow(_ column: Column) -> String { column.order.lowercased() == "desc" ? "↓" : "↑" }

    private static func restrict(_ columns: [Column]) -> String { columns.map { quote($0.name) + " = ?" }.joined(separator: " AND ") }

    /// The query that reads one partition, for the editor.
    static func partitionQuery(_ model: Model) -> String { "SELECT * FROM \(quote(model.table)) WHERE \(restrict(model.partition))" }

    static func report(_ model: Model, defaultTtl: Int, graceSeconds: Int) -> InsightReport {
        let partition = model.partition, clustering = model.clustering, statics = model.statics, regular = model.regular
        func names(_ columns: [Column]) -> String { columns.map(\.name).joined(separator: ", ") }
        func sortedBy(_ columns: [Column]) -> String { columns.map { "\($0.name) \(arrow($0))" }.joined(separator: ", ") }
        let facts = ServerFacts.kept([
            ("Table", model.table),
            ("Partition key", partition.map { "\($0.name) \($0.type)" }.joined(separator: ", ")),
            ("Clustering", clustering.isEmpty ? "None: one row per partition" : sortedBy(clustering)),
            ("Static columns", names(statics)),
            ("Other columns", "\(regular.count)"),
            ("Indexed", model.indexed.joined(separator: ", ")),
            ("Default TTL", defaultTtl > 0 ? ServerFacts.uptime(Double(defaultTtl)) : ""),
            ("Tombstones kept for", graceSeconds > 0 ? ServerFacts.uptime(Double(graceSeconds)) : "")
        ])
        // The card: the partition key above a partition holding its rows, sorted by the clustering columns.
        var marks: [FigureMark] = []
        let width = 860.0
        marks.append(FigureMark(kind: "Text", x: 0, y: 0, w: 0, h: 0, role: "muted", text: "Partition key", size: 11))
        var x = 96.0
        for c in partition {
            let w = max(90, Double(c.name.count + c.type.count) * 7 + 24)
            marks.append(FigureMark(kind: "Rect", x: x, y: -3, w: w, h: 22, role: "accent", key: "query",
                                    tip: "Partition key column \(c.name) (\(c.type)). Click to put a one-partition query in the editor."))
            marks.append(FigureMark(kind: "Text", x: x + 8, y: 0, w: w - 12, h: 0, role: "on", text: "\(c.name) \(c.type)", key: "query", size: 12, bold: true))
            x += w + 8
        }
        let top = 30.0, rowHeight = 30.0
        let rows = clustering.isEmpty ? 1 : 3
        let boxHeight = 34 + (statics.isEmpty ? 0 : 34) + Double(rows) * (rowHeight + 6) + 8
        marks.append(FigureMark(kind: "Rect", x: 0, y: top, w: width, h: boxHeight, role: "track", key: "query",
                                tip: "One partition: every row with the same partition key, stored together on the same replicas."))
        marks.append(FigureMark(kind: "Text", x: 12, y: top + 8, w: 600, h: 0, role: "ink",
                                text: "One partition per \(partition.count == 1 ? partition[0].name : "(\(names(partition)))")" +
                                    (clustering.isEmpty ? " · one row each" : " · rows sorted by \(sortedBy(clustering))"),
                                key: "query", size: 12.5, bold: true))
        var y = top + 34
        if !statics.isEmpty {
            marks.append(FigureMark(kind: "Rect", x: 12, y: y, w: width - 24, h: 26, role: Figures.series(3),
                                    tip: "Static columns hold one value per partition, shared by all its rows."))
            marks.append(FigureMark(kind: "Text", x: 22, y: y + 5, w: width - 44, h: 0, role: "on", text: "Static: \(names(statics)) · one value per partition"))
            y += 34
        }
        let rest = names(regular)
        for row in 0..<rows {
            marks.append(FigureMark(kind: "Rect", x: 12, y: y, w: width - 24, h: rowHeight, role: "soft",
                                    tip: rows > 1 ? "Row \(row + 1) in clustering order" : "The partition's only row"))
            var cx = 20.0
            for c in clustering {
                let label = "\(c.name) \(arrow(c))"
                let w = max(70, Double(label.count) * 7 + 18)
                marks.append(FigureMark(kind: "Rect", x: cx, y: y + 4, w: w, h: rowHeight - 8, role: Figures.series(0),
                                        tip: "Clustering column \(c.name) (\(c.type)), \(arrow(c) == "↓" ? "descending" : "ascending")"))
                marks.append(FigureMark(kind: "Text", x: cx + 8, y: y + 8, w: w - 12, h: 0, role: "on", text: label, size: 11.5, bold: true))
                cx += w + 6
            }
            marks.append(FigureMark(kind: "Text", x: cx + 6, y: y + 8, w: width - cx - 40, h: 0, role: "muted",
                                    text: row == rows - 1 && rows > 1 ? "…" : rest.isEmpty ? "(no other columns)" : rest, size: 11.5))
            y += rowHeight + 6
        }
        if !model.indexed.isEmpty {
            marks.append(FigureMark(kind: "Text", x: 0, y: top + boxHeight + 8, w: width, h: 0, role: "muted",
                                    text: "Indexed: " + model.indexed.joined(separator: ", "), size: 11.5))
        }
        let figure = Figure(width: width, height: top + boxHeight + (model.indexed.isEmpty ? 8 : 30), marks: marks)
        var queries = Figures.table(["Query", "Works", "Why"])
        func add(_ row: [String]) { queries.rows.append(row); queries.nullColumns.append([]) }
        let keyed = restrict(partition), from = "SELECT * FROM \(quote(model.table))"
        add(["\(from) WHERE \(keyed)", "Yes", "Reads one partition from its replicas." + (clustering.isEmpty ? "" : " Rows come back sorted by \(sortedBy(clustering)).")])
        for i in clustering.indices {
            let equal = clustering.prefix(i).map { " AND \(quote($0.name)) = ?" }.joined()
            add(["\(from) WHERE \(keyed)\(equal) AND \(quote(clustering[i].name)) > ?", "Yes",
                 i == 0 ? "Reads a slice of one partition by \(clustering[0].name)." : "Reads a slice: \(names(Array(clustering.prefix(i)))) fixed, then a range on \(clustering[i].name)."])
        }
        if clustering.count >= 2 {
            add(["\(from) WHERE \(keyed) AND \(quote(clustering[1].name)) = ?", "Needs ALLOW FILTERING",
                 "\(clustering[1].name) can only be restricted once \(clustering[0].name) is."])
        }
        if !clustering.isEmpty {
            add(["\(from) WHERE \(keyed) ORDER BY \(clustering.map { quote($0.name) + (arrow($0) == "↑" ? " DESC" : " ASC") }.joined(separator: ", "))", "Yes",
                 "Clustering order can be reversed as a whole, within one partition."])
        }
        if partition.count >= 2 {
            add(["\(from) WHERE \(quote(partition[0].name)) = ?", "Needs ALLOW FILTERING",
                 "Every partition key column (\(names(partition))) is needed to find the partition."])
        }
        if let first = clustering.first {
            add(["\(from) WHERE \(quote(first.name)) = ?", "Needs ALLOW FILTERING", "Without the partition key every partition on every node has to be read."])
        }
        for name in model.indexed {
            add(["\(from) WHERE \(quote(name)) = ?", "Yes, through the index", "The index finds the rows, but without the partition key it asks every node."])
        }
        if let plain = regular.first(where: { !model.indexed.contains($0.name) }) {
            add(["\(from) WHERE \(quote(plain.name)) = ?", "Needs an index or ALLOW FILTERING", "\(plain.name) isn't part of the primary key and has no index."])
        }
        var columns = Figures.table(["Column", "Kind", "Position", "Type", "Order"])
        for c in partition + clustering + statics + regular {
            columns.rows.append([c.name, c.kind.replacingOccurrences(of: "_", with: " "),
                                 c.kind == "partition_key" || c.kind == "clustering" ? "\(c.position + 1)" : "", c.type,
                                 c.kind == "clustering" ? c.order.uppercased() : ""])
            columns.nullColumns.append([])
        }
        return InsightReport(facts: facts, figure: figure,
                             caption: "A partition holds every row with the same partition key and lives on the same replicas; inside it rows are kept in clustering order. Click the partition to put a one-partition query in the editor.",
                             sections: [InsightSection(title: "Queries", note: "What this table can answer without scanning, and what the server would refuse.", table: queries),
                                        InsightSection(title: "Columns", note: "", table: columns)])
    }

    /// Blanks out string contents and comments, so keywords inside them aren't read.
    static func stripComments(_ text: String) -> String {
        let chars = Array(text)
        var output = ""
        var i = 0
        while i < chars.count {
            if chars[i] == "'" {
                var end = i + 1
                while end < chars.count && !(chars[end] == "'" && (end + 1 >= chars.count || chars[end + 1] != "'")) { end += chars[end] == "'" ? 2 : 1 }
                output += "'" + String(repeating: " ", count: max(0, min(end, chars.count) - i - 1)) + "'"
                i = end + 1
                continue
            }
            if i + 1 < chars.count && ((chars[i] == "-" && chars[i + 1] == "-") || (chars[i] == "/" && chars[i + 1] == "/")) {
                while i < chars.count && chars[i] != "\n" { i += 1 }
                output += " "
                continue
            }
            if i + 1 < chars.count && chars[i] == "/" && chars[i + 1] == "*" {
                var end = i + 2
                while end + 1 < chars.count && !(chars[end] == "*" && chars[end + 1] == "/") { end += 1 }
                i = end + 2
                output += " "
                continue
            }
            output.append(chars[i])
            i += 1
        }
        return output
    }

    private static func split(_ written: String) -> (keyspace: String, table: String) {
        var quoted = false
        for (offset, ch) in written.enumerated() {
            if ch == "\"" { quoted.toggle() }
            else if ch == ".", !quoted {
                let index = written.index(written.startIndex, offsetBy: offset)
                return (normalize(String(written[..<index])), normalize(String(written[written.index(after: index)...])))
            }
        }
        return ("", normalize(written))
    }

    private static let fromPattern = regex(#"\bFROM\s+((?:"(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)(?:\.(?:"(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*))?)"#)

    /// The keyspace (empty when not written) and table a query reads, as Cassandra stores their names.
    static func target(_ query: String) -> (keyspace: String, table: String) {
        guard let match = groups(fromPattern, stripComments(query)) else { return ("", "") }
        return split(match[1])
    }

    /// Reads a SELECT's WHERE clause against the table's keys and explains what Cassandra would refuse, or returns
    /// empty when the query reads the table the way it is laid out (or says ALLOW FILTERING, or uses token()).
    static func check(_ model: Model, _ query: String) -> String {
        let text = stripComments(query)
        guard let from = groups(fromPattern, text), split(from[1]).table == model.table else { return "" }
        if groups(regex(#"\bALLOW\s+FILTERING\b"#), text) != nil { return "" }
        guard let where_ = groups(regex(#"\bWHERE\s+(.+?)(?=\s+(?:GROUP\s+BY|ORDER\s+BY|PER\s+PARTITION\s+LIMIT|LIMIT|ALLOW\s+FILTERING)\b|\s*;|\s*$)"#,
                                       [.caseInsensitive, .dotMatchesLineSeparators]), text) else { return "" }
        let clause = Array(where_[1])
        var conditions: [String] = []
        var depth = 0, start = 0, i = 0
        while i < clause.count {
            if clause[i] == "(" { depth += 1 }
            else if clause[i] == ")" { depth -= 1 }
            else if depth == 0, i + 5 <= clause.count, String(clause[i..<i + 5]).uppercased() == " AND " {
                conditions.append(String(clause[start..<i]))
                start = i + 5
                i += 5
                continue
            }
            i += 1
        }
        conditions.append(String(clause[start...]))
        let condition = regex(#"^("(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)\s*(=|<=|>=|<|>|\bIN\b|\bCONTAINS\s+KEY\b|\bCONTAINS\b|\bLIKE\b)"#)
        var restricted: [String: String] = [:]
        for part in conditions {
            guard let match = groups(condition, part.trimmingCharacters(in: .whitespaces)) else { return "" }   // token(), tuples: leave to the server
            restricted[normalize(match[1])] = match[2].uppercased().replacingOccurrences(of: " ", with: "")
        }
        func equality(_ op: String) -> Bool { op == "=" || op == "IN" }
        let partition = model.partition, clustering = model.clustering
        let partitionNames = partition.map(\.name).joined(separator: ", ")
        let missing = partition.filter { !(restricted[$0.name].map(equality) ?? false) }.map(\.name)
        let unindexed = restricted.keys.sorted().filter { name in
            model.columns.contains { $0.name == name && ($0.kind == "regular" || $0.kind == "static") } && !model.indexed.contains(name)
        }
        if !unindexed.isEmpty {
            let one = unindexed.count == 1
            return "\(unindexed.joined(separator: ", ")) \(one ? "isn't" : "aren't") part of the primary key and \(one ? "has" : "have") no index, so the server would have to read every row to filter on \(one ? "it" : "them"). Restrict the partition key (\(partitionNames)) and clustering columns instead, add an index, or add ALLOW FILTERING if a full scan is acceptable."
        }
        if restricted.keys.contains(where: model.indexed.contains) { return "" }   // an indexed column: the index serves the query
        if !missing.isEmpty && missing.count < partition.count {
            return "The partition key needs every column: \(missing.joined(separator: ", ")) \(missing.count == 1 ? "is" : "are") missing, so the server can't tell which partition to read. Restrict \(missing.joined(separator: " and ")) with = or IN too."
        }
        let clusteringUsed = clustering.filter { restricted[$0.name] != nil }.map(\.name)
        if missing.count == partition.count && !clusteringUsed.isEmpty {
            return "Without the partition key (\(partitionNames)) the server would read every partition on every node to filter on \(clusteringUsed.joined(separator: ", ")). Restrict the partition key first."
        }
        var gap: String?, range: String?
        for c in clustering {
            guard let op = restricted[c.name] else { if gap == nil { gap = c.name }; continue }
            if let gap { return "\(c.name) comes after \(gap) in the clustering order, so \(gap) has to be restricted before \(c.name) can be." }
            if let range { return "After a range on \(range), later clustering columns like \(c.name) can't be restricted. Use = on \(range), or drop the condition on \(c.name)." }
            if !equality(op) { range = c.name }
        }
        return ""
    }
}

/// A traced CQL query (README, Cassandra tracing): the server records each step of the request in system_traces, by
/// node and thread, with the microseconds since the request started on that node. This draws them on a timeline and
/// reads the tombstones and SSTables the steps report.
enum CqlTrace {
    struct Event: Sendable { var source: String, thread: String, elapsed: Int64, activity: String }
    struct Trace: Sendable { var coordinator: String, durationMicros: Int64, request: String, started: String, events: [Event] }

    private static let readPattern = try! NSRegularExpression(pattern: #"Read (\d+) live rows? and (\d+) tombstone"#, options: [.caseInsensitive])
    private static let ssTablePattern = try! NSRegularExpression(pattern: #"Merged data from memtables and (\d+) sstables"#, options: [.caseInsensitive])

    private static func numbers(_ expression: NSRegularExpression, _ text: String) -> [Int64]? {
        let ns = text as NSString
        guard let match = expression.firstMatch(in: text, range: NSRange(location: 0, length: ns.length)) else { return nil }
        return (1..<match.numberOfRanges).map { Int64(ns.substring(with: match.range(at: $0))) ?? 0 }
    }

    static func grouped(_ value: Int64) -> String {
        var text = String(value)
        var index = text.count - 3
        while index > 0 { text.insert(",", at: text.index(text.startIndex, offsetBy: index)); index -= 3 }
        return text
    }

    static func report(_ trace: Trace) -> InsightReport {
        let events = trace.events.enumerated().sorted {
            $0.element.source != $1.element.source ? $0.element.source < $1.element.source
                : $0.element.elapsed != $1.element.elapsed ? $0.element.elapsed < $1.element.elapsed : $0.offset < $1.offset
        }.map(\.element)
        var sources: [String] = []
        var live: Int64 = 0, tombstones: Int64 = 0, ssTables: Int64 = 0
        var reads = false, merges = false
        for e in events {
            if !sources.contains(e.source) { sources.append(e.source) }
            if let read = numbers(readPattern, e.activity) { reads = true; live += read[0]; tombstones += read[1] }
            if let merged = numbers(ssTablePattern, e.activity) { merges = true; ssTables += merged[0] }
        }
        let facts = ServerFacts.kept([
            ("Request", trace.request), ("Coordinator", trace.coordinator),
            ("Duration", trace.durationMicros > 0 ? Figures.micros(Double(trace.durationMicros)) : ""),
            ("Started", trace.started), ("Nodes involved", "\(sources.count)"), ("Steps", "\(events.count)"),
            ("Rows read", reads ? grouped(live) : ""), ("Tombstones read", reads ? grouped(tombstones) : ""), ("SSTables merged", merges ? grouped(ssTables) : "")
        ])
        // Each step lasts until the next step on the same node; the coordinator's lane comes first.
        let lanes = sources.sorted { ($0 == trace.coordinator) != ($1 == trace.coordinator) ? $0 == trace.coordinator : $0 < $1 }
        var timeline: [Figures.TimelineEvent] = []
        for source in lanes {
            let steps = events.filter { $0.source == source }
            for (i, step) in steps.enumerated() {
                let end = i + 1 < steps.count ? steps[i + 1].elapsed : step.elapsed
                let heavy = (numbers(readPattern, step.activity)?[1] ?? 0) > 0
                timeline.append(Figures.TimelineEvent(lane: source == trace.coordinator ? "\(source) (coordinator)" : source, start: Double(step.elapsed),
                                                      end: Double(end), label: step.activity, role: heavy ? "accent" : Figures.series(i % 2), key: "\(i)"))
            }
        }
        var table = Figures.table(["Elapsed", "Node", "Thread", "Step"])
        for e in events.sorted(by: { $0.elapsed != $1.elapsed ? $0.elapsed < $1.elapsed : $0.source < $1.source }) {
            table.rows.append([Figures.micros(Double(e.elapsed)), e.source, e.thread, e.activity])
            table.nullColumns.append([])
        }
        let caption = events.isEmpty ? "The server recorded no trace events for this request."
            : "Each lane is a node; each bar is a step of the request, lasting until that node's next step. Times count from when the request reached each node." +
              (tombstones > 0 ? " Copper steps read tombstones, which slow reads down until compaction removes them." : "")
        return InsightReport(facts: facts, figure: events.isEmpty ? nil : Figures.timeline(timeline, width: 860, labelWidth: 190), caption: caption,
                             sections: [InsightSection(title: "Steps", note: "From system_traces.events, in the order they happened.", table: table)])
    }
}
