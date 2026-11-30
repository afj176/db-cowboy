import Foundation

/// Atlas Search and Vector Search in MongoDB (README, MongoDB search): a collection's search and vector indexes from
/// $listSearchIndexes, a $search text query ranked by searchScore, and $vectorSearch from a pasted vector. They need
/// MongoDB Atlas, or MongoDB Community 8.2+ with mongot; without them the view says so.
enum MongoSearch {
    struct VectorPath: Sendable, Equatable { var path: String, dimensions: Int, similarity: String }
    struct Index: Sendable { var name: String, type: String, status: String, queryable: Bool, definition: String, vectors: [VectorPath] }

    struct Reading: Sendable {
        var collection = ""
        var indexes: [Index] = []
        var note = ""
    }

    static let unavailable = "Search and vector indexes need MongoDB Atlas, or MongoDB Community 8.2 or later with mongot running beside mongod. This server has neither."

    /// Whether an error is the server saying it has no search (no mongot), rather than a failed query.
    static func notEnabled(_ message: String, code: Int) -> Bool {
        code == 31082 || code == 6047401 || message.range(of: "requires additional configuration", options: .caseInsensitive) != nil ||
            message.contains("SearchNotEnabled") || message.range(of: "mongot", options: .caseInsensitive) != nil
    }

    /// One index from a $listSearchIndexes document (as relaxed JSON), with its vector fields when it's a vector index.
    static func read(_ item: [String: Any], definition: String) -> Index {
        func text(_ name: String) -> String { item[name] as? String ?? "" }
        var vectors: [VectorPath] = []
        if let latest = item["latestDefinition"] as? [String: Any], let fields = latest["fields"] as? [[String: Any]] {
            for field in fields where field["type"] as? String == "vector" {
                vectors.append(VectorPath(path: field["path"] as? String ?? "", dimensions: (field["numDimensions"] as? NSNumber)?.intValue ?? 0,
                                          similarity: field["similarity"] as? String ?? ""))
            }
        }
        let type = text("type")
        return Index(name: text("name"), type: type.isEmpty ? "search" : type, status: text("status"),
                     queryable: (item["queryable"] as? Bool) ?? false, definition: SearchHits.clipped(definition, 400), vectors: vectors)
    }

    static func json(_ value: Any) -> String {
        String(decoding: (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed, .withoutEscapingSlashes])) ?? Data("null".utf8), as: UTF8.self)
    }

    /// The pipeline for words: every indexed text field through the index's dynamic or static mapping, then the score.
    static func textPipeline(_ index: Index, _ query: String, limit: Int) -> String {
        json(["pipeline": [
            ["$search": ["index": index.name, "text": ["query": query, "path": ["wildcard": "*"]]]],
            ["$limit": limit],
            ["$addFields": ["__score": ["$meta": "searchScore"]]]
        ] + index.vectors.map { ["$unset": $0.path] }])
    }

    /// The pipeline for a vector: the nearest documents by the index's first vector path, ten candidates per result.
    static func vectorPipeline(_ index: Index, _ vector: [Double], limit: Int) throws -> String {
        guard let path = index.vectors.first else { throw SearchHits.Failure("\(index.name) has no vector field; search it with words instead.") }
        if path.dimensions > 0 && vector.count != path.dimensions {
            throw SearchHits.Failure("\(path.path) holds vectors of \(SearchHits.grouped(path.dimensions)) numbers; this one has \(SearchHits.grouped(vector.count)).")
        }
        let stage: [String: Any] = ["index": index.name, "path": path.path, "queryVector": vector, "numCandidates": min(10_000, limit * 10), "limit": limit]
        return json(["pipeline": [["$vectorSearch": stage], ["$addFields": ["__score": ["$meta": "vectorSearchScore"]]]] + index.vectors.map { ["$unset": $0.path] }])
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String) -> InsightReport {
        let building = reading.indexes.filter { !$0.queryable }.count
        let facts = ServerFacts.kept([
            ("Collection", reading.collection),
            ("Search indexes", reading.note.isEmpty ? SearchHits.grouped(reading.indexes.filter { $0.type != "vectorSearch" }.count) : ""),
            ("Vector indexes", reading.note.isEmpty ? SearchHits.grouped(reading.indexes.filter { $0.type == "vectorSearch" }.count) : ""),
            ("Not yet queryable", building > 0 ? SearchHits.grouped(building) : "")
        ])
        let indexes = SearchHits.table(["Index", "Type", "Status", "Queryable", "Vectors", "Definition"], reading.indexes.map { i in
            [i.name, i.type == "vectorSearch" ? "Vector Search" : "Atlas Search", i.status, i.queryable ? "Yes" : "No",
             i.vectors.map { "\($0.path): \($0.dimensions) dimensions, \($0.similarity)" }.joined(separator: ", "), i.definition]
        })
        let hint = !reading.note.isEmpty ? reading.note
            : reading.indexes.isEmpty ? "\(reading.collection) has no search or vector indexes."
            : "Choose an index. An Atlas Search index takes words; a Vector Search index takes a vector like [0.1, 0.2, 0.3]."
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: [
            InsightSection(title: "Search indexes", note: !reading.note.isEmpty ? reading.note : reading.indexes.isEmpty
                           ? "\(reading.collection) has no search or vector indexes." : "Search and vector indexes from $listSearchIndexes.", table: indexes)
        ])
    }
}
