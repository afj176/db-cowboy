import Foundation

/// Redis modules, its equivalent of extensions (README, Redis modules): the modules the server has loaded (INFO
/// modules), Search indexes and their schemas (FT._LIST, FT.INFO), and the keys of module types in a sample of the
/// database (JSON, time series, Bloom and Cuckoo filters, Top-K, Count-Min sketch, t-digest, vector sets). Redis 8
/// ships JSON, Search, time series and the probabilistic types built in.
enum RedisModules {
    struct Module: Sendable, Equatable { var name: String, version: String, usedBy: String, uses: String }
    struct ModuleKey: Sendable { var key: String, type: String, summary: String }
    struct SearchIndex: Sendable { var name: String, on: String, prefixes: String, documents: Int64, fields: String }

    struct Reading: Sendable {
        var server = ""
        var modules: [Module] = []
        var indexes: [SearchIndex]?
        var indexNote = ""
        var keys: [ModuleKey] = []
        var sampled = 0
        var databaseSize: Int64 = 0
    }

    static let keyTypes: [String: String] = [
        "ReJSON-RL": "JSON", "TSDB-TYPE": "Time series", "MBbloom--": "Bloom filter", "MBbloomCF": "Cuckoo filter",
        "TopK-TYPE": "Top-K", "CMSk-TYPE": "Count-Min sketch", "TDIS-TYPE": "t-digest", "vectorset": "Vector set"
    ]

    /// A friendly name for a key type: the module type's name, or the core type as Redis reports it.
    static func typeName(_ type: String) -> String { keyTypes[type] ?? type }

    /// "8.0.1" from a module's numeric version 80001; other numbers as they are.
    static func version(_ text: String) -> String {
        guard let number = Int(text), number >= 10000 else { return text }
        return "\(number / 10000).\(number / 100 % 100).\(number % 100)"
    }

    /// The module lines of INFO modules: module:name=search,ver=80001,usedby=[],using=[ReJSON],…
    static func parseModules(_ info: String) -> [Module] {
        var modules: [Module] = []
        // "\r\n" is one Character in Swift, so split on any newline rather than on "\n".
        for raw in info.split(whereSeparator: \.isNewline) {
            let line = Array(raw)
            guard String(line).hasPrefix("module:") else { continue }
            var fields: [String: String] = [:]
            var at = 7
            while at < line.count {
                guard let equals = line[at...].firstIndex(of: "=") else { break }
                var stop = equals + 1
                if stop < line.count && line[stop] == "[" { stop = (line[stop...].firstIndex(of: "]") ?? line.count - 1) + 1 }
                stop = line[min(stop, line.count)...].firstIndex(of: ",") ?? line.count
                fields[String(line[at..<equals])] = String(line[(equals + 1)..<stop])
                at = stop + 1
            }
            func field(_ name: String) -> String {
                (fields[name] ?? "").replacingOccurrences(of: "[", with: "").replacingOccurrences(of: "]", with: "").replacingOccurrences(of: "|", with: ", ")
            }
            if !field("name").isEmpty { modules.append(Module(name: field("name"), version: version(field("ver")), usedBy: field("usedby"), uses: field("using"))) }
        }
        return modules
    }

    private static func quoted(_ text: String) -> String {
        String(decoding: (try? JSONSerialization.data(withJSONObject: text, options: [.fragmentsAllowed, .withoutEscapingSlashes])) ?? Data(), as: UTF8.self)
    }

