import CMongo
import Foundation

// The MongoDB views beyond schema and search (README, MongoDB views): change stream, time series, validation rules,
// GridFS and index health. Each only reads: a change stream, listCollections, find, $collStats and $indexStats.

/// A BSON value with its fields in their stored order.
struct MongoValue: Sendable {
    enum Kind: Sendable { case document, array, string, objectId, int32, int64, decimal, number, boolean, date, null, binary, timestamp, other }
    var kind: Kind = .null
    /// A string, an ObjectId's hex, a decimal, or other values as relaxed JSON.
    var text = ""
    var number = 0.0
    /// int32 and int64 values, a date's milliseconds, a timestamp's seconds.
    var integer: Int64 = 0
    var flag = false
    var data = Data()
    var members: [(key: String, value: MongoValue)] = []

    subscript(_ name: String) -> MongoValue? { members.first { $0.key == name }?.value }
    var isDocument: Bool { kind == .document }
    var isArray: Bool { kind == .array }
    var isNumber: Bool { kind == .int32 || kind == .int64 || kind == .number || kind == .decimal }
    var double: Double { kind == .int32 || kind == .int64 ? Double(integer) : number }
    func string(_ name: String) -> String { self[name].map { $0.kind == .string ? $0.text : "" } ?? "" }
    func whole(_ name: String) -> Int64? {
        guard let value = self[name], value.isNumber else { return nil }
        return Int64(value.double.rounded())
    }

    static func read(_ iter: UnsafeMutableRawPointer) -> MongoValue {
        var value = MongoValue()
        let type = cowboy_bson_type(iter)
        switch type {
        case BSON_TYPE_DOCUMENT, BSON_TYPE_ARRAY:
            value.kind = type == BSON_TYPE_DOCUMENT ? .document : .array
            if let child = cowboy_bson_children(iter) {
                defer { bson_free(child) }
                while cowboy_bson_next(child) { value.members.append((String(cString: cowboy_bson_key(child)), read(child))) }
            }
        case BSON_TYPE_UTF8:
            var length: UInt32 = 0
            if let text = cowboy_bson_utf8_length(iter, &length) {
                value.text = String(decoding: UnsafeRawBufferPointer(start: text, count: Int(length)), as: UTF8.self)
            }
            value.kind = .string
        case BSON_TYPE_OID:
            var hex = [CChar](repeating: 0, count: 25)
            cowboy_bson_oid_hex(iter, &hex)
            value.kind = .objectId
            value.text = String(cString: hex)
        case BSON_TYPE_INT32: value.kind = .int32; value.integer = cowboy_bson_int64(iter)
        case BSON_TYPE_INT64: value.kind = .int64; value.integer = cowboy_bson_int64(iter)
        case BSON_TYPE_DOUBLE: value.kind = .number; value.number = cowboy_bson_as_double(iter)
        case BSON_TYPE_DECIMAL128:
            var text = [CChar](repeating: 0, count: 64)
            cowboy_bson_decimal_text(iter, &text)
            value.kind = .decimal
            value.text = String(cString: text)
            value.number = Double(value.text) ?? 0
        case BSON_TYPE_BOOL: value.kind = .boolean; value.flag = cowboy_bson_bool(iter)
        case BSON_TYPE_DATE_TIME: value.kind = .date; value.integer = cowboy_bson_date(iter)
        case BSON_TYPE_NULL: value.kind = .null
        case BSON_TYPE_BINARY:
            var length: UInt32 = 0
            if let bytes = cowboy_bson_binary(iter, &length) { value.data = Data(bytes: bytes, count: Int(length)) }
            value.kind = .binary
        case BSON_TYPE_TIMESTAMP: value.kind = .timestamp; value.integer = cowboy_bson_timestamp_seconds(iter)
        default:
            value.kind = .other
            if let wrapped = MongoWorkspace.consume(cowboy_bson_relaxed_value(iter)), let colon = wrapped.firstIndex(of: ":"),
               let end = wrapped.lastIndex(of: "}") {
                value.text = wrapped[wrapped.index(after: colon)..<end].trimmingCharacters(in: .whitespaces)
            }
        }
        return value
    }

    static func document(_ document: UnsafeRawPointer) -> MongoValue {
        var value = MongoValue(kind: .document)
        if let iter = cowboy_bson_iterator(document) {
            defer { bson_free(iter) }
            while cowboy_bson_next(iter) { value.members.append((String(cString: cowboy_bson_key(iter)), read(iter))) }
        }
        return value
    }

    static func text(_ string: String) -> MongoValue { MongoValue(kind: .string, text: string) }
}

enum MongoText {
    /// A number with at most three decimals and no trailing zeros: 12, 12.5, 0.333.
    static func number(_ value: Double) -> String {
        guard value.isFinite else { return value.isNaN ? "NaN" : value > 0 ? "Infinity" : "-Infinity" }
        var text = String(format: "%.3f", (value * 1000).rounded() / 1000)
        if text.contains(".") {
            while text.hasSuffix("0") { text.removeLast() }
            if text.hasSuffix(".") { text.removeLast() }
        }
        return text == "-0" ? "0" : text
    }

    static func count(_ value: Int) -> String { SearchHits.grouped(value) }

    static func format(_ milliseconds: Int64, _ pattern: String) -> String {
        let seconds = milliseconds >= 0 ? milliseconds / 1000 : (milliseconds - 999) / 1000
        var time = time_t(seconds)
        var parts = tm()
        guard gmtime_r(&time, &parts) != nil else { return "" }
        var buffer = [CChar](repeating: 0, count: 64)
        let written = strftime(&buffer, buffer.count, pattern, &parts)
        return written > 0 ? String(cString: buffer) : ""
    }

    /// A UTC time as 2025-01-01 00:05:00Z.
    static func time(_ milliseconds: Int64) -> String { format(milliseconds, "%Y-%m-%d %H:%M:%SZ") }

    static func plural(_ count: Int64, _ unit: String) -> String { "\(self.count(Int(count))) \(unit)\(count == 1 ? "" : "s")" }

    /// "1 day", "6 hours", "90 seconds" from a count of seconds.
    static func duration(_ seconds: Int64) -> String {
        if seconds > 0 && seconds % 86400 == 0 { return plural(seconds / 86400, "day") }
        if seconds > 0 && seconds % 3600 == 0 { return plural(seconds / 3600, "hour") }
        if seconds > 0 && seconds % 60 == 0 { return plural(seconds / 60, "minute") }
        return plural(seconds, "second")
    }

    static func quoted(_ text: String) -> String { MongoSearch.json(text) }

