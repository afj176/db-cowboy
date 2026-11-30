import Foundation

/// Where a Redis database's memory goes (README, Redis memory): a sample of keys from SCAN, each measured with MEMORY
/// USAGE and described by TYPE, OBJECT ENCODING, OBJECT IDLETIME (or OBJECT FREQ under an LFU policy) and PTTL, grouped
/// by key prefix. Only read commands are used.
enum RedisMemory {
    static let sampleSize = 2000

    struct Key: Sendable {
        var display: String, prefix: String, type: String, encoding: String
        var bytes: Int64, idle: Int64, frequency: Int64, ttlMilliseconds: Int64
    }

    struct Sample: Sendable {
        var databaseSize: Int64
        var keys: [Key]
        var complete: Bool
        var lfu: Bool
        var info: [String: String]
    }

    /// The part of a key before its first colon, the usual Redis namespace convention, or empty.
    static func prefixOf(_ display: String) -> String {
        guard let colon = display.firstIndex(of: ":"), colon != display.startIndex else { return "" }
        return String(display[..<colon])
    }

    /// A SCAN MATCH pattern for every key under a prefix, with the prefix's glob characters escaped.
    static func pattern(_ prefix: String) -> String {
        var text = ""
        for ch in prefix {
            if "*?[]\\".contains(ch) { text.append("\\") }
            text.append(ch)
        }
        return text + ":*"
    }

    /// The fixed colour of each Redis type in the figure.
    static func typeRole(_ type: String) -> String {
        Figures.series(["string": 0, "hash": 1, "list": 2, "set": 3, "zset": 4, "stream": 5][type] ?? 6)
    }

    static func grouped(_ value: Int64) -> String {
        var text = String(value)
        var index = text.count - 3
        while index > 0 { text.insert(",", at: text.index(text.startIndex, offsetBy: index)); index -= 3 }
        return text
    }

    private static func before(_ a: String, _ b: String) -> Bool { a.utf8.lexicographicallyPrecedes(b.utf8) }

