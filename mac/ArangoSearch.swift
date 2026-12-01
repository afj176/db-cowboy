import Foundation

/// Search in ArangoDB (README, ArangoDB search): ArangoSearch and search-alias views with the fields and analyzers they
/// index, the database's analyzers with a box to see how one splits text (TOKENS), and vector indexes searched with
/// APPROX_NEAR_COSINE, APPROX_NEAR_L2 or APPROX_NEAR_INNER_PRODUCT. Every query is AQL that only reads, checked by the
/// same server-side parse as the AQL editor.
enum ArangoSearch {
    struct Field: Sendable, Equatable { var collection: String, path: String, analyzer: String }
    struct View: Sendable { var name: String, type: String, fields: [Field], collections: [String] }
    struct Analyzer: Sendable { var name: String, type: String, properties: String, features: String }
    struct VectorIndex: Sendable, Equatable { var collection: String, name: String, field: String, metric: String, dimensions: Int }

    struct Reading: Sendable {
        var views: [View] = []
        var analyzers: [Analyzer] = []
        var vectors: [VectorIndex] = []
        var vectorNote = ""
    }

    static func targetName(_ view: View) -> String { "View · \(view.name)" }
    static func targetName(_ index: VectorIndex) -> String { "Vectors · \(index.collection).\(index.field)" }
    static func targetName(_ analyzer: Analyzer) -> String { "Analyzer · \(analyzer.name)" }

    static let vectorFlag = "Vector indexes need ArangoDB 3.12.4 or later started with --vector-index; this database has none."

