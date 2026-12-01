import Foundation

/// Indexes and vectors in Cassandra (README, Cassandra search): the keyspace's secondary and storage-attached (SAI)
/// indexes with their options, vector<float, n> columns, and nearest neighbours with ORDER BY … ANN OF, which needs a
/// SAI index on the column (Cassandra 5.0+). Scores come from similarity_cosine, similarity_dot_product or
/// similarity_euclidean, as the index is set up; all three are higher-is-closer. ScyllaDB 6 has no vectors.
enum CqlSearch {
    struct Index: Sendable { var table: String, name: String, kind: String, target: String, className: String, options: String }
    struct VectorColumn: Sendable, Equatable { var table: String, column: String, dimensions: Int, index: String, similarity: String }

    struct Reading: Sendable {
        var keyspace = ""
        var indexes: [Index] = []
        var vectors: [VectorColumn] = []
        /// Each table's primary key columns in order, for labels.
        var keys: [String: [String]] = [:]
        /// Each table's other columns that aren't vectors, for the fields shown with a hit.
        var others: [String: [String]] = [:]
    }

    static func targetName(_ column: VectorColumn) -> String { "\(column.table).\(column.column) (vector)" }

    static let noVectors = "This keyspace has no vector columns. Vector search needs Cassandra 5.0 or later; ScyllaDB 6 has no vectors."

    /// The dimensions of a type such as vector<float, 768>, or 0 when it isn't a vector.
    static func dimensions(_ type: String) -> Int {
        guard let expression = try? NSRegularExpression(pattern: #"^vector<\s*float\s*,\s*(\d+)\s*>$"#, options: .caseInsensitive),
              let match = expression.firstMatch(in: type, range: NSRange(type.startIndex..., in: type)),
              let range = Range(match.range(at: 1), in: type) else { return 0 }
        return Int(type[range]) ?? 0
    }

    /// Whether an index is storage-attached, by its class name ('sai' or StorageAttachedIndex).
    static func sai(_ className: String) -> Bool { className.lowercased() == "sai" || className.hasSuffix("StorageAttachedIndex") }

    /// The CQL function that scores a vector index's similarity: cosine unless the index says otherwise.
    static func scoreFunction(_ similarity: String) -> String {
        switch similarity.uppercased() {
        case "DOT_PRODUCT": "similarity_dot_product"
        case "EUCLIDEAN": "similarity_euclidean"
        default: "similarity_cosine"
        }
    }

    /// A vector as a CQL literal; the numbers are parsed first, so nothing else can reach the statement.
    static func literal(_ vector: [Double]) -> String { "[" + vector.map { "\(Float($0))" }.map(trimmed).joined(separator: ", ") + "]" }

    private static func trimmed(_ number: String) -> String { number.hasSuffix(".0") ? String(number.dropLast(2)) : number }

    /// The entries of an options map as the driver prints it: {class_name: sai, target: embedding}.
    static func options(_ printed: String) -> [(String, String)] {
        let inner = printed.trimmingCharacters(in: CharacterSet(charactersIn: "{}"))
        return inner.components(separatedBy: ", ").compactMap { entry in
            guard let colon = entry.range(of: ": ") else { return nil }
            return (String(entry[..<colon.lowerBound]), String(entry[colon.upperBound...]))
        }
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String) -> InsightReport {
        let saiCount = reading.indexes.filter { sai($0.className) }.count
        let ann = reading.vectors.filter { !$0.index.isEmpty }.count
        let facts = ServerFacts.kept([
            ("Keyspace", reading.keyspace),
            ("Indexes", SearchHits.grouped(reading.indexes.count) + (saiCount > 0 ? " (\(SearchHits.grouped(saiCount)) storage-attached)" : "")),
            ("Vector columns", SearchHits.grouped(reading.vectors.count)),
            ("Searchable with ANN", ann > 0 ? SearchHits.grouped(ann) : "")
        ])
        let indexes = SearchHits.table(["Table", "Index", "Kind", "Target", "Type", "Options"], reading.indexes.map { i in
            [i.table, i.name, i.kind, i.target, sai(i.className) ? "Storage-attached (SAI)" : i.className.isEmpty ? "Secondary" : i.className, i.options]
        })
        let vectors = SearchHits.table(["Table", "Column", "Dimensions", "SAI index", "Similarity"], reading.vectors.map { v in
            [v.table, v.column, SearchHits.grouped(v.dimensions), v.index.isEmpty ? "None (ANN needs one)" : v.index, v.index.isEmpty ? "" : v.similarity]
        })
        let hint = reading.vectors.isEmpty ? noVectors : "Choose a vector column with a SAI index and enter a vector like [0.1, 0.2, 0.3] for its nearest rows."
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: [
            InsightSection(title: "Vector columns", note: reading.vectors.isEmpty ? noVectors : "vector<float, n> columns and the SAI index ANN uses on each.", table: vectors),
            InsightSection(title: "Indexes", note: reading.indexes.isEmpty ? "This keyspace has no secondary or storage-attached indexes." : "Indexes from system_schema.indexes with their options.", table: indexes)
        ])
    }
}
