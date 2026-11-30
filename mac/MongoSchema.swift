import Foundation

/// The shape a MongoDB collection's documents actually have (README, MongoDB schema): every field path in a random
/// sample with how often it appears, its mix of BSON types, distinct values in the sample, and examples. Documents
/// arrive as canonical Extended JSON, which keeps every BSON type, so the analysis is the same in each edition.
enum MongoSchema {
    static let sampleSize = 1000
    private static let maxPaths = 400, maxDepth = 6, distinctCap = 1000

    struct Field: Sendable {
        var path: String
        var present = 0
        var types: [String: Int] = [:]
        var distinct = Set<String>()
        var examples: [String] = []
        var distinctCapped = false
        fileprivate var seenIn = -1
        fileprivate var typesInDocument = Set<String>()
    }

    struct Analysis: Sendable {
        var sampled = 0
        var fields: [Field] = []
        var pathsCapped = false
    }

    /// The fixed colour of each BSON type in the figure, so a type keeps its colour across collections.
    static func typeRole(_ type: String) -> String {
        switch type {
        case "string": return Figures.series(0)
        case "int", "long", "double", "decimal": return Figures.series(1)
        case "objectId": return Figures.series(2)
        case "date", "timestamp": return Figures.series(3)
        case "bool": return Figures.series(4)
        case "object": return Figures.series(5)
        case "array": return Figures.series(6)
        case "null": return "muted"
        default: return Figures.series(7)
        }
    }

    private static func isBool(_ value: Any) -> Bool {
        guard let number = value as? NSNumber else { return false }
        return String(cString: number.objCType) == "c"
    }

    /// The single $-key of an Extended JSON type wrapper ($code may carry $scope), or empty.
    private static func wrapper(_ object: [String: Any]) -> String {
        if object.count == 1, let key = object.keys.first, key.hasPrefix("$") { return key }
        if object.count == 2, object["$code"] != nil, object["$scope"] != nil { return "$code" }
        return ""
    }

    /// The BSON type of a canonical Extended JSON value.
    static func typeOf(_ value: Any) -> String {
        if value is NSNull { return "null" }
        if value is String { return "string" }
        if value is [Any] { return "array" }
        if isBool(value) { return "bool" }
        if value is NSNumber { return "double" }
        guard let object = value as? [String: Any] else { return "unknown" }
        let wrappers = ["$oid": "objectId", "$date": "date", "$numberInt": "int", "$numberLong": "long", "$numberDouble": "double",
                        "$numberDecimal": "decimal", "$binary": "binData", "$regularExpression": "regex", "$timestamp": "timestamp",
                        "$minKey": "minKey", "$maxKey": "maxKey", "$code": "javascript", "$symbol": "symbol", "$undefined": "undefined",
                        "$dbPointer": "dbPointer"]
        return wrappers[wrapper(object)] ?? "object"
    }

    private static func scalar(_ value: Any?) -> String {
        switch value {
        case let text as String: return text
        case let number as NSNumber: return isBool(number) ? (number.boolValue ? "true" : "false") : number.stringValue
        default: return ""
        }
    }

    private static func dateDisplay(_ date: Any?) -> String {
        let millis = (date as? [String: Any]).map { scalar($0["$numberLong"]) } ?? scalar(date)
        guard let ms = Int64(millis), ms > -62_135_596_800_000, ms < 253_402_300_800_000 else { return millis }
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.dateFormat = "yyyy-MM-dd HH:mm:ss'Z'"
        return formatter.string(from: Date(timeIntervalSince1970: Double(ms) / 1000))
    }