    /// Compact relaxed Extended JSON, written the way the MongoDB drivers write it: { "city" : 1 }.
    static func json(_ value: MongoValue) -> String {
        switch value.kind {
        case .document, .array:
            if value.members.isEmpty { return value.isDocument ? "{ }" : "[ ]" }
            let parts: [String] = value.members.map { member in
                value.isDocument ? quoted(member.key) + " : " + json(member.value) : json(member.value)
            }
            return (value.isDocument ? "{ " : "[ ") + parts.joined(separator: ", ") + (value.isDocument ? " }" : " ]")
        case .string: return quoted(value.text)
        case .objectId: return "{ \"$oid\" : \"\(value.text)\" }"
        case .int32, .int64: return String(value.integer)
        case .number: return number(value.number)
        case .decimal: return "{ \"$numberDecimal\" : \"\(value.text)\" }"
        case .boolean: return value.flag ? "true" : "false"
        case .date: return "{ \"$date\" : \"\(format(value.integer, "%Y-%m-%dT%H:%M:%SZ"))\" }"
        case .null: return "null"
        case .binary: return "{ \"$binary\" : { \"base64\" : \"\(value.data.base64EncodedString())\", \"subType\" : \"00\" } }"
        case .timestamp: return "{ \"$timestamp\" : { \"t\" : \(value.integer), \"i\" : 0 } }"
        case .other: return value.text
        }
    }

    /// The same JSON, indented two spaces a level, one line per entry.
    static func pretty(_ value: MongoValue, depth: Int = 0, lead: String = "", into lines: inout [String]) {
        let indent = String(repeating: " ", count: depth * 2)
        guard (value.isDocument || value.isArray) && !value.members.isEmpty else {
            lines.append(indent + lead + json(value))
            return
        }
        lines.append(indent + lead + (value.isDocument ? "{" : "["))
        for (index, member) in value.members.enumerated() {
            let before = lines.count
            pretty(member.value, depth: depth + 1, lead: value.isDocument ? quoted(member.key) + " : " : "", into: &lines)
            if index + 1 < value.members.count && lines.count > before { lines[lines.count - 1] += "," }
        }
        lines.append(indent + (value.isDocument ? "}" : "]"))
    }

    /// A value as people read it: strings bare, numbers plainly, ObjectIds as hex, dates as UTC, the rest as relaxed JSON.
    static func show(_ value: MongoValue) -> String {
        switch value.kind {
        case .string, .objectId, .decimal: return value.text
        case .int32, .int64: return String(value.integer)
        case .number: return number(value.number)
        case .boolean: return value.flag ? "true" : "false"
        case .date: return time(value.integer)
        case .null: return "null"
        default: return json(value)
        }
    }

    static func orIfEmpty(_ text: String, _ fallback: String) -> String { text.isEmpty ? fallback : text }
}

/// The change stream view (README, MongoDB change stream): inserts, updates, replaces and deletes on one collection as
/// they happen, newest first and bounded. A change stream only reads; it needs a replica set or a sharded cluster.
enum MongoChanges {
    static let kept = 200
    static let needsReplicaSet = "Change streams need a replica set or a sharded cluster. This server is a standalone mongod, so it has no change stream to watch."

    struct Event: Sendable { var operation: String; var key: String; var time: Int64?; var changed: String }

    static func standalone(_ code: Int, _ message: String) -> Bool { code == 40573 || message.contains("only supported on replica sets") }

    static func read(_ change: MongoValue) -> Event {
        var event = Event(operation: MongoText.orIfEmpty(change.string("operationType"), "unknown"), key: "", time: nil, changed: "")
        if let key = change["documentKey"], key.isDocument { event.key = key["_id"].map(MongoText.show) ?? MongoText.json(key) }
        if let wall = change["wallTime"], wall.kind == .date { event.time = wall.integer }
        else if let cluster = change["clusterTime"], cluster.kind == .timestamp { event.time = cluster.integer * 1000 }
        var parts: [String] = []
        if let update = change["updateDescription"], update.isDocument {
            if let fields = update["updatedFields"], fields.isDocument, !fields.members.isEmpty {
                parts.append(fields.members.map(\.key).joined(separator: ", "))
            }
            if let removed = update["removedFields"], removed.isArray, !removed.members.isEmpty {
                parts.append("removed " + removed.members.map { MongoText.show($0.value) }.joined(separator: ", "))
            }
            if let truncated = update["truncatedArrays"], truncated.isArray, !truncated.members.isEmpty {
                parts.append("truncated " + truncated.members.map { $0.value.string("field") }.joined(separator: ", "))
            }
        } else if let full = change["fullDocument"], full.isDocument {
            parts.append(full.members.map(\.key).filter { $0 != "_id" }.joined(separator: ", "))
        }
        event.changed = parts.joined(separator: "; ")
        return event
    }

    /// Adds events that arrived (oldest first) to the list kept newest first, keeping the newest `kept`.
    static func keep(_ events: inout [Event], _ arrived: [Event]) {
        events.insert(contentsOf: arrived.reversed(), at: 0)
        if events.count > kept { events.removeLast(events.count - kept) }
    }

    static func role(_ operation: String) -> String {
        switch operation {
        case "insert": return "teal"
        case "update", "replace": return "accent"
        case "delete": return "warn"
        default: return "muted"
        }
    }

    static func report(collection: String, events: [Event], status: String, since: Int64?, note: String) -> InsightReport {
        var tally: [String: Int] = [:]
        for event in events { tally[event.operation, default: 0] += 1 }
        let counts: [(operation: String, count: Int)] = tally.map { (operation: $0.key, count: $0.value) }
            .sorted { $0.count != $1.count ? $0.count > $1.count : $0.operation < $1.operation }
        let shown: String = !note.isEmpty ? "" : events.isEmpty ? "None yet" : MongoText.count(events.count) + (events.count >= kept ? " (the newest 200)" : "")
        let facts = ServerFacts.kept([
            ("Collection", collection), ("Status", status), ("Events shown", shown),
            ("By operation", counts.map { "\($0.operation) \(MongoText.count($0.count))" }.joined(separator: " · ")),
            ("Watching since", since.map(MongoText.time) ?? "")
        ])
        var figure: Figure?
        if let most = counts.first?.count {
            let rows: [Figures.BarRow] = counts.map { item in
                let tip = "\(item.operation): \(MongoText.count(item.count)) events"
                return Figures.BarRow(label: item.operation, segments: [Figures.Segment(share: Double(item.count) / Double(most), role: role(item.operation), tip: tip)],
                                      right: MongoText.count(item.count), tip: tip)
            }
            figure = Figures.bars(rows, width: 860, labelWidth: 120, rightWidth: 80)
        }
        var table = Figures.table(["Time", "Operation", "Document key", "Changed fields"])
        for event in events { table.rows.append([event.time.map(MongoText.time) ?? "", event.operation, event.key, event.changed]) }
        let caption = !note.isEmpty ? note
            : "Newest first. DB Cowboy keeps the last 200 events and only reads the change stream; updates list the fields they set, not whole documents."
        let sectionNote = !note.isEmpty ? note : events.isEmpty ? "Nothing has changed since watching started." : ""
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [InsightSection(title: "Events", note: sectionNote, table: table)])
    }
}

/// An open change stream on one collection, from now on, with its own client. next waits up to a second for events.
/// Used from one thread at a time.
final class MongoChangeStream: @unchecked Sendable {
    private let client: OpaquePointer
    private let collection: OpaquePointer
    private let stream: OpaquePointer

