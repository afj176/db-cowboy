import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

struct ArangoWorkspace: Sendable {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
    }

    struct Collection: Identifiable, Sendable {
        let name: String
        let edge: Bool
        var id: String { name }
    }

    struct Edge: Codable, Identifiable, Sendable {
        let collection: String
        let from: [String]
        let to: [String]
        var id: String { collection }
    }

    struct Graph: Identifiable, Sendable {
        let name: String
        let edges: [Edge]
        let orphanCollections: [String]
        var id: String { name }
    }

    struct Document: Identifiable, Sendable {
        let id: Int
        let title: String
        let json: String
        var from: EdgeEndpoint?
        var to: EdgeEndpoint?
    }

    struct EdgeEndpoint: Sendable {
        let collection: String
        let identifier: String

        init?(_ identifier: String?) {
            guard let identifier, identifier.utf8.count <= 1024, !identifier.utf8.contains(0) else { return nil }
            let parts = identifier.split(separator: "/", omittingEmptySubsequences: false)
            guard parts.count == 2, !parts[0].isEmpty, !parts[1].isEmpty else { return nil }
            self.collection = String(parts[0])
            self.identifier = identifier
        }

        var filterValue: String {
            let encoder = JSONEncoder()
            encoder.outputFormatting = .withoutEscapingSlashes
            return String(decoding: (try? encoder.encode(identifier)) ?? Data(), as: UTF8.self)
        }
    }

    struct Page: Sendable {
        var documents: [Document] = []
        var more = false
    }

    private final class DenyRedirects: NSObject, URLSessionTaskDelegate, @unchecked Sendable {
        func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                        newRequest request: URLRequest, completionHandler: @escaping @Sendable (URLRequest?) -> Void) {
            completionHandler(nil)
        }
    }

    private static let session: URLSession = {
        let settings = URLSessionConfiguration.ephemeral
        settings.timeoutIntervalForRequest = 14
        settings.timeoutIntervalForResource = 15
        settings.urlCache = nil
        settings.httpCookieStorage = nil
        settings.urlCredentialStorage = nil
        return URLSession(configuration: settings, delegate: DenyRedirects(), delegateQueue: nil)
    }()

    private static let pageSize = 50
    private static let responseLimit = 16 * 1024 * 1024
    private let root: URL
    private let credentials: String
    let identity: String

    init(address: String) throws {
        guard var uri = URLComponents(string: address), let scheme = uri.scheme?.lowercased(), let host = uri.host,
              !host.isEmpty, scheme == "https" || scheme == "http", uri.query == nil, uri.fragment == nil,
              let port = UInt16(exactly: uri.port ?? (scheme == "https" ? 443 : 80)), port > 0
        else { throw Failure("Enter a valid ArangoDB HTTP or HTTPS connection URI.") }
        let octets = host.split(separator: ".")
        let loopback = host.lowercased() == "localhost" || host == "::1" || host == "[::1]" ||
            (octets.count == 4 && octets.first == "127" && octets.allSatisfy { UInt8($0) != nil && !$0.hasPrefix("+") })
        if scheme == "http", !loopback { throw Failure("Use HTTPS for a remote ArangoDB server. HTTP is available on loopback.") }
        let name = String(uri.path.dropFirst())
        guard let user = uri.user, !user.isEmpty, !user.contains(":"), !user.contains("\0"), uri.path.hasPrefix("/"),
              !name.isEmpty, !name.contains("/"), !name.contains("\0"), name != ".", name != ".."
        else { throw Failure("Include a username and one database name in the ArangoDB URI.") }
        let authorization = Data("\(user):\(uri.password ?? "")".utf8).base64EncodedString()
        credentials = "Basic \(authorization)"
        identity = "\(host)\(uri.port.map { ":\($0)" } ?? "")/\(name)"
        uri.user = nil
        uri.password = nil
        uri.path = "/_db/\(name)/"
        guard let url = uri.url else { throw Failure("The ArangoDB endpoint is invalid.") }
        root = url
    }

    private func request(_ path: String, method: String = "GET", json: [String: Any]? = nil,
                         allowEmpty: Bool = false) async throws -> [String: Any] {
        guard let address = URL(string: path, relativeTo: root)?.absoluteURL else { throw Failure("The ArangoDB request is invalid.") }
        var request = URLRequest(url: address)
        request.httpMethod = method
        request.setValue(credentials, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        if let json {
            request.httpBody = try JSONSerialization.data(withJSONObject: json)
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        }
        do {
            let body: Data
            #if canImport(FoundationNetworking)
            let (data, response) = try await Self.session.data(for: request)
            try Self.verifySize(response)
            guard data.count <= Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
            body = data
            try Self.verify(response, body: body)
            #else
            let (bytes, response) = try await Self.session.bytes(for: request)
            try Self.verifySize(response)
            var data = Data()
            for try await byte in bytes {
                guard data.count < Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
                data.append(byte)
            }
            body = data
            try Self.verify(response, body: body)
            #endif
            if allowEmpty && body.isEmpty { return [:] }
            guard let response = try JSONSerialization.jsonObject(with: body) as? [String: Any]
            else { throw Failure("ArangoDB returned an unexpected object.") }
            return response
        } catch let failure as Failure { throw failure }
        catch {
            try Task.checkCancellation()
            throw Failure("Could not complete the ArangoDB read. Check the endpoint and TLS settings.")
        }
    }

    private static func verifySize(_ response: URLResponse) throws {
        guard let http = response as? HTTPURLResponse else { throw Failure("ArangoDB returned an unexpected response.") }
        if http.statusCode == 401 || http.statusCode == 403 {
            throw Failure("ArangoDB denied access. Check the account and database permissions.")
        }
        if http.expectedContentLength > Self.responseLimit {
            throw Failure("The ArangoDB response exceeded the preview limit.")
        }
    }

    private static func verify(_ response: URLResponse, body: Data) throws {
        guard let http = response as? HTTPURLResponse else { throw Failure("ArangoDB returned an unexpected response.") }
        guard !(200...299).contains(http.statusCode) else { return }
        if let message = queryError(status: http.statusCode, body: body) { throw Failure(message) }
        throw Failure("ArangoDB declined the request (HTTP \(http.statusCode)).")
    }

    /// The server's own message for a query error (AQL syntax, a missing collection or bind parameter).
    static func queryError(status: Int, body: Data) -> String? {
        guard status == 400 || status == 404, body.count <= 64 * 1024,
              let object = try? JSONSerialization.jsonObject(with: body) as? [String: Any],
              let number = object["errorNum"] as? Int, let message = object["errorMessage"] as? String, !message.isEmpty,
              number == 1203 || (1500..<1600).contains(number) else { return nil }
        return "ArangoDB: \(message)"
    }

    func collections() async throws -> [Collection] {
        let response = try await request("_api/collection?excludeSystem=true")
        guard let items = response["result"] as? [[String: Any]] else { throw Failure("ArangoDB returned an unexpected list.") }
        return items.compactMap { item in
            guard let name = item["name"] as? String, let type = item["type"] as? Int, type == 2 || type == 3 else { return nil }
            return Collection(name: name, edge: type == 3)
        }.sorted { $0.name < $1.name }
    }

    func graphs() async throws -> [Graph] {
        let response = try await request("_api/gharial")
        guard let graphs = response["graphs"] as? [[String: Any]] else { throw Failure("ArangoDB returned an unexpected graph list.") }
        return try graphs.map { item in
            guard let name = item["_key"] as? String, let edges = item["edgeDefinitions"] else {
                throw Failure("ArangoDB returned incomplete graph metadata.")
            }
            let data = try JSONSerialization.data(withJSONObject: edges)
            return Graph(name: name, edges: try JSONDecoder().decode([Edge].self, from: data),
                         orphanCollections: item["orphanCollections"] as? [String] ?? [])
        }.sorted { $0.name < $1.name }
    }

    func browse(_ collection: Collection, page: Int, field: String, value: String) async throws -> Page {
        guard (0...(Int.max / Self.pageSize)).contains(page), field.utf8.count <= 256, !field.contains("\0"),
              value.utf8.count <= 128 * 1024, !field.isEmpty || value.isEmpty
        else { throw Failure("Enter a field name and a JSON value for the filter.") }
        var parameters: [String: Any] = ["@collection": collection.name, "offset": page * Self.pageSize, "limit": Self.pageSize + 1]
        var clause = ""
        if !field.isEmpty {
            guard let decoded = try? JSONSerialization.jsonObject(with: Data(value.utf8), options: .fragmentsAllowed) else {
                throw Failure("Enter a valid JSON filter value.")
            }
            parameters["field"] = field
            parameters["value"] = decoded
            clause = " FILTER HAS(doc,@field) AND doc[@field] == @value"
        }
        let response = try await request("_api/cursor", method: "POST", json: [
            "query": "FOR doc IN @@collection\(clause) SORT doc._key LIMIT @offset,@limit RETURN doc",
            "bindVars": parameters, "batchSize": Self.pageSize + 1, "ttl": 10, "memoryLimit": 32 * 1024 * 1024,
            "options": ["maxRuntime": 8]
        ])
        let more = response["hasMore"] as? Bool ?? false
        if more, let cursor = response["id"] as? String,
           !cursor.isEmpty, cursor.utf8.allSatisfy({ (48...57).contains($0) }) {
            _ = try? await request("_api/cursor/\(cursor)", method: "DELETE", allowEmpty: true)
        }
        guard let documents = response["result"] as? [[String: Any]] else { throw Failure("ArangoDB returned an unexpected document set.") }
        let preview = try documents.prefix(Self.pageSize).enumerated().map { index, document in
            var title = document["_key"] as? String ?? "Document \(index + 1)"
            let from = collection.edge ? EdgeEndpoint(document["_from"] as? String) : nil
            let to = collection.edge ? EdgeEndpoint(document["_to"] as? String) : nil
            if let from, let to {
                title += " · \(from.identifier) → \(to.identifier)"
            }
            let data = try JSONSerialization.data(withJSONObject: document, options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes])
            return Document(id: index, title: title, json: String(decoding: data, as: UTF8.self), from: from, to: to)
        }
        return Page(documents: preview, more: more || documents.count > preview.count)
    }

    // MARK: Server status

    /// The server's version, license and mode, and the AQL queries running now and recently slow.
    func serverStatus() async throws -> ServerOverview {
        let version = try await request("_api/version?details=true")
        let details = version["details"] as? [String: Any] ?? [:]
        func text(_ object: [String: Any], _ key: String) -> String {
            switch object[key] {
            case let value as String: return value
            case let value as NSNumber: return value.stringValue
            default: return ""
            }
        }
        let license = text(version, "license")
        let facts = ServerFacts.kept([
            ("Version", text(version, "version")),
            ("License", license == "enterprise" ? "Enterprise" : license == "community" ? "Community" : license),
            ("Deployment", text(details, "mode")), ("Role", text(details, "role")),
            ("Storage engine", text(details, "engine")),
            ("Database", identity.split(separator: "/").last.map(String.init) ?? "")
        ])
        var activity = QueryResult(columns: ["Query", "State", "Seconds", "User", "Started", "AQL"])
        var notes = ["AQL queries running now and recent slow queries in this database."]
        for (path, label) in [("_api/query/current", "running"), ("_api/query/slow", "slow")] {
            do {
                guard let address = URL(string: path, relativeTo: root)?.absoluteURL else { continue }
                var request = URLRequest(url: address)
                request.setValue(credentials, forHTTPHeaderField: "Authorization")
                request.setValue("application/json", forHTTPHeaderField: "Accept")
                let (data, response) = try await Self.session.data(for: request)
                try Self.verify(response, body: data)
                let list = try JSONSerialization.jsonObject(with: data) as? [[String: Any]] ?? []
                for query in list.prefix(100) {
                    let aql = text(query, "query")
                    let time = (query["runTime"] as? NSNumber).map { String(format: "%.2f", $0.doubleValue) } ?? ""
                    activity.rows.append([text(query, "id"), label == "slow" ? "Finished, slow" : (text(query, "state").isEmpty ? "Running" : text(query, "state")),
                                          time, text(query, "user"), text(query, "started"), aql.count > 300 ? String(aql.prefix(300)) + "…" : aql])
                }
            } catch {
                notes.append("The \(label) query list is unavailable: \(error.localizedDescription)")
            }
        }
        return ServerOverview(facts: facts, activity: activity, note: notes.joined(separator: " "))
    }

    // MARK: AQL

    static let aqlRowLimit = 100
    private static let aqlTextLimit = 256 * 1024

    /// What ArangoDB's parser reported: the collections a query names and the bind parameters it declares.
    struct AqlCheck: Sendable {
        let collections: [String]
        let parameters: [String]
    }

    struct AqlRow: Identifiable, Sendable {
        let id: Int
        let title: String
        let json: String
    }

    struct AqlResult: Sendable {
        let rows: [AqlRow]
        let more: Bool
        let seconds: Double
        let scannedFull: Int
        let scannedIndex: Int
        let warnings: [String]
    }

    /// One step of an execution plan, in the order the server runs it. Cost is the running total.
    struct AqlStep: Identifiable, Sendable {
        let id: Int
        let depth: Int
        let label: String
        let detail: String
        let items: Double
        let cost: Double
        let fullScan: Bool
        /// The plan node's id, which a profile's numbers are keyed by.
        var node = 0
    }

    struct AqlPlan: Sendable {
        let steps: [AqlStep]
        let rules: [String]
        let cost: Double
        let indexes: [String]
        let warnings: [String]
    }

    private static let modifyingNodes: Set<String> = ["insert", "update", "replace", "remove", "upsert"]

    /// Whether ArangoDB's syntax tree contains an operation that writes. The server parses the query, so comments,
    /// strings and odd spacing can't hide a write the way they can from a text check.
    static func modifies(_ nodes: Any?) -> Bool {
        guard let nodes = nodes as? [Any] else { return false }
        for case let node as [String: Any] in nodes {
            if let type = node["type"] as? String, modifyingNodes.contains(type) { return true }
            if modifies(node["subNodes"]) { return true }
        }
        return false
    }

    /// Reads the bind parameters box: empty, or one JSON object.
    static func bindParameters(_ text: String) throws -> [String: Any] {
        if text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return [:] }
        guard text.utf8.count <= aqlTextLimit else { throw Failure("The bind parameters are too large to send.") }
        guard let object = try? JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any] else {
            throw Failure("Enter bind parameters as one JSON object, like {\"state\": \"received\"}.")
        }
        return object
    }

    /// Asks the server to parse the query and refuses one that would write.
    func checkAql(_ query: String) async throws -> AqlCheck {
        guard !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { throw Failure("Enter an AQL query.") }
        guard query.utf8.count <= Self.aqlTextLimit else { throw Failure("The AQL query is too large to send.") }
        let parsed = try await request("_api/query", method: "POST", json: ["query": query])
        guard let tree = parsed["ast"] as? [Any] else { throw Failure("ArangoDB did not return a parsed query.") }
        if Self.modifies(tree) {
            throw Failure("This query changes data. DB Cowboy runs AQL read-only, so INSERT, UPDATE, REPLACE, REMOVE and UPSERT are refused.")
        }
        return AqlCheck(collections: parsed["collections"] as? [String] ?? [], parameters: parsed["bindVars"] as? [String] ?? [])
    }

    /// The values for the parameters the query declares. Extra values are dropped.
    private static func bind(_ check: AqlCheck, _ values: [String: Any]) throws -> [String: Any] {
        if let missing = check.parameters.first(where: { values[$0] == nil }) {
            throw Failure("Add a value for @\(missing) in the bind parameters.")
        }
        return values.filter { check.parameters.contains($0.key) }
    }

    private static func warnings(_ holder: [String: Any]?) -> [String] {
        (holder?["warnings"] as? [[String: Any]] ?? []).compactMap { $0["message"] as? String }.filter { !$0.isEmpty }
    }

    static func describe(_ value: Any, index: Int) -> String {
        switch value {
        case let object as [String: Any]:
            if let id = object["_id"] as? String { return id }
            return "Object \(index + 1) · \(object.count) fields"
        case let array as [Any]: return "Array \(index + 1) · \(array.count) items"
        case let text as String: return text.count > 60 ? String(text.prefix(60)) + "…" : text
        case is NSNull: return "null"
        default:
            let data = (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed])) ?? Data()
            return String(decoding: data, as: UTF8.self)
        }
    }

    func runAql(_ query: String, parameters: String) async throws -> AqlResult {
        let values = try Self.bindParameters(parameters)
        let check = try await checkAql(query)
        let response = try await request("_api/cursor", method: "POST", json: [
            "query": query, "bindVars": try Self.bind(check, values), "batchSize": Self.aqlRowLimit + 1, "ttl": 10,
            "memoryLimit": 64 * 1024 * 1024, "options": ["maxRuntime": 12]
        ])
        let more = response["hasMore"] as? Bool ?? false
        if more, let cursor = response["id"] as? String, !cursor.isEmpty, cursor.utf8.allSatisfy({ (48...57).contains($0) }) {
            _ = try? await request("_api/cursor/\(cursor)", method: "DELETE", allowEmpty: true)
        }
        guard let values = response["result"] as? [Any] else { throw Failure("ArangoDB returned an unexpected result.") }
        let rows = try values.prefix(Self.aqlRowLimit).enumerated().map { index, value in
            let data = try JSONSerialization.data(withJSONObject: value, options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes, .fragmentsAllowed])
            return AqlRow(id: index, title: Self.describe(value, index: index), json: String(decoding: data, as: UTF8.self))
        }
        let extra = response["extra"] as? [String: Any]
        let stats = extra?["stats"] as? [String: Any]
        return AqlResult(rows: rows, more: more || values.count > rows.count,
                         seconds: (stats?["executionTime"] as? NSNumber)?.doubleValue ?? 0,
                         scannedFull: (stats?["scannedFull"] as? NSNumber)?.intValue ?? 0,
                         scannedIndex: (stats?["scannedIndex"] as? NSNumber)?.intValue ?? 0,
                         warnings: Self.warnings(extra))
    }

    func explainAql(_ query: String, parameters: String) async throws -> AqlPlan {
        let values = try Self.bindParameters(parameters)
        let check = try await checkAql(query)
        let response = try await request("_api/explain", method: "POST", json: ["query": query, "bindVars": try Self.bind(check, values)])
        guard let plan = response["plan"] as? [String: Any], let nodes = plan["nodes"] as? [[String: Any]] else {
            throw Failure("ArangoDB did not return an execution plan.")
        }
        let (steps, indexes) = Self.planSteps(nodes)
        return AqlPlan(steps: steps, rules: plan["rules"] as? [String] ?? [],
                       cost: (plan["estimatedCost"] as? NSNumber)?.doubleValue ?? 0, indexes: indexes,
                       warnings: Self.warnings(response))
    }

    /// A plain name for a plan node type. The empty name hides the node.
    static func stepLabel(_ type: String) -> String {
        switch type {
        case "SingletonNode": return ""
        case "EnumerateCollectionNode": return "Full collection scan"
        case "IndexNode": return "Index lookup"
        case "FilterNode": return "Filter"
        case "CalculationNode": return "Calculate"
        case "SortNode": return "Sort"
        case "LimitNode": return "Limit"
        case "ReturnNode": return "Return"
        case "CollectNode": return "Collect"
        case "EnumerateListNode": return "Loop over a list"
        case "TraversalNode": return "Graph traversal"
        case "ShortestPathNode": return "Shortest path"
        case "EnumeratePathsNode": return "Find paths"
        case "EnumerateViewNode": return "Search a view"
        case "SubqueryStartNode": return "Subquery"
        case "SubqueryEndNode": return "End of subquery"
        case "JoinNode": return "Join"
        case "MaterializeNode": return "Fetch documents"
        case "NoResultsNode": return "No results"
        case "WindowNode": return "Window"
        default: return type.hasSuffix("Node") ? String(type.dropLast(4)) : type
        }
    }

    /// Turns ArangoDB's plan nodes into readable steps. Subqueries are indented between their start and end.
    static func planSteps(_ nodes: [[String: Any]]) -> ([AqlStep], [String]) {
        var steps: [AqlStep] = []
        var indexes: [String] = []
        var depth = 0
        for node in nodes {
            let type = node["type"] as? String ?? ""
            if type == "SubqueryEndNode" { depth = max(0, depth - 1) }
            let label = stepLabel(type)
            guard !label.isEmpty else { continue }
            let collection = node["collection"] as? String ?? ""
            var detail = collection
            if let used = node["indexes"] as? [[String: Any]] {
                let names = used.map { "\($0["name"] as? String ?? "") (\($0["type"] as? String ?? ""))" }
                indexes += names.map { collection.isEmpty ? $0 : "\(collection) · \($0)" }
                detail = [collection, names.joined(separator: ", ")].filter { !$0.isEmpty }.joined(separator: " · ")
            }
            if type == "EnumerateViewNode" { detail = node["view"] as? String ?? "" }
            if type == "TraversalNode" {
                detail = node["graph"] as? String ?? (node["graph"] as? [String])?.joined(separator: ", ") ?? ""
            }
            if type == "LimitNode" {
                detail = "offset \((node["offset"] as? NSNumber)?.intValue ?? 0), limit \((node["limit"] as? NSNumber)?.intValue ?? 0)"
            }
            steps.append(AqlStep(id: steps.count, depth: depth, label: label, detail: detail,
                                 items: (node["estimatedNrItems"] as? NSNumber)?.doubleValue ?? 0,
                                 cost: (node["estimatedCost"] as? NSNumber)?.doubleValue ?? 0,
                                 fullScan: type == "EnumerateCollectionNode", node: (node["id"] as? NSNumber)?.intValue ?? 0))
            if type == "SubqueryStartNode" { depth += 1 }
        }
        var seen = Set<String>()
        return (steps, indexes.filter { seen.insert($0).inserted })
    }

    /// Runs a read-only query with profiling (README, ArangoDB queries): the same server-side check as Run, then the
    /// cursor with options.profile = 2, which returns the plan with each node's calls, rows and run time.
    func profileAql(_ query: String, parameters: String) async throws -> ArangoQueries.Profile {
        let values = try Self.bindParameters(parameters)
        let check = try await checkAql(query)
        let response = try await request("_api/cursor", method: "POST", json: [
            "query": query, "bindVars": try Self.bind(check, values), "batchSize": Self.aqlRowLimit + 1, "ttl": 10,
            "memoryLimit": 64 * 1024 * 1024, "options": ["maxRuntime": 12, "profile": 2]
        ])
        var more = response["hasMore"] as? Bool ?? false
        if more, let cursor = response["id"] as? String, !cursor.isEmpty, cursor.utf8.allSatisfy({ (48...57).contains($0) }) {
            _ = try? await request("_api/cursor/\(cursor)", method: "DELETE", allowEmpty: true)
        }
        let count = (response["result"] as? [Any])?.count ?? 0
        more = more || count > Self.aqlRowLimit
        let extra = response["extra"] as? [String: Any]
        guard let plan = extra?["plan"] as? [String: Any], let nodes = plan["nodes"] as? [[String: Any]] else {
            throw Failure("ArangoDB did not return a profiled plan.")
        }
        let stats = extra?["stats"] as? [String: Any]
        func whole(_ name: String) -> Int { Int(ArangoCollections.number(stats?[name]) ?? 0) }
        return ArangoQueries.Profile(steps: ArangoQueries.profiled(nodes, stats?["nodes"] as? [[String: Any]] ?? []),
                                     phases: ArangoQueries.phases(extra?["profile"] as? [String: Any]),
                                     seconds: ArangoCollections.number(stats?["executionTime"]) ?? 0, rows: min(count, Self.aqlRowLimit), more: more,
                                     scannedFull: whole("scannedFull"), scannedIndex: whole("scannedIndex"), filtered: whole("filtered"),
                                     peakMemory: whole("peakMemoryUsage"), rules: plan["rules"] as? [String] ?? [],
                                     indexes: Self.planSteps(nodes).1, warnings: Self.warnings(extra))
    }

    /// A response that is a JSON list, such as the running and slow query lists.
    private func requestList(_ path: String) async throws -> [[String: Any]] {
        guard let address = URL(string: path, relativeTo: root)?.absoluteURL else { throw Failure("The ArangoDB request is invalid.") }
        var request = URLRequest(url: address)
        request.setValue(credentials, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        let (data, response) = try await Self.session.data(for: request)
        try Self.verifySize(response)
        guard data.count <= Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
        try Self.verify(response, body: data)
        guard let list = try JSONSerialization.jsonObject(with: data) as? [[String: Any]] else { throw Failure("ArangoDB returned an unexpected list.") }
        return list
    }

    /// Every collection's indexes (with their memory), figures, count and schema rule (README, ArangoDB collections):
    /// two reads per collection, for at most 200 collections.
    func collectionDetails() async throws -> ArangoCollections.Reading {
        var reading = ArangoCollections.Reading()
        let known = try await collections()
        if known.count > 200 { reading.notes.append("Showing the first 200 of \(ArangoCollections.grouped(known.count)) collections.") }
        for collection in known.prefix(200) {
            let name = Self.escaped(collection.name)
            let figures = try await request("_api/collection/\(name)/figures?details=true")
            reading.collections.append(ArangoCollections.readDetail(collection.name, edge: collection.edge, figures))
            let listed = try await request("_api/index?collection=\(name)&withStats=true")
            reading.indexes += (listed["indexes"] as? [[String: Any]] ?? []).map { ArangoCollections.readIndex(collection.name, $0) }
        }
        return reading
    }

    /// The query tracking settings and the queries running now and recently slow (README, ArangoDB queries). A list the
    /// account may not read is noted rather than failing the rest.
    func queries() async throws -> ArangoQueries.Reading {
        var reading = ArangoQueries.Reading()
        do { reading.tracking = ArangoQueries.readTracking(try await request("_api/query/properties")) }
        catch { reading.notes.append("The tracking settings are unavailable: \(error.localizedDescription)") }
        for (path, slow) in [("_api/query/current", false), ("_api/query/slow", true)] {
            do {
                let listed = try await requestList(path).prefix(200).map { ArangoQueries.readQuery($0, slow: slow) }
                if slow { reading.slow = listed } else { reading.running = listed }
            } catch {
                reading.notes.append("The \(slow ? "slow" : "running") query list is unavailable: \(error.localizedDescription)")
            }
        }
        return reading
    }

    /// Checks of the AQL helpers that need no server.
    /// The database's Foxx services (system services aside) and user-defined AQL functions (README, ArangoDB services).
    func services() async throws -> ArangoServices.Reading {
        var reading = ArangoServices.Reading()
        do {
            guard let address = URL(string: "_api/foxx?excludeSystem=true", relativeTo: root)?.absoluteURL else { throw Failure("The ArangoDB request is invalid.") }
            var request = URLRequest(url: address)
            request.setValue(credentials, forHTTPHeaderField: "Authorization")
            request.setValue("application/json", forHTTPHeaderField: "Accept")
            let (data, response) = try await Self.session.data(for: request)
            try Self.verify(response, body: data)
            for item in (try JSONSerialization.jsonObject(with: data) as? [[String: Any]] ?? []).prefix(100) {
                let mount = ArangoServices.text(item, "mount")
                let encoded = mount.addingPercentEncoding(withAllowedCharacters: .alphanumerics) ?? ""
                let details = try? await self.request("_api/foxx/service?mount=" + encoded)
                reading.services.append(ArangoServices.readService(item, details))
            }
        } catch {
            reading.serviceNote = "The Foxx service list is unavailable: \(error.localizedDescription)"
        }
        do {
            let reply = try await request("_api/aqlfunction")
            reading.functions = (reply["result"] as? [[String: Any]] ?? []).prefix(500).map(ArangoServices.readFunction)
        } catch {
            reading.functionNote = "The AQL function list is unavailable: \(error.localizedDescription)"
        }
        return reading
    }

    /// A name for a URL path or query, with only RFC 3986's unreserved characters left as they are.
    private static func escaped(_ name: String) -> String {
        name.addingPercentEncoding(withAllowedCharacters: CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~")) ?? ""
    }

    private static func milliseconds(since start: ContinuousClock.Instant) -> Double {
        let elapsed = start.duration(to: .now)
        return Double(elapsed.components.seconds) * 1000 + Double(elapsed.components.attoseconds) / 1e15
    }

    /// Views with the fields and analyzers they index, the analyzers, and every collection's vector indexes (README,
    /// ArangoDB search). A link that indexes all fields is described by the string fields of a sample of 20 documents.
    func searchTargets() async throws -> ArangoSearch.Reading {
        var reading = ArangoSearch.Reading()
        let listed = try await request("_api/view")
        for view in (listed["result"] as? [[String: Any]] ?? []).prefix(100) {
            let name = ArangoSearch.text(view, "name"), type = ArangoSearch.text(view, "type")
            let properties = try await request("_api/view/\(Self.escaped(name))/properties")
            var fields: [ArangoSearch.Field] = []
            var collections: [String] = []
            if type == "arangosearch", let links = properties["links"] as? [String: Any] {
                for collection in links.keys.sorted() {
                    let link = links[collection] as? [String: Any] ?? [:]
                    collections.append(collection)
                    var linked = ArangoSearch.linkFields(collection, link)
                    if linked.isEmpty, link["includeAllFields"] as? Bool == true {
                        let analyzer = (link["analyzers"] as? [String])?.first { $0 != "identity" } ?? "identity"
                        let sampled = try await runAql("FOR d IN @@c LIMIT 20 FOR a IN ATTRIBUTES(d, true) FILTER IS_STRING(d[a]) RETURN DISTINCT a",
                                                       parameters: ArangoSearch.json(["@c": collection]))
                        linked += sampled.rows.compactMap { (try? JSONSerialization.jsonObject(with: Data($0.json.utf8), options: .fragmentsAllowed)) as? String }
                            .filter { !$0.isEmpty }.prefix(20).map { ArangoSearch.Field(collection: collection, path: $0, analyzer: analyzer) }
                    }
                    fields += linked
                }
            } else if type == "search-alias", let indexes = properties["indexes"] as? [[String: Any]] {
                for entry in indexes {
                    let collection = ArangoSearch.text(entry, "collection"), indexName = ArangoSearch.text(entry, "index")
                    collections.append(collection)
                    let found = try await request("_api/index?collection=\(Self.escaped(collection))")
                    for index in found["indexes"] as? [[String: Any]] ?? [] where ArangoSearch.text(index, "name") == indexName {
                        fields += ArangoSearch.invertedFields(collection, index)
                    }
                }
            }
            reading.views.append(ArangoSearch.View(name: name, type: type, fields: fields, collections: collections))
        }
        let analyzers = try await request("_api/analyzer")
        reading.analyzers = (analyzers["result"] as? [[String: Any]] ?? []).prefix(500).map(ArangoSearch.readAnalyzer)
        for collection in try await collections().prefix(200) {
            let found = try await request("_api/index?collection=\(Self.escaped(collection.name))")
            reading.vectors += (found["indexes"] as? [[String: Any]] ?? []).compactMap { ArangoSearch.readVector(collection.name, $0) }
        }
        if reading.vectors.isEmpty { reading.vectorNote = ArangoSearch.vectorFlag }
        reading.views.sort { $0.name < $1.name }
        return reading
    }

    /// A view searched for words, best BM25 first (README, ArangoDB search).
    func searchView(_ view: ArangoSearch.View, words: String, limit: Int) async throws -> SearchHits.Search {
        let words = words.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !words.isEmpty else { throw Failure("Enter words to search for.") }
        let request = try ArangoSearch.textQuery(view, words: words, limit: min(max(limit, 1), 100))
        let started = ContinuousClock.now
        let result = try await runAql(request.query, parameters: request.parameters)
        return SearchHits.Search(kind: "Text", target: view.name, query: words, measure: "BM25", lowerIsCloser: false,
                                 hits: result.rows.map { ArangoSearch.hit($0.json) }, milliseconds: Self.milliseconds(since: started))
    }

    /// The documents nearest a vector by a vector index, by its metric (README, ArangoDB search).
    func searchVector(_ index: ArangoSearch.VectorIndex, text: String, limit: Int) async throws -> SearchHits.Search {
        let request = try ArangoSearch.vectorQuery(index, vector: try SearchHits.parseVector(text), limit: min(max(limit, 1), 100))
        let (_, lower, measure) = ArangoSearch.metric(index.metric)
        let started = ContinuousClock.now
        let result = try await runAql(request.query, parameters: request.parameters)
        return SearchHits.Search(kind: "Vector", target: "\(index.collection).\(index.field)", query: text.trimmingCharacters(in: .whitespacesAndNewlines),
                                 measure: measure, lowerIsCloser: lower, hits: result.rows.map { ArangoSearch.hit($0.json) }, milliseconds: Self.milliseconds(since: started))
    }

    /// How an analyzer splits a text, from TOKENS() (README, ArangoDB search).
    func tokens(analyzer: String, text: String) async throws -> [String] {
        guard !text.isEmpty else { throw Failure("Enter some text to split.") }
        guard text.count <= 10_000 else { throw Failure("Try an analyzer on at most 10,000 characters.") }
        let result = try await runAql("RETURN TOKENS(@text, @analyzer)", parameters: ArangoSearch.json(["text": text, "analyzer": analyzer]))
        guard let first = result.rows.first, let tokens = (try? JSONSerialization.jsonObject(with: Data(first.json.utf8))) as? [Any] else { return [] }
        return tokens.prefix(500).map { $0 as? String ?? ArangoSearch.json($0) }
    }

    /// The Search sheet's read: views, vector indexes and analyzers, and a search or a TOKENS try-out of the chosen one.
    func search(target: String, text: String) async throws -> SearchRead {
        let reading = try await searchTargets()
        let names = reading.views.map(ArangoSearch.targetName) + reading.vectors.map(ArangoSearch.targetName) + reading.analyzers.map(ArangoSearch.targetName)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        var tried: ArangoSearch.Analyzer?
        var split: [String]?
        if let chosen, !text.isEmpty {
            if let view = reading.views.first(where: { ArangoSearch.targetName($0) == chosen }) {
                found = try await searchView(view, words: text, limit: SearchHits.defaultLimit)
            } else if let index = reading.vectors.first(where: { ArangoSearch.targetName($0) == chosen }) {
                found = try await searchVector(index, text: text, limit: SearchHits.defaultLimit)
            } else if let analyzer = reading.analyzers.first(where: { ArangoSearch.targetName($0) == chosen }) {
                tried = analyzer
                split = try await tokens(analyzer: analyzer.name, text: text)
            }
        }
        return SearchRead(targets: names, target: chosen ?? "", report: ArangoSearch.report(reading, search: found, note: "", tried: tried, tokens: split))
    }

    /// Search: the cowboy_search database (arango-search.js) with an ArangoSearch view on a custom analyzer, a
    /// search-alias view on an inverted index, and a cosine vector index when the server runs with --vector-index.
    @discardableResult
    static func checkSearch(_ endpoint: String) async throws -> Bool {
        let searching = try ArangoWorkspace(address: endpoint.replacingOccurrences(of: "/cowboy_arango_fixture", with: "/cowboy_search"))
        let targets = try await searching.searchTargets()
        guard targets.views.count == 2, targets.views[0].name == "notes_alias", targets.views[0].type == "search-alias",
              targets.views[1].name == "notes_view", targets.views[1].type == "arangosearch",
              targets.views[1].fields.map({ "\($0.path):\($0.analyzer)" }).sorted() == ["body:cargo_words", "title:cargo_words"],
              targets.views[0].fields.map({ "\($0.path):\($0.analyzer)" }).sorted() == ["body:text_en", "title:text_en"],
              targets.analyzers.contains(where: { $0.name == "cowboy_search::cargo_words" && $0.type == "text" }),
              targets.analyzers.contains(where: { $0.name == "text_en" }) else {
            throw Failure("ArangoDB search views were read wrongly: \(targets.views.map { "\($0.name):\($0.type):\($0.fields.map { $0.path + ":" + $0.analyzer })" })")
        }
        let stemmed = try await searching.searchView(targets.views[1], words: "parcel shipment", limit: 10)
        let aliased = try await searching.searchView(targets.views[0], words: "customs", limit: 10)
        let split = try await searching.tokens(analyzer: "text_en", text: "Parcels Shipped")
        let tokensReport = ArangoSearch.report(targets, search: nil, note: "", tried: targets.analyzers.first { $0.name == "text_en" }, tokens: split)
        guard stemmed.kind == "Text", stemmed.measure == "BM25", stemmed.hits.count == 3, stemmed.hits[0].label == "notes/customs",
              stemmed.hits.allSatisfy({ $0.score > 0 }), zip(stemmed.hits, stemmed.hits.dropFirst()).allSatisfy({ $0.score >= $1.score }),
              stemmed.hits[0].fields.contains(where: { $0.name == "title" && $0.value == "Customs" }),
              aliased.hits.map(\.label).sorted() == ["notes/customs", "notes/harbour"],
              split == ["parcel", "ship"], tokensReport.sections[0].title == "Tokens", tokensReport.sections[0].table.rows.count == 2 else {
            throw Failure("ArangoDB view search was wrong: \(stemmed.hits.map { "\($0.label)=\($0.score)" }) / \(aliased.hits.map(\.label)) / \(split)")
        }
        if let vectors = targets.vectors.first {
            let near = try await searching.searchVector(vectors, text: "[0, 1, 0]", limit: 3)
            guard targets.vectors == [ArangoSearch.VectorIndex(collection: "cargo", name: "cargo_embedding", field: "embedding", metric: "cosine", dimensions: 3)],
                  near.kind == "Vector", near.measure == "cosine similarity", !near.lowerIsCloser,
                  near.hits.map(\.label) == ["cargo/east", "cargo/northeast", "cargo/north"],
                  !near.hits.contains(where: { $0.fields.contains { $0.name == "embedding" } }), abs(near.hits[0].score - 1) < 1e-3 else {
                throw Failure("ArangoDB vector search was wrong: \(near.hits.map { "\($0.label)=\($0.score)" })")
            }
            do {
                _ = try await searching.searchVector(vectors, text: "[1, 0]", limit: 3)
                throw Failure("A 2-number vector searched a 3-dimensional index.")
            } catch let error as SearchHits.Failure where error.message.contains("3 numbers") {}
            print("ArangoDB vector search passed.")
        } else if targets.vectorNote != ArangoSearch.vectorFlag {
            throw Failure("ArangoDB without vector indexes wasn't explained.")
        }
        guard try ArangoSearch.access("d", "a.b") == "d.`a`.`b`", ArangoSearch.metric("l2") == ("APPROX_NEAR_L2", true, "L2 distance"),
              (try? ArangoSearch.access("d", "a`b")) == nil else {
            throw Failure("ArangoDB search helpers were wrong.")
        }
        return !targets.vectors.isEmpty
    }

    /// Indexes, figures and schema rules: the cowboy_extras database (arango-extras.js) with one index of each kind on
    /// parcels (the vector index only with --vector-index) and a JSON Schema rule on manifests. Then running and slow
    /// queries: a sleeping read on a second connection shows while it runs, then in the slow list (arango-extras.js
    /// lowers the slow threshold to 1 second). The app only reads these lists.
    static func checkExtras(_ endpoint: String, vectors: Bool) async throws {
        let address = endpoint.replacingOccurrences(of: "/cowboy_arango_fixture", with: "/cowboy_extras")
        let extras = try ArangoWorkspace(address: address)
        let details = try await extras.collectionDetails()
        guard details.collections.map(\.name) == ["manifests", "parcels"] else { throw Failure("The ArangoDB extras collections were not found.") }
        let parcel = details.collections[1], manifest = details.collections[0]
        let parcels = Dictionary(details.indexes.filter { $0.collection == "parcels" }.map { ($0.name, $0) }, uniquingKeysWith: { a, _ in a })
        let kinds = Set(parcels.values.map(\.type))
        var expected: Set<String> = ["fulltext", "geo", "inverted", "mdi", "mdi-prefixed", "persistent", "primary", "ttl"]
        if vectors { expected.insert("vector") }
        guard parcel.documents == 12, !parcel.edge, parcel.indexes == (vectors ? 10 : 9), parcel.indexMemory > 0, kinds == expected,
              parcels["expiry"]?.options == "expires after 3600 s", parcels["by_code"]?.unique == true, parcels["by_code"]?.sparse == true,
              parcels["by_code"]?.fields == ["code"], parcels["by_state_created"]?.options == "stores code",
              parcels["by_state_created"]?.fields == ["state", "created"], (parcels["by_state_created"]?.selectivity ?? 0) > 0,
              parcels["grid_by_state"]?.options == "double values, prefix fields state", parcels["grid"]?.options == "double values",
              parcels["where"]?.options == "GeoJSON", parcels["note_words"]?.options == "min length 3",
              parcels["note_search"]?.options == "analyzer text_en", (parcels["note_search"]?.memory ?? 0) > 0,
              parcels["primary"]?.selectivity == 1, (parcels["primary"]?.memory ?? 0) > 0,
              !vectors || parcels["parcel_embedding"]?.options == "metric l2, 3 dimensions, 2 lists, training ready",
              parcel.figures.contains(where: { $0.figure == "Documents (storage engine)" && $0.value == "12" }), parcel.schema == nil else {
            throw Failure("ArangoDB indexes were read wrongly: \(details.indexes.map { "\($0.name):\($0.type):\($0.options)" })")
        }
        let collectionsReport = ArangoCollections.report(details)
        guard let schema = manifest.schema, schema.level == "moderate", schema.message == "A manifest needs a code like M1 and a weight of at least 0.",
              schema.summary == ["code (required): string matching ^M[0-9]+$", "tags: array of string", "weight: number, at least 0", "No other attributes allowed"],
              schema.rule.contains("\"pattern\""), collectionsReport.sections.map(\.title) == ["Indexes", "Collections", "Figures", "Schema rules"],
              collectionsReport.sections[3].table.rows.count == 1, collectionsReport.figure != nil,
              collectionsReport.facts.contains(where: { $0.name == "Schema rules" && $0.value == "1" }) else {
            throw Failure("ArangoDB schema rules were read wrongly: \(manifest.schema?.summary ?? [])")
        }
        let sleepy = "FOR p IN parcels FILTER p.state == @state LIMIT 1 RETURN SLEEP(1.5)"
        let sleeping = Task { try await ArangoWorkspace(address: address).runAql(sleepy, parameters: #"{"state":"held"}"#) }
        var during = ArangoQueries.Reading()
        for _ in 0..<12 where !during.running.contains(where: { $0.aql == sleepy }) {
            try await Task.sleep(nanoseconds: 300_000_000)
            during = try await extras.queries()
        }
        guard try await sleeping.value.rows.count == 1 else { throw Failure("The sleeping query didn't finish.") }
        let after = try await extras.queries()
        guard let tracking = during.tracking, tracking.enabled, tracking.slowThreshold == 1, tracking.trackBindVars, during.notes.isEmpty,
              during.running.contains(where: { $0.aql == sleepy && $0.user == "cowboy_reader" && $0.state == "executing" && !$0.slow && $0.bindVars.contains("\"held\"") }),
              after.slow.contains(where: { $0.aql == sleepy && $0.state == "finished" && $0.slow && $0.seconds >= 1.4 && $0.bindVars.contains("\"held\"") }),
              !after.running.contains(where: { $0.aql == sleepy }), !ArangoQueries.report(after).sections[1].table.rows.isEmpty else {
            throw Failure("ArangoDB running or slow queries were missed: \(during.running.count) running, \(after.slow.count) slow, \(during.notes)")
        }
    }

    /// Profile: the same read-only check as Run, then each step's rows, calls and own time on the drawn plan.
    func checkProfile() async throws {
        let profile = try await profileAql("FOR s IN shipments FILTER s.state == @state RETURN s._key", parameters: #"{"state":"received"}"#)
        let shares = profile.steps.reduce(0) { $0 + $1.share }
        guard profile.rows == 1, !profile.more, profile.scannedFull == 53, profile.seconds > 0, profile.phases.contains(where: { $0.phase == "executing" }),
              profile.steps.contains(where: { $0.step.fullScan && $0.step.detail == "shipments" && $0.items == 1 && $0.filtered == 52 && $0.calls >= 1 }),
              profile.steps.last?.step.label == "Return", profile.steps.last?.items == 1,
              profile.steps.allSatisfy({ $0.seconds >= 0 && (0...1).contains($0.share) }), shares >= 0.5, shares <= 1.0001,
              ArangoQueries.summary(profile).first?.hasPrefix("Ran in ") == true else {
            throw Failure("The ArangoDB profile was read wrongly: \(profile.steps.map(ArangoQueries.stepNote))")
        }
        do {
            _ = try await profileAql("FOR s IN shipments REMOVE s IN shipments", parameters: "")
            throw Failure("A writing AQL query was profiled.")
        } catch let failure as Failure where failure.errorDescription?.hasPrefix("This query changes data.") == true {}
    }

    /// Indexes, schema rules, query lists and profiles read without a server (README, ArangoDB collections and queries).
    static func checkExtraHelpers() throws {
        func object(_ text: String) -> [String: Any] { (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any] ?? [:] }
        func list(_ text: String) -> [[String: Any]] { (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [[String: Any]] ?? [] }
        guard ArangoCollections.options(object(#"{"type":"ttl","expireAfter":3600,"estimates":false}"#)) == "expires after 3600 s",
              ArangoCollections.options(object(#"{"type":"mdi-prefixed","fieldValueTypes":"double","prefixFields":["state"]}"#)) == "double values, prefix fields state",
              ArangoCollections.options(object(#"{"type":"vector","params":{"metric":"l2","dimension":3,"nLists":2,"defaultNProbe":1},"trainingState":"ready"}"#))
                == "metric l2, 3 dimensions, 2 lists, training ready",
              ArangoCollections.options(object(#"{"type":"persistent","estimates":false,"storedValues":["code"],"cacheEnabled":true,"deduplicate":true}"#))
                == "stores code, cached, no estimates",
              ArangoCollections.options(object(#"{"type":"inverted","analyzer":"text_en","storedValues":[],"primarySort":{"fields":[{"field":"created","direction":"asc"}]}}"#))
                == "analyzer text_en, sorted by created",
              ArangoCollections.options(object(#"{"type":"geo","geoJson":true,"legacyPolygons":false}"#)) == "GeoJSON",
              ArangoCollections.options(object(#"{"type":"fulltext","minLength":3}"#)) == "min length 3",
              ArangoCollections.readIndex("notes", object(#"{"name":"notes_inverted","type":"inverted","fields":[{"name":"title"},{"name":"body"}],"figures":{"indexSize":1171},"sparse":true}"#))
                == ArangoCollections.Index(collection: "notes", name: "notes_inverted", type: "inverted", fields: ["title", "body"], unique: false, sparse: true,
                                           selectivity: nil, memory: 1171, options: "")
        else { throw Failure("ArangoDB index options were not written out.") }
        let rule = object(#"{"type":"object","properties":{"weight":{"type":"number","minimum":0},"code":{"type":"string","pattern":"^M[0-9]+$"},"tags":{"type":"array","items":{"type":"string"}}},"required":["code","id"],"additionalProperties":false}"#)
        let flat = ArangoCollections.flatten(object(#"{"indexes":{"count":1,"size":2048},"cacheInUse":false,"engine":{"documents":53,"indexes":[{"type":"primary","id":0,"count":53}]}}"#))
        guard ArangoCollections.describe(rule) == ["code (required): string matching ^M[0-9]+$", "tags: array of string", "weight: number, at least 0",
                                                   "id (required): any value", "No other attributes allowed"],
              flat.map({ "\($0.figure)=\($0.value)" }) == ["Cache in use=No", "Documents (storage engine)=53", "Index entries · primary 0=53", "Indexes=1", "Index memory=2.0 KB"]
        else { throw Failure("ArangoDB schema rules or collection figures were not read: \(flat.map { "\($0.figure)=\($0.value)" })") }
        let steps = ArangoQueries.profiled(list(#"""
            [{"type":"SingletonNode","id":1,"dependencies":[],"estimatedCost":1,"estimatedNrItems":1},
             {"type":"EnumerateCollectionNode","id":2,"dependencies":[1],"collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
             {"type":"ReturnNode","id":3,"dependencies":[2],"estimatedCost":108,"estimatedNrItems":53}]
            """#), list(#"[{"id":1,"calls":1,"items":1,"runtime":0.001},{"id":2,"calls":1,"items":1,"filtered":52,"runtime":0.004},{"id":3,"calls":1,"items":1,"runtime":0.005}]"#))
        guard steps.count == 2, steps[0].step.fullScan, steps[0].items == 1, steps[0].filtered == 52, steps[1].step.label == "Return",
              ArangoQueries.stepNote(steps[0]) == "3.00 ms here (60% of the run) · 1 out, estimated 53 · 1 call · 52 filtered",
              ArangoQueries.stepNote(steps[1]) == "1.00 ms here (20% of the run) · 1 out, estimated 53 · 1 call"
        else { throw Failure("A profiled AQL plan lost its own times or row counts: \(steps.map(ArangoQueries.stepNote))") }
        var listed = ArangoQueries.Reading()
        listed.tracking = ArangoQueries.readTracking(object(#"{"enabled":true,"trackSlowQueries":true,"trackBindVars":true,"slowQueryThreshold":1,"slowStreamingQueryThreshold":10,"maxSlowQueries":64,"maxQueryStringLength":4096}"#))
        listed.running.append(ArangoQueries.readQuery(object(#"{"id":"9","query":"RETURN SLEEP(@n)","bindVars":{"n":2},"runTime":1.5,"state":"executing","user":"cowboy_reader","started":"2026-01-01T00:00:00Z","stream":false}"#), slow: false))
        let report = ArangoQueries.report(listed)
        guard report.sections[0].table.rows.first?[5] == #"{"n":2}"#, report.sections[0].table.rows.first?[3] == "1.5 s",
              report.facts.contains(where: { $0.name == "Slow query threshold" && $0.value == "1 s" }), report.figure != nil,
              report.sections[1].note.contains("superuser") else {
            throw Failure("ArangoDB running and slow queries were not listed.")
        }
    }

    static func checkAqlHelpers() throws {
        func json(_ text: String) -> Any? { try? JSONSerialization.jsonObject(with: Data(text.utf8)) }
        guard !modifies(json(#"[{"type":"root","subNodes":[{"type":"for","subNodes":[{"type":"collection"}]},{"type":"return"}]}]"#)),
              modifies(json(#"[{"type":"root","subNodes":[{"type":"let","subNodes":[{"type":"subquery","subNodes":[{"type":"remove"}]}]}]}]"#)),
              modifies(json(#"[{"type":"root","subNodes":[{"type":"upsert"}]}]"#))
        else { throw Failure("AQL writes were not found in the parsed query.") }
        guard try bindParameters(" ").isEmpty, (try bindParameters(#"{"@coll":"shipments"}"#))["@coll"] as? String == "shipments"
        else { throw Failure("AQL bind parameters were not read.") }
        for invalid in ["[1]", "\"text\"", "{"] where (try? bindParameters(invalid)) != nil {
            throw Failure("Invalid AQL bind parameters were accepted.")
        }
        let nodes = json(#"""
            [{"type":"SingletonNode","estimatedCost":1,"estimatedNrItems":1},
             {"type":"EnumerateCollectionNode","collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
             {"type":"SubqueryStartNode","estimatedCost":56,"estimatedNrItems":53},
             {"type":"IndexNode","collection":"routes","indexes":[{"name":"edge","type":"edge"}],"estimatedCost":90,"estimatedNrItems":60},
             {"type":"SubqueryEndNode","estimatedCost":91,"estimatedNrItems":53},
             {"type":"LimitNode","offset":0,"limit":20,"estimatedCost":92,"estimatedNrItems":20},
             {"type":"ReturnNode","estimatedCost":112,"estimatedNrItems":20}]
            """#) as? [[String: Any]] ?? []
        let (steps, indexes) = planSteps(nodes)
        guard steps.count == 6, steps[0].label == "Full collection scan", steps[0].fullScan, steps[0].detail == "shipments",
              steps[2].label == "Index lookup", steps[2].depth == 1, steps[2].detail == "routes · edge (edge)",
              steps[3].label == "End of subquery", steps[3].depth == 0, steps[4].detail == "offset 0, limit 20",
              indexes == ["routes · edge (edge)"]
        else { throw Failure("AQL plan steps were not read in order with subqueries indented.") }
        let spans = AqlLanguage.highlights("FOR d IN @@coll /* x */ FILTER d.`a b` == 'it' // note\nRETURN d")
        guard spans.filter({ $0.syntax == .keyword }).count == 4, spans.filter({ $0.syntax == .comment }).count == 2,
              spans.filter({ $0.syntax == .identifier }).count == 2, spans.filter({ $0.syntax == .string }).count == 1
        else { throw Failure("AQL highlighting did not recognise the query.") }
        guard queryError(status: 400, body: Data(#"{"errorNum":1501,"errorMessage":"syntax error near 'x' at position 1:5"}"#.utf8))
                == "ArangoDB: syntax error near 'x' at position 1:5",
              queryError(status: 500, body: Data(#"{"errorNum":1501,"errorMessage":"x"}"#.utf8)) == nil,
              queryError(status: 404, body: Data(#"{"errorNum":1228,"errorMessage":"database not found"}"#.utf8)) == nil
        else { throw Failure("ArangoDB query errors were not reported with the server's message.") }
    }

    /// AQL against a live server: its parser decides what writes, and nothing that writes is sent to run.
    func checkAqlServer() async throws {
        let parsed = try await checkAql("FOR s IN shipments FILTER s.state == @state RETURN s")
        guard parsed.collections == ["shipments"], parsed.parameters == ["state"] else {
            throw Failure("ArangoDB did not report the query's collections and parameters.")
        }
        for write in ["FOR s IN shipments UPDATE s WITH { seen: true } IN shipments",
                      "LET gone = (FOR s IN shipments REMOVE s IN shipments RETURN 1) RETURN gone",
                      "/* RETURN 1 */ INSERT { _key: 'x' } INTO shipments"] {
            do {
                _ = try await runAql(write, parameters: "")
                throw Failure("A writing AQL query was sent: \(write)")
            } catch let failure as Failure where failure.errorDescription?.hasPrefix("This query changes data.") == true {}
        }
        do {
            _ = try await runAql("FOR s IN shipments RETRN s", parameters: "")
            throw Failure("An AQL syntax error was accepted.")
        } catch let failure as Failure where failure.errorDescription?.contains("RETRN") == true {}
        do {
            _ = try await runAql("FOR s IN shipments FILTER s.state == @state RETURN s", parameters: "")
            throw Failure("A missing bind parameter was sent.")
        } catch let failure as Failure where failure.errorDescription?.contains("@state") == true {}
        let received = try await runAql("FOR s IN shipments FILTER s.state == @state RETURN s._key",
                                        parameters: #"{"state":"received","unused":1}"#)
        guard received.rows.map(\.title) == ["001"], !received.more, received.scannedFull == 53 else {
            throw Failure("An AQL query with a bind parameter returned the wrong rows or statistics.")
        }
        let bounded = try await runAql("FOR i IN 1..250 RETURN { i }", parameters: "")
        guard bounded.rows.count == Self.aqlRowLimit, bounded.more, bounded.rows[0].json.contains("\"i\" : 1") else {
            throw Failure("AQL results were not limited to the first page.")
        }
        let scan = try await explainAql("FOR s IN shipments FILTER s.state == 'received' RETURN s", parameters: "")
        let lookup = try await explainAql("FOR s IN shipments FILTER s._key == @key RETURN s", parameters: #"{"key":"001"}"#)
        guard scan.steps.contains(where: { $0.fullScan && $0.detail == "shipments" }), scan.steps.last?.label == "Return",
              !lookup.steps.contains(where: \.fullScan), lookup.indexes.contains(where: { $0.contains("primary") })
        else { throw Failure("The AQL plan did not show the full scan or the primary index.") }
    }

    static func check() async throws {
        try checkAqlHelpers()
        try checkExtraHelpers()
        let remote = try ArangoWorkspace(address: "https://cowboy:p%40ss@db.example.org:443/warehouse")
        guard remote.identity.hasSuffix("/warehouse"), !remote.identity.contains("p@ss") else {
            throw Failure("ArangoDB endpoint identity exposed credentials.")
        }
        for invalid in ["http://cowboy@db.example.org/warehouse", "https://db.example.org/warehouse",
                        "https://cowboy@db.example.org/", "https://cowboy@db.example.org/warehouse/other"] {
            if (try? ArangoWorkspace(address: invalid)) != nil { throw Failure("An invalid ArangoDB endpoint was accepted.") }
        }
        guard let endpoint = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_ARANGO_URI"] else { return }
        let session = try ArangoWorkspace(address: endpoint)
        let collections = try await session.collections()
        let graphs = try await session.graphs()
        guard collections.count == 4, let shipments = collections.first(where: { $0.name == "shipments" && !$0.edge }),
              let routes = collections.first(where: { $0.name == "routes" && $0.edge }),
              let depots = collections.first(where: { $0.name == "depots" && !$0.edge }),
              graphs.count == 1, graphs[0].name == "registry", graphs[0].edges.count == 1,
              graphs[0].edges[0].collection == "routes", graphs[0].edges[0].from == ["shipments"],
              graphs[0].edges[0].to == ["warehouses"], graphs[0].orphanCollections == ["depots"]
        else { throw Failure("ArangoDB collections or graph declarations were lost.") }
        let first = try await session.browse(shipments, page: 0, field: "", value: "")
        let second = try await session.browse(shipments, page: 1, field: "", value: "")
        let filtered = try await session.browse(shipments, page: 0, field: "state", value: "\"received\"")
        let edges = try await session.browse(routes, page: 0, field: "_key", value: "\"audit\"")
        let orphan = try await session.browse(depots, page: 0, field: "", value: "")
        guard first.more, first.documents.count == 50, !second.more, second.documents.count == 3,
              second.documents.first?.title == "051", filtered.documents.count == 1,
              filtered.documents.first?.json.contains("null") == true, edges.documents.count == 1,
              edges.documents.first?.title.contains("shipments/001 → warehouses/western") == true,
              orphan.documents.map(\.title) == ["overflow"]
        else { throw Failure("ArangoDB document paging, typed filters or edge previews failed.") }
        guard let edge = edges.documents.first, let start = edge.from, let end = edge.to,
              start.identifier == "shipments/001", end.identifier == "warehouses/western",
              let destination = collections.first(where: { $0.name == end.collection }) else {
            throw Failure("ArangoDB edge document links were lost.")
        }
        let opened = try await session.browse(destination, page: 0, field: "_id", value: end.filterValue)
        guard opened.documents.map(\.title) == ["western"], !opened.more else {
            throw Failure("Following an ArangoDB edge did not open its exact destination document.")
        }
        let dangling = try await session.browse(routes, page: 0, field: "_key", value: "\"dangling\"")
        guard let missing = dangling.documents.first?.to, missing.collection == destination.name else {
            throw Failure("ArangoDB lost the missing vertex identifier.")
        }
        let unavailable = try await session.browse(destination, page: 0, field: "_id", value: missing.filterValue)
        guard unavailable.documents.isEmpty, !unavailable.more else {
            throw Failure("A missing vertex matched another document.")
        }
        try await session.checkAqlServer()
        let status = try await session.serverStatus()
        guard status.facts.contains(where: { $0.name == "Version" && !$0.value.isEmpty }),
              status.facts.contains(where: { $0.name == "Database" && $0.value == "cowboy_arango_fixture" }),
              status.activity.columns.contains("AQL"), !status.note.isEmpty
        else { throw Failure("ArangoDB server status failed.") }
        // Services: no Foxx services beyond the system ones, and the fixture's AQL function.
        let services = try await session.services()
        guard services.serviceNote.isEmpty, services.services.isEmpty, services.functionNote.isEmpty, services.functions.count == 1,
              services.functions[0].name == "COWBOY::DOUBLE", services.functions[0].deterministic, services.functions[0].code.contains("value * 2"),
              ArangoServices.report(services).sections[1].table.rows.count == 1 else {
            throw Failure("ArangoDB services were read wrongly: \(services.serviceNote) \(services.functionNote)")
        }
        // The graph explorer against the fixture's registry graph: one hop from a shipment with its dangling edge, then
        // the shortest path to the warehouse.
        let explored = ArangoGraph()
        explored.graph = "registry"
        explored.start = "shipments/001"
        let walk = try ArangoGraph.traversal(graph: "registry", from: "shipments/001", depth: 1, direction: "ANY")
        for row in try await session.runAql(walk.query, parameters: walk.parameters).rows { try explored.merge(row.json) }
        let path = ArangoGraph()
        let shortest = ArangoGraph.shortestPath(graph: "registry", from: "shipments/001", to: "warehouses/western")
        for row in try await session.runAql(shortest.query, parameters: shortest.parameters).rows { try path.merge(row.json) }
        guard Set(explored.nodes.keys) == ["shipments/001", "warehouses/western"], Array(explored.edges.keys) == ["routes/audit"],
              explored.missing == ["warehouses/missing"], explored.selected == "shipments/001",
              explored.nodes["warehouses/western"]?.label == "western", path.nodes.count == 2, path.edges.count == 1,
              explored.report().figure != nil else {
            throw Failure("The ArangoDB graph explorer did not draw the fixture graph.")
        }
        let placed = Figures.graphLayout([.init(id: "a/1", label: "one", group: 0, center: true), .init(id: "b/2", label: "two", group: 1),
                                          .init(id: "b/3", label: "three", group: 1)], [.init(from: "a/1", to: "b/2", label: ""), .init(from: "b/3", to: "a/1", label: "")])
        guard placed["a/1"]! == (0.5, 0.5), placed["b/2"]! != placed["b/3"]!,
              placed.values.allSatisfy({ (0...1).contains($0.x) && (0...1).contains($0.y) }) else {
            throw Failure("The graph layout moved its centre or left its bounds.")
        }
        let vectors = try await checkSearch(endpoint)
        try await checkExtras(endpoint, vectors: vectors)
        try await session.checkProfile()
    }
}
