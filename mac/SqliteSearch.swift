import Foundation

/// Full-text search in a SQLite file (README, SQLite search): the file's FTS5 tables with their columns, tokenizer and
/// content table, and a MATCH query ranked by bm25 with the matches marked by snippet(). FTS3 and FTS4 tables are
/// listed; they have no bm25, so only FTS5 tables are searched.
enum SqliteSearch {
    struct Table: Sendable {
        var name: String, module: String, columns: [String], tokenizer: String
        /// The content option: nil when it isn't given (stored in the table), empty when contentless, else the table.
        var content: String?
        var rows: Int64
    }

    struct Reading: Sendable {
        var tables: [Table] = []
        var fts5 = false
    }

    static func targetName(_ table: Table) -> String { table.name }

    /// An option inside a virtual table's USING clause (tokenize, content, prefix), or nil when it isn't given.
    static func option(_ sql: String, _ name: String) -> String? {
        let pattern = #"(?:\(|,)\s*([A-Za-z_]+)\s*=\s*('(?:[^']|'')*'|"(?:[^"]|"")*"|[^,)]*)"#
        guard let expression = try? NSRegularExpression(pattern: pattern) else { return nil }
        for match in expression.matches(in: sql, range: NSRange(sql.startIndex..., in: sql)) {
            guard let key = Range(match.range(at: 1), in: sql), let raw = Range(match.range(at: 2), in: sql),
                  sql[key].lowercased() == name.lowercased() else { continue }
            var value = sql[raw].trimmingCharacters(in: .whitespaces)
            if value.count >= 2, let quote = value.first, quote == "'" || quote == "\"", value.last == quote {
                value = String(value.dropFirst().dropLast()).replacingOccurrences(of: String(repeating: quote, count: 2), with: String(quote))
            }
            return value
        }
        return nil
    }

    /// The searched match marked with brackets, as snippet() returns it, made readable.
    static func marked(_ snippet: String) -> String {
        snippet.split(whereSeparator: { $0 == "\n" || $0 == "\r" || $0 == "\t" }).joined(separator: " ")
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String) -> InsightReport {
        let fts5 = reading.tables.filter { $0.module == "fts5" }.count
        let old = reading.tables.count - fts5
        let facts = ServerFacts.kept([
            ("FTS5 tables", SearchHits.grouped(fts5)),
            ("FTS3 and FTS4 tables", old > 0 ? SearchHits.grouped(old) : ""),
            ("FTS5 in this build", reading.fts5 ? "Yes" : "No"),
            ("Ranking", fts5 > 0 ? "bm25, best match first" : "")
        ])
        let tables = SearchHits.table(["Table", "Module", "Columns", "Tokenizer", "Content", "Rows"], reading.tables.map { t in
            [t.name, t.module, t.columns.joined(separator: ", "), t.tokenizer,
             t.content == nil ? "Stored in the table" : t.content!.isEmpty ? "None (contentless)" : "External: " + t.content!,
             t.rows < 0 ? "" : SearchHits.grouped(Int(t.rows))]
        })
        let empty = reading.tables.isEmpty
            ? "This file has no full-text tables. FTS5 tables are made with CREATE VIRTUAL TABLE … USING fts5(…)."
            : !reading.fts5 ? "This SQLite build has no FTS5, so the FTS5 tables can't be searched here." : ""
        let hint = empty.isEmpty ? "Choose a full-text table and enter a search, such as shipment OR parcel, \"exact phrase\" or ship*." : empty
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: [
            SearchHits.section("Full-text tables", empty: "This file has no full-text tables.",
                               note: "Full-text tables, their tokenizer and where their text is stored.", table: tables)
        ])
    }
}

extension SqliteWorkspace {
    /// The Search sheet's read: the FTS5 tables, and a search of the chosen one when there's text (README, SQLite search).
    func search(target: String, text: String) throws -> SearchRead {
        let reading = try searchTables()
        let names = reading.tables.filter { $0.module == "fts5" }.map(\.name)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        if let chosen, !text.isEmpty { found = try fullText(chosen, text, limit: SearchHits.defaultLimit) }
        return SearchRead(targets: names, target: chosen ?? "", report: SqliteSearch.report(reading, search: found, note: ""))
    }
}