    init(session: MongoWorkspace, collection name: String) throws {
        try session.requireCollection(name, "Select a collection to watch.")
        let uri = try MongoWorkspace.parseURI(session.address)
        defer { mongoc_uri_destroy(uri) }
        guard let client = mongoc_client_new_from_uri(uri) else { throw MongoWorkspace.Failure("Could not initialize the MongoDB client.") }
        mongoc_client_set_appname(client, "DB Cowboy")
        guard let collection = mongoc_client_get_collection(client, session.database, name) else {
            mongoc_client_destroy(client)
            throw MongoWorkspace.Failure("MongoDB could not open the collection.")
        }
        guard let stream = cowboy_mongo_watch(collection) else {
            mongoc_collection_destroy(collection)
            mongoc_client_destroy(client)
            throw MongoWorkspace.Failure("MongoDB could not open the change stream.")
        }
        self.client = client
        self.collection = collection
        self.stream = stream
        try check()
    }

    private func check() throws {
        guard let detail = MongoWorkspace.consume(cowboy_change_error(stream)) else { return }
        let parts = detail.split(separator: ":", maxSplits: 1)
        let code = Int(parts.first ?? "") ?? 0, message = parts.count == 2 ? String(parts[1]) : detail
        if MongoChanges.standalone(code, message) { throw MongoWorkspace.Failure(MongoChanges.needsReplicaSet) }
        throw MongoWorkspace.Failure("The change stream stopped: \(message)")
    }

    func next() throws -> [MongoChanges.Event] {
        var arrived: [MongoChanges.Event] = []
        var change: UnsafeRawPointer?
        while arrived.count < 100, cowboy_change_next(stream, &change), let change {
            arrived.append(MongoChanges.read(MongoValue.document(change)))
        }
        try check()
        return arrived
    }

    deinit {
        mongoc_change_stream_destroy(stream)
        mongoc_collection_destroy(collection)
        mongoc_client_destroy(client)
    }
}

/// Time series collections (README, MongoDB time series): their settings from listCollections, and the newest
/// measurements drawn as a line chart over the time field, one line per metaField value.
enum MongoTimeSeries {
    static let pointLimit = 1000, maxSeries = 8

    struct Settings: Sendable {
        var name, timeField, metaField, granularity: String
        var bucketMaxSpanSeconds, bucketRoundingSeconds, expireAfterSeconds: Int64?
    }
    struct Point: Sendable {
        var time: Int64
        var series: String
        var values: [(name: String, value: Double)]
        func value(_ name: String) -> Double? { values.first { $0.name == name }?.value }
    }
    struct Reading: Sendable {
        var collection = ""
        var current: Settings?
        var all: [Settings] = []
        var points: [Point] = []
        var measures: [String] = []
        var measure = ""
    }

    static func read(_ entry: MongoValue) -> Settings? {
        guard entry.string("type") == "timeseries" else { return nil }
        let options = entry["options"].flatMap { $0.isDocument ? $0 : nil } ?? MongoValue(kind: .document)
        let series = options["timeseries"].flatMap { $0.isDocument ? $0 : nil } ?? MongoValue(kind: .document)
        return Settings(name: entry.string("name"), timeField: series.string("timeField"), metaField: series.string("metaField"),
                        granularity: series.string("granularity"), bucketMaxSpanSeconds: series.whole("bucketMaxSpanSeconds"),
                        bucketRoundingSeconds: series.whole("bucketRoundingSeconds"), expireAfterSeconds: options.whole("expireAfterSeconds"))
    }

    /// A series name for a metaField value: a string as it is, a document's single value, else relaxed JSON.
    static func seriesName(_ meta: MongoValue?) -> String {
        guard let meta else { return "All measurements" }
        if meta.isDocument, meta.members.count == 1, !meta.members[0].value.isDocument, !meta.members[0].value.isArray {
            return MongoText.show(meta.members[0].value)
        }
        return MongoText.show(meta)
    }

    static func readPoint(_ document: MongoValue, _ settings: Settings) -> Point? {
        guard let time = document[settings.timeField], time.kind == .date else { return nil }
        var point = Point(time: time.integer, series: seriesName(settings.metaField.isEmpty ? nil : document[settings.metaField]), values: [])
        for member in document.members where member.key != "_id" && member.key != settings.timeField && member.key != settings.metaField && member.value.isNumber {
            point.values.append((name: member.key, value: member.value.double))
        }
        return point
    }

    static func measuresOf(_ points: [Point]) -> [String] {
        var seen: [String] = []
        for point in points { for item in point.values where !seen.contains(item.name) { seen.append(item.name) } }
        return seen
    }

    static func tickTime(_ milliseconds: Int64, span: Int64) -> String {
        MongoText.format(milliseconds, span < 86_400_000 ? "%H:%M" : span < 60 * 86_400_000 ? "%m-%d %H:%M" : "%Y-%m-%d")
    }