    /// A JSON document as one entry per leaf, keyed by its JSONPath ($.a.b[0]), up to limit leaves; an empty object or
    /// array is a leaf of its own. Members keep the order the document gives them. JSON.GET with the root path returns
    /// the matches as an array.
    static func flattenJson(_ json: String, limit: Int) throws -> (leaves: [(path: String, value: String)], limited: Bool) {
        var leaves: [(path: String, value: String)] = []
        var limited = false
        var parser = OrderedJson(Array(json.utf8))
        guard let root = try parser.value() else { return ([], false) }
        func walk(_ value: OrderedJson.Value, _ path: String) {
            if leaves.count >= limit { limited = true; return }
            switch value {
            case .object(let members) where !members.isEmpty:
                for (name, member) in members {
                    let simple = !name.isEmpty && !name.first!.isNumber && name.allSatisfy { $0.isLetter || $0.isNumber || $0 == "_" } && name.allSatisfy(\.isASCII)
                    walk(member, simple ? "\(path).\(name)" : "\(path)[\(quoted(name))]")
                }
            case .array(let items) where !items.isEmpty:
                for (index, item) in items.enumerated() { walk(item, "\(path)[\(index)]") }
            case .object: leaves.append((path, "{}"))
            case .array: leaves.append((path, "[]"))
            case .scalar(let text): leaves.append((path, text))
            }
        }
        if case .array(let matches) = root, matches.count == 1 { walk(matches[0], "$") } else { walk(root, "$") }
        return (leaves, limited)
    }

    /// The command that summarises a module key, and the INFO fields worth showing from its reply.
    static func summaryCommand(_ type: String) -> (command: String, fields: [String])? {
        switch type {
        case "ReJSON-RL": ("JSON.TYPE", [])
        case "TSDB-TYPE": ("TS.INFO", ["totalSamples", "retentionTime", "firstTimestamp", "lastTimestamp"])
        case "MBbloom--": ("BF.INFO", ["Capacity", "Number of items inserted", "Size"])
        case "MBbloomCF": ("CF.INFO", ["Number of items inserted", "Number of buckets", "Size"])
        case "TopK-TYPE": ("TOPK.INFO", ["k", "width", "depth"])
        case "CMSk-TYPE": ("CMS.INFO", ["width", "depth", "count"])
        case "TDIS-TYPE": ("TDIGEST.INFO", ["Compression", "Observations"])
        case "vectorset": ("VINFO", ["vector-dim", "size", "quant-type"])
        default: nil
        }
    }

    /// "Capacity 100 · Size 296" from a flat INFO reply's name and value pairs.
    static func summarize(_ pairs: [(String, String)], _ fields: [String]) -> String {
        fields.compactMap { field in pairs.first { $0.0 == field }.map { "\($0.0) \($0.1)" } }.joined(separator: " · ")
    }

    static func report(_ reading: Reading) -> InsightReport {
        let facts = ServerFacts.kept([
            ("Server", reading.server),
            ("Modules", reading.modules.isEmpty ? "None loaded" : reading.modules.map { "\($0.name) \($0.version)" }.joined(separator: ", ")),
            ("Search indexes", reading.indexes.map { "\($0.count)" } ?? ""),
            ("Keys sampled", reading.sampled == 0 ? "" : "\(reading.sampled) of \(reading.databaseSize)"),
            ("Module keys in the sample", "\(reading.keys.count)")
        ])
        let groups = Dictionary(grouping: reading.keys, by: { typeName($0.type) }).map { ($0.key, $0.value.count) }
            .sorted { $0.1 != $1.1 ? $0.1 > $1.1 : $0.0.utf8.lexicographicallyPrecedes($1.0.utf8) }
        let most = Double(max(1, groups.map(\.1).max() ?? 1))
        let rows = groups.enumerated().map { index, group in
            Figures.BarRow(label: group.0, segments: [Figures.Segment(share: Double(group.1) / most, role: Figures.series(index), tip: "\(group.1) \(group.0) keys")],
                           right: "\(group.1) keys", key: group.0)
        }
        let caption = reading.modules.isEmpty
            ? "This server has no modules loaded. Redis 8 includes JSON, Search, time series and the probabilistic types; earlier versions load them as modules."
            : rows.isEmpty ? "No keys of a module type turned up in the sample."
            : "Keys of each module type in a sample of this database. Open one from the key list to see its contents."
        var modules = Figures.table(["Module", "Version", "Used by", "Uses"])
        for m in reading.modules { modules.rows.append([m.name, m.version, m.usedBy, m.uses]); modules.nullColumns.append([]) }
        var indexes = Figures.table(["Index", "On", "Prefixes", "Documents", "Fields"])
        for x in reading.indexes ?? [] { indexes.rows.append([x.name, x.on, x.prefixes, "\(x.documents)", x.fields]); indexes.nullColumns.append([]) }
        var keys = Figures.table(["Key", "Type", "Summary"])
        for k in reading.keys.sorted(by: { typeName($0.type) != typeName($1.type) ? typeName($0.type) < typeName($1.type) : $0.key < $1.key }) {
            keys.rows.append([k.key, typeName(k.type), k.summary]); keys.nullColumns.append([])
        }
        return InsightReport(facts: facts, figure: rows.isEmpty ? nil : Figures.bars(rows, width: 860, labelWidth: 200, rightWidth: 120), caption: caption, sections: [
            InsightSection(title: "Modules", note: reading.modules.isEmpty ? "No modules are loaded." : "From INFO modules.", table: modules),
            InsightSection(title: "Search indexes", note: reading.indexNote.isEmpty ? "Search indexes with what they index and their fields, from FT._LIST and FT.INFO." : reading.indexNote, table: indexes),
            InsightSection(title: "Module keys", note: "Keys of module types in the sample, with a short summary of each.", table: keys)
        ])
    }
}

