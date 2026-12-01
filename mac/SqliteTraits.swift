import Foundation

/// What kind of table each table is (README, SQLite table traits): STRICT, WITHOUT ROWID, generated columns (virtual or
/// stored) and AUTOINCREMENT, from PRAGMA table_list, table_xinfo and sqlite_sequence; and how selective each index is,
/// from the sqlite_stat1 statistics ANALYZE leaves behind.
enum SqliteTraits {
    struct TableTraits: Sendable, Equatable {
        var name: String, type: String, strict: Bool, withoutRowid: Bool
        var virtualColumns: [String], storedColumns: [String]
        var autoincrement: Bool, sequence: Int64?, columns: Int64
    }

    /// An index's sqlite_stat1 row: the rows it covers and, for each leading run of its columns, the average rows per distinct value.
    struct IndexStat: Sendable, Equatable { var table: String, index: String, columns: String, rows: Int64, perValue: [Double] }

    struct Unanalyzed: Sendable, Equatable { var table: String, index: String, columns: String }

    struct Reading: Sendable {
        var tables: [TableTraits] = []
        var indexes: [IndexStat] = []
        /// Indexes with no sqlite_stat1 row.
        var unanalyzed: [Unanalyzed] = []
        /// Whether sqlite_stat1 exists, so ANALYZE has run at least once.
        var analyzed = false
        /// Whether PRAGMA table_list answered (SQLite 3.37 and later); otherwise the traits come from the CREATE statements.
        var tableList = false
    }

    /// The badges for a table, in the order they're drawn.
    static func badges(_ t: TableTraits) -> [(text: String, role: String)] {
        var badges: [(text: String, role: String)] = []
        if t.type == "virtual" { badges.append(("VIRTUAL TABLE", "muted")) }
        if t.type == "shadow" { badges.append(("SHADOW", "muted")) }
        if t.strict { badges.append(("STRICT", Figures.series(0))) }
        if t.withoutRowid { badges.append(("WITHOUT ROWID", Figures.series(1))) }
        if t.autoincrement { badges.append(("AUTOINCREMENT", Figures.series(2))) }
        if !t.virtualColumns.isEmpty { badges.append(("\(t.virtualColumns.count) VIRTUAL GENERATED", Figures.series(3))) }
        if !t.storedColumns.isEmpty { badges.append(("\(t.storedColumns.count) STORED GENERATED", Figures.series(5))) }
        return badges
    }

    private static func matches(_ pattern: String, _ text: String) -> Bool {
        text.range(of: pattern, options: [.regularExpression, .caseInsensitive]) != nil
    }