    /// A line chart: value against time, one coloured line per series (the first eight by name), dots with tooltips
    /// when there are few enough points, gridlines with value labels at the left and times underneath.
    static func chart(_ points: [Point], measure: String, width: Double = 860, height: Double = 260) -> Figure {
        var drawn = points.filter { $0.value(measure) != nil }
        if drawn.isEmpty {
            let text = measure.isEmpty ? "No numeric fields to draw." : "No values for \(measure)."
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 0, y: 8, w: 0, h: 0, role: "muted", text: text)])
        }
        let names = Array(Set(drawn.map(\.series)).sorted().prefix(maxSeries))
        drawn = drawn.filter { names.contains($0.series) }
        let left = 64.0, right = width - 16, top = 30.0, bottom = height - 24
        var first = drawn[0].time, last = drawn[0].time
        var low = drawn[0].value(measure) ?? 0, high = low
        for point in drawn {
            let value = point.value(measure) ?? 0
            first = min(first, point.time); last = max(last, point.time)
            low = min(low, value); high = max(high, value)
        }
        if last == first { first -= 60_000; last += 60_000 }
        if high == low { low -= 1; high += 1 }
        let span = Double(last - first), range = high - low
        func x(_ time: Int64) -> Double { left + Double(time - first) / span * (right - left) }
        func y(_ value: Double) -> Double { bottom - (value - low) / range * (bottom - top) }
        var marks: [FigureMark] = []
        for i in 0...4 {
            let value = low + range * Double(i) / 4
            let tick = first + (last - first) * Int64(i) / 4
            marks.append(FigureMark(kind: "Line", x: left, y: y(value), w: right - left, h: 0, role: "line"))
            marks.append(FigureMark(kind: "Text", x: 0, y: y(value) - 8, w: left - 8, h: 0, role: "muted", text: MongoText.number(value), size: 11))
            let labelX = min(max(x(tick) - 50, 0), width - 100)
            marks.append(FigureMark(kind: "Label", x: labelX, y: bottom + 6, w: 100, h: 0, role: "muted", text: tickTime(tick, span: last - first), size: 11))
        }
        let dots = drawn.count <= 400
        var legend = left
        for (s, name) in names.enumerated() {
            let role = Figures.series(s)
            let line = drawn.filter { $0.series == name }.sorted { $0.time < $1.time }
            for i in line.indices.dropFirst() {
                let x1 = x(line[i - 1].time), y1 = y(line[i - 1].value(measure) ?? 0)
                marks.append(FigureMark(kind: "Line", x: x1, y: y1, w: x(line[i].time) - x1, h: y(line[i].value(measure) ?? 0) - y1, role: role))
            }
            if dots {
                for point in line {
                    let value = point.value(measure) ?? 0
                    let tip = "\(point.series) · \(MongoText.time(point.time)) · \(measure) \(MongoText.number(value))"
                    marks.append(FigureMark(kind: "Dot", x: x(point.time) - 3, y: y(value) - 3, w: 6, h: 6, role: role, tip: tip))
                }
            }
            marks.append(FigureMark(kind: "Rect", x: legend, y: 5, w: 10, h: 10, role: role, tip: name))
            marks.append(FigureMark(kind: "Text", x: legend + 14, y: 2, w: 0, h: 0, role: "muted", text: name, size: 11))
            legend += 14 + Double(min(name.count, 24)) * 6.5 + 16
        }
        return Figure(width: width, height: height, marks: marks)
    }

    static func report(_ reading: Reading) -> InsightReport {
        var all = Figures.table(["Collection", "Time field", "Meta field", "Granularity", "Bucket span"])
        for s in reading.all {
            all.rows.append([s.name, s.timeField, s.metaField, s.granularity, s.bucketMaxSpanSeconds.map(MongoText.duration) ?? ""])
        }
        let listed = InsightSection(title: "Time series collections",
                                    note: reading.all.isEmpty ? "This database has no time series collections. They need MongoDB 5.0 or later." : "", table: all)
        guard let settings = reading.current else {
            let more = reading.all.isEmpty ? " This database has none; time series collections need MongoDB 5.0 or later."
                : " The time series collections in this database are listed below."
            return InsightReport(facts: ServerFacts.kept([("Collection", reading.collection), ("Type", "Not a time series collection")]), figure: nil,
                                 caption: "\(reading.collection) is not a time series collection." + more, sections: [listed])
        }
        let series = Set(reading.points.map(\.series))
        let times = reading.points.map(\.time)
        let range = times.isEmpty ? "" : "\(MongoText.time(times.min() ?? 0)) to \(MongoText.time(times.max() ?? 0))"
        let pointsRead = MongoText.count(reading.points.count) + (reading.points.count >= pointLimit ? " (the newest 1,000)" : "")
        let facts = ServerFacts.kept([
            ("Collection", settings.name), ("Time field", settings.timeField), ("Meta field", MongoText.orIfEmpty(settings.metaField, "None")),
            ("Granularity", MongoText.orIfEmpty(settings.granularity, "Custom buckets")),
            ("Bucket span", settings.bucketMaxSpanSeconds.map(MongoText.duration) ?? ""),
            ("Bucket rounding", settings.bucketRoundingSeconds.map(MongoText.duration) ?? ""),
            ("Expire after", settings.expireAfterSeconds.map(MongoText.duration) ?? ""),
            ("Measures", MongoText.orIfEmpty(reading.measures.joined(separator: ", "), "None")),
            ("Points read", pointsRead), ("Series", MongoText.count(series.count)), ("Range", range)
        ])
        var table = Figures.table(["Time", "Series", MongoText.orIfEmpty(reading.measure, "Value")])
        let shown = reading.points.filter { $0.value(reading.measure) != nil }.sorted { $0.time > $1.time }
        for point in shown { table.rows.append([MongoText.time(point.time), point.series, MongoText.number(point.value(reading.measure) ?? 0)]) }
        var caption = "\(settings.name) has no measurements yet."
        var figure: Figure?
        if !reading.points.isEmpty {
            let lines = settings.metaField.isEmpty ? "one line" : "one line per \(settings.metaField) value"
            caption = "\(reading.measure) over \(settings.timeField), \(lines); the newest 1,000 measurements at most." +
                (series.count > maxSeries ? " The first 8 series by name are drawn." : "")
            figure = chart(reading.points, measure: reading.measure)
        }
        return InsightReport(facts: facts, figure: figure, caption: caption,
                             sections: [InsightSection(title: "Points", note: "Newest first.", table: table), listed])
    }
}

/// A collection's validator as a readable form (README, MongoDB validation): each field its $jsonSchema describes, with
/// whether it's required, its type, and its rules; the validation level and action; and the raw validator.
enum MongoValidation {
    struct Rule: Sendable { var field: String; var required: Bool; var type, rules, description: String }
    struct Reading: Sendable { var collection: String; var validator: MongoValue?; var level, action: String }

    static let plain = ["minimum", "exclusiveMinimum", "maximum", "exclusiveMaximum", "minLength", "maxLength", "pattern",
                        "minItems", "maxItems", "uniqueItems", "minProperties", "maxProperties"]

    static func names(_ value: MongoValue) -> String {
        value.isArray ? value.members.map { MongoText.show($0.value) }.joined(separator: ", ") : MongoText.show(value)
    }

    static func types(_ schema: MongoValue) -> String {
        if let bson = schema["bsonType"] { return names(bson) }
        if let type = schema["type"] { return names(type) }
        return schema["enum"] == nil ? "any" : "enum"
    }

    /// The rules of one field's schema, in a fixed order, as "minimum 0 · maximum 500".
    static func rules(_ schema: MongoValue) -> String {
        var parts: [String] = []
        if let choices = schema["enum"], choices.isArray { parts.append("one of " + names(choices)) }
        for key in plain { if let value = schema[key] { parts.append("\(key) \(MongoText.show(value))") } }
        if let more = schema["additionalProperties"] {
            parts.append(more.kind == .boolean && !more.flag ? "no other fields" : more.isDocument ? "other fields must match a schema" : "other fields allowed")
        }
        for key in ["anyOf", "oneOf", "allOf"] {
            if let options = schema[key], options.isArray { parts.append("\(key) \(options.members.count) schemas") }
        }
        if schema["not"] != nil { parts.append("must not match a schema") }
        if let patterns = schema["patternProperties"], patterns.isDocument {
            parts.append("fields matching " + patterns.members.map(\.key).joined(separator: ", "))
        }
        return parts.joined(separator: " · ")
    }

    static func row(_ path: String, _ required: Bool, _ schema: MongoValue) -> Rule {
        let description = MongoText.orIfEmpty(schema.string("description"), schema.string("title"))
        return Rule(field: path, required: required, type: types(schema), rules: rules(schema), description: description)
    }

    /// Every field a $jsonSchema describes, depth first: properties, then array items as name[].
    static func fields(_ schema: MongoValue, prefix: String = "") -> [Rule] {
        var rows: [Rule] = []
        var required = Set<String>()
        if let names = schema["required"], names.isArray {
            for item in names.members where item.value.kind == .string { required.insert(item.value.text) }
        }
        guard let properties = schema["properties"], properties.isDocument else { return rows }
        for member in properties.members {
            let path = prefix.isEmpty ? member.key : prefix + "." + member.key
            let sub = member.value.isDocument ? member.value : MongoValue(kind: .document)
            rows.append(row(path, required.contains(member.key), sub))
            rows += children(sub, path)
        }
        return rows
    }

    static func children(_ schema: MongoValue, _ path: String) -> [Rule] {
        var rows = fields(schema, prefix: path)
        guard let items = schema["items"] else { return rows }
        if items.isDocument {
            rows.append(row(path + "[]", false, items))
            rows += children(items, path + "[]")
        } else if items.isArray {
            for (index, item) in items.members.enumerated() where item.value.isDocument {
                rows.append(row("\(path)[\(index)]", false, item.value))
                rows += children(item.value, "\(path)[\(index)]")
            }
        }
        return rows
    }