/// A small JSON reader that keeps object members in document order (JSONSerialization doesn't), with scalars kept as
/// their JSON text, so JSON paths list in the order the document gives them.
struct OrderedJson {
    indirect enum Value { case object([(String, Value)]), array([Value]), scalar(String) }
    struct Failure: LocalizedError { var errorDescription: String? { "Redis returned unreadable JSON." } }
    private let bytes: [UInt8]
    private var at = 0
    init(_ bytes: [UInt8]) { self.bytes = bytes }

    private mutating func space() { while at < bytes.count, [0x20, 0x09, 0x0A, 0x0D].contains(bytes[at]) { at += 1 } }

    mutating func value() throws -> Value? {
        space()
        guard at < bytes.count else { return nil }
        switch bytes[at] {
        case 0x7B:   // {
            at += 1
            var members: [(String, Value)] = []
            space()
            if at < bytes.count, bytes[at] == 0x7D { at += 1; return .object(members) }
            while true {
                space()
                guard case .scalar(let key)? = try value(), key.hasPrefix("\"") else { throw Failure() }
                space()
                guard at < bytes.count, bytes[at] == 0x3A else { throw Failure() }
                at += 1
                guard let member = try value() else { throw Failure() }
                let name = (try? JSONSerialization.jsonObject(with: Data(key.utf8), options: .fragmentsAllowed)) as? String ?? key
                members.append((name, member))
                space()
                guard at < bytes.count else { throw Failure() }
                if bytes[at] == 0x2C { at += 1; continue }
                if bytes[at] == 0x7D { at += 1; return .object(members) }
                throw Failure()
            }
        case 0x5B:   // [
            at += 1
            var items: [Value] = []
            space()
            if at < bytes.count, bytes[at] == 0x5D { at += 1; return .array(items) }
            while true {
                guard let item = try value() else { throw Failure() }
                items.append(item)
                space()
                guard at < bytes.count else { throw Failure() }
                if bytes[at] == 0x2C { at += 1; continue }
                if bytes[at] == 0x5D { at += 1; return .array(items) }
                throw Failure()
            }
        case 0x22:   // a string, kept with its quotes and escapes
            let start = at
            at += 1
            while at < bytes.count, bytes[at] != 0x22 { at += bytes[at] == 0x5C ? 2 : 1 }
            guard at < bytes.count else { throw Failure() }
            at += 1
            return .scalar(String(decoding: bytes[start..<at], as: UTF8.self))
        default:
            let start = at
            while at < bytes.count, ![0x2C, 0x7D, 0x5D, 0x20, 0x09, 0x0A, 0x0D].contains(bytes[at]) { at += 1 }
            guard at > start else { throw Failure() }
            return .scalar(String(decoding: bytes[start..<at], as: UTF8.self))
        }
    }
}
