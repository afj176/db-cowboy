import Foundation

/// The languages the query editor can color.
enum QueryLanguage: Sendable {
    case sql, aql, mysql, sqlite, cql

    var name: String {
        switch self {
        case .sql: "SQL"
        case .aql: "AQL"
        case .mysql: "MySQL"
        case .sqlite: "SQLite"
        case .cql: "CQL"
        }
    }

    func highlights(_ text: String) -> [SQLLanguage.Highlight] {
        switch self {
        case .sql: SQLLanguage.highlights(text)
        case .aql: AqlLanguage.highlights(text)
        case .mysql: SqlDialect.mysql.highlights(text)
        case .sqlite: SqlDialect.sqlite.highlights(text)
        case .cql: SqlDialect.cql.highlights(text)
        }
    }
}

/// Lexical rules for the SQL-like languages of the other engines: which quotes make strings or identifiers, which
/// comments exist, and their keywords.
struct SqlDialect: Sendable {
    let stringQuotes: Set<UInt16>
    let identifierQuotes: Set<UInt16>
    let hashComments: Bool
    let slashComments: Bool
    let brackets: Bool
    let dollarStrings: Bool
    let backslashEscapes: Bool
    let keywords: Set<String>

    private static func words(_ text: String) -> Set<String> { Set(text.split(separator: " ").map(String.init)) }
    private static let common = "SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER CROSS ON AS WITH RECURSIVE AND OR NOT NULL IS IN EXISTS " +
        "BETWEEN LIKE CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL DISTINCT TRUE FALSE " +
        "COUNT SUM AVG MIN MAX COALESCE CAST OVER PARTITION EXPLAIN INSERT INTO VALUES UPDATE SET DELETE CREATE ALTER DROP " +
        "TABLE VIEW INDEX PRIMARY KEY"

    static let mysql = SqlDialect(stringQuotes: [39, 34], identifierQuotes: [96], hashComments: true, slashComments: false,
                                  brackets: false, dollarStrings: false, backslashEscapes: true,
                                  keywords: words(common + " SHOW DESCRIBE FORMAT JSON TREE ANALYZE USE FORCE IGNORE REGEXP RLIKE DIV MOD " +
                                                  "XOR INTERVAL IFNULL IF GROUP_CONCAT NOW SYSTEM_TIME FOR ROW_NUMBER LEAD LAG RANK WINDOW"))
    static let sqlite = SqlDialect(stringQuotes: [39], identifierQuotes: [34, 96], hashComments: false, slashComments: false,
                                   brackets: true, dollarStrings: false, backslashEscapes: false,
                                   keywords: words(common + " QUERY PLAN PRAGMA GLOB MATCH ESCAPE COLLATE NOCASE IFNULL IIF " +
                                                   "GROUP_CONCAT ROWID STRICT WITHOUT ROW_NUMBER LEAD LAG RANK WINDOW FILTER"))
    static let cql = SqlDialect(stringQuotes: [39], identifierQuotes: [34], hashComments: false, slashComments: true,
                                brackets: false, dollarStrings: true, backslashEscapes: false,
                                keywords: words("SELECT FROM WHERE AND IN CONTAINS KEY LIMIT PER PARTITION ORDER BY ASC DESC ALLOW " +
                                                "FILTERING DISTINCT JSON AS COUNT TOKEN TTL WRITETIME CAST NULL TRUE FALSE GROUP " +
                                                "INSERT UPDATE DELETE SET INTO VALUES IF EXISTS NOT CREATE TABLE KEYSPACE INDEX " +
                                                "TYPE MATERIALIZED VIEW PRIMARY ANN OF"))

    /// Highlight ranges in UTF-16 units, as the text view measures them.
    func highlights(_ text: String) -> [SQLLanguage.Highlight] {
        let units = Array(text.utf16)
        var spans: [SQLLanguage.Highlight] = []
        func letter(_ unit: UInt16) -> Bool { (65...90).contains(unit) || (97...122).contains(unit) || unit == 95 || unit > 127 }
        func digit(_ unit: UInt16) -> Bool { (48...57).contains(unit) }
        func starts(_ index: Int, _ a: UInt16, _ b: UInt16) -> Bool { index + 1 < units.count && units[index] == a && units[index + 1] == b }
        var index = 0
        while index < units.count {
            let unit = units[index], start = index
            if unit == 32 || unit == 9 || unit == 10 || unit == 13 { index += 1; continue }
            var syntax: SQLLanguage.Syntax?
            if starts(index, 45, 45) || (hashComments && unit == 35) || (slashComments && starts(index, 47, 47)) {
                while index < units.count, units[index] != 10, units[index] != 13 { index += 1 }
                syntax = .comment
            } else if starts(index, 47, 42) {
                index += 2
                while index < units.count, !starts(index, 42, 47) { index += 1 }
                index = min(units.count, index + 2)
                syntax = .comment
            } else if dollarStrings, starts(index, 36, 36) {
                index += 2
                while index < units.count, !starts(index, 36, 36) { index += 1 }
                index = min(units.count, index + 2)
                syntax = .string
            } else if stringQuotes.contains(unit) || identifierQuotes.contains(unit) || (brackets && unit == 91) {
                let close: UInt16 = unit == 91 ? 93 : unit
                index += 1
                while index < units.count {
                    if backslashEscapes, units[index] == 92 { index = min(units.count, index + 2); continue }
                    index += 1
                    if units[index - 1] == close {
                        if unit != 91, index < units.count, units[index] == close { index += 1; continue }
                        break
                    }
                }
                syntax = stringQuotes.contains(unit) ? .string : .identifier
            } else if letter(unit) {
                while index < units.count, letter(units[index]) || digit(units[index]) || units[index] == 36 { index += 1 }
                if keywords.contains(String(decoding: units[start..<index], as: UTF16.self).uppercased()) { syntax = .keyword }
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
