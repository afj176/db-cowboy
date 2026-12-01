import CMongo
import Foundation

struct MongoWorkspace: Sendable {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ detail: String) { errorDescription = detail }
    }

    struct Document: Identifiable, Sendable {
        let id: Int
        let title: String
        let json: String
    }

    struct Source: Identifiable, Sendable {
        let name: String
        let isView: Bool
        var id: String { name }
    }

    struct Field: Identifiable, Sendable {
        let id: Int
        let name: String
        let type: String
        let value: String
        let children: [Field]?
    }

    struct Preview: Sendable {
        var documents: [Document] = []
        var limited = false
    }

    struct StagePreview: Sendable {
        let number: Int
        let output: Bool
    }

    enum Mode: String, CaseIterable, Identifiable, Sendable {
        case find = "Documents"
        case aggregate = "Aggregation"
        case indexes = "Indexes"
        case validation = "Validation"
        var id: Self { self }
        var showsQuery: Bool { self == .find || self == .aggregate }
    }

    enum DocumentOrder: Int32, CaseIterable, Identifiable, Sendable {
        case server = 0, ascending = 1, descending = -1
        var id: Self { self }
        var title: String {
            switch self {
            case .server: return "Server order"
            case .ascending: return "_id ascending"
            case .descending: return "_id descending"
            }
        }
    }

    private static let driver: Void = { mongoc_init() }()
    private static let blocked: Set<String> = [
        "$out", "$merge", "$where", "$function", "$accumulator", "$eval", "$mapReduce"
    ]
    private static let readStages: Set<String> = [
        "$match", "$project", "$set", "$addFields", "$unset", "$sort", "$skip", "$limit", "$group",
        "$count", "$unwind", "$replaceRoot", "$replaceWith", "$sample", "$facet", "$lookup",
        "$unionWith", "$graphLookup", "$bucket", "$bucketAuto", "$sortByCount", "$setWindowFields",
        "$densify", "$fill", "$redact"
    ]
    private static let typeNames: [bson_type_t.RawValue: String] = [
        BSON_TYPE_DOUBLE.rawValue: "Double", BSON_TYPE_UTF8.rawValue: "String",
        BSON_TYPE_DOCUMENT.rawValue: "Document", BSON_TYPE_ARRAY.rawValue: "Array",
        BSON_TYPE_BINARY.rawValue: "Binary", BSON_TYPE_OID.rawValue: "ObjectId",
        BSON_TYPE_BOOL.rawValue: "Boolean", BSON_TYPE_DATE_TIME.rawValue: "Date",
        BSON_TYPE_NULL.rawValue: "Null", BSON_TYPE_REGEX.rawValue: "Regular expression",
        BSON_TYPE_INT32.rawValue: "Int32", BSON_TYPE_INT64.rawValue: "Int64",
        BSON_TYPE_DECIMAL128.rawValue: "Decimal128", BSON_TYPE_TIMESTAMP.rawValue: "Timestamp"
    ]

    let database: String
    let address: String

    init(address: String, database: String) throws {
        self.address = address
        let uri = try Self.parseURI(address)
        defer { mongoc_uri_destroy(uri) }
        let name = database.isEmpty ? mongoc_uri_get_database(uri).map(String.init(cString:)) ?? "" : database
        guard !name.isEmpty else { throw Failure("Choose a database or include one in the URI.") }
        guard name.utf8.count < 64, name.rangeOfCharacter(from: CharacterSet(charactersIn: "/\\.\" $\0")) == nil
        else { throw Failure("Enter a valid MongoDB database name.") }
        self.database = name
    }

    static func parseURI(_ address: String) throws -> OpaquePointer {
        _ = driver
        guard !address.contains("\0"), address.hasPrefix("mongodb://") || address.hasPrefix("mongodb+srv://")
        else { throw Failure("Enter a mongodb:// or mongodb+srv:// connection URI.") }
        guard let uri = mongoc_uri_new_with_error(address, nil) else {
            throw Failure("Check the MongoDB URI and connection options.")
        }
        for option in ["connectTimeoutMS", "serverSelectionTimeoutMS", "socketTimeoutMS"] {
            mongoc_uri_set_option_as_int32(uri, option, 10_000)
        }
        mongoc_uri_set_option_as_bool(uri, "retryWrites", false)
        return uri
    }

    func withClient<T>(_ run: (OpaquePointer) throws -> T) throws -> T {
        try Task.checkCancellation()
        let uri = try Self.parseURI(address)
        defer { mongoc_uri_destroy(uri) }
        guard let client = mongoc_client_new_from_uri(uri) else {
            throw Failure("Could not initialize the MongoDB client.")
        }
        defer { mongoc_client_destroy(client) }
        mongoc_client_set_appname(client, "DB Cowboy")
        return try run(client)
    }

    /// Runs an admin command; returns its reply, or nil with the server's error code when it was refused.
    static func admin(_ client: OpaquePointer, _ json: String) -> (reply: [String: Any]?, code: Int, message: String) {
        var error: UnsafeMutablePointer<CChar>?
        guard let text = cowboy_admin_command(client, json, &error) else {
            let detail = error.map { String(cString: $0) } ?? ""
            bson_free(error)
            let parts = detail.split(separator: ":", maxSplits: 1)
            return (nil, Int(parts.first ?? "") ?? 0, parts.count == 2 ? String(parts[1]) : detail)
        }
        defer { bson_free(text) }
        let reply = (try? JSONSerialization.jsonObject(with: Data(String(cString: text).utf8))) as? [String: Any]
        return (reply, 0, "")
    }

    /// Version, role and replica set from hello and buildInfo; uptime, connections and operation counts from
    /// serverStatus when the account may read it; and this account's running operations from $currentOp.
    func serverStatus() throws -> ServerOverview {
        try withClient { client in
            func text(_ object: Any?, _ path: String...) -> String {
                var value = object
                for part in path { value = (value as? [String: Any])?[part] }
                switch value {
                case let string as String: return string
                case let number as NSNumber: return number.stringValue
                case let wrapped as [String: Any]:
                    return (wrapped["$numberLong"] as? String) ?? (wrapped["$date"] as? String) ?? ""
                default: return ""
                }
            }
            guard let hello = Self.admin(client, #"{"hello": 1}"#).reply else {
                throw Failure("MongoDB did not answer. Check the endpoint, TLS, and credentials.")
            }
            let build = Self.admin(client, #"{"buildInfo": 1}"#).reply
            let status = Self.admin(client, #"{"serverStatus": 1}"#)
            let primary = (hello["isWritablePrimary"] as? Bool) ?? (hello["ismaster"] as? Bool) ?? false
            let role = primary ? (hello["setName"] == nil ? "Standalone" : "Primary") : (hello["secondary"] as? Bool == true ? "Secondary" : "Other member")
            let counters = ["query", "insert", "update", "delete", "getmore", "command"]
            let facts = ServerFacts.kept([
                ("Version", text(build, "version")), ("Role", role), ("Replica set", text(hello, "setName")),
                ("Up for", status.reply.map { ServerFacts.uptime(Double(text($0, "uptime"))) } ?? ""),
                ("Connections", status.reply.map { "\(text($0, "connections", "current")) open · \(text($0, "connections", "available")) available" } ?? ""),
                ("Operations since start", status.reply.map { reply in counters.map { "\($0) \(text(reply, "opcounters", $0))" }.joined(separator: " · ") } ?? ""),
                ("Memory in use", status.reply.map { "\(text($0, "mem", "resident")) MB" } ?? ""),
                ("Server status", status.reply == nil ? "Uptime, connections and counters need the clusterMonitor role." : "")
            ])
            var activity = QueryResult(columns: ["Operation", "Type", "Namespace", "Seconds", "Client", "Description"])
            let current = Self.admin(client, #"{"aggregate": 1, "pipeline": [{"$currentOp": {"allUsers": false, "idleConnections": false}}, {"$limit": 100}], "cursor": {}}"#)
            let note: String
            if let reply = current.reply {
                let batch = ((reply["cursor"] as? [String: Any])?["firstBatch"] as? [[String: Any]]) ?? []
                for op in batch {
                    var description = text(op, "desc")
                    if let command = op["command"], let data = try? JSONSerialization.data(withJSONObject: command, options: [.sortedKeys]) {
                        let json = String(decoding: data, as: UTF8.self)
                        description = json.count > 300 ? String(json.prefix(300)) + "…" : json
                    }
                    activity.rows.append([text(op, "opid"), text(op, "op"), text(op, "ns"), text(op, "secs_running"), text(op, "client"), description])
                }
                note = "Operations this account is running now. Other users' operations need the inprog privilege."
            } else {
                note = "Running operations are unavailable: \(current.message)"
            }
            return ServerOverview(facts: facts, activity: activity, note: note)
        }
    }

    func collections() throws -> [Source] {
        try withClient { client in
            guard let cursor = cowboy_mongo_collections(client, database) else {
                throw Failure("MongoDB could not open the catalog cursor.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            var object: UnsafeRawPointer?
            var visible: [Source] = []
            while cowboy_mongo_next(cursor, &object), let object {
                try Task.checkCancellation()
                var isView = false
                if let name = cowboy_mongo_source(object, &isView) {
                    visible.append(Source(name: String(cString: name), isView: isView))
                }
            }
            guard cowboy_mongo_error_code(cursor) == 0 else {
                throw Failure("MongoDB could not list collections and views. Check the endpoint, TLS, and credentials.")
            }
            return visible.sorted { $0.name < $1.name }
        }
    }

    func read(collection: String, query: String, mode: Mode, preview: StagePreview? = nil,
              order: DocumentOrder = .server, offset: Int32 = 0) throws -> Preview {
        guard !collection.isEmpty, !collection.contains("\0") else { throw Failure("Select a valid collection.") }
        guard offset >= 0, offset == 0 || (mode == .find && order != .server) else {
            throw Failure("Paging requires documents sorted by _id.")
        }
        if mode == .validation { return try validation(collection: collection) }
        let input = mode == .indexes ? nil : try Self.prepare(query, mode: mode, preview: preview)
        defer { if let input { cowboy_bson_destroy(input) } }
        return try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else {
                throw Failure("MongoDB could not open the collection.")
            }
            defer { mongoc_collection_destroy(handle) }
            let opened: OpaquePointer?
            if let input { opened = cowboy_mongo_read(handle, input, mode == .aggregate, order.rawValue, offset) }
            else { opened = cowboy_mongo_indexes(handle) }
            guard let cursor = opened else {
                throw Failure("MongoDB could not open a cursor.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            var result = Preview()
            var document: UnsafeRawPointer?
            var bytes = 0
            while cowboy_mongo_next(cursor, &document), let document {
                try Task.checkCancellation()
                bytes += Int(cowboy_bson_size(document))
                if result.documents.count >= (mode == .indexes ? 64 : 50) || (!result.documents.isEmpty && bytes > 12 * 1024 * 1024) {
                    result.limited = true
                    break
                }
                guard let json = Self.consume(cowboy_bson_json(document)) else {
                    throw Failure("MongoDB returned a document that could not be displayed.")
                }
                let index = result.documents.count
                let title = Self.title(document, indexDefinition: mode == .indexes) ?? "\(mode == .indexes ? "Index" : "Document") \(Int64(offset) + Int64(index) + 1)"
                result.documents.append(Document(id: index, title: title, json: json))
            }
            let code = cowboy_mongo_error_code(cursor)
            guard code == 0 else { throw Failure("MongoDB declined the query (code \(code)).") }
            return result
        }
    }

    /// A random sample of a collection's documents as canonical Extended JSON, for the schema map, and the estimated
    /// document count. $sample reads only; a view is sampled through its own pipeline.
    func sample(collection: String, size: Int) throws -> (documents: [String], estimated: Int64) {
        guard !collection.isEmpty, !collection.contains("\0") else { throw Failure("Select a valid collection.") }
        return try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else {
                throw Failure("MongoDB could not open the collection.")
            }
            defer { mongoc_collection_destroy(handle) }
            let estimated = cowboy_mongo_estimated(handle)
            guard let cursor = cowboy_mongo_sample(handle, Int32(size)) else { throw Failure("MongoDB could not open a cursor.") }
            defer { mongoc_cursor_destroy(cursor) }
            var documents: [String] = []
            var document: UnsafeRawPointer?
            var bytes = 0
            while bytes <= 64 * 1024 * 1024, cowboy_mongo_next(cursor, &document), let document {
                try Task.checkCancellation()
                guard let json = Self.consume(cowboy_bson_json(document)) else {
                    throw Failure("MongoDB returned a document that could not be displayed.")
                }
                bytes += json.utf8.count
                documents.append(json)
            }
            let code = cowboy_mongo_error_code(cursor)
            guard code == 0 else { throw Failure("MongoDB declined the sample (code \(code)).") }
            return (documents, max(estimated, Int64(documents.count)))
        }
    }

    /// Runs a pipeline DB Cowboy built for the Search view and hands each document to `each`; returns the server's
    /// error code and message when it refused.
    private func searchPipeline(_ collection: String, _ json: String, batch: Int32, maxMilliseconds: Int32,
                                _ each: (UnsafeRawPointer) throws -> Void) throws -> (code: Int, message: String)? {
        try withClient { client in
            guard let handle = mongoc_client_get_collection(client, database, collection) else { throw Failure("MongoDB could not open the collection.") }
            defer { mongoc_collection_destroy(handle) }
            guard let cursor = cowboy_mongo_pipeline(handle, json, maxMilliseconds, batch) else { throw Failure("MongoDB could not open a cursor.") }
            defer { mongoc_cursor_destroy(cursor) }
            var document: UnsafeRawPointer?
            while cowboy_mongo_next(cursor, &document), let document {
                try Task.checkCancellation()
                try each(document)
            }
            guard let detail = Self.consume(cowboy_mongo_error_text(cursor)) else { return nil }
            let parts = detail.split(separator: ":", maxSplits: 1)
            return (Int(parts.first ?? "") ?? 0, parts.count == 2 ? String(parts[1]) : detail)
        }
    }

    func requireCollection(_ collection: String, _ message: String) throws {
        guard !collection.isEmpty, !collection.contains("\0"), try collections().contains(where: { $0.name == collection && !$0.isView }) else {
            throw Failure(message)
        }
    }

    private static func relaxedValue(_ iter: UnsafeMutableRawPointer) -> String {
        if cowboy_bson_type(iter) == BSON_TYPE_UTF8 { return cowboy_bson_utf8(iter).map(String.init(cString:)) ?? "" }
        guard let wrapped = consume(cowboy_bson_relaxed_value(iter)), let colon = wrapped.firstIndex(of: ":"),
              let end = wrapped.lastIndex(of: "}") else { return "" }
        return wrapped[wrapped.index(after: colon)..<end].trimmingCharacters(in: .whitespaces)
    }

    /// A collection's Atlas Search and Vector Search indexes (README, MongoDB search). A server without search (no
    /// mongot) answers with an error, which becomes the note.
    func searchIndexes(collection: String) throws -> MongoSearch.Reading {
        try requireCollection(collection, "Select a collection to see its search indexes.")
        var reading = MongoSearch.Reading(collection: collection)
        let failure = try searchPipeline(collection, MongoSearch.json(["pipeline": [["$listSearchIndexes": [String: Any]()]]]), batch: 100, maxMilliseconds: 10_000) { document in
            guard reading.indexes.count < 100, let text = Self.consume(cowboy_bson_relaxed_json(document)),
                  let item = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any] else { return }
            var definition = "{}"
            if let iter = cowboy_bson_iterator(document) {
                defer { bson_free(iter) }
                while cowboy_bson_next(iter) {
                    if String(cString: cowboy_bson_key(iter)) == "latestDefinition" { definition = Self.relaxedValue(iter); break }
                }
            }
            reading.indexes.append(MongoSearch.read(item, definition: definition))
        }
        if let failure {
            guard MongoSearch.notEnabled(failure.message, code: failure.code) else { throw Failure("MongoDB declined the search index list: \(failure.message)") }
            reading.indexes = []
            reading.note = MongoSearch.unavailable
        }
        reading.indexes.sort { $0.name < $1.name }
        return reading
    }

    /// $search with words, or $vectorSearch with a vector in brackets, on one search index, best first, with each hit's
    /// score from $meta (README, MongoDB search). Only reads.
    func search(collection: String, index: MongoSearch.Index, text: String, limit: Int) throws -> SearchHits.Search {
        try requireCollection(collection, "Select a collection to search.")
        let query = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { throw Failure("Enter words to search for, or a vector like [0.1, 0.2].") }
        let limit = min(max(limit, 1), 100)
        let vector = query.hasPrefix("[")
        guard vector == (index.type == "vectorSearch") else {
            throw Failure(vector ? "\(index.name) is an Atlas Search index; search it with words." : "\(index.name) is a Vector Search index; search it with a vector like [0.1, 0.2].")
        }
        let pipeline = vector ? try MongoSearch.vectorPipeline(index, try SearchHits.parseVector(query), limit: limit) : MongoSearch.textPipeline(index, query, limit: limit)
        let started = ContinuousClock.now
        var hits: [SearchHits.Hit] = []
        let failure = try searchPipeline(collection, pipeline, batch: Int32(limit), maxMilliseconds: 15_000) { document in
            guard let iter = cowboy_bson_iterator(document) else { return }
            defer { bson_free(iter) }
            var label = "(no _id)", score = 0.0
            var fields: [(name: String, value: String)] = []
            while cowboy_bson_next(iter) {
                switch String(cString: cowboy_bson_key(iter)) {
                case "_id": label = Self.relaxedValue(iter)
                case "__score": score = cowboy_bson_as_double(iter)
                case let name where fields.count < 6: fields.append((name, SearchHits.clipped(Self.relaxedValue(iter))))
                default: break
                }
            }
            hits.append(SearchHits.Hit(label: label.count > 60 ? String(label.prefix(60)) + "…" : label, score: score, fields: fields, key: label))
        }
        if let failure {
            if MongoSearch.notEnabled(failure.message, code: failure.code) { throw Failure(MongoSearch.unavailable) }
            throw Failure("MongoDB couldn't run that search: \(failure.message)")
        }
        let elapsed = started.duration(to: .now)
        return SearchHits.Search(kind: vector ? "Vector" : "Text", target: "\(collection) (\(index.name))", query: query,
                                 measure: vector ? "vectorSearchScore" : "searchScore", lowerIsCloser: false, hits: hits,
                                 milliseconds: Double(elapsed.components.seconds) * 1000 + Double(elapsed.components.attoseconds) / 1e15)
    }

    /// The Search sheet's read: the collection's indexes, and a search of the chosen one when there's text.
    func search(collection: String, target: String, text: String) throws -> SearchRead {
        let reading = try searchIndexes(collection: collection)
        let names = reading.indexes.map(\.name)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        if let chosen, let index = reading.indexes.first(where: { $0.name == chosen }), !text.isEmpty {
            found = try search(collection: collection, index: index, text: text, limit: SearchHits.defaultLimit)
        }
        return SearchRead(targets: names, target: chosen ?? "", report: MongoSearch.report(reading, search: found, note: ""))
    }

    private func validation(collection: String) throws -> Preview {
        try withClient { client in
            var code: UInt32 = 0
            let settings = cowboy_mongo_validation(client, database, collection, &code)
            defer { if let settings { cowboy_bson_destroy(settings) } }
            try Task.checkCancellation()
            guard code == 0 else { throw Failure("MongoDB declined the validation metadata request (code \(code)).") }
            guard let settings else { throw Failure("The collection is no longer available. Refresh the collection list.") }
            if cowboy_bson_empty(settings) { return Preview() }
            guard let json = Self.consume(cowboy_bson_json(settings)) else {
                throw Failure("MongoDB returned validation settings that could not be displayed.")
            }
            return Preview(documents: [Document(id: 0, title: "Collection validation", json: json)])
        }
    }

    private static func parse(_ text: String) throws -> UnsafeMutableRawPointer {
        guard let document = cowboy_bson_parse(text, text.utf8.count) else {
            throw Failure("Enter valid MongoDB Extended JSON.")
        }
        return document
    }

    private static func validate(_ iter: UnsafeMutableRawPointer, depth: Int = 0) throws {
        guard depth < 100 else { throw Failure("The query is nested too deeply.") }
        while cowboy_bson_next(iter) {
            let key = String(cString: cowboy_bson_key(iter))
            let type = cowboy_bson_type(iter)
            guard !blocked.contains(key), type != BSON_TYPE_CODE, type != BSON_TYPE_CODEWSCOPE else {
                throw Failure("This workspace blocks write stages and server-side JavaScript.")
            }
            if let children = cowboy_bson_children(iter) {
                defer { bson_free(children) }
                try validate(children, depth: depth + 1)
            }
        }
    }

    private static func prepare(_ query: String, mode: Mode, preview: StagePreview? = nil) throws -> UnsafeMutableRawPointer {
        let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
        let text = trimmed.isEmpty ? (mode == .find ? "{}" : "[]") : trimmed
        let json = try? JSONSerialization.jsonObject(with: Data(text.utf8))
        if mode == .find {
            guard json is [String: Any] else { throw Failure("A find filter must be a JSON object.") }
            let document = try parse(text)
            do {
                if let iter = cowboy_bson_iterator(document) {
                    defer { bson_free(iter) }
                    try validate(iter)
                }
                return document
            } catch {
                cowboy_bson_destroy(document)
                throw error
            }
        }

        guard json is [Any] else { throw Failure("An aggregation pipeline must be a JSON array.") }
        let document = try parse("{\"pipeline\":\(text)}")
        defer { cowboy_bson_destroy(document) }
        guard let root = cowboy_bson_iterator(document) else { throw Failure("Enter a valid pipeline.") }
        defer { bson_free(root) }
        guard cowboy_bson_next(root), let stages = cowboy_bson_children(root) else {
            throw Failure("Enter a valid pipeline.")
        }
        defer { bson_free(stages) }
        var count = 0
        while cowboy_bson_next(stages) {
            try checkStage(stages)
            count += 1
        }
        if let preview {
            guard preview.number >= 1, preview.number <= count else {
                throw Failure("Choose a stage number in the current pipeline.")
            }
            count = preview.output ? preview.number : preview.number - 1
        }
        guard let bounded = cowboy_bson_preview_pipeline(document, count) else {
            throw Failure("The aggregation pipeline exceeds MongoDB’s BSON size limit.")
        }
        return bounded
    }

    private static func checkStage(_ stage: UnsafeMutableRawPointer) throws {
        let invalid = Failure("Use one supported read-only stage per entry. Write stages are disabled.")
        guard cowboy_bson_type(stage) == BSON_TYPE_DOCUMENT, let fields = cowboy_bson_children(stage)
        else { throw invalid }
        defer { bson_free(fields) }
        guard cowboy_bson_next(fields), readStages.contains(String(cString: cowboy_bson_key(fields))),
              !cowboy_bson_next(fields)
        else { throw invalid }
        guard let validation = cowboy_bson_children(stage) else { throw invalid }
        defer { bson_free(validation) }
        try validate(validation)
    }

    static func consume(_ buffer: UnsafeMutablePointer<CChar>?) -> String? {
        guard let buffer else { return nil }
        defer { bson_free(buffer) }
        return String(cString: buffer)
    }

    private static func value(_ iter: UnsafeMutableRawPointer, limit: Int) -> String {
        guard let wrapped = consume(cowboy_bson_value(iter)), let colon = wrapped.firstIndex(of: ":"),
              let end = wrapped.lastIndex(of: "}") else { return "" }
        let json = wrapped[wrapped.index(after: colon)..<end].trimmingCharacters(in: .whitespaces)
        let prefix = json.prefix(limit)
        return prefix.endIndex == json.endIndex ? json : String(prefix) + "…"
    }

    private static func title(_ document: UnsafeRawPointer, indexDefinition: Bool) -> String? {
        guard let iter = cowboy_bson_iterator(document) else { return nil }
        defer { bson_free(iter) }
        while cowboy_bson_next(iter) {
            if String(cString: cowboy_bson_key(iter)) == (indexDefinition ? "name" : "_id") {
                let type = cowboy_bson_type(iter)
                if indexDefinition { return type == BSON_TYPE_UTF8 ? cowboy_bson_utf8(iter).map(String.init(cString:)) : nil }
                return type == BSON_TYPE_DOCUMENT || type == BSON_TYPE_ARRAY ? nil : value(iter, limit: 100)
            }
        }
        return nil
    }

    static func inspect(_ document: Document) throws -> [Field] {
        let bson = try parse(document.json)
        defer { cowboy_bson_destroy(bson) }
        guard let iter = cowboy_bson_iterator(bson) else { return [] }
        defer { bson_free(iter) }
        var remaining = 2000
        return fields(iter, depth: 0, array: false, remaining: &remaining)
    }

    static func check() throws {
        let invalid: [(Mode, String)] = [
            (.find, "[]"), (.find, #"{ "$where": "true" }"#),
            (.find, #"{"x":{"$code":"return true"}}"#),
            (.aggregate, "{}"), (.aggregate, #"[{"$out":"unauthorized"}]"#),
            (.aggregate, #"[{"$facet":{"child":[{"$merge":"unauthorized"}]}}]"#),
            (.aggregate, #"[{"$match":{},"$match":{"ignored":true}}]"#)
        ]
        for (mode, input) in invalid {
            let parsed = try? prepare(input, mode: mode)
            if let parsed {
                cowboy_bson_destroy(parsed)
                throw Failure("MongoDB accepted an invalid or unsafe fixture query.")
            }
        }
        for (mode, input) in [(Mode.find, "{}"), (.aggregate, #"[{"$match":{}},{"$sort":{"b":1,"a":-1}}]"#)] {
            let parsed = try prepare(input, mode: mode)
            cowboy_bson_destroy(parsed)
        }
        for (text, stage) in [(#"[{"$match":{}},{"$out":"target"}]"#, StagePreview(number: 1, output: true)),
                              (#"[{"$match":{}}]"#, StagePreview(number: 2, output: false))] {
            if let parsed = try? prepare(text, mode: .aggregate, preview: stage) {
                cowboy_bson_destroy(parsed)
                throw Failure("MongoDB accepted an invalid preview range or unsafe suffix.")
            }
        }
        guard let uri = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_MONGO_URI"] else { return }
        let session = try MongoWorkspace(address: uri, database: "")
        let collections = try session.collections()
        guard collections.contains(where: { $0.name == "shipments" && !$0.isView }),
              collections.contains(where: { $0.name == "shipment_summary" && $0.isView }) else {
            throw Failure("MongoDB discovery did not distinguish collections and views.")
        }
        let scoped = uri.replacingOccurrences(of: "cowboy_reader:cowboy-mongo-fixture@", with: "cowboy_view_only:cowboy-view-fixture@")
        let viewReader = try MongoWorkspace(address: scoped, database: "")
        let visible = try viewReader.collections()
        let summarized = try viewReader.read(collection: "shipment_summary", query: "{}", mode: .find)
        guard visible.count == 1, visible.first?.isView == true, visible.first?.name == "shipment_summary",
              summarized.documents.count == 1, summarized.documents.first?.json.contains("received") == true else {
            throw Failure("The find-only fixture role could not discover or browse its MongoDB view.")
        }
        let indexes = try session.read(collection: "shipments", query: "", mode: .indexes)
        guard !indexes.limited, indexes.documents.count == 2,
              let compound = indexes.documents.first(where: { $0.title == "shipment_state_reference" }) else {
            throw Failure("MongoDB did not return the fixture indexes.")
        }
        let definition = try inspect(compound)
        let keys = definition.first(where: { $0.name == "key" })?.children
        guard keys?.map(\.name) == ["state", "reference"], keys?.last?.value.contains("-1") == true,
              definition.contains(where: { $0.name == "hidden" && $0.value == "true" }),
              definition.contains(where: { $0.name == "partialFilterExpression" && $0.children?.first?.name == "reference" }) else {
            throw Failure("MongoDB did not preserve index key order, direction, or options.")
        }
        let validation = try session.read(collection: "shipments", query: "", mode: .validation)
        let unconfigured = try session.read(collection: "archive", query: "", mode: .validation)
        guard !validation.limited, validation.documents.count == 1, let rules = validation.documents.first,
              unconfigured.documents.isEmpty else {
            throw Failure("MongoDB did not distinguish configured validation from unrelated settings.")
        }
        let settings = try inspect(rules)
        guard settings.count == 3, settings.first(where: { $0.name == "validator" })?.children?.first?.name == "$jsonSchema",
              settings.first(where: { $0.name == "validationLevel" })?.value == #""moderate""#,
              settings.first(where: { $0.name == "validationAction" })?.value == #""warn""# else {
            throw Failure("MongoDB did not preserve schema rules and enforcement settings.")
        }
        let eligible = #"{"eligible":true}"#
        let ascending = try session.read(collection: "archive", query: eligible, mode: .find, order: .ascending)
        let descending = try session.read(collection: "archive", query: eligible, mode: .find, order: .descending)
        guard ascending.limited, ascending.documents.count == 50, ascending.documents.first?.title == #""001""#,
              ascending.documents.last?.title == #""050""#, descending.limited, descending.documents.count == 50,
              descending.documents.first?.title == #""051""#, descending.documents.last?.title == #""002""# else {
            throw Failure("MongoDB should filter and sort on the server before taking the document preview.")
        }
        let ascendingTail = try session.read(collection: "archive", query: eligible, mode: .find, order: .ascending, offset: Int32(ascending.documents.count))
        let descendingTail = try session.read(collection: "archive", query: eligible, mode: .find, order: .descending, offset: Int32(descending.documents.count))
        guard !ascendingTail.limited, ascendingTail.documents.map(\.title) == [#""051""#],
              !descendingTail.limited, descendingTail.documents.map(\.title) == [#""001""#] else {
            throw Failure("Sorted MongoDB pages lost the last matching document.")
        }
        var byteOffset: Int32 = 0
        for expected in 1...3 {
            let page = try session.read(collection: "archive", query: #"{"preview_bytes":true}"#, mode: .find, order: .ascending, offset: byteOffset)
            guard page.documents.map(\.title) == ["\"byte-\(expected)\""], page.limited == (expected < 3) else {
                throw Failure("MongoDB paging must advance by the number of documents displayed when the byte budget is reached.")
            }
            byteOffset += Int32(page.documents.count)
        }
        let preview = try session.read(collection: "shipments", query: "{}", mode: .find)
        guard preview.documents.count == 50, preview.limited else {
            throw Failure("MongoDB discovery or preview bounds failed.")
        }
        let filter = #"{"_id":{"$oid":"64f000000000000000000001"}}"#
        let matching = try session.read(collection: "shipments", query: filter, mode: .find)
        guard matching.documents.count == 1, let document = matching.documents.first else {
            throw Failure("MongoDB did not find the typed ObjectId fixture.")
        }
        let typed = try inspect(document)
        guard typed.contains(where: { $0.name == "_id" && $0.type == "ObjectId" }),
              typed.contains(where: { $0.name == "cost" && $0.type == "Decimal128" }),
              typed.contains(where: { $0.name == "received" && $0.type == "Date" }),
              typed.first(where: { $0.name == "details" })?.children?.first?.children?.last?.type == "Null"
        else { throw Failure("MongoDB BSON type inspection failed.") }
        let aggregate = try session.read(collection: "shipments", query: #"[{"$match":{"state":"received"}}]"#, mode: .aggregate)
        guard aggregate.documents.count == 1 else { throw Failure("MongoDB aggregation failed.") }
        let pipeline = #"[{"$match":{"state":"received"}},{"$project":{"details":0}}]"#
        let initial = try session.read(collection: "shipments", query: pipeline, mode: .aggregate, preview: .init(number: 1, output: false))
        let input = try session.read(collection: "shipments", query: pipeline, mode: .aggregate, preview: .init(number: 2, output: false))
        let output = try session.read(collection: "shipments", query: pipeline, mode: .aggregate, preview: .init(number: 2, output: true))
        guard initial.limited, initial.documents.count == 50, input.documents.count == 1, output.documents.count == 1,
              input.documents[0].json.contains("\"details\""), !output.documents[0].json.contains("\"details\"") else {
            throw Failure("MongoDB stage previews returned the wrong input, output, or window size.")
        }
        // Schema map: a $sample of the whole shipments collection keeps every BSON type and nested path.
        let sampled = try session.sample(collection: "shipments", size: 1000)
        let shape = MongoSchema.analyze(sampled.documents)
        func path(_ name: String) -> MongoSchema.Field? { shape.fields.first { $0.path == name } }
        func only(_ name: String, _ type: String) -> Bool { path(name).map { Array($0.types.keys) == [type] } ?? false }
        guard sampled.documents.count == 52, sampled.estimated == 52, shape.sampled == 52, shape.fields.first?.path == "_id",
              path("_id")?.present == 52, only("_id", "objectId"), path("state")?.present == 52,
              path("state")?.distinct == ["pending", "received"], only("cost", "decimal"), only("received", "date"),
              path("received")?.examples == ["2025-01-15 00:00:00Z"], only("details", "object"), only("details.notes", "array"),
              path("reference")?.present == 51, path("reference").map(MongoSchema.filterFor) == #"{ "reference": { "$exists": true } }"# else {
            throw Failure("The MongoDB schema sample was wrong: " + shape.fields.map { "\($0.path):\($0.present):\(MongoSchema.typeMix($0, shape.sampled))" }.joined(separator: " / "))
        }
        let schemaReport = MongoSchema.report(collection: "shipments", analysis: shape, estimated: sampled.estimated)
        guard schemaReport.figure?.marks.contains(where: { $0.key == "details.notes" }) == true,
              schemaReport.sections.first?.table.rows.count == shape.fields.count, schemaReport.sections.last?.table.rows.isEmpty == true else {
            throw Failure("The MongoDB schema report was incomplete.")
        }
        // Mixed types: the rarest type is what a click filters on; arrays of documents contribute their fields.
        let mixed = MongoSchema.analyze([#"{"price":"12.50","tags":[{"name":"a"},{"name":{"$numberInt":"1"}}]}"#,
                                         #"{"price":{"$numberDouble":"3.5"}}"#, #"{"price":{"$numberDouble":"4.0"}}"#, #"{"price":null}"#])
        guard let price = mixed.fields.first(where: { $0.path == "price" }), price.present == 4,
              price.types == ["double": 2, "string": 1, "null": 1], MongoSchema.filterFor(price) == #"{ "price": { "$type": "string" } }"#,
              mixed.fields.first(where: { $0.path == "tags.name" })?.types.count == 2,
              MongoSchema.report(collection: "mixed", analysis: mixed, estimated: 4).sections.last?.table.rows.count == 2 else {
            throw Failure("MongoDB mixed-type analysis failed.")
        }
        // Search: the fixture server has no mongot, so the view says what search needs instead of failing.
        let noSearch = try session.searchIndexes(collection: "shipments")
        guard noSearch.note == MongoSearch.unavailable, noSearch.indexes.isEmpty,
              MongoSearch.report(noSearch, search: nil, note: "").caption.contains("mongot") else {
            throw Failure("A MongoDB server without search was reported wrongly: \(noSearch.note)")
        }
        if (try? session.searchIndexes(collection: "shipment_summary")) != nil { throw Failure("A view listed search indexes.") }
        // Extras (README, MongoDB views): time series, validation form, GridFS, index health and change streams, on the
        // cowboy_extras fixture database, after the pure checks in MongoExtrasChecks.
        try MongoExtrasChecks.pure()
        try MongoExtrasChecks.live(session, uri: uri)
        // With a search-capable server (MongoDB Atlas local: mongod and mongot), the fixture's cargo collection is searched for real.
        if let searchUri = ProcessInfo.processInfo.environment["DBCOWBOY_MONGO_SEARCH_URI"], !searchUri.isEmpty {
            let searching = try MongoWorkspace(address: searchUri, database: "cowboy_search")
            let reading = try searching.searchIndexes(collection: "cargo")
            guard reading.note.isEmpty, reading.indexes.count == 2, reading.indexes.allSatisfy({ $0.queryable && $0.status == "READY" }),
                  reading.indexes[0].name == "cargo_text", reading.indexes[0].type == "search", reading.indexes[0].vectors.isEmpty,
                  reading.indexes[1].name == "cargo_vectors", reading.indexes[1].type == "vectorSearch",
                  reading.indexes[1].vectors == [MongoSearch.VectorPath(path: "embedding", dimensions: 3, similarity: "cosine")] else {
                throw Failure("MongoDB search indexes were read wrongly: \(reading.indexes.map { "\($0.name):\($0.type):\($0.status)" }) \(reading.note)")
            }
            let words = try searching.search(collection: "cargo", index: reading.indexes[0], text: "cold", limit: 10)
            let near = try searching.search(collection: "cargo", index: reading.indexes[1], text: "[0, 1, 0]", limit: 3)
            let nearReport = MongoSearch.report(reading, search: near, note: "")
            guard words.kind == "Text", words.measure == "searchScore", words.hits.count == 2,
                  words.hits.allSatisfy({ $0.score > 0 && ($0.label == "north" || $0.label == "northeast") }),
                  near.kind == "Vector", !near.lowerIsCloser, near.hits.map(\.label) == ["east", "northeast", "north"],
                  near.hits.allSatisfy({ !$0.fields.contains { $0.name == "embedding" } && $0.fields.contains { $0.name == "title" } }),
                  near.hits[0].score > near.hits[2].score,
                  nearReport.sections[0].table.rows.count == 3, nearReport.sections[1].table.rows.count == 2 else {
                throw Failure("MongoDB search was wrong: \(near.hits.map { "\($0.label)=\($0.score)" }) / \(words.hits.map(\.label))")
            }
            for (index, text) in [(reading.indexes[1], "[1, 0]"), (reading.indexes[1], "cold"), (reading.indexes[0], "[1, 0, 0]")] {
                if (try? searching.search(collection: "cargo", index: index, text: text, limit: 3)) != nil {
                    throw Failure("MongoDB accepted a mismatched search: \(index.name) \(text)")
                }
            }
            print("MongoDB Atlas Search and Vector Search checks passed.")
        }
    }

    private static func fields(_ iter: UnsafeMutableRawPointer, depth: Int, array: Bool, remaining: inout Int) -> [Field] {
        var fields: [Field] = []
        while cowboy_bson_next(iter) {
            guard remaining > 0, depth < 12 else {
                fields.append(Field(id: fields.count, name: "Preview limited", type: "",
                                    value: "Copy Extended JSON for the full document.", children: nil))
                break
            }
            remaining -= 1
            let type = cowboy_bson_type(iter)
            let key = String(cString: cowboy_bson_key(iter))
            var children: [Field]?
            if let nested = cowboy_bson_children(iter) {
                defer { bson_free(nested) }
                children = Self.fields(nested, depth: depth + 1, array: type == BSON_TYPE_ARRAY, remaining: &remaining)
            }
            fields.append(Field(id: fields.count, name: array ? "[\(key)]" : key,
                                type: typeNames[type.rawValue] ?? "BSON value",
                                value: children == nil ? value(iter, limit: 220) : "", children: children))
        }
        return fields
    }
}
