import Foundation

/// A search read: the targets the engine has, the one used, and the report (README, search and vectors).
struct SearchRead: Sendable {
    var targets: [String]
    var target: String
    var report: InsightReport
}

/// Search and nearest-neighbour results (README, search and vectors) in the same shape for every engine: a bar per hit
/// sized by how close it is, like Vector Lab's neighbour list, the hits as a table, and the engine's own search and
/// vector indexes in the sections after them. The engine runs the search; this only lays out what came back.
enum SearchHits {
    /// One hit: a label, its score, a snippet with the match marked, and the fields worth showing.
    struct Hit: Sendable {
        var label: String
        var score: Double
        var snippet = ""
        var fields: [(name: String, value: String)] = []
        var key = ""
    }

    /// A search that ran. lowerIsCloser is true for distances (L2, cosine distance, bm25 in SQLite), false for
    /// similarities and relevance scores.
    struct Search: Sendable {
        var kind: String
        var target: String
        var query: String
        var measure: String
        var lowerIsCloser: Bool
        var hits: [Hit]
        var milliseconds: Double
    }

    struct Failure: LocalizedError {
        let message: String
        init(_ message: String) { self.message = message }
        var errorDescription: String? { message }
    }

    static let defaultLimit = 20
    static let maxDimensions = 4096

    /// A vector pasted as JSON ([0.1, 0.2]), or numbers separated by commas or spaces. Throws with a plain message
    /// when it isn't one.
    static func parseVector(_ text: String) throws -> [Double] {
        var trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.hasPrefix("[") && trimmed.hasSuffix("]") { trimmed = String(trimmed.dropFirst().dropLast()) }
        let parts = trimmed.split(whereSeparator: { $0 == "," || $0.isWhitespace }).map(String.init)
        if parts.isEmpty { throw Failure("Paste a vector, such as [0.1, 0.2, 0.3].") }
        if parts.count > maxDimensions {
            throw Failure("The vector has \(grouped(parts.count)) numbers; DB Cowboy searches with at most \(grouped(maxDimensions)).")
        }
        return try parts.map { part in
            guard let value = Double(part), value.isFinite else { throw Failure("“\(part)” in the vector isn't a number.") }
            return value
        }
    }

    static func grouped(_ value: Int) -> String {
        let formatter = NumberFormatter()
        formatter.numberStyle = .decimal
        formatter.locale = Locale(identifier: "en_US")
        return formatter.string(from: NSNumber(value: value)) ?? String(value)
    }

    /// A number written the shortest way that reads back the same.
    static func plain(_ value: Double) -> String {
        if value == value.rounded() && abs(value) < 1e15 { return String(Int64(value)) }
        return "\(value)"
    }

    /// A vector written back as JSON, for the engines that take it as text.
    static func vectorText(_ values: [Double]) -> String { "[" + values.map(plain).joined(separator: ",") + "]" }

    /// A vector as little-endian float32 bytes, as Redis Search and vector sets take it.
    static func float32(_ values: [Double]) -> [UInt8] {
        var bytes: [UInt8] = []
        bytes.reserveCapacity(values.count * 4)
        for value in values { withUnsafeBytes(of: Float(value).bitPattern.littleEndian) { bytes.append(contentsOf: $0) } }
        return bytes
    }

    /// A score as the table shows it.
    static func number(_ value: Double) -> String {
        let formatter = NumberFormatter()
        formatter.locale = Locale(identifier: "en_US")
        formatter.numberStyle = .decimal
        if abs(value) >= 1000 || (value == value.rounded() && abs(value) < 1e15) {
            formatter.maximumFractionDigits = 3
        } else {
            formatter.usesGroupingSeparator = false
            formatter.maximumFractionDigits = 4
            formatter.minimumIntegerDigits = 1
        }
        return formatter.string(from: NSNumber(value: value)) ?? String(value)
    }

