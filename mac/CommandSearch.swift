import Foundation

enum CommandSearch {
    static let limit = 40

    static func matches(_ query: String, entries: [String]) -> [Int] {
        let terms = query.split(whereSeparator: \.isWhitespace).map(String.init)
        var matches: [Int] = []
        for (index, entry) in entries.enumerated() {
            if terms.allSatisfy({ entry.localizedCaseInsensitiveContains($0) }) {
                matches.append(index)
                if matches.count == limit { break }
            }
        }
        return matches
    }

    static func check() throws {
        let commands = ["New query", "Browse Orders · warehouse", "Favorite Weekly Ångström · Query",
                        "Connect Staging · Saved connection"]
        guard matches("warehouse ord", entries: commands) == [1],
              matches("ång favorite", entries: commands) == [2],
              matches("saved staging", entries: commands) == [3],
              matches("missing", entries: commands).isEmpty,
              matches("  ", entries: Array(repeating: "command", count: 75)) == Array(0..<limit) else {
            throw DatabaseError(message: "Command search lost multi-term matching, Unicode case folding, or the result limit.")
        }
    }
}