    static func levelMeaning(_ level: String) -> String {
        switch level {
        case "off": return "Validation is off, so nothing is checked."
        case "moderate": return "Inserts, and updates to documents that already pass, are checked; documents that already fail can still be updated."
        default: return "Every insert and update is checked."
        }
    }

    static func actionMeaning(_ action: String) -> String {
        switch action {
        case "warn": return "A document that fails is still written, and the server logs a warning."
        case "errorAndLog": return "A document that fails is rejected, and the server logs it."
        default: return "A document that fails is rejected."
        }
    }

    static func report(_ reading: Reading) -> InsightReport {
        var table = Figures.table(["Field", "Required", "Type", "Rules", "Description"])
        guard let validator = reading.validator, !validator.members.isEmpty else {
            return InsightReport(facts: ServerFacts.kept([("Collection", reading.collection), ("Validator", "None")]), figure: nil,
                                 caption: "\(reading.collection) has no validator, so MongoDB accepts any document here.",
                                 sections: [InsightSection(title: "Fields", note: "No validator is configured.", table: table)])
        }
        let schema = validator["$jsonSchema"].flatMap { $0.isDocument ? $0 : nil }
        let operators = validator.members.filter { $0.key != "$jsonSchema" }
        let rows = schema.map { fields($0) } ?? []
        for rule in rows { table.rows.append([rule.field, rule.required ? "Yes" : "", rule.type, rule.rules, rule.description]) }
        let level = MongoText.orIfEmpty(reading.level, "strict"), action = MongoText.orIfEmpty(reading.action, "error")
        var source = "Query operators"
        if schema != nil { source = operators.isEmpty ? "$jsonSchema" : "$jsonSchema and query operators" }
        var required = "", described = "", others = "", documentType = ""
        if let schema {
            required = MongoText.orIfEmpty(schema["required"].map(names) ?? "", "None")
            described = MongoText.count(rows.count)
            let more = schema["additionalProperties"]
            others = more?.kind == .boolean && more?.flag == false ? "Not allowed" : "Allowed"
            documentType = types(schema) == "any" ? "" : types(schema)
        }
        let facts = ServerFacts.kept([
            ("Collection", reading.collection),
            ("Validation level", reading.level.isEmpty ? "strict (the default)" : level),
            ("Validation action", reading.action.isEmpty ? "error (the default)" : action),
            ("Rules from", source), ("Required fields", required), ("Fields described", described),
            ("Other fields", others), ("Document type", documentType)
        ])
        var sections = [InsightSection(title: "Fields", note: schema == nil ? "This validator uses query operators only; they are listed under Query operators." : "", table: table)]
        if !operators.isEmpty {
            var query = Figures.table(["Operator", "Extended JSON"])
            for member in operators { query.rows.append([member.key, MongoText.json(member.value)]) }
            sections.append(InsightSection(title: "Query operators", note: "Conditions outside $jsonSchema; a document must match them too.", table: query))
        }
        var full = MongoValue(kind: .document)
        full.members.append((key: "validator", value: validator))
        if !reading.level.isEmpty { full.members.append((key: "validationLevel", value: MongoValue.text(reading.level))) }
        if !reading.action.isEmpty { full.members.append((key: "validationAction", value: MongoValue.text(reading.action))) }
        var lines: [String] = []
        MongoText.pretty(full, into: &lines)
        var raw = Figures.table(["Extended JSON"])
        raw.rows = lines.map { [$0] }
        sections.append(InsightSection(title: "Raw", note: "The validator and settings as stored, in relaxed Extended JSON.", table: raw))
        return InsightReport(facts: facts, figure: nil, caption: levelMeaning(level) + " " + actionMeaning(action), sections: sections)
    }
}

/// GridFS (README, MongoDB GridFS): buckets (name.files beside name.chunks), their files, and a preview read from the
/// chunks: the first 64 KB of text, or a PNG, JPEG, GIF or WebP image up to 16 MB. Everything here only reads.
enum MongoGridFs {
    static let textBytes = 64 * 1024, imageBytes = 16 * 1024 * 1024, fileLimit = 200

    struct FileEntry: Sendable {
        /// {"files_id": <the file's _id>} as canonical Extended JSON, to read its chunks.
        var filter: String
        var id, name: String
        var length: Int64
        var chunkSize: Int
        var uploaded: Int64?
        var contentType: String
        var chunks: Int64 { chunkSize > 0 ? (length + Int64(chunkSize) - 1) / Int64(chunkSize) : 0 }
    }

    /// A preview: its kind (text, png, jpeg, gif, webp or binary), the bytes read, whether it stops short, and a note.
    struct Preview: Sendable { var kind: String; var bytes: Data; var truncated: Bool; var note: String }

    static func buckets(_ collections: [String]) -> [String] {
        let names = Set(collections)
        return names.filter { $0.count > 6 && $0.hasSuffix(".files") && names.contains(String($0.dropLast(6)) + ".chunks") }
            .map { String($0.dropLast(6)) }.sorted()
    }

    /// The bytes as UTF-8 text, dropping a character cut at the end when the read stopped short.
    static func utf8(_ bytes: Data, truncated: Bool) -> String? {
        for cut in 0...(truncated ? min(3, bytes.count) : 0) {
            if let text = String(data: bytes.prefix(bytes.count - cut), encoding: .utf8) { return text }
        }
        return nil
    }

    /// What the first bytes are: png, jpeg, gif, webp, text (UTF-8 without NUL) or binary.
    static func kind(_ head: Data, truncated: Bool) -> String {
        let bytes = [UInt8](head)
        func starts(_ prefix: [UInt8]) -> Bool { bytes.count >= prefix.count && Array(bytes[0..<prefix.count]) == prefix }
        if starts([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]) { return "png" }
        if starts([0xFF, 0xD8, 0xFF]) { return "jpeg" }
        if starts(Array("GIF87a".utf8)) || starts(Array("GIF89a".utf8)) { return "gif" }
        if bytes.count >= 12 && starts(Array("RIFF".utf8)) && Array(bytes[8..<12]) == Array("WEBP".utf8) { return "webp" }
        return !bytes.isEmpty && !bytes.contains(0) && utf8(head, truncated: truncated) != nil ? "text" : "binary"
    }

    static func kindName(_ kind: String) -> String {
        switch kind {
        case "png": return "PNG image"
        case "jpeg": return "JPEG image"
        case "gif": return "GIF image"
        case "webp": return "WebP image"
        case "text": return "Text"
        default: return "Binary data"
        }
    }

