import Foundation

/// Search and vectors in Redis (README, Redis search): Search indexes with their fields, queried with FT.SEARCH, KNN
/// over an index's VECTOR field, and Redis 8 vector sets queried with VSIM. All three only read.
enum RedisSearch {
    struct VectorField: Sendable, Equatable { var name: String, dataType: String, dimensions: Int, metric: String, algorithm: String }
    struct Index: Sendable { var name: String, on: String, prefixes: String, documents: Int64, fields: String, vectors: [VectorField] }
    struct VectorSet: Sendable { var key: String, size: Int64, dimensions: Int64, quantization: String, raw: Data }

    struct Reading: Sendable {
        var server = ""
        var indexes: [Index] = []
        var indexNote = ""
        var sets: [VectorSet] = []
        var setNote = ""
        var sampled = 0
    }

    static func targetName(_ index: Index) -> String { "Index · " + index.name }
    static func targetName(_ set: VectorSet) -> String { "Vector set · " + set.key }

    /// A field of FT.INFO's attributes list. Flags such as SORTABLE stand alone, so this looks a name up and takes the
    /// value after it rather than reading the list in pairs.
    static func attribute(_ parts: [String], _ name: String) -> String {
        guard parts.count > 1 else { return "" }
        for i in 0..<(parts.count - 1) where parts[i].lowercased() == name.lowercased() { return parts[i + 1] }
        return ""
    }

    /// The fields of an index from FT.INFO's attributes, and its VECTOR fields with their settings.
    static func readAttributes(_ attributes: [[String]]) -> (fields: String, vectors: [VectorField]) {
        var fields: [String] = []
        var vectors: [VectorField] = []
        for parts in attributes {
            let name = attribute(parts, "attribute"), type = attribute(parts, "type")
            fields.append("\(name) \(type)".trimmingCharacters(in: .whitespaces))
            if type.uppercased() == "VECTOR" {
                vectors.append(VectorField(name: name, dataType: attribute(parts, "data_type").uppercased(), dimensions: Int(attribute(parts, "dim")) ?? 0,
                                           metric: attribute(parts, "distance_metric").uppercased(), algorithm: attribute(parts, "algorithm").uppercased()))
            }
        }
        return (fields.joined(separator: ", "), vectors)
    }

    /// How Redis reports a KNN distance for each metric; all three are lower-is-closer.
    static func measure(_ metric: String) -> String {
        switch metric {
        case "COSINE": "cosine distance"
        case "IP": "inner product distance"
        default: "L2 distance"
        }
    }

    /// A vector as the bytes a VECTOR field of this data type stores.
    static func blob(_ field: VectorField, _ values: [Double]) throws -> Data {
        if field.dimensions > 0 && values.count != field.dimensions {
            throw SearchHits.Failure("\(field.name) holds vectors of \(SearchHits.grouped(field.dimensions)) numbers; this one has \(SearchHits.grouped(values.count)).")
        }
        switch field.dataType {
        case "FLOAT32", "": return Data(SearchHits.float32(values))
        case "FLOAT64":
            var bytes = Data()
            for value in values { withUnsafeBytes(of: value.bitPattern.littleEndian) { bytes.append(contentsOf: $0) } }
            return bytes
        default: throw SearchHits.Failure("\(field.name) stores \(field.dataType) vectors; DB Cowboy searches FLOAT32 and FLOAT64 fields.")
        }
    }

    /// The KNN query FT.SEARCH takes for a VECTOR field: the k nearest by the field's metric, as __distance.
    static func knn(_ field: VectorField, limit: Int) throws -> String {
        guard !field.name.isEmpty, field.name.allSatisfy({ $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "_") }) else {
            throw SearchHits.Failure("DB Cowboy searches vector fields named with letters, digits and underscores; \(field.name) isn't.")
        }
        return "*=>[KNN \(limit) @\(field.name) $vector AS __distance]"
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String) -> InsightReport {
        let vectorIndexes = reading.indexes.filter { !$0.vectors.isEmpty }.count
        let facts = ServerFacts.kept([
            ("Server", reading.server),
            ("Search indexes", reading.indexNote.isEmpty ? SearchHits.grouped(reading.indexes.count) : ""),
            ("With vector fields", vectorIndexes > 0 ? SearchHits.grouped(vectorIndexes) : ""),
            ("Vector sets in the sample", reading.setNote.isEmpty ? "\(SearchHits.grouped(reading.sets.count)) of \(SearchHits.grouped(reading.sampled)) keys" : "")
        ])
        let indexes = SearchHits.table(["Index", "On", "Prefixes", "Documents", "Fields", "Vectors"], reading.indexes.map { i in
            [i.name, i.on, i.prefixes, SearchHits.grouped(Int(i.documents)), i.fields,
             i.vectors.map { "\($0.name): \($0.dimensions) × \($0.dataType), \($0.metric), \($0.algorithm)" }.joined(separator: ", ")]
        })
        let sets = SearchHits.table(["Key", "Elements", "Dimensions", "Quantization"], reading.sets.map {
            [$0.key, SearchHits.grouped(Int($0.size)), SearchHits.grouped(Int($0.dimensions)), $0.quantization]
        })
        let hint = reading.indexes.isEmpty && reading.sets.isEmpty
            ? "This server has no Search indexes and the sample found no vector sets."
            : "Choose an index or vector set. A Search index takes a query such as cold @kind:{fresh}, or a vector like [0.1, 0.2, 0.3] for its nearest neighbours; a vector set takes a vector or the name of one of its elements."
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: [
            InsightSection(title: "Search indexes", note: !reading.indexNote.isEmpty ? reading.indexNote : reading.indexes.isEmpty
                           ? "This server has no Search indexes." : "Search indexes from FT._LIST and FT.INFO. Indexes cover database 0.", table: indexes),
            InsightSection(title: "Vector sets", note: !reading.setNote.isEmpty ? reading.setNote : reading.sets.isEmpty
                           ? "No vector sets among the \(SearchHits.grouped(reading.sampled)) keys sampled." : "Vector sets in the sampled keys, from VCARD, VDIM and VINFO.", table: sets)
        ])
    }
}
