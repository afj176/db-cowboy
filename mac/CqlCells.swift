import Foundation

/// Write time and TTL for the cells of one row (README, Cassandra cells): the row is read again by its primary key with
/// SELECT WRITETIME(c), TTL(c) for each regular and static column. Key columns, counters and non-frozen collections or
/// user-defined types have no single write time, so they are listed with the reason. Also the read consistency levels
/// the workspace offers, with what each one means.
enum CqlCells {
    struct Cell: Sendable, Equatable {
        var column: String, kind: String, type: String, value: String
        var writeTime: Int64?
        var ttl: Int?
        var note: String
    }

    struct Plan: Sendable { var statement = "", read: [CqlModel.Column] = [], others: [Cell] = [], key = "", problem = "" }

    private static let native: Set<String> = ["ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float", "inet", "int",
                                              "smallint", "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"]

    /// Why a column has no single write time, or empty when WRITETIME and TTL can read it.
    static func unreadable(_ type: String) -> String {
        let t = type.trimmingCharacters(in: .whitespaces).lowercased()
        if t == "counter" { return "Counters have no write time or TTL." }
        if t.hasPrefix("list<") || t.hasPrefix("set<") || t.hasPrefix("map<") {
            return "A non-frozen collection keeps each element as its own cell, so it has no single write time or TTL."
        }
        let single = native.contains(t) || t.hasPrefix("frozen<") || t.hasPrefix("tuple<") || t.hasPrefix("vector<") || t.hasPrefix("'")
        return single ? "" : "A non-frozen user-defined type keeps each field as its own cell, so it has no single write time or TTL."
    }

    static func quote(_ name: String) -> String { "\"" + name.replacingOccurrences(of: "\"", with: "\"\"") + "\"" }

    private static func matches(_ text: String, _ pattern: String) -> Bool {
        text.range(of: "^(?:" + pattern + ")$", options: .regularExpression) != nil
    }

    private static let integer = #"-?\d+"#