    /// Each hit's closeness as a share of the bar: the best hit fills it, the rest scale by score (or, for distances,
    /// by how far they are from the farthest), with a sliver left so every hit shows.
    static func share(_ search: Search, _ score: Double) -> Double {
        guard !search.hits.isEmpty else { return 0 }
        let scores = search.hits.map(\.score)
        let best = search.lowerIsCloser ? scores.min()! : scores.max()!
        let worst = search.lowerIsCloser ? scores.max()! : scores.min()!
        if !search.lowerIsCloser && best > 0 && worst >= 0 { return max(0.04, score / best) }
        if best == worst { return 1 }
        return max(0.04, (score - worst) / (best - worst))
    }

    /// A query or vector shortened for a note.
    static func shorten(_ text: String) -> String {
        let flat = text.split(whereSeparator: { $0 == "\n" || $0 == "\r" || $0 == "\t" }).joined(separator: " ").trimmingCharacters(in: .whitespaces)
        return flat.count > 120 ? String(flat.prefix(120)) + "…" : flat
    }

    /// A value cut to 160 characters for a table cell.
    static func clipped(_ text: String, _ limit: Int = 160) -> String { text.count > limit ? String(text.prefix(limit)) + "…" : text }

    /// The report: facts about the engine's indexes, the hits drawn and listed when a search ran, then the engine's
    /// index sections. note explains an empty or unavailable search.
    static func report(facts: [ServerFact], search: Search?, note: String, sections indexSections: [InsightSection]) -> InsightReport {
        var sections: [InsightSection] = []
        var figure: Figure?
        var caption = note
        if let search {
            var columns: [String] = []
            for hit in search.hits { for field in hit.fields where !columns.contains(field.name) && columns.count < 6 { columns.append(field.name) } }
            let snippets = search.hits.contains { !$0.snippet.isEmpty }
            var table = Figures.table(["#", "Hit", search.measure] + (snippets ? ["Match"] : []) + columns)
            for (i, hit) in search.hits.enumerated() {
                var row = [String(i + 1), hit.label, number(hit.score)]
                if snippets { row.append(hit.snippet) }
                for column in columns { row.append(hit.fields.first { $0.name == column }?.value ?? "") }
                table.rows.append(row)
                table.nullColumns.append([])
            }
            let rows = search.hits.enumerated().map { i, hit in
                Figures.BarRow(label: hit.label,
                               segments: [Figures.Segment(share: share(search, hit.score), role: i == 0 ? "accent" : "teal",
                                                          tip: "\(hit.label) · \(search.measure) \(number(hit.score))")],
                               right: number(hit.score), key: hit.key.isEmpty ? hit.label : hit.key)
            }
            figure = rows.isEmpty ? nil : Figures.bars(rows, width: 860, labelWidth: 260, rightWidth: 120)
            let closer = search.lowerIsCloser ? "lower is closer" : "higher is closer"
            if search.hits.isEmpty {
                caption = note.isEmpty ? "Nothing in \(search.target) matched." : note
            } else {
                caption = "The \(grouped(search.hits.count)) best \(search.kind == "Vector" ? "neighbours" : "matches") in \(search.target) by \(search.measure) (\(closer)), in \(grouped(Int(search.milliseconds.rounded()))) ms. The longest bar is the closest."
                    + (note.isEmpty ? "" : " " + note)
            }
            sections.append(InsightSection(title: search.kind == "Vector" ? "Neighbours" : "Matches",
                                           note: search.hits.isEmpty ? "Nothing matched." : "\(search.kind) search for \(shorten(search.query)).", table: table))
        }
        sections.append(contentsOf: indexSections)
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: sections)
    }

    /// A table section, or a note when the engine has nothing of this kind.
    static func section(_ title: String, empty: String, note: String, table: QueryResult) -> InsightSection {
        InsightSection(title: title, note: table.rows.isEmpty ? empty : note, table: table)
    }

    /// A table of rows, each row's null columns left empty.
    static func table(_ columns: [String], _ rows: [[String]]) -> QueryResult {
        var table = Figures.table(columns)
        for row in rows { table.rows.append(row); table.nullColumns.append([]) }
        return table
    }

    /// The target a search uses: the one chosen when it's still there, else the first.
    static func chosen(_ names: [String], _ target: String) -> String? { names.contains(target) ? target : names.first }

    /// Splits a picked "Kind · name" target, as the pickers list them.
    static func isTarget(_ name: String, _ kind: String) -> Bool { name.hasPrefix(kind + " · ") }
}