    static func report(bucket: String, buckets: [String], files: [FileEntry], chosen: FileEntry?, preview: Preview?) -> InsightReport {
        guard !buckets.isEmpty else {
            return InsightReport(facts: ServerFacts.kept([("Buckets", "None")]), figure: nil,
                                 caption: "This database has no GridFS buckets. A bucket is a pair of collections named name.files and name.chunks.", sections: [])
        }
        let total = files.reduce(0.0) { $0 + Double($1.length) }
        let largest = max(1.0, Double(files.map(\.length).max() ?? 0))
        var described = ""
        if let chosen, let preview {
            if !preview.note.isEmpty { described = preview.note }
            else if preview.kind == "text" && preview.truncated {
                described = "Text, the first \(Figures.bytes(Double(preview.bytes.count))) of \(Figures.bytes(Double(chosen.length)))"
            } else { described = "\(kindName(preview.kind)), \(Figures.bytes(Double(preview.bytes.count)))" }
        }
        let facts = ServerFacts.kept([
            ("Bucket", bucket), ("Files", MongoText.count(files.count) + (files.count >= fileLimit ? " (the newest 200)" : "")),
            ("Total size", Figures.bytes(total)), ("Buckets here", buckets.joined(separator: ", ")),
            ("Previewing", chosen?.name ?? ""), ("Preview", described)
        ])
        var table = Figures.table(["File", "Size", "Content type", "Uploaded", "Chunk size", "Chunks", "_id"])
        var rows: [Figures.BarRow] = []
        for (index, f) in files.enumerated() {
            table.rows.append([f.name, Figures.bytes(Double(f.length)), f.contentType, f.uploaded.map(MongoText.time) ?? "",
                               Figures.bytes(Double(f.chunkSize)), MongoText.count(Int(f.chunks)), f.id])
            if index < 40 {
                let role = chosen?.filter == f.filter ? "accent" : "teal"
                let tip = "\(f.name) · \(Figures.bytes(Double(f.length)))" + (f.contentType.isEmpty ? "" : " · \(f.contentType)")
                rows.append(Figures.BarRow(label: f.name, segments: [Figures.Segment(share: Double(f.length) / largest, role: role)],
                                           right: Figures.bytes(Double(f.length)), key: String(index), tip: tip))
            }
        }
        var sections = [InsightSection(title: "Files", note: files.isEmpty ? "\(bucket) has no files." : "Newest first, by upload date.", table: table)]
        if let chosen, let preview, preview.kind == "text" {
            var lines = Figures.table(["Line", "Text"])
            let text = utf8(preview.bytes, truncated: preview.truncated) ?? ""
            for (number, line) in text.split(separator: "\n", omittingEmptySubsequences: false).prefix(2000).enumerated() {
                lines.rows.append([String(number + 1), line.hasSuffix("\r") ? String(line.dropLast()) : String(line)])
            }
            let note = preview.truncated ? "The first \(Figures.bytes(Double(preview.bytes.count))) of \(chosen.name)." : chosen.name
            sections.insert(InsightSection(title: "Preview", note: note, table: lines), at: 0)
        } else if let chosen, let preview, preview.kind == "binary" {
            var dump = Figures.table(["Offset", "Hex", "Text"])
            let bytes = [UInt8](preview.bytes.prefix(512))
            for start in stride(from: 0, to: bytes.count, by: 16) {
                let row = bytes[start..<min(start + 16, bytes.count)]
                let hex = row.map { String(format: "%02x", $0) }.joined(separator: " ")
                let text = String(row.map { $0 >= 32 && $0 < 127 ? Character(UnicodeScalar($0)) : "." })
                dump.rows.append([String(format: "%04X", start), hex, text])
            }
            sections.insert(InsightSection(title: "Preview", note: "\(chosen.name) isn't text or an image DB Cowboy draws; its first bytes are shown.", table: dump), at: 0)
        }
        let caption = files.isEmpty ? "" : "File sizes. Click a file to preview it: text shows its first 64 KB, and PNG, JPEG, GIF and WebP images show in full up to 16 MB. Previews read the chunks only."
        return InsightReport(facts: facts, figure: files.isEmpty ? nil : Figures.bars(rows, width: 860, labelWidth: 220, rightWidth: 110),
                             caption: caption, sections: sections)
    }
}

/// Index health (README, MongoDB index health): each index's size from $collStats and how often it has been used since
/// the counters started from $indexStats, flagging indexes nothing has used.
enum MongoIndexHealth {
    static let usageNeedsPrivilege = "Index usage needs the indexStats privilege: the clusterMonitor role, or a role that grants indexStats on this database."
    static let sizeNeedsPrivilege = "Index sizes need the collStats privilege, which the read role includes."

    struct Index: Sendable { var name, keys: String; var size, uses: Int64?; var since: Int64? }
    struct Reading: Sendable { var collection = ""; var indexes: [Index] = []; var totalSize: Int64?; var sizeNote = ""; var usageNote = "" }

    /// Unused: no recorded use, apart from the _id index, which MongoDB always keeps.
    static func unused(_ index: Index) -> Bool { index.uses == 0 && index.name != "_id_" }

    static func report(_ reading: Reading) -> InsightReport {
        let idle = reading.indexes.filter(unused).map(\.name)
        let since = reading.indexes.compactMap(\.since).min()
        let largest = max(1.0, Double(reading.indexes.compactMap(\.size).max() ?? 0))
        let usage = reading.usageNote.isEmpty
        let facts = ServerFacts.kept([
            ("Collection", reading.collection), ("Indexes", MongoText.count(reading.indexes.count)),
            ("Total index size", reading.totalSize.map { Figures.bytes(Double($0)) } ?? ""),
            ("Unused", usage ? (idle.isEmpty ? "None" : idle.joined(separator: ", ")) : ""),
            ("Counting since", usage ? since.map(MongoText.time) ?? "" : ""),
            ("Index usage", reading.usageNote), ("Index sizes", reading.sizeNote)
        ])
        var rows: [Figures.BarRow] = []
        var table = Figures.table(["Index", "Keys", "Size", "Uses", "Counting since", "Note"])
        for i in reading.indexes {
            let size = i.size.map { Figures.bytes(Double($0)) }
            let uses = i.uses.map { MongoText.count(Int($0)) }
            let segments = i.size.map { [Figures.Segment(share: Double($0) / largest, role: unused(i) ? "warn" : "teal")] } ?? []
            let tip = "\(i.name) · \(i.keys)" + (unused(i) ? " · not used since \(MongoText.time(i.since ?? 0))" : "")
            rows.append(Figures.BarRow(label: i.name, segments: segments, right: "\(size ?? "size unknown") · \(uses.map { "\($0) uses" } ?? "uses unknown")",
                                       key: i.name, tip: tip))
            var note = ""
            if unused(i) { note = "Not used since " + (i.since.map(MongoText.time) ?? "the counters started") }
            else if i.name == "_id_" && i.uses == 0 { note = "Required; MongoDB keeps it" }
            table.rows.append([i.name, i.keys, size ?? "", uses ?? "", i.since.map(MongoText.time) ?? "", note])
        }
        let caption = "Bar length is each index's size on disk; amber marks an index with no recorded use. Usage counts start when the server starts or the index is built, so after a restart every index looks unused for a while."
        return InsightReport(facts: facts, figure: rows.isEmpty ? nil : Figures.bars(rows, width: 860, labelWidth: 220, rightWidth: 170), caption: caption,
                             sections: [InsightSection(title: "Indexes", note: usage ? "" : reading.usageNote, table: table)])
    }
}

/// The change stream sheet's state: whether to watch, and the stream and events, which one read at a time uses.
final class MongoChangeWatcher: @unchecked Sendable {
    private let lock = NSLock()
    private var stream: MongoChangeStream?
    private var events: [MongoChanges.Event] = []
    private var since: Int64?
    private var note = ""
    private var checked = false