    /// A key value as a CQL literal, from the text the workspace shows for it, or nil when that text can't stand for the
    /// value exactly (a shortened blob, a duration, a collection).
    static func literal(_ type: String, _ text: String) -> String? {
        switch type.trimmingCharacters(in: .whitespaces).lowercased() {
        case "text", "varchar", "ascii":
            return "'" + text.replacingOccurrences(of: "'", with: "''") + "'"
        case "int", "bigint", "smallint", "tinyint", "varint":
            return matches(text, integer) ? text : nil
        case "float", "double", "decimal":
            let number = matches(text, #"-?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?"#)
            return number || ["NaN", "Infinity", "-Infinity"].contains(text) ? text : nil
        case "boolean":
            let value = text.lowercased()
            return value == "true" || value == "false" ? value : nil
        case "uuid", "timeuuid":
            return matches(text, "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}") ? text.lowercased() : nil
        case "inet":
            return matches(text, "[0-9a-fA-F:.]+") ? "'" + text + "'" : nil
        case "timestamp":
            if matches(text, integer) { return text }
            return timestamp(text).map { String($0) }
        case "date":
            if matches(text, integer), let seconds = Int64(text), seconds > -62_135_596_800, seconds < 253_402_300_800 {
                return "'" + day(seconds) + "'"
            }
            return matches(text, #"-?\d{1,9}-\d{2}-\d{2}"#) ? "'" + text + "'" : nil
        case "time":
            if matches(text, integer) { return text }
            return matches(text, #"\d{2}:\d{2}:\d{2}(\.\d{1,9})?"#) ? "'" + text + "'" : nil
        case "blob":
            guard matches(text, #"0x[0-9A-Fa-f]* · \d+ bytes?"#), let space = text.firstIndex(of: " ") else { return nil }
            return String(text[..<space])
        default:
            return nil
        }
    }

    /// Milliseconds since 1970 from an ISO 8601 time such as 2024-03-01T06:30:00.0000000+00:00.
    private static func timestamp(_ text: String) -> Int64? {
        let pattern = #"^(\d{4})-(\d{2})-(\d{2})[T ](\d{2}):(\d{2}):(\d{2})(\.\d+)?(Z|[+-]\d{2}:?\d{2})?$"#
        guard let expression = try? NSRegularExpression(pattern: pattern),
              let match = expression.firstMatch(in: text, range: NSRange(text.startIndex..., in: text)) else { return nil }
        func part(_ index: Int) -> String {
            guard let range = Range(match.range(at: index), in: text) else { return "" }
            return String(text[range])
        }
        var components = DateComponents()
        components.year = Int(part(1)); components.month = Int(part(2)); components.day = Int(part(3))
        components.hour = Int(part(4)); components.minute = Int(part(5)); components.second = Int(part(6))
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = TimeZone(identifier: "UTC")!
        guard let date = calendar.date(from: components) else { return nil }
        var millis = Int64(date.timeIntervalSince1970) * 1000
        let fraction = part(7)
        if fraction.count > 1 { millis += Int64((Double("0" + fraction) ?? 0) * 1000) }
        let zone = part(8).replacingOccurrences(of: ":", with: "")
        if zone.count == 5, let hours = Int64(zone.dropFirst().prefix(2)), let minutes = Int64(zone.suffix(2)) {
            let offset = (hours * 60 + minutes) * 60_000
            millis += zone.hasPrefix("-") ? offset : -offset
        }
        return millis
    }

    private static func day(_ seconds: Int64) -> String {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.dateFormat = "yyyy-MM-dd"
        return formatter.string(from: Date(timeIntervalSince1970: TimeInterval(seconds)))
    }

    /// The statement that reads one row's write times and TTLs by its primary key, from the values the result shows.
    /// value gives a column's shown text, or nil when the result has no such column.
    static func lookup(keyspace: String, model: CqlModel.Model, value: (String) -> String?) -> Plan {
        var plan = Plan()
        var conditions: [String] = [], shown: [String] = []
        for c in model.partition + model.clustering {
            guard let text = value(c.name) else {
                plan.problem = "This result doesn't include \(c.name), part of \(model.table)'s primary key, so the row can't be found again. Browse the table or select every key column."
                return plan
            }
            if text == "NULL" { plan.problem = "\(c.name) is empty in this result, so the row can't be found by its key."; return plan }
            guard let shownLiteral = literal(c.type, text) else {
                plan.problem = "\(c.name) is a \(c.type), and its value as shown can't be used to find the row again."
                return plan
            }
            conditions.append("\(quote(c.name)) = \(shownLiteral)")
            shown.append("\(c.name) = \(text)")
            plan.others.append(Cell(column: c.name, kind: c.kind == "partition_key" ? "Partition key" : "Clustering", type: c.type, value: text,
                                    writeTime: nil, ttl: nil, note: "Part of the primary key; key columns carry no write time of their own."))
        }
        plan.key = shown.joined(separator: ", ")
        for c in model.statics + model.regular {
            let why = unreadable(c.type)
            if why.isEmpty { plan.read.append(c); continue }
            plan.others.append(Cell(column: c.name, kind: c.kind == "static" ? "Static" : "Regular", type: c.type, value: value(c.name) ?? "",
                                    writeTime: nil, ttl: nil, note: why))
        }
        guard !plan.read.isEmpty else { plan.problem = "\(model.table) has no columns with a write time of their own."; return plan }
        let selected = plan.read.map { "WRITETIME(\(quote($0.name))), TTL(\(quote($0.name))), \(quote($0.name))" }
        plan.statement = "SELECT \(selected.joined(separator: ", ")) FROM \(quote(keyspace)).\(quote(model.table)) WHERE \(conditions.joined(separator: " AND "))"
        return plan
    }

    /// "2023-11-14 22:13:20 UTC" from microseconds since 1970, or the raw number when it isn't a plausible time.
    static func written(_ micros: Int64) -> String {
        guard micros > 0, micros < 253_402_300_800_000_000 else { return "\(micros) (not microseconds since 1970)" }
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.dateFormat = "yyyy-MM-dd HH:mm:ss"
        return formatter.string(from: Date(timeIntervalSince1970: TimeInterval(micros / 1_000_000))) + " UTC"
    }

    static func age(_ micros: Int64, _ now: Int64) -> String {
        micros > 0 && now >= micros ? ServerFacts.uptime(Double(now - micros) / 1e6) + " ago" : ""
    }

    static func left(_ ttl: Int?) -> String { ttl.map { ServerFacts.uptime(Double($0)) + " left" } ?? "No TTL" }

    /// One line for a cell: when it was written and how long it has left, or why it has neither.
    static func describe(_ cell: Cell, now: Int64) -> String {
        if !cell.note.isEmpty { return cell.note }
        guard let time = cell.writeTime else { return "No value, so no write time." }
        return "Written \(written(time)) (\(age(time, now))) · \(left(cell.ttl))"
    }

    static func now() -> Int64 { Int64(Date().timeIntervalSince1970 * 1000) * 1000 }

    static func report(table: String, key: String, cells: [Cell], now: Int64) -> InsightReport {
        let timed = cells.filter { $0.writeTime != nil }
        let newest = timed.max { $0.writeTime! < $1.writeTime! }
        let oldest = timed.min { $0.writeTime! < $1.writeTime! }
        let expiring = cells.filter { $0.ttl != nil }.count
        var newestFact = "", oldestFact = ""
        if let newest, let time = newest.writeTime { newestFact = "\(newest.column): \(written(time))" }
        if let oldest, let time = oldest.writeTime, oldest != newest { oldestFact = "\(oldest.column): \(written(time))" }
        let facts = ServerFacts.kept([
            ("Table", table), ("Row", key), ("Newest write", newestFact), ("Oldest write", oldestFact),
            ("Cells with a TTL", expiring > 0 ? CqlCluster.count(expiring) : "None")
        ])
        let rows = SearchHits.table(["Column", "Kind", "Type", "Value", "Written", "Age", "TTL", "Note"], cells.map { c in
            let time = c.writeTime.map(written) ?? ""
            let since = c.writeTime.map { age($0, now) } ?? ""
            let remaining = !c.note.isEmpty || c.writeTime == nil ? "" : left(c.ttl)
            let note = !c.note.isEmpty ? c.note : (c.writeTime == nil ? "No value, so no write time." : "")
            return [c.column, c.kind, c.type, c.value, time, since, remaining, note]
        })
        let caption = "Each cell's write time is the timestamp stored with it (microseconds since 1970, set by the client or the coordinator); the newest write wins when replicas disagree. TTL is the seconds left before the cell expires and becomes a tombstone."
        return InsightReport(facts: facts, figure: nil, caption: caption, sections: [
            InsightSection(title: "Cells", note: "Read again by the row's primary key with WRITETIME() and TTL().", table: rows)
        ])
    }

    // MARK: Read consistency

    struct Level: Sendable { var name: String, explanation: String }

    static let levels: [Level] = [
        Level(name: "LOCAL_ONE", explanation: "One replica in this data center answers. The fastest read; it can miss a write that hasn't reached that replica yet."),
        Level(name: "ONE", explanation: "The first replica to answer, in any data center. Fast, and like LOCAL_ONE it can return older data."),
        Level(name: "TWO", explanation: "Two replicas must answer; the newest value of the two wins."),
        Level(name: "THREE", explanation: "Three replicas must answer; the newest value of the three wins."),
        Level(name: "LOCAL_QUORUM", explanation: "A majority of the replicas in this data center. With writes at LOCAL_QUORUM too, reads see the latest write."),
        Level(name: "QUORUM", explanation: "A majority of all replicas across data centers. Consistent with QUORUM writes, at the cost of cross-data-center latency."),
        Level(name: "ALL", explanation: "Every replica must answer. The read fails if any replica is down.")
    ]

    static let vectorNote = "Vector searches (ANN OF) always read at LOCAL_ONE; Cassandra refuses them at higher levels."

    static func explain(_ level: String) -> String { levels.first { $0.name == level }?.explanation ?? "" }
}
