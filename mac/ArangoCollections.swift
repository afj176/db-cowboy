import Foundation

/// ArangoDB collections in detail (README, ArangoDB collections): every index of every collection with its fields,
/// uniqueness, sparseness, selectivity estimate, memory and the options its type takes (TTL expiry, GeoJSON, prefix
/// fields, vector parameters and so on), each collection's figures from /_api/collection/{name}/figures, and the JSON
/// Schema rule a collection checks documents against, written out readably. Everything here only reads.
enum ArangoCollections {
    struct Index: Sendable, Equatable {
        var collection: String, name: String, type: String
        var fields: [String]
        var unique: Bool, sparse: Bool
        var selectivity: Double?
        var memory: Int?
        var options: String
    }
    struct Schema: Sendable, Equatable { var level: String, message: String, rule: String, summary: [String] }
    struct Detail: Sendable {
        var name: String, edge: Bool
        var documents: Int, documentsSize: Int, indexes: Int, indexMemory: Int
        var figures: [(figure: String, value: String)]
        var schema: Schema?
    }
    struct Reading: Sendable { var collections: [Detail] = [], indexes: [Index] = [], notes: [String] = [] }

    static func text(_ item: [String: Any]?, _ name: String) -> String { ArangoSearch.text(item, name) }

    /// A JSON number, leaving booleans out (JSONSerialization reads both as NSNumber).
    static func number(_ value: Any?) -> Double? {
        guard let value = value as? NSNumber, !isBool(value) else { return nil }
        return value.doubleValue
    }

    static func isBool(_ value: NSNumber) -> Bool { String(cString: value.objCType) == "c" }

    static func boolean(_ value: Any?) -> Bool? {
        guard let value = value as? NSNumber, isBool(value) else { return nil }
        return value.boolValue
    }

    static func whole(_ item: [String: Any]?, _ name: String) -> Int { Int(number(item?[name]) ?? 0) }

    /// "0", "4.5": a JSON scalar as written.
    static func raw(_ value: Any?) -> String {
        guard let value else { return "" }
        if let number = number(value) { return number == number.rounded() && abs(number) < 1e15 ? String(Int(number)) : "\(number)" }
        return ArangoSearch.json(value)
    }

    /// "3600" or "0.5": a number without trailing zeros.
    static func plain(_ value: Double) -> String {
        var result = String(format: "%.3f", value)
        while result.contains("."), let last = result.last, last == "0" || last == "." {
            result.removeLast()
            if last == "." { break }
        }
        return result
    }

    static func grouped(_ value: Int) -> String {
        var digits = String(abs(value))
        var index = digits.count - 3
        while index > 0 {
            digits.insert(",", at: digits.index(digits.startIndex, offsetBy: index))
            index -= 3
        }
        return (value < 0 ? "-" : "") + digits
    }

    /// The names in a list of fields: strings, objects with a name (or field), or objects holding fields of their own.
    static func names(_ list: Any?) -> [String] {
        guard let items = list as? [Any] else { return [] }
        return items.compactMap { item -> String? in
            if let name = item as? String { return name }
            guard let object = item as? [String: Any] else { return nil }
            if object["fields"] != nil { return names(object["fields"]).joined(separator: " ") }
            let name = text(object, "name")
            return name.isEmpty ? text(object, "field") : name
        }.filter { !$0.isEmpty }
    }