    /// Compact JSON with sorted keys, so what's shown doesn't depend on dictionary order.
    static func json(_ value: Any) -> String {
        String(decoding: (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed, .sortedKeys, .withoutEscapingSlashes])) ?? Data(), as: UTF8.self)
    }

    static func text(_ item: [String: Any]?, _ name: String) -> String {
        switch item?[name] {
        case let value as String: value
        case nil, is NSNull: ""
        case let value?: json(value)
        }
    }

    private static func firstAnalyzer(_ holder: [String: Any]?, _ fallback: String) -> String {
        guard let list = holder?["analyzers"] as? [String], !list.isEmpty else { return fallback }
        return list.first { $0 != "identity" } ?? list[0]
    }

    /// The fields an ArangoSearch view's link indexes, each with the analyzer it uses: the field's own analyzers, else the
    /// link's, else identity. Nested fields are written as dotted paths; fields are in name order.
    static func linkFields(_ collection: String, _ link: [String: Any]) -> [Field] {
        var fields: [Field] = []
        func walk(_ holder: [String: Any], _ prefix: String, _ inherited: String) {
            let analyzer = firstAnalyzer(holder, inherited)
            guard let children = holder["fields"] as? [String: Any] else { return }
            for name in children.keys.sorted() {
                let child = children[name] as? [String: Any] ?? [:]
                let path = prefix.isEmpty ? name : prefix + "." + name
                let own = firstAnalyzer(child, analyzer)
                if let nested = child["fields"] as? [String: Any], !nested.isEmpty { walk(child, path, own) }
                else { fields.append(Field(collection: collection, path: path, analyzer: own)) }
            }
        }
        walk(link, "", "identity")
        return fields
    }

    /// The fields of an inverted index (behind a search-alias view), each with its analyzer.
    static func invertedFields(_ collection: String, _ index: [String: Any]) -> [Field] {
        let fallback = text(index, "analyzer").isEmpty ? "identity" : text(index, "analyzer")
        return (index["fields"] as? [Any] ?? []).map { field in
            if let name = field as? String { return Field(collection: collection, path: name, analyzer: fallback) }
            let object = field as? [String: Any]
            let own = text(object, "analyzer")
            return Field(collection: collection, path: text(object, "name"), analyzer: own.isEmpty ? fallback : own)
        }
    }

    static func readAnalyzer(_ item: [String: Any]) -> Analyzer {
        Analyzer(name: text(item, "name"), type: text(item, "type"), properties: text(item, "properties"),
                 features: (item["features"] as? [String] ?? []).joined(separator: ", "))
    }

    static func readVector(_ collection: String, _ index: [String: Any]) -> VectorIndex? {
        guard text(index, "type") == "vector" else { return nil }
        let parameters = index["params"] as? [String: Any]
        return VectorIndex(collection: collection, name: text(index, "name"), field: (index["fields"] as? [String])?.first ?? "",
                           metric: text(parameters, "metric"), dimensions: (parameters?["dimension"] as? NSNumber)?.intValue ?? 0)
    }

    /// An attribute path as AQL: each part in backticks, refused when a part holds a backtick.
    static func access(_ variable: String, _ path: String) throws -> String {
        let parts = path.split(separator: ".", omittingEmptySubsequences: false).map(String.init)
        guard !parts.contains(where: { $0.isEmpty || $0.contains("`") || $0.contains("\0") }) else {
            throw SearchHits.Failure("DB Cowboy can't search the field \(path).")
        }
        return variable + parts.map { ".`\($0)`" }.joined()
    }

    /// A view search: every indexed field matched against the words through its analyzer, best BM25 score first. An
    /// ArangoSearch view names the analyzer with ANALYZER(); a search-alias view takes it from its inverted indexes.
    static func textQuery(_ view: View, words: String, limit: Int) throws -> (query: String, parameters: String) {
        var fields: [Field] = []
        for field in view.fields where !fields.contains(where: { $0.path == field.path && $0.analyzer == field.analyzer }) && fields.count < 20 { fields.append(field) }
        guard !fields.isEmpty else { throw SearchHits.Failure("\(view.name) indexes no fields DB Cowboy can name; search it from the AQL editor.") }
        var analyzers: [String] = []
        for field in fields where !analyzers.contains(field.analyzer) { analyzers.append(field.analyzer) }
        let conditions = try fields.map { field -> String in
            let a = "@a\(analyzers.firstIndex(of: field.analyzer)!)"
            let path = try access("d", field.path)
            return view.type == "arangosearch" ? "ANALYZER(\(path) IN TOKENS(@words, \(a)), \(a))" : "\(path) IN TOKENS(@words, \(a))"
        }
        let query = "FOR d IN @@view SEARCH \(conditions.joined(separator: " OR ")) LET __score = BM25(d) SORT __score DESC LIMIT @limit RETURN MERGE(d, { __score })"
        var parameters: [String: Any] = ["@view": view.name, "words": words, "limit": limit]
        for (i, analyzer) in analyzers.enumerated() { parameters["a\(i)"] = analyzer }
        return (query, json(parameters))
    }

    /// The AQL function and order for a vector index's metric; cosine and inner product rank highest first.
    static func metric(_ metric: String) -> (function: String, lowerIsCloser: Bool, measure: String) {
        switch metric {
        case "l2": ("APPROX_NEAR_L2", true, "L2 distance")
        case "innerProduct": ("APPROX_NEAR_INNER_PRODUCT", false, "inner product")
        default: ("APPROX_NEAR_COSINE", false, "cosine similarity")
        }
    }

    /// The nearest documents by a vector index, the vector field left out of what comes back.
    static func vectorQuery(_ index: VectorIndex, vector: [Double], limit: Int) throws -> (query: String, parameters: String) {
        if index.dimensions > 0 && vector.count != index.dimensions {
            throw SearchHits.Failure("\(index.field) holds vectors of \(SearchHits.grouped(index.dimensions)) numbers; this one has \(SearchHits.grouped(vector.count)).")
        }
        let (function, lower, _) = metric(index.metric)
        let query = "FOR d IN @@collection LET __score = \(function)(\(try access("d", index.field)), @vector) SORT __score \(lower ? "ASC" : "DESC") LIMIT @limit " +
            "RETURN MERGE(UNSET(d, @hidden), { __score })"
        let hidden = String(index.field.split(separator: ".", omittingEmptySubsequences: false).first ?? "")
        return (query, json(["@collection": index.collection, "vector": vector, "limit": limit, "hidden": hidden] as [String: Any]))
    }

    /// A hit from a returned document: its _id, its __score, and its other top-level attributes in name order.
    static func hit(_ json: String) -> SearchHits.Hit {
        let document = (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any] ?? [:]
        let id = text(document, "_id")
        let fields = document.keys.filter { !["_id", "_key", "_rev", "__score"].contains($0) }.sorted().prefix(6)
            .map { (name: $0, value: SearchHits.clipped(text(document, $0))) }
        return SearchHits.Hit(label: id, score: (document["__score"] as? NSNumber)?.doubleValue ?? 0, fields: fields, key: id)
    }

    static func report(_ reading: Reading, search: SearchHits.Search?, note: String, tried: Analyzer? = nil, tokens: [String]? = nil) -> InsightReport {
        let custom = reading.analyzers.filter { $0.name.contains("::") }.count
        let facts = ServerFacts.kept([
            ("Views", SearchHits.grouped(reading.views.count)),
            ("Analyzers", SearchHits.grouped(reading.analyzers.count) + (custom > 0 ? " (\(SearchHits.grouped(custom)) defined in this database)" : "")),
            ("Vector indexes", !reading.vectorNote.isEmpty && reading.vectors.isEmpty ? "" : SearchHits.grouped(reading.vectors.count))
        ])
        let views = SearchHits.table(["View", "Type", "Collections", "Fields and analyzers"], reading.views.map { v in
            [v.name, v.type == "arangosearch" ? "ArangoSearch" : "search-alias", v.collections.joined(separator: ", "),
             v.fields.map { "\($0.collection).\($0.path) (\($0.analyzer))" }.joined(separator: ", ")]
        })
        let ordered = reading.analyzers.sorted { a, b in
            let ownA = a.name.contains("::"), ownB = b.name.contains("::")
            return ownA != ownB ? ownA : a.name < b.name
        }
        let analyzers = SearchHits.table(["Analyzer", "Type", "Features", "Properties"], ordered.map {
            [$0.name, $0.type, $0.features, SearchHits.clipped($0.properties, 200)]
        })
        let vectors = SearchHits.table(["Collection", "Index", "Field", "Metric", "Dimensions"], reading.vectors.map {
            [$0.collection, $0.name, $0.field, $0.metric, SearchHits.grouped($0.dimensions)]
        })
        var sections: [InsightSection] = []
        if let tried, let tokens {
            sections.append(InsightSection(title: "Tokens", note: "How \(tried.name) (\(tried.type)) splits the text, from TOKENS(). A search matches documents whose indexed tokens include these.",
                                           table: SearchHits.table(["#", "Token"], tokens.enumerated().map { [String($0 + 1), $1] })))
        }
        sections.append(InsightSection(title: "Views", note: reading.views.isEmpty ? "This database has no ArangoSearch or search-alias views." : "Views with the collections and fields they index.", table: views))
        sections.append(InsightSection(title: "Vector indexes", note: reading.vectors.isEmpty ? (reading.vectorNote.isEmpty ? "This database has no vector indexes." : reading.vectorNote)
                                       : "Vector indexes with their metric and dimension.", table: vectors))
        sections.append(InsightSection(title: "Analyzers", note: "Analyzers available here; those named database::name are this database's own.", table: analyzers))
        let hint: String
        if let tried, let tokens { hint = "\(SearchHits.grouped(tokens.count)) tokens from \(tried.name)." }
        else if reading.views.isEmpty && reading.vectors.isEmpty { hint = "This database has no search views or vector indexes. Choose an analyzer to see how it splits text." }
        else { hint = "Choose a view and enter words, a vector index and a vector like [0.1, 0.2, 0.3], or an analyzer and some text to see its tokens." }
        return SearchHits.report(facts: facts, search: search, note: search == nil ? hint : note, sections: sections)
    }
}
