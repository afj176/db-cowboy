import Foundation

/// Search and vectors in MySQL and MariaDB (README, MySQL search): FULLTEXT indexes searched with MATCH … AGAINST and
/// ranked by relevance, and VECTOR columns. MariaDB 11.7+ finds nearest neighbours with VEC_DISTANCE_COSINE or
/// VEC_DISTANCE_EUCLIDEAN, by the distance its vector index uses; MySQL 9 stores vectors but has no distance functions
/// outside HeatWave, so its vector columns are listed only.
enum MySqlSearch {
    struct FullText: Sendable, Equatable { var table: String, index: String, columns: [String] }
    struct VectorColumn: Sendable, Equatable { var table: String, column: String, dimensions: Int, index: String, distance: String }

    struct Reading: Sendable {
        var version = ""
        var mariaDb = false
        var fullTexts: [FullText] = []
        var vectors: [VectorColumn] = []
        var keys: [String: [String]] = [:]
        /// Why vectors can't be searched here, or empty when they can.
        var vectorNote = ""
    }

    static func targetName(_ target: FullText) -> String { "\(target.table) · \(target.index) (full text)" }
    static func targetName(_ target: VectorColumn) -> String { "\(target.table).\(target.column) (vector)" }

    static let fullTextQuery =
        "SELECT TABLE_NAME, INDEX_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_TYPE = 'FULLTEXT' GROUP BY TABLE_NAME, INDEX_NAME ORDER BY TABLE_NAME, INDEX_NAME"
    static let vectorQuery =
        "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE, COALESCE(MIN(s.INDEX_NAME), '') FROM information_schema.COLUMNS c " +
        "LEFT JOIN information_schema.STATISTICS s ON s.TABLE_SCHEMA = c.TABLE_SCHEMA AND s.TABLE_NAME = c.TABLE_NAME AND s.COLUMN_NAME = c.COLUMN_NAME AND s.INDEX_TYPE = 'VECTOR' " +
        "WHERE c.TABLE_SCHEMA = DATABASE() AND c.DATA_TYPE = 'vector' GROUP BY c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE ORDER BY c.TABLE_NAME, c.COLUMN_NAME"
    static let keyQuery =
        "SELECT TABLE_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_NAME = 'PRIMARY' GROUP BY TABLE_NAME"

    private static func first(_ pattern: String, _ text: String) -> String? {
        guard let expression = try? NSRegularExpression(pattern: pattern, options: .caseInsensitive),
              let match = expression.firstMatch(in: text, range: NSRange(text.startIndex..., in: text)),
              let range = Range(match.range(at: 1), in: text) else { return nil }
        return String(text[range])
    }

    /// The number of dimensions in a column type such as vector(768).
    static func dimensions(_ columnType: String) -> Int { first(#"vector\s*\(\s*(\d+)\s*\)"#, columnType).flatMap { Int($0) } ?? 0 }

    /// The distance a MariaDB vector index uses, from SHOW CREATE TABLE (written `DISTANCE`='cosine'); euclidean unless
    /// it says otherwise.
    static func indexDistance(_ createTable: String, _ index: String) -> String {
        let name = "`" + index.replacingOccurrences(of: "`", with: "``") + "`"
        for line in createTable.split(separator: "\n").map(String.init)
        where line.range(of: "VECTOR KEY", options: .caseInsensitive) != nil && line.contains(name) {
            return first(#"\bDISTANCE`?\s*=\s*'?(\w+)'?"#, line)?.lowercased() ?? "euclidean"
        }
        return "euclidean"
    }

    /// Boolean mode when the search uses its operators (+word -word "phrase" prefix* and the like), else natural language.
    static func mode(_ query: String) -> String {
        query.contains(where: { "+-\"*()<>~@".contains($0) }) ? "IN BOOLEAN MODE" : "IN NATURAL LANGUAGE MODE"
    }

    /// The MariaDB function for a distance: VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN.
    static func distanceFunction(_ distance: String) -> String { distance == "cosine" ? "VEC_DISTANCE_COSINE" : "VEC_DISTANCE_EUCLIDEAN" }

    /// Whether this server can search vectors: MariaDB from 11.7. MySQL 9 has the type but no distance functions outside
    /// HeatWave; older servers have no vectors at all.
    static func vectorSupport(_ version: String, mariaDb: Bool) -> String {
        let numbers = first(#"(\d+\.\d+)"#, version) ?? "0.0"
        let parts = numbers.split(separator: ".").compactMap { Int($0) }
        let major = parts.first ?? 0, minor = parts.count > 1 ? parts[1] : 0
        if mariaDb { return (major, minor) >= (11, 7) ? "" : "Vectors need MariaDB 11.7 or later; this server is MariaDB \(major).\(minor)." }
        return major >= 9 ? "MySQL stores VECTOR columns but has no distance functions outside HeatWave, so they're listed here and not searched."
            : "Vectors need MariaDB 11.7 or later, or MySQL 9.0 or later; this server is MySQL \(major).\(minor)."
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String) -> InsightReport {
        let facts = ServerFacts.kept([
            ("Server", reading.version),
            ("Full-text indexes", SearchHits.grouped(reading.fullTexts.count)),
            ("Vector columns", !reading.vectors.isEmpty || reading.vectorNote.isEmpty ? SearchHits.grouped(reading.vectors.count) : ""),
            ("Vector search", reading.vectorNote.isEmpty ? "Yes, with VEC_DISTANCE" : "Not on this server")
        ])
        let fullTexts = SearchHits.table(["Table", "Index", "Columns"], reading.fullTexts.map { [$0.table, $0.index, $0.columns.joined(separator: ", ")] })
        let vectors = SearchHits.table(["Table", "Column", "Dimensions", "Vector index", "Distance"], reading.vectors.map {
            [$0.table, $0.column, SearchHits.grouped($0.dimensions), $0.index, $0.index.isEmpty ? "" : $0.distance]
        })
        var hint = reading.fullTexts.isEmpty && reading.vectors.isEmpty
            ? "This database has no FULLTEXT indexes or VECTOR columns."
            : "Choose a full-text index and enter words (natural language, or +must -not \"a phrase\" prefix* for boolean mode), or a vector column and a vector like [0.1, 0.2, 0.3]."
        if !reading.vectorNote.isEmpty && search == nil { hint += " " + reading.vectorNote }
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: [
            InsightSection(title: "Full-text indexes", note: reading.fullTexts.isEmpty ? "This database has no FULLTEXT indexes." : "FULLTEXT indexes from information_schema.STATISTICS.", table: fullTexts),
            InsightSection(title: "Vector columns", note: reading.vectors.isEmpty ? (reading.vectorNote.isEmpty ? "This database has no VECTOR columns." : reading.vectorNote)
                           : reading.vectorNote.isEmpty ? "VECTOR columns, with the vector index and distance each one uses." : reading.vectorNote, table: vectors)
        ])
    }
}