    /// The options an index type takes, in words: TTL expiry, GeoJSON, minimum word length, value types and prefix
    /// fields of multi-dimensional indexes, stored values, caching, estimates, an inverted index's analyzer and sort,
    /// and a vector index's metric, dimensions and lists.
    static func options(_ index: [String: Any]) -> String {
        var parts: [String] = []
        let type = text(index, "type")
        if let expire = number(index["expireAfter"]) { parts.append("expires after \(plain(expire)) s") }
        if let geo = boolean(index["geoJson"]) { parts.append(geo ? "GeoJSON" : "coordinate pairs") }
        if boolean(index["legacyPolygons"]) == true { parts.append("legacy polygons") }
        if let shortest = number(index["minLength"]) { parts.append("min length \(String(format: "%.0f", shortest))") }
        if case let types = text(index, "fieldValueTypes"), !types.isEmpty { parts.append("\(types) values") }
        if case let prefix = names(index["prefixFields"]), !prefix.isEmpty { parts.append("prefix fields " + prefix.joined(separator: ", ")) }
        if case let stored = names(index["storedValues"]), !stored.isEmpty { parts.append("stores " + stored.joined(separator: ", ")) }
        if boolean(index["cacheEnabled"]) == true { parts.append("cached") }
        if type == "persistent", boolean(index["estimates"]) == false { parts.append("no estimates") }
        if type == "persistent", boolean(index["deduplicate"]) == false { parts.append("no array deduplication") }
        if case let analyzer = text(index, "analyzer"), !analyzer.isEmpty { parts.append("analyzer " + analyzer) }
        if boolean(index["includeAllFields"]) == true { parts.append("all fields") }
        if case let sort = names((index["primarySort"] as? [String: Any])?["fields"]), !sort.isEmpty { parts.append("sorted by " + sort.joined(separator: ", ")) }
        if let parameters = index["params"] as? [String: Any] {
            if case let metric = text(parameters, "metric"), !metric.isEmpty { parts.append("metric " + metric) }
            if case let dimension = text(parameters, "dimension"), !dimension.isEmpty { parts.append(dimension + " dimensions") }
            if case let lists = text(parameters, "nLists"), !lists.isEmpty { parts.append(lists + " lists") }
            if case let factory = text(parameters, "factory"), !factory.isEmpty { parts.append("factory " + factory) }
        }
        if case let training = text(index, "trainingState"), !training.isEmpty { parts.append("training " + training) }
        return parts.joined(separator: ", ")
    }

    static func readIndex(_ collection: String, _ index: [String: Any]) -> Index {
        let figures = index["figures"] as? [String: Any]
        let memory = (number(figures?["memory"]) ?? number(figures?["indexSize"])).map { Int($0) }
        return Index(collection: collection, name: text(index, "name"), type: text(index, "type"), fields: names(index["fields"]),
                     unique: boolean(index["unique"]) ?? false, sparse: boolean(index["sparse"]) ?? false,
                     selectivity: number(index["selectivityEstimate"]), memory: memory, options: options(index))
    }

    /// A figure's path in plain words, for the ones ArangoDB documents; others keep their dotted path.
    static func figureName(_ path: String) -> String {
        switch path {
        case "indexes.count": "Indexes"
        case "indexes.size": "Index memory"
        case "documentsSize": "Documents size"
        case "cacheInUse": "Cache in use"
        case "cacheSize": "Cache size"
        case "cacheUsage": "Cache usage"
        case "engine.documents": "Documents (storage engine)"
        default: path
        }
    }

    /// Every figure ArangoDB reports for a collection, flattened to name and value. Keys go in name order, since a
    /// dictionary keeps none.
    static func flatten(_ figures: [String: Any]) -> [(figure: String, value: String)] {
        var flat: [(figure: String, value: String)] = []
        func walk(_ value: Any, _ path: String) {
            if let object = value as? [String: Any] {
                for key in object.keys.sorted() { walk(object[key]!, path.isEmpty ? key : path + "." + key) }
            } else if path == "engine.indexes", let items = value as? [[String: Any]] {
                for index in items { flat.append(("Index entries · \(text(index, "type")) \(text(index, "id"))", grouped(whole(index, "count")))) }
            } else if let amount = number(value) {
                let size = path.hasSuffix("ize") || path.hasSuffix("Usage")
                flat.append((figureName(path), size ? Figures.bytes(amount) : amount == amount.rounded() ? grouped(Int(amount)) : plain(amount)))
            } else if let flag = boolean(value) {
                flat.append((figureName(path), flag ? "Yes" : "No"))
            } else if let string = value as? String {
                flat.append((figureName(path), string))
            } else {
                flat.append((figureName(path), ArangoSearch.json(value)))
            }
        }
        walk(figures, "")
        return flat
    }