    /// Opens, reads or closes the stream as `wanted` says, and reports. Waits up to a second when watching.
    func read(_ session: MongoWorkspace, collection: String, wanted: Bool) throws -> (report: InsightReport, watching: Bool, unavailable: Bool) {
        lock.lock()
        defer { lock.unlock() }
        if !checked {
            note = try session.changeStreamNote()
            checked = true
        }
        if wanted && stream == nil && note != MongoChanges.needsReplicaSet {
            do {
                stream = try MongoChangeStream(session: session, collection: collection)
                since = Int64(Date().timeIntervalSince1970 * 1000)
                note = ""
            } catch { note = error.localizedDescription }
        }
        if !wanted { stream = nil }
        if let current = stream {
            do { MongoChanges.keep(&events, try current.next()) }
            catch { stream = nil; note = error.localizedDescription }
        }
        let status = note == MongoChanges.needsReplicaSet ? "Needs a replica set" : stream != nil ? "Watching" : "Stopped"
        return (MongoChanges.report(collection: collection, events: events, status: status, since: since, note: note), stream != nil,
                note == MongoChanges.needsReplicaSet)
    }
}

extension MongoWorkspace {
    /// Every document a cursor returns, up to a limit, with the cursor's error code and message (0 and "" when none).
    private static func drain(_ cursor: OpaquePointer, limit: Int) throws -> (documents: [MongoValue], code: Int, message: String) {
        var documents: [MongoValue] = []
        var document: UnsafeRawPointer?
        while documents.count < limit, cowboy_mongo_next(cursor, &document), let document {
            try Task.checkCancellation()
            documents.append(MongoValue.document(document))
        }
        guard let detail = consume(cowboy_mongo_error_text(cursor)) else { return (documents, 0, "") }
        let parts = detail.split(separator: ":", maxSplits: 1)
        return (documents, Int(parts.first ?? "") ?? 1, parts.count == 2 ? String(parts[1]) : detail)
    }

