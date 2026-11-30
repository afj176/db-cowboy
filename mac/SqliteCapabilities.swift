import Foundation

/// What a SQLite build and file can do (README, SQLite capabilities): the version and features compiled in (FTS5,
/// JSON, R*Tree, math functions, dbstat and others), the file's settings, its virtual tables and whether this build can
/// read them, and the quick and foreign-key checks. Loading extensions stays blocked, so this is what's available.
enum SqliteCapabilities {
    struct Feature: Sendable { var name: String, option: String, purpose: String }
    struct VirtualTable: Sendable, Equatable { var name: String, module: String }
    struct Problem: Sendable { var table: String, row: String, parent: String, key: String }

    struct Reading: Sendable {
        var version = ""
        var options: [String] = []
        var settings: [String: String] = [:]
        var virtualTables: [VirtualTable] = []
        var quickCheck: [String] = []
        var foreignKeyProblems: [Problem] = []
    }

    static let features: [Feature] = [
        Feature(name: "FTS5", option: "ENABLE_FTS5", purpose: "Full-text search with ranking"),
        Feature(name: "FTS3 and FTS4", option: "ENABLE_FTS4", purpose: "Older full-text search"),
        Feature(name: "JSON", option: "", purpose: "json_extract, ->> and json_tree"),
        Feature(name: "R*Tree", option: "ENABLE_RTREE", purpose: "Spatial and range indexes"),
        Feature(name: "Geopoly", option: "ENABLE_GEOPOLY", purpose: "Polygons on R*Tree"),
        Feature(name: "Math functions", option: "ENABLE_MATH_FUNCTIONS", purpose: "sqrt, pow, log and the like"),
        Feature(name: "dbstat", option: "ENABLE_DBSTAT_VTAB", purpose: "Pages per table and index"),
        Feature(name: "Column metadata", option: "ENABLE_COLUMN_METADATA", purpose: "Where each result column comes from"),
        Feature(name: "Sessions", option: "ENABLE_SESSION", purpose: "Changesets and patchsets"),
        Feature(name: "Loading extensions", option: "", purpose: "Native extension libraries (DB Cowboy keeps them blocked)")
    ]

    static let settingNames = ["journal_mode", "page_size", "page_count", "freelist_count", "encoding", "auto_vacuum",
                               "application_id", "user_version", "schema_version", "wal_autocheckpoint", "cache_size", "synchronous"]

    /// Whether a feature is in this build: its compile option, JSON since 3.38 unless left out.
    static func has(_ reading: Reading, _ feature: Feature) -> Bool {
        switch feature.name {
        case "JSON":
            let parts = reading.version.split(separator: ".").compactMap { Int($0) }
            let recent = parts.count >= 2 && (parts[0] > 3 || (parts[0] == 3 && parts[1] >= 38))
            return !reading.options.contains("OMIT_JSON") && (recent || reading.options.contains("ENABLE_JSON1"))
        case "FTS3 and FTS4": return reading.options.contains("ENABLE_FTS4") || reading.options.contains("ENABLE_FTS3")
        case "Loading extensions": return !reading.options.contains("OMIT_LOAD_EXTENSION")
        default: return reading.options.contains(feature.option)
        }
    }