    static func report(_ sample: Sample) -> InsightReport {
        func get(_ name: String) -> String { sample.info[name] ?? "" }
        let sampled = sample.keys.reduce(Int64(0)) { $0 + $1.bytes }
        let n = Int64(sample.keys.count)
        let expiring = Int64(sample.keys.filter { $0.ttlMilliseconds >= 0 }.count)
        let facts = ServerFacts.kept([
            ("Keys in this database", grouped(sample.databaseSize)),
            ("Keys sampled", sample.complete ? "All \(grouped(n))" : "\(grouped(n)) of \(grouped(sample.databaseSize))"),
            ("Memory of sampled keys", Figures.bytes(Double(sampled))),
            ("Estimated for this database", n > 0 && !sample.complete ? "about " + Figures.bytes(Double(sampled) / Double(n) * Double(sample.databaseSize)) : ""),
            ("Server memory in use", get("used_memory_human").isEmpty ? "" : "\(get("used_memory_human")) · peak \(get("used_memory_peak_human"))"),
            ("Fragmentation ratio", get("mem_fragmentation_ratio")),
            ("Eviction policy", get("maxmemory_policy")),
            ("Keys with an expiry", n == 0 ? "" : "\(grouped(expiring)) (\(Figures.percent(Double(expiring) / Double(n))))")
        ])
        struct Group { var prefix: String; var keys: [Key]; var bytes: Int64 }
        let groups = Dictionary(grouping: sample.keys, by: \.prefix)
            .map { Group(prefix: $0.key, keys: $0.value, bytes: $0.value.reduce(Int64(0)) { $0 + $1.bytes }) }
            .sorted { $0.bytes != $1.bytes ? $0.bytes > $1.bytes : before($0.prefix, $1.prefix) }
        func label(_ prefix: String) -> String { prefix.isEmpty ? "(no prefix)" : prefix + ":*" }
        func typeCounts(_ keys: [Key]) -> [(String, Int)] {
            Dictionary(grouping: keys, by: \.type).map { ($0.key, $0.value.count) }
                .sorted { $0.1 != $1.1 ? $0.1 > $1.1 : before($0.0, $1.0) }
        }
        func types(_ keys: [Key]) -> String { typeCounts(keys).map { "\($0.0) \(grouped(Int64($0.1)))" }.joined(separator: ", ") }
        let tiles = groups.map { group in
            Figures.Tile(label: label(group.prefix), value: Double(group.bytes), role: typeRole(typeCounts(group.keys)[0].0), key: group.prefix,
                         tip: "\(label(group.prefix)) · \(grouped(Int64(group.keys.count))) keys · \(Figures.bytes(Double(group.bytes))) · \(types(group.keys))")
        }
        let caption = n == 0 ? "This database has no keys."
            : "Each tile is a key prefix (the part before the first colon), sized by the memory its sampled keys use and coloured by its most common type. Click a prefix to list its keys." +
              (sample.complete ? "" : " Sizes come from \(grouped(n)) sampled keys; the estimate scales them to the \(grouped(sample.databaseSize)) keys in this database.")
        var prefixes = Figures.table(["Prefix", "Keys sampled", "Memory", "Share", "Average per key", "Types"])
        for group in groups {
            prefixes.rows.append([label(group.prefix), grouped(Int64(group.keys.count)), Figures.bytes(Double(group.bytes)),
                                  String(format: "%.1f%%", sampled > 0 ? 100 * Double(group.bytes) / Double(sampled) : 0),
                                  Figures.bytes(Double(group.bytes) / Double(group.keys.count)), types(group.keys)])
            prefixes.nullColumns.append([])
        }
        var biggest = Figures.table(["Key", "Type", "Encoding", "Memory", sample.lfu ? "Access frequency" : "Idle for", "Expires in"])
        for key in sample.keys.sorted(by: { $0.bytes != $1.bytes ? $0.bytes > $1.bytes : before($0.display, $1.display) }).prefix(100) {
            let age = sample.lfu ? (key.frequency < 0 ? "" : "\(key.frequency)") : key.idle < 0 ? "" : ServerFacts.uptime(Double(key.idle))
            biggest.rows.append([key.display, key.type, key.encoding, Figures.bytes(Double(key.bytes)), age,
                                 key.ttlMilliseconds < 0 ? "No expiry" : ServerFacts.uptime(Double(key.ttlMilliseconds) / 1000)])
            biggest.nullColumns.append([])
        }
        var encodings = Figures.table(["Type", "Encoding", "Keys", "Memory", "Average per key"])
        // Spelled out step by step: as one chained expression the macOS compiler can't type-check it in time.
        struct Encoding { var type: String, encoding: String, count: Int, bytes: Int64 }
        let buckets: [String: [Key]] = Dictionary(grouping: sample.keys, by: { (key: Key) -> String in key.type + "\u{1}" + key.encoding })
        var byEncoding: [Encoding] = []
        for (_, keys) in buckets {
            var bytes: Int64 = 0
            for key in keys { bytes += key.bytes }
            byEncoding.append(Encoding(type: keys[0].type, encoding: keys[0].encoding, count: keys.count, bytes: bytes))
        }
        byEncoding.sort { (a: Encoding, b: Encoding) -> Bool in
            if a.type != b.type { return before(a.type, b.type) }
            if a.count != b.count { return a.count > b.count }
            return before(a.encoding, b.encoding)
        }
        for row in byEncoding {
            encodings.rows.append([row.type, row.encoding, grouped(Int64(row.count)), Figures.bytes(Double(row.bytes)), Figures.bytes(Double(row.bytes) / Double(row.count))])
            encodings.nullColumns.append([])
        }
        return InsightReport(facts: facts, figure: n == 0 ? nil : Figures.treemap(tiles, width: 860, height: 260), caption: caption, sections: [
            InsightSection(title: "Prefixes", note: "Memory per prefix in the sample, largest first.", table: prefixes),
            InsightSection(title: "Biggest keys", note: sample.lfu ? "The largest sampled keys. Under an LFU eviction policy Redis reports access frequency instead of idle time."
                           : "The largest sampled keys, with how long since each was last read or written.", table: biggest),
            InsightSection(title: "Encodings", note: "listpack, intset and embstr are the compact encodings Redis uses for small values; past the *-max-listpack-entries and *-max-listpack-value settings it switches to hashtable, quicklist or skiplist, which take more memory per item.", table: encodings)
        ])
    }
}
