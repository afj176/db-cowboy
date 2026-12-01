import Foundation

/// The live server card (README, Redis live server): INFO read every two seconds, the recent samples drawn as
/// sparklines (memory, fragmentation, operations per second, cache hit rate, clients) beside what the server says now
/// about eviction, snapshots and the append-only file. INFO only reads.
enum RedisLive {
    /// Samples kept: three minutes at one every two seconds.
    static let kept = 90
    static let intervalSeconds = 2

    struct Sample: Sendable {
        var at: Date
        var info: [String: String]
        func get(_ name: String) -> String { info[name] ?? "" }
        func number(_ name: String) -> Double { Double(get(name)) ?? .nan }
    }

    /// "Redis 8.0.2" or "Valkey 8.1.0": the server_name INFO reports (Valkey and Redis 7.2+), else Redis.
    static func product(_ info: [String: String]) -> String {
        let serverName = info["server_name"] ?? ""
        let name = !serverName.isEmpty ? serverName.prefix(1).uppercased() + serverName.dropFirst()
            : (info["redis_version"] ?? "").isEmpty ? "" : "Redis"
        let valkey = info["valkey_version"] ?? ""
        let version = valkey.isEmpty ? info["redis_version"] ?? "" : valkey
        return "\(name) \(version)".trimmingCharacters(in: .whitespaces)
    }

    /// Keeps the newest samples, at most `kept`.
    static func add(_ history: [Sample], _ next: Sample) -> [Sample] { Array((history + [next]).suffix(kept)) }

    /// The cache hit rate between two samples (keyspace hits over hits and misses in that interval), or over the
    /// server's lifetime for the first sample. NaN when nothing was looked up.
    static func hitRate(_ before: Sample?, _ now: Sample) -> Double {
        var hits = now.number("keyspace_hits"), misses = now.number("keyspace_misses")
        if let before {
            hits -= before.number("keyspace_hits")
            misses -= before.number("keyspace_misses")
        }
        return hits + misses > 0 && hits >= 0 && misses >= 0 ? hits / (hits + misses) : .nan
    }

    static func persistence(_ now: Sample) -> String {
        var parts: [String] = []
        if now.get("rdb_bgsave_in_progress") == "1" { parts.append("snapshot in progress") }
        let status = now.get("rdb_last_bgsave_status")
        if !status.isEmpty && status != "ok" { parts.append("last snapshot " + status) }
        if now.get("aof_enabled") == "1" {
            parts.insert("Append-only file on" + (now.get("aof_rewrite_in_progress") == "1" ? ", rewrite in progress" : ""), at: 0)
            let write = now.get("aof_last_write_status")
            if !write.isEmpty && write != "ok" { parts.append("last write " + write) }
        } else if now.get("aof_enabled") == "0" {
            parts.insert("Append-only file off", at: 0)
        }
        return parts.joined(separator: " · ")
    }

    private static func hit(_ rate: Double) -> String { rate.isNaN ? "no lookups" : String(format: "%.1f%%", rate * 100) }