    /// The module a virtual table uses, from its CREATE VIRTUAL TABLE statement.
    static func moduleOf(_ sql: String) -> String {
        guard let expression = try? NSRegularExpression(pattern: #"\bUSING\s+([A-Za-z_][A-Za-z0-9_]*)"#, options: .caseInsensitive),
              let match = expression.firstMatch(in: sql, range: NSRange(sql.startIndex..., in: sql)),
              let range = Range(match.range(at: 1), in: sql) else { return "" }
        return sql[range].lowercased()
    }

    /// Whether this build can read a virtual table of a module.
    static func readable(_ reading: Reading, _ module: String) -> String {
        switch module {
        case "fts5": has(reading, features[0]) ? "Yes" : "No: FTS5 isn't compiled in"
        case "fts3", "fts4": has(reading, features[1]) ? "Yes" : "No: FTS3 and FTS4 aren't compiled in"
        case "rtree", "rtree_i32": has(reading, features[3]) ? "Yes" : "No: R*Tree isn't compiled in"
        case "geopoly": has(reading, features[4]) ? "Yes" : "No: Geopoly isn't compiled in"
        default: "Needs an extension this build doesn't load"
        }
    }

    static func report(_ reading: Reading, file: String) -> InsightReport {
        func setting(_ name: String) -> String { reading.settings[name] ?? "" }
        let unreadable = reading.virtualTables.filter { !readable(reading, $0.module).hasPrefix("Yes") }.count
        let facts = ServerFacts.kept([
            ("File", file), ("SQLite", reading.version), ("Journal mode", setting("journal_mode").uppercased()), ("Encoding", setting("encoding")),
            ("Page size", setting("page_size").isEmpty ? "" : Figures.bytes(Double(setting("page_size")) ?? 0)),
            ("Auto-vacuum", SqliteSpace.autoVacuumName(Int64(setting("auto_vacuum")) ?? 0)),
            ("Application ID", setting("application_id") == "0" ? "" : setting("application_id")), ("User version", setting("user_version")),
            ("Virtual tables", reading.virtualTables.isEmpty ? "" : "\(reading.virtualTables.count)" + (unreadable > 0 ? " (\(unreadable) this build can't read)" : "")),
            ("Quick check", reading.quickCheck == ["ok"] ? "No problems" : "\(reading.quickCheck.count) problems"),
            ("Foreign keys", reading.foreignKeyProblems.isEmpty ? "Every reference has its parent row" : "\(reading.foreignKeyProblems.count) rows without a parent")
        ])
        // One chip per feature: green when compiled in, grey when not.
        var marks: [FigureMark] = []
        let chipWidth = 205.0, chipHeight = 46.0
        for (i, feature) in features.enumerated() {
            let blocked = feature.name == "Loading extensions", on = has(reading, feature) && !blocked
            let x = Double(i % 4) * (chipWidth + 10), y = Double(i / 4) * (chipHeight + 10)
            let state = blocked ? "blocked in DB Cowboy" : on ? "compiled in" : "not in this build"
            let tip = "\(feature.name): \(state). \(feature.purpose)."
            marks.append(FigureMark(kind: "Rect", x: x, y: y, w: chipWidth, h: chipHeight, role: on ? Figures.series(0) : "track", tip: tip))
            marks.append(FigureMark(kind: "Text", x: x + 10, y: y + 7, w: chipWidth - 20, h: 0, role: on ? "on" : "ink", text: feature.name, tip: tip, size: 12.5, bold: true))
            marks.append(FigureMark(kind: "Text", x: x + 10, y: y + 25, w: chipWidth - 20, h: 0, role: on ? "on" : "muted", text: state, tip: tip, size: 11))
        }
        let figure = Figure(width: 4 * (chipWidth + 10), height: Double((features.count + 3) / 4) * (chipHeight + 10), marks: marks)
        func table(_ columns: [String], _ rows: [[String]]) -> QueryResult {
            var result = Figures.table(columns)
            result.rows = rows
            result.nullColumns = rows.map { _ in [] }
            return result
        }
        return InsightReport(facts: facts, figure: figure,
                             caption: "What this SQLite build can do. Loading extensions stays blocked in DB Cowboy, because an extension runs native code from a file; the features compiled in are what's available.",
                             sections: [
            InsightSection(title: "Settings", note: "The file's settings, read with PRAGMA.",
                           table: table(["Setting", "Value"], reading.settings.sorted { $0.key < $1.key }.map { [$0.key, $0.value] })),
            InsightSection(title: "Virtual tables", note: reading.virtualTables.isEmpty ? "This file has no virtual tables." : "Virtual tables and whether this build has the module to read them.",
                           table: table(["Table", "Module", "Readable here"], reading.virtualTables.map { [$0.name, $0.module, readable(reading, $0.module)] })),
            InsightSection(title: "Foreign keys", note: reading.foreignKeyProblems.isEmpty ? "PRAGMA foreign_key_check found every referenced parent row."
                           : "Rows whose parent row is missing, from PRAGMA foreign_key_check.",
                           table: table(["Table", "Row", "Parent table", "Constraint"], reading.foreignKeyProblems.map { [$0.table, $0.row, $0.parent, $0.key] })),
            InsightSection(title: "Quick check", note: "PRAGMA quick_check: the structure of every page, without the slower index cross-checks of the full integrity check.",
                           table: table(["Quick check"], reading.quickCheck.map { [$0] })),
            InsightSection(title: "Compile options", note: "Every option this SQLite build was compiled with.", table: table(["Compile option"], reading.options.map { [$0] }))
        ])
    }
}
