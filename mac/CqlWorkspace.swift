import CCql
import Foundation

struct CqlWorkspace: Sendable {
    private struct DriverFailure: LocalizedError {
        let code: CassError
        var errorDescription: String? { String(cString: cass_error_desc(code)) }
    }
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
    }
    struct Table: Identifiable, Sendable {
        let name: String
        let ttl: String
        let graceSeconds: String
        var id: String { name }
    }
    struct Catalogue: Sendable {
        let cluster: String
        let version: String
        let tables: [Table]
    }
    struct Page: Sendable {
        var rows = QueryResult()
        var next: Data?
    }
    enum Mode: Sendable { case rows, columns, indexes, query }

    private let host: String
    private let port: Int
    private let keyspace: String
    private let user: String
    private let password: String
    private let tls: Bool
    let engine: String

    var identity: String { "\(host.contains(":") ? "[\(host)]" : host):\(port)/\(keyspace)" }

    init(_ address: String) throws {
        guard let parts = URLComponents(string: address), let scheme = parts.scheme?.lowercased(),
              ["cassandra", "scylla"].contains(scheme), let rawHost = parts.host, !rawHost.isEmpty,
              !rawHost.contains(","), parts.fragment == nil, parts.path.hasPrefix("/"),
              !parts.path.dropFirst().isEmpty, !parts.path.dropFirst().contains("/"),
              (1...65535).contains(parts.port ?? 9042),
              ["", "tls=verify-full", "tls=disable"].contains(parts.percentEncodedQuery ?? ""),
              !parts.path.unicodeScalars.contains(where: CharacterSet.controlCharacters.contains),
              !(parts.user ?? "").unicodeScalars.contains(where: CharacterSet.controlCharacters.contains),
              !(parts.password ?? "").contains("\0"),
              !(parts.user ?? "").isEmpty || (parts.password ?? "").isEmpty else {
            throw Failure("Enter a cassandra:// or scylla:// connection URI with a keyspace.")
        }
        host = rawHost.lowercased().trimmingCharacters(in: CharacterSet(charactersIn: "[]"))
        let local = host == "localhost" || host == "::1" || host == "127.0.0.1"
        guard local || parts.percentEncodedQuery != "tls=disable" else {
            throw Failure("Remote CQL endpoints require verified TLS.")
        }
        port = parts.port ?? 9042
        keyspace = String(parts.path.dropFirst())
        user = parts.user ?? ""
        password = parts.password ?? ""
        tls = !local || parts.percentEncodedQuery == "tls=verify-full"
        engine = scheme == "scylla" ? "ScyllaDB" : "Cassandra"
    }

    private static func require(_ code: CassError) throws {
        guard code == CASS_OK else { throw DriverFailure(code: code) }
    }

    private static func wait(_ pending: OpaquePointer, statement: Bool = false) throws {
        while cass_future_wait_timed(pending, 50_000) == cass_false { try Task.checkCancellation() }
        try Task.checkCancellation()
        let code = cass_future_error_code(pending)
        if statement, code == CASS_ERROR_SERVER_INVALID_QUERY || code == CASS_ERROR_SERVER_SYNTAX_ERROR {
            var message: UnsafePointer<CChar>?
            var length = 0
            cass_future_error_message(pending, &message, &length)
            let detail = string(message, length)
            if !detail.isEmpty { throw Failure(detail) }
        }
        try require(code)
    }

    private static func configureTLS(_ cluster: OpaquePointer) throws {
        guard let ssl = cass_ssl_new() else { throw Failure("Unable to initialize CQL TLS.") }
        defer { cass_ssl_free(ssl) }
        #if os(macOS)
        let path = "/etc/ssl/cert.pem"
        #else
        let path = "/etc/ssl/certs/ca-certificates.crt"
        #endif
        let source = try String(contentsOfFile: path, encoding: .utf8)
        let marker = "-----END CERTIFICATE-----"
        var trusted = 0
        for block in source.components(separatedBy: marker) {
            guard let start = block.range(of: "-----BEGIN CERTIFICATE-----")?.lowerBound else { continue }
            let pem = String(block[start...]) + marker + "\n"
            try require(cass_ssl_add_trusted_cert_n(ssl, pem, pem.utf8.count))
            trusted += 1
        }
        guard trusted > 0 else { throw Failure("The system CA bundle is empty.") }
        cass_ssl_set_verify_flags(ssl, Int32(CASS_SSL_VERIFY_PEER_CERT.rawValue | CASS_SSL_VERIFY_PEER_IDENTITY.rawValue))
        cass_cluster_set_ssl(cluster, ssl)
    }

    private func connect<T>(_ operation: (OpaquePointer) throws -> T) throws -> T {
        try Task.checkCancellation()
        guard let cluster = cass_cluster_new() else { throw Failure("Unable to initialize the CQL driver.") }
        defer { cass_cluster_free(cluster) }
        try Self.require(cass_cluster_set_contact_points(cluster, host))
        try Self.require(cass_cluster_set_port(cluster, Int32(port)))
        try Self.require(cass_cluster_set_protocol_version(cluster, 4))
        var ip = CassInet()
        if cass_inet_from_string(host, &ip) == CASS_OK { cass_cluster_set_whitelist_filtering(cluster, host) }
        cass_cluster_set_connect_timeout(cluster, 5_000)
        cass_cluster_set_request_timeout(cluster, 10_000)
        if !user.isEmpty { cass_cluster_set_credentials(cluster, user, password) }
        if tls { try Self.configureTLS(cluster) }
        guard let session = cass_session_new() else { throw Failure("Unable to initialize the CQL session.") }
        defer { cass_session_free(session) }
        guard let pending = cass_session_connect(session, cluster) else { throw Failure("Unable to connect to CQL.") }
        defer { cass_future_free(pending) }
        try Self.wait(pending)
        return try operation(session)
    }

    private func identifier(_ name: String) -> String {
        "\"" + name.replacingOccurrences(of: "\"", with: "\"\"") + "\""
    }

    private static func string(_ chars: UnsafePointer<CChar>?, _ length: Int) -> String {
        guard let chars else { return "" }
        let data = UnsafeRawBufferPointer(start: chars, count: min(length, 2400))
        return String(decoding: data, as: UTF8.self).replacingOccurrences(of: "\0", with: "\\0") +
            (length > 2400 ? "…" : "")
    }

    private static func display(_ value: OpaquePointer?, depth: Int = 0) -> String {
        guard let value, cass_value_is_null(value) == cass_false else { return "NULL" }
        guard depth < 4 else { return "…" }
        let type = cass_value_type(value)
        var text: UnsafePointer<CChar>?
        var length = 0
        if type == CASS_VALUE_TYPE_ASCII || type == CASS_VALUE_TYPE_TEXT || type == CASS_VALUE_TYPE_VARCHAR {
            if cass_value_get_string(value, &text, &length) == CASS_OK { return string(text, length) }
        }
        var tiny: Int8 = 0, small: Int16 = 0, int: Int32 = 0, date: UInt32 = 0, large: Int64 = 0
        var single: Float = 0, double: Double = 0, flag = cass_false
        var uuid = CassUuid(), inet = CassInet()
        if cass_value_get_int8(value, &tiny) == CASS_OK { return String(tiny) }
        if cass_value_get_int16(value, &small) == CASS_OK { return String(small) }
        if cass_value_get_int32(value, &int) == CASS_OK { return String(int) }
        if cass_value_get_uint32(value, &date) == CASS_OK { return String(cass_date_time_to_epoch(date, 0)) }
        if cass_value_get_int64(value, &large) == CASS_OK { return String(large) }
        if cass_value_get_float(value, &single) == CASS_OK { return String(single) }
        if cass_value_get_double(value, &double) == CASS_OK { return String(double) }
        if cass_value_get_bool(value, &flag) == CASS_OK { return flag == cass_true ? "true" : "false" }
        if cass_value_get_uuid(value, &uuid) == CASS_OK {
            var buffer = [CChar](repeating: 0, count: Int(CASS_UUID_STRING_LENGTH))
            cass_uuid_string(uuid, &buffer)
            return String(cString: buffer)
        }
        if cass_value_get_inet(value, &inet) == CASS_OK {
            var buffer = [CChar](repeating: 0, count: Int(CASS_INET_STRING_LENGTH))
            cass_inet_string(inet, &buffer)
            return String(cString: buffer)
        }
        let iterator: OpaquePointer?
        switch type {
        case CASS_VALUE_TYPE_LIST, CASS_VALUE_TYPE_SET: iterator = cass_iterator_from_collection(value)
        case CASS_VALUE_TYPE_MAP: iterator = cass_iterator_from_map(value)
        case CASS_VALUE_TYPE_TUPLE: iterator = cass_iterator_from_tuple(value)
        case CASS_VALUE_TYPE_UDT: iterator = cass_iterator_fields_from_user_type(value)
        default: iterator = nil
        }
        if let iterator {
            defer { cass_iterator_free(iterator) }
            var items: [String] = []
            while cass_iterator_next(iterator) == cass_true {
                if items.count == 12 { items.append("…"); break }
                switch type {
                case CASS_VALUE_TYPE_MAP:
                    items.append(display(cass_iterator_get_map_key(iterator), depth: depth + 1) + ": " +
                                 display(cass_iterator_get_map_value(iterator), depth: depth + 1))
                case CASS_VALUE_TYPE_UDT:
                    guard cass_iterator_get_user_type_field_name(iterator, &text, &length) == CASS_OK else { continue }
                    items.append(string(text, length) + ": " +
                                 display(cass_iterator_get_user_type_field_value(iterator), depth: depth + 1))
                default: items.append(display(cass_iterator_get_value(iterator), depth: depth + 1))
                }
            }
            let map = type == CASS_VALUE_TYPE_MAP || type == CASS_VALUE_TYPE_UDT
            return (map ? "{" : "[") + items.joined(separator: ", ") + (map ? "}" : "]")
        }
        var bytes: UnsafePointer<UInt8>?
        if cass_value_get_bytes(value, &bytes, &length) == CASS_OK {
            let prefix = UnsafeBufferPointer(start: bytes, count: bytes == nil ? 0 : min(length, 32))
            return "0x" + prefix.map { String(format: "%02X", $0) }.joined() + (length > 32 ? "…" : "") + " · \(length) bytes"
        }
        return "CQL type \(type.rawValue)"
    }

    private static func execute(_ session: OpaquePointer, _ source: String, bindings: [String] = [], token: Data? = nil) throws -> Page {
        guard let statement = cass_statement_new_n(source, source.utf8.count, bindings.count) else {
            throw Failure("Unable to initialize the CQL statement.")
        }
        defer { cass_statement_free(statement) }
        try require(cass_statement_set_paging_size(statement, 100))
        try require(cass_statement_set_consistency(statement, CASS_CONSISTENCY_LOCAL_ONE))
        for (index, value) in bindings.enumerated() {
            try require(cass_statement_bind_string_n(statement, index, value, value.utf8.count))
        }
        if let token {
            try token.withUnsafeBytes { bytes in
                try require(cass_statement_set_paging_state_token(statement, bytes.bindMemory(to: CChar.self).baseAddress, bytes.count))
            }
        }
        guard let pending = cass_session_execute(session, statement) else { throw Failure("Unable to execute CQL.") }
        defer { cass_future_free(pending) }
        try wait(pending, statement: true)
        guard let result = cass_future_get_result(pending) else { throw Failure("CQL returned no result.") }
        defer { cass_result_free(result) }
        var page = Page()
        for index in 0..<cass_result_column_count(result) {
            var name: UnsafePointer<CChar>?
            var size = 0
            try require(cass_result_column_name(result, index, &name, &size))
            page.rows.columns.append(string(name, size))
        }
        if let iterator = cass_iterator_from_result(result) {
            defer { cass_iterator_free(iterator) }
            while cass_iterator_next(iterator) == cass_true {
                try Task.checkCancellation()
                var nulls = Set<Int>()
                let row = cass_iterator_get_row(iterator)
                page.rows.rows.append(page.rows.columns.indices.map { index in
                    let value = cass_row_get_column(row, index)
                    if cass_value_is_null(value) == cass_true { nulls.insert(index) }
                    return display(value)
                })
                page.rows.nullColumns.append(nulls)
            }
        }
        if cass_result_has_more_pages(result) == cass_true {
            var bytes: UnsafePointer<CChar>?
            var size = 0
            try require(cass_result_paging_state_token(result, &bytes, &size))
            if let bytes { page.next = Data(bytes: bytes, count: size) }
        }
        return page
    }

    func discover() throws -> Catalogue {
        try connect { session in
            let key = try Self.execute(session, "SELECT keyspace_name FROM system_schema.keyspaces WHERE keyspace_name = ?", bindings: [keyspace])
            guard !key.rows.rows.isEmpty else { throw Failure("The requested keyspace is unavailable.") }
            let local = try Self.execute(session, "SELECT cluster_name, release_version FROM system.local")
            guard let server = local.rows.rows.first else { throw Failure("CQL returned no node metadata.") }
            let cluster = local.rows.isNull(row: 0, column: 0) ? "" : server[0]
            var version = server[1]
            if engine == "ScyllaDB" {
                version = "Cassandra compatibility \(version)"
                do {
                    let release = try Self.execute(session, "SELECT version FROM system.versions WHERE key = 'local'")
                    if let row = release.rows.rows.first, !release.rows.isNull(row: 0, column: 0) { version = row[0] }
                } catch let failure as DriverFailure where
                    failure.code == CASS_ERROR_SERVER_UNAUTHORIZED || failure.code == CASS_ERROR_SERVER_INVALID_QUERY {
                } catch is Failure {
                    // execute(…statement: true) reports INVALID_QUERY as Failure; the release name is optional.
                }
            }
            var tables: [Table] = []
            var token: Data?
            repeat {
                let page = try Self.execute(session, "SELECT table_name, default_time_to_live, gc_grace_seconds FROM system_schema.tables WHERE keyspace_name = ?",
                                            bindings: [keyspace], token: token)
                tables.append(contentsOf: page.rows.rows.map { Table(name: $0[0], ttl: $0[1], graceSeconds: $0[2]) })
                token = page.next
            } while token != nil
            return Catalogue(cluster: cluster, version: version, tables: tables.sorted { $0.name < $1.name })
        }
    }

    /// Cluster, version, data center and node count from the system tables, and the connected clients from
    /// system_views.clients (Cassandra 4.0+) or system.clients (ScyllaDB).
    func serverStatus() throws -> ServerOverview {
        try connect { session in
            let local = try Self.execute(session, "SELECT cluster_name, release_version, data_center, rack, partitioner, cql_version FROM system.local")
            let row = local.rows.rows.first ?? []
            func value(_ index: Int) -> String { row.count > index && !local.rows.isNull(row: 0, column: index) ? row[index] : "" }
            var peers = 0
            for table in ["system.peers_v2", "system.peers"] {
                if let page = try? Self.execute(session, "SELECT peer FROM \(table)") { peers = page.rows.rows.count; break }
            }
            let facts = ServerFacts.kept([
                ("Engine", engine), ("Cluster", value(0)), ("Version", value(1)),
                ("Data center", [value(2), value(3)].filter { !$0.isEmpty }.joined(separator: " · ")),
                ("Nodes", "\(peers + 1)"),
                ("Partitioner", value(4).split(separator: ".").last.map(String.init) ?? ""), ("CQL", value(5))
            ])
            var activity = QueryResult(columns: ["Address", "User", "Driver", "Requests", "Stage", "Keyspace"])
            var note = "This server has no clients table to read (it needs Cassandra 4.0 or later, or ScyllaDB)."
            for table in ["system_views.clients", "system.clients"] {
                do {
                    let page = try Self.execute(session, "SELECT address, port, username, driver_name, driver_version, request_count, connection_stage, keyspace_name FROM \(table)")
                    activity.rows = page.rows.rows.prefix(200).map { client in
                        ["\(client[0]):\(client[1])", client[2], [client[3], client[4]].filter { !$0.isEmpty }.joined(separator: " "),
                         client[5], client[6], client[7]]
                    }
                    note = "Clients connected to this node."
                    break
                } catch let failure as DriverFailure where failure.code == CASS_ERROR_SERVER_UNAUTHORIZED {
                    note = "This account may not read the clients table."
                    break
                } catch {
                    continue
                }
            }
            return ServerOverview(facts: facts, activity: activity, note: note)
        }
    }

    var keyspaceName: String { keyspace }

    /// The table's keys, columns and indexed columns from system_schema, for the data model card.
    func model(_ table: String) throws -> CqlModel.Model {
        try connect { session in
            var model = CqlModel.Model(table: table, columns: [], indexed: [])
            var token: Data?
            repeat {
                let page = try Self.execute(session, "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
                                            bindings: [keyspace, table], token: token)
                model.columns += page.rows.rows.map { CqlModel.Column(name: $0[0], kind: $0[1], position: Int($0[2]) ?? 0, type: $0[3], order: $0[4].lowercased()) }
                token = page.next
            } while token != nil
            // Options print as {class_name: …, target: note}; the target names the indexed column.
            for row in try Self.execute(session, "SELECT options FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?", bindings: [keyspace, table]).rows.rows {
                guard let at = row[0].range(of: "target: ") else { continue }
                let rest = row[0][at.upperBound...]
                let end = rest.range(of: ", ")?.lowerBound ?? rest.lastIndex(of: "}") ?? rest.endIndex
                let name = CqlModel.indexTarget(String(rest[..<end]))
                if !model.indexed.contains(name) { model.indexed.append(name) }
            }
            model.indexed.sort()
            return model
        }
    }

    /// Every row of a system table query, following the paging state.
    private static func all(_ session: OpaquePointer, _ source: String, bindings: [String]) throws -> [[String]] {
        var rows: [[String]] = []
        var token: Data?
        repeat {
            let page = try execute(session, source, bindings: bindings, token: token)
            rows += page.rows.rows
            token = page.next
        } while token != nil && rows.count < 100_000
        return rows
    }

    /// The keyspace's indexes and vector columns, with each table's key for labels (README, Cassandra search).
    func searchTargets() throws -> CqlSearch.Reading {
        try connect { session in
            var reading = CqlSearch.Reading(keyspace: keyspace)
            let columns = try Self.all(session, "SELECT table_name, column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ?", bindings: [keyspace])
            for row in try Self.all(session, "SELECT table_name, index_name, kind, options FROM system_schema.indexes WHERE keyspace_name = ?", bindings: [keyspace]) {
                let options = CqlSearch.options(row[3])
                reading.indexes.append(CqlSearch.Index(table: row[0], name: row[1], kind: row[2],
                                                       target: options.first { $0.0 == "target" }.map { CqlModel.indexTarget($0.1) } ?? "",
                                                       className: options.first { $0.0 == "class_name" }?.1 ?? "",
                                                       options: options.filter { $0.0 != "target" && $0.0 != "class_name" }.sorted { $0.0 < $1.0 }
                                                           .map { "\($0.0)=\($0.1)" }.joined(separator: ", ")))
            }
            reading.indexes.sort { $0.table != $1.table ? $0.table < $1.table : $0.name < $1.name }
            for table in Set(columns.map { $0[0] }).sorted() {
                let mine = columns.filter { $0[0] == table }
                func ordered(_ kind: String) -> [String] { mine.filter { $0[2] == kind }.sorted { (Int($0[3]) ?? 0) < (Int($1[3]) ?? 0) }.map { $0[1] } }
                reading.keys[table] = ordered("partition_key") + ordered("clustering")
                reading.others[table] = mine.filter { ($0[2] == "regular" || $0[2] == "static") && CqlSearch.dimensions($0[4]) == 0 }.map { $0[1] }.sorted()
                for column in mine.filter({ CqlSearch.dimensions($0[4]) > 0 }).sorted(by: { $0[1] < $1[1] }) {
                    let index = reading.indexes.first { $0.table == table && $0.target == column[1] && CqlSearch.sai($0.className) }
                    let similarity = index.flatMap { found in
                        found.options.components(separatedBy: ", ").map { $0.split(separator: "=", maxSplits: 1).map(String.init) }
                            .first { $0.first == "similarity_function" }?.last
                    } ?? "COSINE"
                    reading.vectors.append(CqlSearch.VectorColumn(table: table, column: column[1], dimensions: CqlSearch.dimensions(column[4]),
                                                                  index: index?.name ?? "", similarity: index == nil ? "" : similarity.uppercased()))
                }
            }
            return reading
        }
    }

    /// The rows nearest a vector by ORDER BY … ANN OF, scored by the similarity the column's SAI index uses (README,
    /// Cassandra search). Read at LOCAL_ONE, as ANN requires.
    func searchVector(_ reading: CqlSearch.Reading, _ target: CqlSearch.VectorColumn, text: String, limit: Int) throws -> SearchHits.Search {
        guard !target.index.isEmpty else { throw Failure("\(target.table).\(target.column) has no storage-attached index; ANN OF needs one.") }
        let values = try SearchHits.parseVector(text)
        if target.dimensions > 0 && values.count != target.dimensions {
            throw Failure("\(target.column) holds vectors of \(SearchHits.grouped(target.dimensions)) numbers; this one has \(SearchHits.grouped(values.count)).")
        }
        let literal = CqlSearch.literal(values)
        let keys = reading.keys[target.table] ?? []
        let shown = Array((reading.others[target.table] ?? []).prefix(4))
        let started = ContinuousClock.now
        let page: Page = try connect { session in
            do {
                return try Self.execute(session, "SELECT \(CqlSearch.scoreFunction(target.similarity))(\(identifier(target.column)), \(literal)) AS score" +
                                        (keys + shown).map { ", " + identifier($0) }.joined() +
                                        " FROM \(identifier(keyspace)).\(identifier(target.table)) ORDER BY \(identifier(target.column)) ANN OF \(literal) LIMIT \(min(max(limit, 1), 100))")
            } catch let error as Failure {
                throw Failure("The server couldn't run that search: \(error.errorDescription ?? "")")
            }
        }
        let hits = page.rows.rows.enumerated().map { index, row -> SearchHits.Hit in
            func value(_ column: Int) -> String { page.rows.isNull(row: index, column: column) ? "" : row[column] }
            let label = keys.indices.map { value(1 + $0) }.joined(separator: " · ")
            let fields = shown.enumerated().map { (name: $1, value: SearchHits.clipped(value(1 + keys.count + $0))) }
            return SearchHits.Hit(label: label, score: Double(row[0]) ?? 0, fields: fields, key: label)
        }
        let elapsed = started.duration(to: .now)
        return SearchHits.Search(kind: "Vector", target: "\(target.table).\(target.column)", query: text.trimmingCharacters(in: .whitespacesAndNewlines),
                                 measure: CqlSearch.scoreFunction(target.similarity).replacingOccurrences(of: "_", with: " "), lowerIsCloser: false, hits: hits,
                                 milliseconds: Double(elapsed.components.seconds) * 1000 + Double(elapsed.components.attoseconds) / 1e15)
    }

    /// The Search sheet's read: indexes and vector columns, and the nearest rows of the chosen column when there's a vector.
    func search(target: String, text: String) throws -> SearchRead {
        let reading = try searchTargets()
        let names = reading.vectors.map(CqlSearch.targetName)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        if let chosen, let column = reading.vectors.first(where: { CqlSearch.targetName($0) == chosen }), !text.isEmpty {
            found = try searchVector(reading, column, text: text, limit: SearchHits.defaultLimit)
        }
        return SearchRead(targets: names, target: chosen ?? "", report: CqlSearch.report(reading, search: found, note: ""))
    }

    /// Search: Cassandra's cowboy_search keyspace (cql-search.cql) has SAI indexes and vector columns; ScyllaDB 6 has
    /// neither, so its fixture keyspace lists the ordinary index on note and explains vectors.
    private static func checkSearch(_ session: CqlWorkspace, _ address: String) throws {
        let plain = try session.searchTargets()
        guard plain.vectors.isEmpty, plain.indexes.contains(where: { $0.table == "shipments" && $0.target == "note" && !sai($0.className) }),
              CqlSearch.report(plain, search: nil, note: "").caption == CqlSearch.noVectors else {
            throw Failure("\(session.engine) indexes were read wrongly: \(plain.indexes.map { "\($0.table).\($0.name):\($0.target):\($0.className)" })")
        }
        if session.engine == "Cassandra" {
            let searching = try CqlWorkspace(address.replacingOccurrences(of: "/cowboy_cql_fixture", with: "/cowboy_search"))
            let targets = try searching.searchTargets()
            guard targets.vectors == [CqlSearch.VectorColumn(table: "cargo", column: "embedding", dimensions: 3, index: "cargo_embedding", similarity: "COSINE"),
                                      CqlSearch.VectorColumn(table: "loose", column: "embedding", dimensions: 2, index: "", similarity: "")],
                  targets.indexes.filter({ sai($0.className) }).count == 2, targets.keys["cargo"] == ["id"], targets.others["cargo"] == ["kind", "title"] else {
                throw Failure("Cassandra vector columns were read wrongly: \(targets.vectors) \(targets.indexes.map { "\($0.name):\($0.className)" })")
            }
            let near = try searching.searchVector(targets, targets.vectors[0], text: "[0, 1, 0]", limit: 3)
            let report = CqlSearch.report(targets, search: near, note: "")
            guard near.kind == "Vector", near.measure == "similarity cosine", !near.lowerIsCloser, near.hits.map(\.label) == ["east", "northeast", "north"],
                  abs(near.hits[0].score - 1) < 1e-4, near.hits[2].score < near.hits[1].score,
                  near.hits[0].fields.contains(where: { $0.name == "title" && $0.value == "dry crate east" }),
                  report.sections[0].table.rows.count == 3, report.sections[1].table.rows.count == 2 else {
                throw Failure("Cassandra vector search was wrong: \(near.hits.map { "\($0.label)=\($0.score)" })")
            }
            for column in [targets.vectors[0], targets.vectors[1]] where (try? searching.searchVector(targets, column, text: "[1, 0]", limit: 3)) != nil {
                throw Failure("Cassandra accepted an impossible search on \(column.table).")
            }
        }
        guard CqlSearch.dimensions("vector<float, 768>") == 768, CqlSearch.dimensions("list<float>") == 0,
              CqlSearch.scoreFunction("DOT_PRODUCT") == "similarity_dot_product", CqlSearch.literal([1, -0.5]) == "[1, -0.5]" else {
            throw Failure("CQL vector helpers were wrong.")
        }
    }

    private static func sai(_ className: String) -> Bool { CqlSearch.sai(className) }

    /// Runs one read-only query with tracing on and reads back what the server recorded in system_traces (README,
    /// Cassandra tracing), waiting briefly for the trace to be written.
    func trace(_ source: String) throws -> CqlTrace.Trace {
        try Self.validate(source)
        return try connect { session in
            _ = try Self.execute(session, "USE \(identifier(keyspace))")
            guard let statement = cass_statement_new_n(source, source.utf8.count, 0) else { throw Failure("Unable to initialize the CQL statement.") }
            defer { cass_statement_free(statement) }
            try Self.require(cass_statement_set_paging_size(statement, 100))
            try Self.require(cass_statement_set_consistency(statement, CASS_CONSISTENCY_LOCAL_ONE))
            try Self.require(cass_statement_set_tracing(statement, cass_true))
            guard let pending = cass_session_execute(session, statement) else { throw Failure("Unable to execute CQL.") }
            defer { cass_future_free(pending) }
            try Self.wait(pending, statement: true)
            var id = CassUuid()
            try Self.require(cass_future_tracing_id(pending, &id))
            var text = [CChar](repeating: 0, count: Int(CASS_UUID_STRING_LENGTH))
            cass_uuid_string(id, &text)
            let uuid = String(cString: text)
            var trace = CqlTrace.Trace(coordinator: "", durationMicros: 0, request: "", started: "", events: [])
            do {
                for _ in 0..<30 {
                    let sessions = try Self.execute(session, "SELECT coordinator, duration, request, started_at FROM system_traces.sessions WHERE session_id = \(uuid)")
                    if let row = sessions.rows.rows.first, !sessions.rows.isNull(row: 0, column: 1) {
                        trace.coordinator = row[0]; trace.durationMicros = Int64(row[1]) ?? 0; trace.request = row[2]; trace.started = row[3]
                        break
                    }
                    Thread.sleep(forTimeInterval: 0.15)
                }
                var token: Data?
                repeat {
                    let page = try Self.execute(session, "SELECT source, thread, source_elapsed, activity FROM system_traces.events WHERE session_id = \(uuid)", token: token)
                    trace.events += page.rows.rows.map { CqlTrace.Event(source: $0[0], thread: $0[1], elapsed: Int64($0[2]) ?? 0, activity: $0[3]) }
                    token = page.next
                } while token != nil
            } catch let failure as DriverFailure where failure.code == CASS_ERROR_SERVER_UNAUTHORIZED {
                throw Failure("The query ran, but reading its trace needs SELECT on system_traces.sessions and system_traces.events for this account.")
            }
            guard !trace.coordinator.isEmpty || !trace.events.isEmpty else { throw Failure("The server did not record a trace for this query.") }
            return trace
        }
    }

    func read(_ mode: Mode, source: String, token: Data? = nil) throws -> Page {
        if mode == .query { try Self.validate(source) }
        return try connect { session in
            switch mode {
            case .rows:
                return try Self.execute(session, "SELECT * FROM \(identifier(keyspace)).\(identifier(source))", token: token)
            case .columns:
                return try Self.execute(session, "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
                                        bindings: [keyspace, source], token: token)
            case .indexes:
                return try Self.execute(session, #"SELECT index_name AS "Index", kind AS "Kind", options AS "Target and options" FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?"#,
                                        bindings: [keyspace, source], token: token)
            case .query:
                _ = try Self.execute(session, "USE \(identifier(keyspace))")
                return try Self.execute(session, source, token: token)
            }
        }
    }

    static func validate(_ source: String) throws {
        let error = Failure("Run one read-only CQL SELECT statement.")
        let bytes = Array(source.utf8)
        guard !bytes.isEmpty, bytes.count <= 128 * 1024, !bytes.contains(0) else { throw error }
        var index = 0, started = false, ended = false
        func at(_ first: UInt8, _ second: UInt8) -> Bool {
            index + 1 < bytes.count && bytes[index] == first && bytes[index + 1] == second
        }
        while index < bytes.count {
            let byte = bytes[index]
            if [UInt8(9), 10, 12, 13, 32].contains(byte) { index += 1; continue }
            if at(45, 45) || at(47, 47) {
                while index < bytes.count && bytes[index] != 10 && bytes[index] != 13 { index += 1 }
                continue
            }
            let comment = at(47, 42)
            if comment || (started && !ended && at(36, 36)) {
                let close: (UInt8, UInt8) = comment ? (42, 47) : (36, 36)
                index += 2
                while index < bytes.count && !at(close.0, close.1) { index += 1 }
                guard index < bytes.count else { throw error }
                index += 2
                continue
            }
            guard !ended else { throw error }
            if !started {
                guard index + 6 <= bytes.count,
                      String(decoding: bytes[index..<(index + 6)], as: UTF8.self).lowercased() == "select" else { throw error }
                index += 6
                if index < bytes.count {
                    let next = bytes[index]
                    guard !(65...90).contains(next), !(97...122).contains(next), !(48...57).contains(next), next != 95 else { throw error }
                }
                started = true
                continue
            }
            if byte == 59 { ended = true }
            index += 1
            if byte == 39 || byte == 34 {
                while true {
                    while index < bytes.count && bytes[index] != byte { index += 1 }
                    guard index < bytes.count else { throw error }
                    index += 1
                    if index == bytes.count || bytes[index] != byte { break }
                    index += 1
                }
            }
        }
        guard started else { throw error }
    }

    static func check() throws {
        try validate("/* fixture */ SELECT * FROM shipments WHERE note = 'a;''b'; -- trailing")
        for query in ["DELETE FROM shipments", "SELECT * FROM shipments; TRUNCATE shipments", "SELECT 'unclosed"]
            where (try? validate(query)) != nil { throw Failure("The CQL guard accepted a prohibited statement.") }
        // The WHERE check: what Cassandra would refuse, explained before the query is sent.
        func key(_ name: String, _ kind: String, _ position: Int, _ order: String = "none") -> CqlModel.Column {
            CqlModel.Column(name: name, kind: kind, position: position, type: "int", order: order)
        }
        let composite = CqlModel.Model(table: "legs", columns: [key("a", "partition_key", 0), key("b", "partition_key", 1), key("c1", "clustering", 0, "asc"),
                                                                key("c2", "clustering", 1, "desc"), key("s", "static", -1), key("note", "regular", -1),
                                                                key("tagged", "regular", -1)], indexed: ["tagged"])
        for (query, expected) in [
            ("SELECT * FROM legs WHERE a = 1 AND b = 2", ""), ("SELECT * FROM fleet.legs WHERE a = 1 AND b IN (2, 3) AND c1 = 1 AND c2 > 3", ""),
            ("SELECT * FROM legs", ""), ("SELECT * FROM legs WHERE token(a, b) > 0", ""), ("SELECT * FROM legs WHERE note = 'x' ALLOW FILTERING", ""),
            ("SELECT * FROM legs WHERE tagged = 1", ""), ("SELECT * FROM other WHERE note = 1", ""), ("SELECT * FROM legs WHERE (c1, c2) > (1, 2)", ""),
            ("SELECT * FROM legs WHERE a = 1", "partition key needs every column: b"),
            (#"SELECT * FROM "legs" WHERE a = 1 AND b = 2 AND c2 = 3"#, "has to be restricted before c2"),
            ("SELECT * FROM legs WHERE a = 1 AND b = 2 AND c1 > 1 AND c2 = 3", "After a range on c1"),
            ("SELECT * FROM legs WHERE c1 = 1", "Without the partition key"),
            ("select * from LEGS where A = 1 and B = 2 and NOTE = 'where c1 = 1' -- and c2 = 2", "note isn't part of the primary key")
        ] {
            let problem = CqlModel.check(composite, query)
            guard expected.isEmpty ? problem.isEmpty : problem.contains(expected) else { throw Failure("The CQL WHERE check was wrong for \(query): \(problem)") }
        }
        guard CqlModel.indexTarget("values(tags)") == "tags", CqlModel.indexTarget(#""Note""#) == "Note",
              CqlModel.target(#"SELECT x FROM "Fleet".legs"#) == ("Fleet", "legs"),
              CqlModel.partitionQuery(composite) == "SELECT * FROM legs WHERE a = ? AND b = ?",
              CqlModel.report(composite, defaultTtl: 60, graceSeconds: 0).sections[0].table.rows.count >= 8 else {
            throw Failure("CQL index targets, query targets or the data model card were wrong.")
        }
        let traced = CqlTrace.report(CqlTrace.Trace(coordinator: "10.0.0.1", durationMicros: 1200, request: "Execute CQL3 query", started: "now", events: [
            .init(source: "10.0.0.1", thread: "Native-1", elapsed: 10, activity: "Parsing"),
            .init(source: "10.0.0.2", thread: "Read-1", elapsed: 300, activity: "Read 3 live rows and 412 tombstone cells"),
            .init(source: "10.0.0.2", thread: "Read-1", elapsed: 500, activity: "Merged data from memtables and 2 sstables"),
            .init(source: "10.0.0.1", thread: "Native-1", elapsed: 900, activity: "Sending response")]))
        guard traced.facts.contains(where: { $0.name == "Tombstones read" && $0.value == "412" }),
              traced.facts.contains(where: { $0.name == "SSTables merged" && $0.value == "2" }),
              traced.figure?.marks.contains(where: { $0.role == "accent" }) == true, traced.sections[0].table.rows.count == 4 else {
            throw Failure("The CQL trace report was wrong.")
        }
        guard let address = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_CQL_URI"] else {
            print("CQL read-only statement guard passed.")
            return
        }
        let session = try CqlWorkspace(address)
        let catalogue = try session.discover()
        let tables = catalogue.tables
        let schema = try session.read(.columns, source: "shipments")
        let indexes = try session.read(.indexes, source: "shipments")
        let unindexed = try session.read(.indexes, source: "warehouses")
        let first = try session.read(.rows, source: "shipments")
        let last = try session.read(.rows, source: "shipments", token: first.next)
        let query = "SELECT sequence FROM shipments WHERE depot = 'western'"
        let queryFirst = try session.read(.query, source: query)
        let queryLast = try session.read(.query, source: query, token: queryFirst.next)
        do {
            _ = try session.read(.query, source: "SELECT unknown_column FROM shipments")
            throw Failure("A CQL SELECT accepted a nonexistent column.")
        } catch let error as Failure where error.localizedDescription.contains("unknown_column") {}
        let typed = try session.read(.query, source: "SELECT packet,tags,note,ttl(packet) FROM shipments WHERE depot='western' AND sequence=1")
        guard (session.engine != "Cassandra" || !catalogue.cluster.isEmpty), !catalogue.version.isEmpty,
              tables.map(\.name) == ["shipments", "warehouses"], tables[0].ttl == "3600", tables[0].graceSeconds == "864000",
              schema.rows.rows.contains(where: { $0[0] == "depot" && $0[1] == "partition_key" }),
              schema.rows.rows.contains(where: { $0[0] == "sequence" && $0[1] == "clustering" }),
              indexes.rows.columns == ["Index", "Kind", "Target and options"], indexes.rows.rows.count == 1,
              indexes.rows.rows[0][0] == "shipment_note_idx", !indexes.rows.rows[0][1].isEmpty,
              indexes.rows.rows[0][2].contains("target: note"), unindexed.rows.columns == indexes.rows.columns,
              unindexed.rows.rows.isEmpty, unindexed.next == nil,
              first.rows.rows.count == 100, first.next != nil, last.rows.rows.count == 5, last.next == nil,
              queryFirst.rows.rows.count == 100, queryFirst.rows.rows.first == ["1"], queryFirst.next != nil,
              queryLast.rows.rows.count == 5, queryLast.rows.rows.first == ["101"], queryLast.next == nil,
              let row = typed.rows.rows.first, row[0] == "0xFF0009 · 3 bytes", row[1] == "[cold, checked]",
              typed.rows.isNull(row: 0, column: 2), (Int(row[3]) ?? 0) > 0 else {
            throw Failure("CQL schema, paging or typed values failed.")
        }
        if session.engine == "ScyllaDB" {
            let readable = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SCYLLA_VERSION"] != nil
            guard catalogue.version.hasPrefix(readable ? "6.2" : "Cassandra compatibility ") else {
                throw Failure("ScyllaDB version visibility was reported incorrectly.")
            }
        }
        // The data model of the fixture table, and a traced read of one partition.
        let shape = try session.model("shipments")
        guard shape.partition.map(\.name) == ["depot"], shape.clustering.count == 1, shape.clustering[0].order == "asc",
              shape.regular.map(\.name) == ["note", "packet", "tags"], shape.indexed == ["note"],
              CqlModel.check(shape, "SELECT * FROM shipments WHERE sequence = 3").contains("Without the partition key"),
              CqlModel.check(shape, "SELECT * FROM shipments WHERE note = 'Shipment 3'").isEmpty else {
            throw Failure("The CQL data model was read wrongly.")
        }
        let liveTrace = try session.trace("SELECT * FROM shipments WHERE depot = 'western' LIMIT 5")
        guard !liveTrace.events.isEmpty, liveTrace.durationMicros > 0, CqlTrace.report(liveTrace).figure != nil else { throw Failure("The CQL trace was empty.") }
        try checkSearch(session, address)
        print("\(session.engine) table discovery, key metadata, paging, typed values, data model and tracing passed.")
    }
}
