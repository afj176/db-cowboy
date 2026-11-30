import Foundation

/// What a server says about itself and what is running on it, the same shape for every engine: a short list of
/// facts, and a table of current activity with a note on what it covers (or why it is unavailable).
struct ServerOverview: Sendable {
    var facts: [ServerFact]
    var activity: QueryResult
    var note: String
}

struct ServerFact: Identifiable, Equatable, Sendable {
    let name: String
    let value: String
    var id: String { name }
}

enum ServerFacts {
    /// Keeps facts that have a value, in order.
    static func kept(_ facts: [(String, String)]) -> [ServerFact] {
        facts.filter { !$0.1.trimmingCharacters(in: .whitespaces).isEmpty }.map { ServerFact(name: $0.0, value: $0.1) }
    }

    /// "3 days 4 h", "5 h 12 min" or "42 s" from a count of seconds.
    static func uptime(_ seconds: Double?) -> String {
        guard let seconds, seconds.isFinite, seconds >= 0 else { return "" }
        let total = Int(seconds)
        let days = total / 86_400, hours = total % 86_400 / 3_600, minutes = total % 3_600 / 60
        if days > 0 { return "\(days) days \(hours) h" }
        if hours > 0 { return "\(hours) h \(minutes) min" }
        if minutes > 0 { return "\(minutes) min \(total % 60) s" }
        return "\(total % 60) s"
    }

    /// "97.4%" from hits and misses, or empty when nothing was counted.
    static func hitRate(_ hits: Double?, _ misses: Double?) -> String {
        guard let hits, let misses, hits + misses > 0 else { return "" }
        return String(format: "%.1f%%", hits / (hits + misses) * 100)
    }

    /// Reads Redis INFO into its name and value pairs.
    static func parseInfo(_ text: String) -> [String: String] {
        var values: [String: String] = [:]
        for line in text.split(whereSeparator: \.isNewline) {
            let trimmed = line.trimmingCharacters(in: CharacterSet(charactersIn: "\r"))
            guard !trimmed.isEmpty, !trimmed.hasPrefix("#"), let colon = trimmed.firstIndex(of: ":") else { continue }
            values[String(trimmed[..<colon])] = String(trimmed[trimmed.index(after: colon)...])
        }
        return values
    }

    /// Reads Redis CLIENT LIST into one row per client.
    static func parseClients(_ text: String) -> QueryResult {
        var result = QueryResult(columns: ["Client", "Address", "Name", "Database", "Seconds idle", "Last command", "User"])
        for line in text.split(whereSeparator: \.isNewline).prefix(200) {
            var fields: [String: String] = [:]
            for part in line.split(separator: " ") {
                let pair = part.split(separator: "=", maxSplits: 1, omittingEmptySubsequences: false)
                if pair.count == 2, fields[String(pair[0])] == nil { fields[String(pair[0])] = String(pair[1]) }
            }
            result.rows.append(["id", "addr", "name", "db", "idle", "cmd", "user"].map { fields[$0] ?? "" })
        }
        return result
    }

    static func check() throws {
        struct Failure: LocalizedError { let errorDescription: String? }
        let info = parseInfo("# Server\r\nredis_version:8.0.2\r\nuptime_in_seconds:90\r\n\r\n# Stats\r\nkeyspace_hits:3\r\n")
        let clients = parseClients("id=7 addr=127.0.0.1:5000 laddr=x fd=8 name= age=1 idle=0 flags=N db=3 cmd=client|list user=cowboy_reader\n")
        guard info == ["redis_version": "8.0.2", "uptime_in_seconds": "90", "keyspace_hits": "3"],
              clients.rows == [["7", "127.0.0.1:5000", "", "3", "0", "client|list", "cowboy_reader"]],
              uptime(90_061) == "1 days 1 h", uptime(125) == "2 min 5 s", hitRate(3, 1) == "75.0%", hitRate(0, 0).isEmpty
        else { throw Failure(errorDescription: "Server status parsing or formatting failed.") }
    }
}