    /// A JSON Schema rule in words, one line per top-level property in name order: its type, whether it is required,
    /// and the pattern, bounds or allowed values it carries; then whether other attributes are allowed.
    static func describe(_ rule: [String: Any]?) -> [String] {
        guard let rule else { return [] }
        let required = names(rule["required"])
        func kind(_ property: [String: Any]?) -> String {
            var result = "any value"
            if let type = property?["type"] as? String { result = type }
            else if let types = property?["type"] as? [String] { result = types.joined(separator: " or ") }
            if result == "array", case let items = text(property?["items"] as? [String: Any], "type"), !items.isEmpty { result += " of " + items }
            if case let pattern = text(property, "pattern"), !pattern.isEmpty { result += " matching " + pattern }
            if number(property?["minimum"]) != nil { result += ", at least " + raw(property?["minimum"]) }
            if number(property?["maximum"]) != nil { result += ", at most " + raw(property?["maximum"]) }
            if number(property?["minLength"]) != nil { result += ", at least " + raw(property?["minLength"]) + " characters" }
            if number(property?["maxLength"]) != nil { result += ", at most " + raw(property?["maxLength"]) + " characters" }
            if let allowed = property?["enum"] as? [Any] { result += ", one of " + allowed.map(raw).joined(separator: ", ") }
            return result
        }
        let properties = rule["properties"] as? [String: Any] ?? [:]
        var lines = properties.keys.sorted().map { key in
            "\(key)\(required.contains(key) ? " (required)" : ""): \(kind(properties[key] as? [String: Any]))"
        }
        lines += required.filter { properties[$0] == nil }.sorted().map { "\($0) (required): any value" }
        if boolean(rule["additionalProperties"]) == false { lines.append("No other attributes allowed") }
        return lines
    }

    static func readSchema(_ schema: Any?) -> Schema? {
        guard let schema = schema as? [String: Any] else { return nil }
        let rule = schema["rule"]
        return Schema(level: text(schema, "level"), message: text(schema, "message"), rule: rule.map(ArangoSearch.json) ?? "",
                      summary: describe(rule as? [String: Any]))
    }

    /// A collection from its figures response (details=true), which also carries its count and schema.
    static func readDetail(_ name: String, edge: Bool, _ response: [String: Any]) -> Detail {
        let figures = response["figures"] as? [String: Any]
        let indexes = figures?["indexes"] as? [String: Any]
        return Detail(name: name, edge: edge, documents: whole(response, "count"), documentsSize: whole(figures, "documentsSize"),
                      indexes: whole(indexes, "count"), indexMemory: whole(indexes, "size"), figures: figures.map(flatten) ?? [],
                      schema: readSchema(response["schema"]))
    }

    static func percent(_ share: Double?) -> String {
        guard let share else { return "" }
        var value = String(format: "%.1f", share * 100)
        if value.hasSuffix(".0") { value.removeLast(2) }
        return value + "%"
    }