    private func aggregate(_ collection: String, _ pipeline: String, limit: Int) throws -> (documents: [MongoValue], code: Int, message: String) {
        try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_pipeline(handle, pipeline, 15_000, 500) else { throw Failure("MongoDB could not open a cursor.") }
            defer { mongoc_cursor_destroy(cursor) }
            return try Self.drain(cursor, limit: limit)
        }
    }

    private func find(_ collection: String, filter: String, options: String, limit: Int) throws -> [MongoValue] {
        try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_find(handle, filter, options) else { throw Failure("MongoDB could not open a cursor.") }
            defer { mongoc_cursor_destroy(cursor) }
            let found = try Self.drain(cursor, limit: limit)
            guard found.code == 0 else { throw Failure("MongoDB declined the read (code \(found.code)).") }
            return found.documents
        }
    }

    private func catalog(_ filter: String) throws -> [MongoValue] {
        try withClient { client in
            guard let cursor = cowboy_mongo_catalog(client, database, "{\"filter\": \(filter), \"maxTimeMS\": 10000}") else {
                throw Failure("MongoDB could not open the catalog cursor.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            let found = try Self.drain(cursor, limit: 10_000)
            guard found.code == 0 else { throw Failure("MongoDB could not list collections (code \(found.code)).") }
            return found.documents
        }
    }

    /// Empty when the server can open a change stream (a replica set member or mongos); otherwise why not.
    func changeStreamNote() throws -> String {
        try withClient { client in
            guard let hello = Self.admin(client, #"{"hello": 1}"#).reply else {
                throw Failure("MongoDB did not answer. Check the endpoint, TLS, and credentials.")
            }
            return hello["setName"] != nil || hello["msg"] as? String == "isdbgrid" ? "" : MongoChanges.needsReplicaSet
        }
    }

    /// A collection's time series settings and its newest measurements, with every time series collection here.
    func timeSeries(collection: String, measure: String) throws -> MongoTimeSeries.Reading {
        guard !collection.isEmpty, !collection.contains("\0") else { throw Failure("Select an available collection.") }
        var reading = MongoTimeSeries.Reading(collection: collection)
        reading.all = try catalog(#"{"type": "timeseries"}"#).compactMap(MongoTimeSeries.read).sorted { $0.name < $1.name }
        guard let current = reading.all.first(where: { $0.name == collection }) else { return reading }
        reading.current = current
        let pipeline = "{\"pipeline\": [{\"$sort\": {\(MongoText.quoted(current.timeField)): -1}}, {\"$limit\": \(MongoTimeSeries.pointLimit)}]}"
        let found = try aggregate(collection, pipeline, limit: MongoTimeSeries.pointLimit)
        guard found.code == 0 else { throw Failure("MongoDB declined the measurements (code \(found.code)).") }
        reading.points = Array(found.documents.compactMap { MongoTimeSeries.readPoint($0, current) }.reversed())
        reading.measures = MongoTimeSeries.measuresOf(reading.points)
        reading.measure = reading.measures.contains(measure) ? measure : reading.measures.first ?? ""
        return reading
    }

    /// A collection's validator, validation level and validation action from listCollections.
    func validationRules(collection: String) throws -> MongoValidation.Reading {
        try requireCollection(collection, "Select a collection to see its validation rules.")
        guard let entry = try catalog("{\"name\": \(MongoText.quoted(collection))}").first else {
            throw Failure("The collection is no longer available. Refresh the collection list.")
        }
        let options = entry["options"].flatMap { $0.isDocument ? $0 : nil } ?? MongoValue(kind: .document)
        return MongoValidation.Reading(collection: collection, validator: options["validator"].flatMap { $0.isDocument ? $0 : nil },
                                       level: options.string("validationLevel"), action: options.string("validationAction"))
    }

    /// The GridFS buckets among the collections this account can list.
    func gridFsBuckets() throws -> [String] { MongoGridFs.buckets(try collections().filter { !$0.isView }.map(\.name)) }

    /// A bucket's files, newest first, at most fileLimit.
    func gridFsFiles(bucket: String) throws -> [MongoGridFs.FileEntry] {
        guard try gridFsBuckets().contains(bucket) else { throw Failure("Choose a GridFS bucket.") }
        return try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, bucket + ".files") else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_find(handle, "{}", #"{"sort": {"uploadDate": -1, "_id": -1}, "limit": 200, "maxTimeMS": 10000}"#) else {
                throw Failure("MongoDB could not open a cursor.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            var files: [MongoGridFs.FileEntry] = []
            var document: UnsafeRawPointer?
            while files.count < MongoGridFs.fileLimit, cowboy_mongo_next(cursor, &document), let document {
                try Task.checkCancellation()
                let file = MongoValue.document(document)
                var filter = "", id = ""
                if let iter = cowboy_bson_iterator(document) {
                    defer { bson_free(iter) }
                    while cowboy_bson_next(iter) {
                        guard String(cString: cowboy_bson_key(iter)) == "_id" else { continue }
                        filter = Self.consume(cowboy_bson_files_filter(iter)) ?? ""
                        id = MongoText.show(MongoValue.read(iter))
                        break
                    }
                }
                var type = file.string("contentType")
                if type.isEmpty, let metadata = file["metadata"], metadata.isDocument { type = metadata.string("contentType") }
                let uploaded = file["uploadDate"].flatMap { $0.kind == .date ? $0.integer : nil }
                files.append(MongoGridFs.FileEntry(filter: filter, id: id, name: MongoText.orIfEmpty(file.string("filename"), "(no name)"),
                                                   length: file.whole("length") ?? 0, chunkSize: Int(file.whole("chunkSize") ?? 0),
                                                   uploaded: uploaded, contentType: type))
            }
            let code = cowboy_mongo_error_code(cursor)
            guard code == 0 else { throw Failure("MongoDB declined the GridFS file list (code \(code)).") }
            return files
        }
    }

    /// Reads a file's chunks in order: up to 64 KB for text, the whole file for an image up to 16 MB, 512 bytes of
    /// anything else. A missing chunk ends the preview with a note.
    func gridFsPreview(bucket: String, file: MongoGridFs.FileEntry) throws -> MongoGridFs.Preview {
        guard try gridFsBuckets().contains(bucket) else { throw Failure("Choose a GridFS bucket.") }
        return try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, bucket + ".chunks") else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_find(handle, file.filter, #"{"sort": {"n": 1}, "maxTimeMS": 30000, "batchSize": 4}"#) else {
                throw Failure("Choose a GridFS file.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            var preview = MongoGridFs.Preview(kind: "", bytes: Data(), truncated: false, note: "")
            var limit = MongoGridFs.textBytes
            var expected: Int64 = 0
            var document: UnsafeRawPointer?
            while preview.bytes.count < limit, cowboy_mongo_next(cursor, &document), let document {
                try Task.checkCancellation()
                let chunk = MongoValue.document(document)
                guard chunk.whole("n") == expected else {
                    preview.note = "Chunk \(expected) is missing, so the preview stops there."
                    break
                }
                expected += 1
                if let data = chunk["data"], data.kind == .binary { preview.bytes.append(data.data) }
                if preview.kind.isEmpty {
                    preview.kind = MongoGridFs.kind(preview.bytes, truncated: Int64(preview.bytes.count) < file.length)
                    if ["png", "jpeg", "gif", "webp"].contains(preview.kind) {
                        if file.length > Int64(MongoGridFs.imageBytes) {
                            return MongoGridFs.Preview(kind: preview.kind, bytes: Data(), truncated: true,
                                                       note: "This image is \(Figures.bytes(Double(file.length))); DB Cowboy previews images up to 16 MB.")
                        }
                        limit = MongoGridFs.imageBytes
                    } else if preview.kind == "binary" { limit = 512 }
                }
            }
            let code = cowboy_mongo_error_code(cursor)
            guard code == 0 else { throw Failure("MongoDB declined the GridFS chunks (code \(code)).") }
            if preview.kind.isEmpty { preview.kind = "binary" }
            preview.truncated = Int64(preview.bytes.count) < file.length
            if preview.bytes.count > limit { preview.bytes = preview.bytes.prefix(limit) }
            if preview.kind == "text" && preview.truncated && MongoGridFs.utf8(preview.bytes, truncated: true) == nil { preview.kind = "binary" }
            if preview.bytes.isEmpty && preview.note.isEmpty { preview.note = file.length == 0 ? "The file is empty." : "The file has no chunks." }
            return preview
        }
    }

    /// The GridFS sheet's read: the buckets, the chosen bucket's files, and the chosen file's preview.
    func gridFs(bucket wanted: String, near: String, chosen: String) throws -> (buckets: [String], bucket: String, files: [MongoGridFs.FileEntry], preview: MongoGridFs.Preview?, report: InsightReport) {
        let buckets = try gridFsBuckets()
        var bucket = wanted
        if !buckets.contains(bucket) { bucket = buckets.contains(near) ? near : buckets.first ?? "" }
        let files = bucket.isEmpty ? [] : try gridFsFiles(bucket: bucket)
        let file = chosen.isEmpty ? nil : files.first { $0.filter == chosen }
        let preview = try file.map { try gridFsPreview(bucket: bucket, file: $0) }
        return (buckets, bucket, files, preview, MongoGridFs.report(bucket: bucket, buckets: buckets, files: files, chosen: file, preview: preview))
    }

    /// Each index's size ($collStats storageStats) and use since the counters started ($indexStats). Each half the
    /// account may not read becomes a note saying which privilege it needs.
    func indexHealth(collection: String) throws -> MongoIndexHealth.Reading {
        try requireCollection(collection, "Select a collection to see its index health.")
        var reading = MongoIndexHealth.Reading(collection: collection)
        let listed: [MongoValue] = try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_indexes(handle) else { throw Failure("MongoDB could not open a cursor.") }
            defer { mongoc_cursor_destroy(cursor) }
            let found = try Self.drain(cursor, limit: 1000)
            guard found.code == 0 else { throw Failure("MongoDB declined the index list (code \(found.code)).") }
            return found.documents
        }
        reading.indexes = listed.map { MongoIndexHealth.Index(name: $0.string("name"), keys: $0["key"].map(MongoText.json) ?? "", size: nil, uses: nil, since: nil) }
        let stats = try aggregate(collection, #"{"pipeline": [{"$collStats": {"storageStats": {}}}]}"#, limit: 100)
        if stats.code == 13 { reading.sizeNote = MongoIndexHealth.sizeNeedsPrivilege }
        else if stats.code != 0 { throw Failure("MongoDB declined $collStats (code \(stats.code)).") }
        else {
            var total: Int64 = 0
            var sizes: [String: Int64] = [:]
            for document in stats.documents {
                guard let storage = document["storageStats"], storage.isDocument else { continue }
                total += storage.whole("totalIndexSize") ?? 0
                if let each = storage["indexSizes"], each.isDocument {
                    for member in each.members where member.value.isNumber { sizes[member.key, default: 0] += Int64(member.value.double.rounded()) }
                }
            }
            reading.totalSize = total
            for i in reading.indexes.indices { reading.indexes[i].size = sizes[reading.indexes[i].name] }
        }
        let usage = try aggregate(collection, #"{"pipeline": [{"$indexStats": {}}]}"#, limit: 1000)
        if usage.code == 13 { reading.usageNote = MongoIndexHealth.usageNeedsPrivilege }
        else if usage.code != 0 { throw Failure("MongoDB declined $indexStats (code \(usage.code)).") }
        else {
            // A sharded collection reports each shard; add the uses and keep the earliest start.
            var uses: [String: (ops: Int64, since: Int64?)] = [:]
            for document in usage.documents {
                let accesses = document["accesses"] ?? MongoValue(kind: .document)
                let started = accesses["since"].flatMap { $0.kind == .date ? $0.integer : nil }
                var entry = uses[document.string("name")] ?? (ops: 0, since: nil)
                entry.ops += accesses.whole("ops") ?? 0
                if let started, entry.since.map({ started < $0 }) ?? true { entry.since = started }
                uses[document.string("name")] = entry
            }
            for i in reading.indexes.indices {
                let entry = uses[reading.indexes[i].name]
                reading.indexes[i].uses = entry?.ops ?? 0
                reading.indexes[i].since = entry?.since
            }
        }
        return reading
    }
}
