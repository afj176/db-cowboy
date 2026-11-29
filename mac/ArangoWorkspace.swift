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
            try Self.verify(response)
            guard data.count <= Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
            body = data
            #else
            let (bytes, response) = try await Self.session.bytes(for: request)
            try Self.verify(response)
            var data = Data()
            for try await byte in bytes {
                guard data.count < Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
                data.append(byte)
            }
            body = data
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

    private static func verify(_ response: URLResponse) throws {
        guard let http = response as? HTTPURLResponse else { throw Failure("ArangoDB returned an unexpected response.") }
        if http.statusCode == 401 || http.statusCode == 403 {
            throw Failure("ArangoDB denied access. Check the account and database permissions.")
        }
        if !(200...299).contains(http.statusCode) {
            throw Failure("ArangoDB declined the request (HTTP \(http.statusCode)).")
        }
        if http.expectedContentLength > Self.responseLimit {
            throw Failure("The ArangoDB response exceeded the preview limit.")
        }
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

    static func check() async throws {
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
    }
}