    static func report(_ reading: Reading) -> InsightReport {
        var counts: [String: Int] = [:]
        for index in reading.indexes { counts[index.type, default: 0] += 1 }
        let types = counts.sorted { $0.value != $1.value ? $0.value > $1.value : $0.key < $1.key }.map { "\($0.key) \(grouped($0.value))" }
        let schemas = reading.collections.filter { $0.schema != nil }.count
        let facts = ServerFacts.kept([
            ("Collections", grouped(reading.collections.count)),
            ("Documents", grouped(reading.collections.reduce(0) { $0 + $1.documents })),
            ("Documents size", Figures.bytes(Double(reading.collections.reduce(0) { $0 + $1.documentsSize }))),
            ("Index memory", Figures.bytes(Double(reading.collections.reduce(0) { $0 + $1.indexMemory }))),
            ("Indexes", grouped(reading.indexes.count)),
            ("Index types", types.joined(separator: ", ")),
            ("Schema rules", schemas > 0 ? "\(schemas)" : "None")
        ])
        // One bar per collection: its documents and its index memory, as shares of the largest collection.
        let largest = Double(max(1, reading.collections.map { $0.documentsSize + $0.indexMemory }.max() ?? 0))
        let ordered = reading.collections.enumerated().sorted { a, b in
            let left = a.element.documentsSize + a.element.indexMemory, right = b.element.documentsSize + b.element.indexMemory
            return left != right ? left > right : a.offset < b.offset
        }.map(\.element)
        let bars = ordered.prefix(24).map { c in
            Figures.BarRow(label: c.name, segments: [
                Figures.Segment(share: Double(c.documentsSize) / largest, role: "teal", tip: "Documents " + Figures.bytes(Double(c.documentsSize))),
                Figures.Segment(share: Double(c.indexMemory) / largest, role: "accent", tip: "Indexes " + Figures.bytes(Double(c.indexMemory)))
            ], right: Figures.bytes(Double(c.documentsSize + c.indexMemory)), key: c.name,
            tip: "\(c.name) · \(grouped(c.documents)) documents · \(grouped(c.indexes)) indexes")
        }
        var indexes = Figures.table(["Collection", "Index", "Type", "Fields", "Unique", "Sparse", "Selectivity", "Memory", "Options"])
        for i in reading.indexes {
            indexes.rows.append([i.collection, i.name, i.type, i.fields.joined(separator: ", "), i.unique ? "Yes" : "No", i.sparse ? "Yes" : "No",
                                 percent(i.selectivity), i.memory.map { Figures.bytes(Double($0)) } ?? "", i.options])
            indexes.nullColumns.append([])
        }
        var collections = Figures.table(["Collection", "Type", "Documents", "Documents size", "Indexes", "Index memory", "Schema"])
        var figures = Figures.table(["Collection", "Figure", "Value"])
        var rules = Figures.table(["Collection", "Level", "Message", "Rule in words", "Rule"])
        for c in reading.collections {
            collections.rows.append([c.name, c.edge ? "Edges" : "Documents", grouped(c.documents), Figures.bytes(Double(c.documentsSize)),
                                     grouped(c.indexes), Figures.bytes(Double(c.indexMemory)), c.schema.map { "Level " + $0.level } ?? "None"])
            collections.nullColumns.append([])
            for (figure, value) in c.figures {
                figures.rows.append([c.name, figure, value])
                figures.nullColumns.append([])
            }
            if let s = c.schema {
                rules.rows.append([c.name, s.level, s.message, s.summary.joined(separator: "; "), s.rule.count > 2000 ? String(s.rule.prefix(2000)) + "…" : s.rule])
                rules.nullColumns.append([])
            }
        }
        let caption = reading.collections.isEmpty ? "This database has no collections."
            : "Each bar is a collection: documents in teal and index memory in copper, as shares of the largest. Figures come from the storage engine and can lag recent writes."
        let notes = reading.notes.joined(separator: " ")
        return InsightReport(facts: facts, figure: bars.isEmpty ? nil : Figures.bars(Array(bars), width: 860, labelWidth: 200, rightWidth: 110), caption: caption, sections: [
            InsightSection(title: "Indexes", note: (notes.isEmpty ? "" : notes + " ") +
                           "Every index with its fields and options. Selectivity is ArangoDB's estimate of distinct values per entry; 100% means every entry is unique.",
                           table: indexes),
            InsightSection(title: "Collections", note: "Document counts, sizes and index memory per collection.", table: collections),
            InsightSection(title: "Figures", note: "Everything /_api/collection/{name}/figures reports, with details.", table: figures),
            InsightSection(title: "Schema rules", note: schemas == 0 ? "No collection here has a JSON Schema rule."
                           : "Levels: none ignores the rule, new checks inserted documents, moderate also checks changes to documents that already pass, strict checks every insert and change. ArangoDB rejects failing writes with the message shown.",
                           table: rules)
        ])
    }
}
