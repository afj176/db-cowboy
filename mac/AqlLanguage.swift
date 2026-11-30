import Foundation

/// The languages the query editor can color.
enum QueryLanguage: Sendable {
    case sql, aql

    var name: String { self == .aql ? "AQL" : "SQL" }

    func highlights(_ text: String) -> [SQLLanguage.Highlight] {
        self == .aql ? AqlLanguage.highlights(text) : SQLLanguage.highlights(text)
    }
}

/// ArangoDB Query Language lexical services: keywords, strings, comments and bind parameters.
enum AqlLanguage {
    static let keywords: Set<String> = Set((
        "FOR IN RETURN FILTER SEARCH SORT LIMIT LET COLLECT WINDOW WITH INTO KEEP AGGREGATE COUNT OPTIONS PRUNE " +
        "GRAPH SHORTEST_PATH K_SHORTEST_PATHS K_PATHS ALL_SHORTEST_PATHS OUTBOUND INBOUND ANY ALL NONE AT LEAST " +
        "DISTINCT ASC DESC NOT AND OR LIKE TRUE FALSE NULL INSERT UPDATE REPLACE REMOVE UPSERT")
        .split(separator: " ").map(String.init))

    /// Highlight ranges in UTF-16 units, as the text view measures them.
    static func highlights(_ text: String) -> [SQLLanguage.Highlight] {
        let units = Array(text.utf16)
        var spans: [SQLLanguage.Highlight] = []
        func letter(_ unit: UInt16) -> Bool {
            (65...90).contains(unit) || (97...122).contains(unit) || unit == 95 || unit == 36 || unit > 127
        }
        func digit(_ unit: UInt16) -> Bool { (48...57).contains(unit) }
        var index = 0
        while index < units.count {
            let unit = units[index]
            let start = index
            if unit == 32 || unit == 9 || unit == 10 || unit == 13 { index += 1; continue }
            var syntax: SQLLanguage.Syntax?
            if unit == 47, index + 1 < units.count, units[index + 1] == 47 {
                while index < units.count, units[index] != 10, units[index] != 13 { index += 1 }
                syntax = .comment
            } else if unit == 47, index + 1 < units.count, units[index + 1] == 42 {
                index += 2
                while index < units.count, !(units[index] == 42 && index + 1 < units.count && units[index + 1] == 47) { index += 1 }
                index = min(units.count, index + 2)
                syntax = .comment
            } else if unit == 39 || unit == 34 || unit == 96 || unit == 180 {
                index += 1
                while index < units.count {
                    if units[index] == 92 { index = min(units.count, index + 2); continue }
                    index += 1
                    if units[index - 1] == unit { break }
                }
                syntax = unit == 96 || unit == 180 ? .identifier : .string
            } else if unit == 64 {
                index += 1
                if index < units.count, units[index] == 64 { index += 1 }
                while index < units.count, letter(units[index]) || digit(units[index]) { index += 1 }
                syntax = .identifier
            } else if letter(unit) {
                while index < units.count, letter(units[index]) || digit(units[index]) { index += 1 }
                let word = String(decoding: units[start..<index], as: UTF16.self).uppercased()
                if keywords.contains(word) { syntax = .keyword }
            } else if digit(unit) {
                while index < units.count, letter(units[index]) || digit(units[index]) || units[index] == 46 { index += 1 }
                syntax = .number
            } else {
                index += 1
            }
            if let syntax { spans.append(SQLLanguage.Highlight(range: NSRange(location: start, length: index - start), syntax: syntax)) }
        }
        return spans
    }
}