    /// STRICT and WITHOUT ROWID from the options after a CREATE TABLE's closing parenthesis, for builds before table_list.
    static func options(_ sql: String) -> (strict: Bool, withoutRowid: Bool) {
        guard let close = sql.lastIndex(of: ")") else { return (false, false) }
        let tail = String(sql[sql.index(after: close)...])
        return (matches(#"\bSTRICT\b"#, tail), matches(#"\bWITHOUT\s+ROWID\b"#, tail))
    }

    /// Whether a CREATE TABLE statement declares AUTOINCREMENT (outside quoted names and strings).
    static func declaresAutoincrement(_ sql: String) -> Bool {
        let bare = sql.replacingOccurrences(of: #""(?:[^"]|"")*"|'(?:[^']|'')*'|`[^`]*`|\[[^\]]*\]"#, with: " ", options: .regularExpression)
        return matches(#"\bAUTOINCREMENT\b"#, bare)
    }

    /// Reads a sqlite_stat1 stat value: the row count, then the average rows per value of each leading run of columns.
    static func parseStat(_ stat: String) -> (rows: Int64, perValue: [Double]) {
        let parts = stat.split(separator: " ")
        let rows = parts.first.flatMap { Int64($0) } ?? 0
        var per: [Double] = []
        for part in parts.dropFirst() {
            guard let value = Double(part) else { break }
            per.append(value)
        }
        return (rows, per)
    }

    /// How selective an index is: the share of the table one value of its first column finds, and a word for it.
    static func selectivity(_ stat: IndexStat) -> (share: Double, verdict: String) {
        guard stat.rows > 0, let first = stat.perValue.first else { return (.nan, "Unknown: the table was empty when ANALYZE ran") }
        let share = first / Double(stat.rows)
        if first <= 1 { return (share, "Unique: each value finds one row") }
        let verdict = share <= 0.01 ? "High" : share <= 0.1 ? "Medium" : "Low: a value finds a large share of the table"
        return (share, stat.perValue.count > 1 && stat.perValue.last! <= 1 ? verdict + "; the full key finds one row" : verdict)
    }

    private static func share(_ value: Double) -> String {
        value.isNaN ? "" : String(format: value < 0.01 ? "%.2f%%" : "%.1f%%", value * 100)
    }

    private static func stat(_ value: Double) -> String {
        var text = String(format: "%.2f", value)
        while text.hasSuffix("0") { text.removeLast() }
        if text.hasSuffix(".") { text.removeLast() }
        return text
    }

    /// One row per table: its name and its badges, or "rowid table" when it has none. A table's row can be clicked.
    static func chart(_ tables: [TableTraits], width: Double) -> Figure {
        let rowHeight = 28.0, nameWidth = 220.0
        guard !tables.isEmpty else {
            return Figure(width: width, height: 30, marks: [FigureMark(kind: "Text", x: 12, y: 8, w: 0, h: 0, role: "muted", text: "This file has no tables.")])
        }
        var marks: [FigureMark] = []
        for (i, t) in tables.enumerated() {
            let y = Double(i) * rowHeight
            var x = nameWidth + 12
            let list = badges(t)
            let tip = list.isEmpty ? "\(t.name): an ordinary rowid table" : "\(t.name): " + list.map { $0.text.lowercased() }.joined(separator: ", ")
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 6, w: nameWidth, h: 0, role: "ink", text: t.name, key: t.name, tip: tip, size: 12.5, bold: true))
            if list.isEmpty { marks.append(FigureMark(kind: "Text", x: x, y: y + 6, w: 200, h: 0, role: "muted", text: "rowid table", key: t.name, tip: tip)) }
            for badge in list {
                let w = 18 + Double(badge.text.count) * 6.8
                marks.append(FigureMark(kind: "Rect", x: x, y: y + 3, w: w, h: 20, role: badge.role, key: t.name, tip: tip))
                marks.append(FigureMark(kind: "Label", x: x, y: y + 6, w: w, h: 0, role: "on", text: badge.text, key: t.name, tip: tip, size: 10.5, bold: true))
                x += w + 8
            }
        }
        return Figure(width: width, height: Double(tables.count) * rowHeight + 4, marks: marks)
    }

    static func report(_ reading: Reading) -> InsightReport {
        let ordinary = reading.tables.filter { $0.type == "table" }
        let statistics = reading.analyzed
            ? "\(reading.indexes.count) indexes analysed" + (reading.unanalyzed.isEmpty ? "" : ", \(reading.unanalyzed.count) not")
            : "ANALYZE hasn't run on this file"
        let facts = ServerFacts.kept([
            ("Tables", "\(ordinary.count)"),
            ("STRICT", "\(ordinary.filter(\.strict).count)"),
            ("WITHOUT ROWID", "\(ordinary.filter(\.withoutRowid).count)"),
            ("AUTOINCREMENT", "\(ordinary.filter(\.autoincrement).count)"),
            ("Generated columns", "\(ordinary.reduce(0) { $0 + $1.virtualColumns.count }) virtual, \(ordinary.reduce(0) { $0 + $1.storedColumns.count }) stored"),
            ("Index statistics", statistics),
            ("Read from", reading.tableList ? "PRAGMA table_list and table_xinfo" : "The CREATE statements (this SQLite is older than 3.37)")
        ])
        let tables = SearchHits.table(["Table", "Type", "Columns", "STRICT", "WITHOUT ROWID", "AUTOINCREMENT", "Sequence", "Virtual generated", "Stored generated"],
                                      reading.tables.map { t in
            [t.name, t.type, "\(t.columns)", t.strict ? "Yes" : "No", t.withoutRowid ? "Yes" : "No", t.autoincrement ? "Yes" : "No",
             t.sequence.map { "\($0)" } ?? "", t.virtualColumns.joined(separator: ", "), t.storedColumns.joined(separator: ", ")]
        })
        let sorted = reading.indexes.sorted {
            $0.table.lowercased() != $1.table.lowercased() ? $0.table.lowercased() < $1.table.lowercased() : $0.index.lowercased() < $1.index.lowercased()
        }
        var rows = sorted.map { s -> [String] in
            let measured = selectivity(s)
            return [s.table, s.index, s.columns, "\(s.rows)", s.perValue.map(stat).joined(separator: " · "), share(measured.share), measured.verdict]
        }
        rows += reading.unanalyzed.map {
            [$0.table, $0.index, $0.columns, "", "", "", reading.analyzed ? "Not analysed: made after the last ANALYZE" : "Unknown: ANALYZE hasn't run"]
        }
        let indexes = SearchHits.table(["Table", "Index", "Columns", "Rows", "Rows per value", "Share one value finds", "Selectivity"], rows)
        let note = reading.analyzed
            ? "From sqlite_stat1, written by the last ANALYZE. Rows per value is the average number of rows one value of the first column finds, then of the first two columns, and so on; the fewer, the more selective the index. The figures are as of that ANALYZE."
            : "This file has no sqlite_stat1 table, so ANALYZE hasn't run and SQLite has no statistics on how selective each index is. Running ANALYZE writes to the file, so do it from a tool that writes; DB Cowboy opens files read-only."
        return InsightReport(facts: facts, figure: chart(reading.tables, width: 860),
                             caption: "Each table with what sets it apart: STRICT type checking, WITHOUT ROWID storage, AUTOINCREMENT keys and generated columns. Click a table to open it.",
                             sections: [
            InsightSection(title: "Indexes", note: note, table: indexes),
            InsightSection(title: "Tables", note: "Each table's traits. Sequence is the largest key AUTOINCREMENT has handed out, from sqlite_sequence.", table: tables)
        ])
    }
}