    static func report(_ history: [Sample]) -> InsightReport {
        guard let now = history.last else { return InsightReport(facts: [], figure: nil, caption: "Reading INFO…", sections: []) }
        let before: Sample? = history.count > 1 ? history[history.count - 2] : nil
        var rates: [Double] = []
        for (i, sample) in history.enumerated() { rates.append(hitRate(i == 0 ? nil : history[i - 1], sample)) }
        var lastSave = ""
        let saved = now.number("rdb_last_save_time")
        if saved > 0 {
            lastSave = DateFormatter.localizedString(from: Date(timeIntervalSince1970: saved), dateStyle: .short, timeStyle: .short)
            let changes = now.get("rdb_changes_since_last_save")
            if !changes.isEmpty { lastSave += " · \(RedisFigures.format(Double(changes) ?? 0, decimals: 0)) changes since" }
        }
        let evicted = now.number("evicted_keys")
        var memoryText = ""
        if !now.get("used_memory_human").isEmpty {
            memoryText = "\(now.get("used_memory_human")) · peak \(now.get("used_memory_peak_human"))"
            let cap = now.get("maxmemory_human")
            if !cap.isEmpty && cap != "0B" { memoryText += " · limit \(cap)" }
        }
        var clients = ""
        if !now.get("connected_clients").isEmpty {
            clients = "\(now.get("connected_clients")) connected" + (now.number("blocked_clients") > 0 ? " · \(now.get("blocked_clients")) blocked" : "")
        }
        var eviction = ""
        if !now.get("maxmemory_policy").isEmpty {
            eviction = now.get("maxmemory_policy") + (evicted.isFinite ? " · \(RedisFigures.format(evicted, decimals: 0)) keys evicted" : "")
        }
        let modeRole = [now.get("redis_mode"), now.get("role")].filter { !$0.isEmpty }.joined(separator: " · ")
        let facts = ServerFacts.kept([
            ("Server", product(now.info)),
            ("Mode and role", modeRole),
            ("Memory used", memoryText),
            ("Fragmentation ratio", now.get("mem_fragmentation_ratio")),
            ("Operations per second", now.get("instantaneous_ops_per_sec")),
            ("Cache hit rate", "\(hit(rates[rates.count - 1])) \(before == nil ? "since the server started" : "in the last interval")"),
            ("Clients", clients),
            ("Eviction policy", eviction),
            ("Last RDB save", lastSave),
            ("Persistence", persistence(now)),
            ("Up for", ServerFacts.uptime(Double(now.get("uptime_in_seconds"))))
        ])
        let memory = history.map { $0.number("used_memory") }
        let rows: [RedisFigures.Spark] = [
            RedisFigures.Spark(label: "Memory used", values: memory, now: Figures.bytes(memory[memory.count - 1]), role: "teal"),
            RedisFigures.Spark(label: "Fragmentation ratio", values: history.map { $0.number("mem_fragmentation_ratio") }, now: now.get("mem_fragmentation_ratio"), role: "warn"),
            RedisFigures.Spark(label: "Operations per second", values: history.map { $0.number("instantaneous_ops_per_sec") }, now: now.get("instantaneous_ops_per_sec"), role: "accent"),
            RedisFigures.Spark(label: "Cache hit rate", values: rates.map { $0.isNaN ? .nan : $0 * 100 }, now: hit(rates[rates.count - 1]), role: "series:1"),
            RedisFigures.Spark(label: "Connected clients", values: history.map { $0.number("connected_clients") }, now: now.get("connected_clients"), role: "series:4")
        ]
        let span = now.at.timeIntervalSince(history[0].at)
        let caption = "INFO is read every \(intervalSeconds) seconds while this view is open; each line covers the last \(RedisFigures.grouped(history.count)) " +
            (history.count == 1 ? "sample." : "samples (\(ServerFacts.uptime(span))), scaled to its own range.")
        var samples = Figures.table(["Read at", "Memory used", "Fragmentation", "Operations per second", "Hit rate", "Clients"])
        for i in stride(from: history.count - 1, through: 0, by: -1) {
            let s = history[i]
            RedisFigures.add(&samples, [RedisFigures.clock(s.at.timeIntervalSince1970, "HH:mm:ss"), Figures.bytes(s.number("used_memory")),
                                        s.get("mem_fragmentation_ratio"), s.get("instantaneous_ops_per_sec"),
                                        rates[i].isNaN ? "" : String(format: "%.1f%%", rates[i] * 100), s.get("connected_clients")])
        }
        var keyspace = Figures.table(["Database", "Keys", "Expiring", "Average TTL"])
        let databases = now.info.keys.filter { $0.hasPrefix("db") && $0.count > 2 && $0.dropFirst(2).allSatisfy(\.isNumber) }
            .sorted { (Int($0.dropFirst(2)) ?? 0) < (Int($1.dropFirst(2)) ?? 0) }
        for name in databases {
            var parts: [String: String] = [:]
            for part in now.get(name).split(separator: ",") {
                let pair = part.split(separator: "=", maxSplits: 1)
                if pair.count == 2 { parts[String(pair[0])] = String(pair[1]) }
            }
            let ttl = Double(parts["avg_ttl"] ?? "") ?? 0
            RedisFigures.add(&keyspace, [name, RedisFigures.format(Double(parts["keys"] ?? "") ?? 0, decimals: 0),
                                         RedisFigures.format(Double(parts["expires"] ?? "") ?? 0, decimals: 0), ttl > 0 ? ServerFacts.uptime(ttl / 1000) : ""])
        }
        return InsightReport(facts: facts, figure: RedisFigures.sparklines(rows, width: 860), caption: caption, sections: [
            InsightSection(title: "Samples", note: "The samples behind the lines, newest first.", table: samples),
            InsightSection(title: "Keyspace", note: "Keys per database from INFO keyspace.", table: keyspace)
        ])
    }
}