    /// A short display of a value for the examples column.
    static func display(_ value: Any, _ type: String) -> String {
        var text: String
        switch type {
        case "string": text = value as? String ?? ""
        case "int", "long", "double", "decimal": text = (value as? [String: Any]).map { scalar($0.values.first) } ?? scalar(value)
        case "objectId": text = scalar((value as? [String: Any])?["$oid"])
        case "date": text = dateDisplay((value as? [String: Any])?["$date"])
        case "bool": text = scalar(value)
        case "null": text = "null"
        case "object": text = "{…}"
        case "array": text = "[\((value as? [Any])?.count ?? 0) items]"
        default:
            let data = (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed, .sortedKeys])) ?? Data()
            text = String(decoding: data, as: UTF8.self)
        }
        return text.count > 60 ? String(text.prefix(60)) + "…" : text
    }

    static func analyze(_ documents: [String]) -> Analysis {
        var fields: [String: Field] = [:]
        var result = Analysis()
        func visit(_ path: String, _ value: Any, _ document: Int, _ depth: Int) {
            if fields[path] == nil {
                guard fields.count < maxPaths else { result.pathsCapped = true; return }
                fields[path] = Field(path: path)
            }
            let type = typeOf(value)
            var field = fields[path]!
            if field.seenIn != document { field.seenIn = document; field.present += 1; field.typesInDocument = [] }
            if field.typesInDocument.insert(type).inserted { field.types[type, default: 0] += 1 }
            if type != "object" && type != "array" {
                let shown = display(value, type)
                if field.distinct.count < distinctCap {
                    if field.distinct.insert(shown).inserted && field.examples.count < 3 { field.examples.append(shown) }
                } else if !field.distinct.contains(shown) { field.distinctCapped = true }
            }
            fields[path] = field
            guard depth < maxDepth else { return }
            if type == "object", let object = value as? [String: Any] {
                for key in object.keys.sorted() { visit(path + "." + key, object[key]!, document, depth + 1) }
            } else if type == "array", let items = value as? [Any] {
                for item in items where typeOf(item) == "object" {
                    if let object = item as? [String: Any] {
                        for key in object.keys.sorted() { visit(path + "." + key, object[key]!, document, depth + 1) }
                    }
                }
            }
        }
        for text in documents {
            guard let object = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any] else { continue }
            for key in object.keys.sorted() { visit(key, object[key]!, result.sampled, 1) }
            result.sampled += 1
        }
        let ordered = fields.values.sorted { $0.path.utf8.lexicographicallyPrecedes($1.path.utf8) }
        result.fields = ordered.filter { $0.path == "_id" } + ordered.filter { $0.path != "_id" }
        return result
    }

    static func share(_ value: Double) -> String { String(format: value > 0 && value < 0.01 ? "%.1f%%" : "%.0f%%", value * 100) }

    private static func orderedTypes(_ field: Field) -> [(String, Int)] {
        field.types.sorted { $0.value != $1.value ? $0.value > $1.value : $0.key.utf8.lexicographicallyPrecedes($1.key.utf8) }.map { ($0.key, $0.value) }
    }

    /// Types, most common first, as "string 97% · double 3%".
    static func typeMix(_ field: Field, _ sampled: Int) -> String {
        orderedTypes(field).map { "\($0.0) \(share(Double($0.1) / Double(sampled)))" }.joined(separator: " · ")
    }

    private static func quoted(_ text: String) -> String {
        let data = (try? JSONSerialization.data(withJSONObject: text, options: [.fragmentsAllowed])) ?? Data()
        return String(decoding: data, as: UTF8.self)
    }

    /// The filter a click on a field opens: its rarest type when it has several (ignoring null when two other types
    /// compete), else that it exists.
    static func filterFor(_ field: Field) -> String {
        if field.types.count > 1 {
            let skipNull = field.types.keys.filter { $0 != "null" }.count > 1
            let rare = field.types.filter { !(skipNull && $0.key == "null") }
                .sorted { $0.value != $1.value ? $0.value < $1.value : $0.key.utf8.lexicographicallyPrecedes($1.key.utf8) }.first!.key
            return "{ \(quoted(field.path)): { \"$type\": \(quoted(rare)) } }"
        }
        return "{ \(quoted(field.path)): { \"$exists\": true } }"
    }

    static func report(collection: String, analysis: Analysis, estimated: Int64) -> InsightReport {
        let n = max(1, analysis.sampled)
        let mixed = analysis.fields.filter { $0.types.keys.filter { $0 != "null" }.count > 1 }
        var mixedNames = mixed.prefix(4).map(\.path).joined(separator: ", ")
        if mixed.isEmpty { mixedNames = "None" } else if mixed.count > 4 { mixedNames += " and \(mixed.count - 4) more" }
        let facts = ServerFacts.kept([
            ("Collection", collection),
            ("Documents sampled", estimated > Int64(analysis.sampled) ? "\(analysis.sampled) of about \(estimated)" : "\(analysis.sampled)"),
            ("Field paths", "\(analysis.fields.count)" + (analysis.pathsCapped ? " (stopped at the limit)" : "")),
            ("In every document", "\(analysis.fields.filter { $0.present == analysis.sampled }.count)"),
            ("Mixed types", mixedNames),
            ("Sampled with", "$sample, read only")
        ])
        let rows = analysis.fields.prefix(80).map { field -> Figures.BarRow in
            let depth = field.path.filter { $0 == "." }.count
            let name = field.path.split(separator: ".", omittingEmptySubsequences: false).last.map(String.init) ?? field.path
            let present = Double(field.present) / Double(n)
            return Figures.BarRow(
                label: String(repeating: " ", count: 2 * depth) + name,
                segments: orderedTypes(field).map { type, count in
                    Figures.Segment(share: Double(count) / Double(n), role: typeRole(type),
                                    tip: "\(field.path): \(type) in \(share(Double(count) / Double(n))) of sampled documents")
                },
                right: share(present) + (field.types.count > 1 ? " · \(field.types.count) types" : ""),
                key: field.path, tip: "\(field.path) · in \(share(present)) · \(typeMix(field, n))")
        }
        var bars = Figures.bars(Array(rows), width: 860, labelWidth: 220, rightWidth: 120)
        for index in bars.marks.indices { bars.marks[index].y += 24 }
        // A legend of the types present, above the bars, in the order of their colours.
        let legend = Set(analysis.fields.flatMap { $0.types.keys }).sorted { $0.utf8.lexicographicallyPrecedes($1.utf8) }
            .enumerated().sorted { typeRole($0.element) != typeRole($1.element) ? typeRole($0.element).utf8.lexicographicallyPrecedes(typeRole($1.element).utf8) : $0.offset < $1.offset }
            .map(\.element)
        var x = 0.0
        for type in legend {
            bars.marks.append(FigureMark(kind: "Rect", x: x, y: 5, w: 10, h: 10, role: typeRole(type), tip: type))
            bars.marks.append(FigureMark(kind: "Text", x: x + 14, y: 2, w: 0, h: 0, role: "muted", text: type, size: 11))
            x += 14 + Double(type.count) * 6.5 + 14
        }
        bars.height += 24
        let caption = analysis.sampled == 0 ? "The collection is empty, so there is nothing to sample."
            : "Bar length is the share of sampled documents that have the field; colours are BSON types. Click a field to filter on it" +
              (mixed.isEmpty ? "." : " (fields with mixed types filter on their rarest type).") +
              (analysis.fields.count > 80 ? " The first 80 of \(analysis.fields.count) paths are drawn; the table lists all." : "")
        var table = Figures.table(["Field", "Present", "Types", "Distinct in sample", "Examples"])
        for field in analysis.fields {
            table.rows.append([field.path, share(Double(field.present) / Double(n)), typeMix(field, n),
                               field.distinct.isEmpty ? "" : "\(field.distinct.count)" + (field.distinctCapped ? "+" : ""),
                               field.examples.joined(separator: ", ")])
            table.nullColumns.append([])
        }
        var mixedTable = Figures.table(["Field", "Types", "Present"])
        for field in mixed {
            mixedTable.rows.append([field.path, typeMix(field, n), share(Double(field.present) / Double(n))])
            mixedTable.nullColumns.append([])
        }
        return InsightReport(facts: facts, figure: bars, caption: caption, sections: [
            InsightSection(title: "Fields", note: "Distinct counts and examples come from the sample, not the whole collection.", table: table),
            InsightSection(title: "Mixed types", note: mixed.isEmpty ? "Every field has one type in the sample (null aside)."
                           : "Fields whose values have more than one type, besides null.", table: mixedTable)
        ])
    }
}
