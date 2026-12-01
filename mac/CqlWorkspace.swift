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
    /// The consistency level for reads of table data (rows, queries, traces, write times); see CqlCells.levels.
    var readConsistency = "LOCAL_ONE"
    /// Each table's columns, kinds and types as row edits last read them, shared by every copy of this workspace.
    let shapes = CqlShapeCache()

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
        while cass_future_wait_timed(pending, 50_000) == cass_false {
            if Task.isCancelled {
                // Freeing a session while its connect or request is still in flight can block for good inside the driver,
                // so a cancelled read lets the call finish first; the connect and request timeouts (5 s, 10 s) bound it.
                cass_future_wait(pending)
                break
            }
        }
        try Task.checkCancellation()
        let code = cass_future_error_code(pending)
        if statement, code == CASS_ERROR_SERVER_INVALID_QUERY || code == CASS_ERROR_SERVER_SYNTAX_ERROR || code == CASS_ERROR_SERVER_UNAVAILABLE {
            var message: UnsafePointer<CChar>?
            var length = 0
            cass_future_error_message(pending, &message, &length)
            let detail = string(message, length)
            let advice = code == CASS_ERROR_SERVER_UNAVAILABLE ? ": not enough replicas are up. Choose a lower read consistency." : ""
            if !detail.isEmpty { throw Failure(detail + advice) }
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

    private static func execute(_ session: OpaquePointer, _ source: String, bindings: [String] = [], token: Data? = nil,
                                consistency: CassConsistency = CASS_CONSISTENCY_LOCAL_ONE) throws -> Page {
        guard let statement = cass_statement_new_n(source, source.utf8.count, bindings.count) else {
            throw Failure("Unable to initialize the CQL statement.")
        }
        defer { cass_statement_free(statement) }
        try require(cass_statement_set_paging_size(statement, 100))
        try require(cass_statement_set_consistency(statement, consistency))
        try fallThrough(statement, consistency)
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

    /// At a level other than LOCAL_ONE, report the server's own "cannot achieve consistency" rather than retrying on
    /// another host and ending with "no hosts available".
    private static func fallThrough(_ statement: OpaquePointer, _ consistency: CassConsistency) throws {
        guard consistency != CASS_CONSISTENCY_LOCAL_ONE, let policy = cass_retry_policy_fallthrough_new() else { return }
        defer { cass_retry_policy_free(policy) }
        try require(cass_statement_set_retry_policy(statement, policy))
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
            // ScyllaDB's system.clients has no request_count or keyspace_name.
            for (table, full) in [("system_views.clients", true), ("system.clients", false)] {
                do {
                    let columns = full ? "request_count, connection_stage, keyspace_name" : "connection_stage"
                    let page = try Self.execute(session, "SELECT address, port, username, driver_name, driver_version, \(columns) FROM \(table)")
                    activity.rows = page.rows.rows.prefix(200).map { client in
                        let driver = [client[3], client[4]].filter { !$0.isEmpty }.joined(separator: " ")
                        return full ? ["\(client[0]):\(client[1])", client[2], driver, client[5], client[6], client[7]]
                            : ["\(client[0]):\(client[1])", client[2], driver, "", client[5], ""]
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

    /// similarity_function from an SAI index's options ("key=value, key=value"), if it names one.
    static func similarityFunction(_ options: String) -> String? {
        for option in options.components(separatedBy: ", ") {
            let parts = option.split(separator: "=", maxSplits: 1).map(String.init)
            if parts.count == 2 && parts[0] == "similarity_function" { return parts[1] }
        }
        return nil
    }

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
                    let similarity = index.flatMap { Self.similarityFunction($0.options) } ?? "COSINE"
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

    // MARK: Cluster, hot spots, node health, options, schema objects and write times

    static func consistency(_ level: String) -> CassConsistency {
        switch level {
        case "ONE": CASS_CONSISTENCY_ONE
        case "TWO": CASS_CONSISTENCY_TWO
        case "THREE": CASS_CONSISTENCY_THREE
        case "QUORUM": CASS_CONSISTENCY_QUORUM
        case "LOCAL_QUORUM": CASS_CONSISTENCY_LOCAL_QUORUM
        case "ALL": CASS_CONSISTENCY_ALL
        default: CASS_CONSISTENCY_LOCAL_ONE
        }
    }

    /// A value as the workspace shows it, or empty when the column is missing or null.
    private static func cell(_ row: OpaquePointer?, _ column: String) -> String {
        guard let value = cass_row_get_column_by_name(row, column), cass_value_is_null(value) == cass_false else { return "" }
        return display(value)
    }

    /// Every row of a statement, page by page, handed to read with the raw driver row (for counts and tuples).
    private static func eachRow(_ session: OpaquePointer, _ source: String, bindings: [String] = [], limit: Int = 100_000,
                                _ read: (OpaquePointer?) throws -> Void) throws {
        var token: Data?
        var seen = 0
        repeat {
            guard let statement = cass_statement_new_n(source, source.utf8.count, bindings.count) else { throw Failure("Unable to initialize the CQL statement.") }
            defer { cass_statement_free(statement) }
            try require(cass_statement_set_paging_size(statement, 1000))
            try require(cass_statement_set_consistency(statement, CASS_CONSISTENCY_LOCAL_ONE))
            for (index, value) in bindings.enumerated() { try require(cass_statement_bind_string_n(statement, index, value, value.utf8.count)) }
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
            if let iterator = cass_iterator_from_result(result) {
                defer { cass_iterator_free(iterator) }
                while seen < limit, cass_iterator_next(iterator) == cass_true {
                    try Task.checkCancellation()
                    seen += 1
                    try read(cass_iterator_get_row(iterator))
                }
            }
            token = nil
            if seen < limit, cass_result_has_more_pages(result) == cass_true {
                var bytes: UnsafePointer<CChar>?
                var size = 0
                try require(cass_result_paging_state_token(result, &bytes, &size))
                if let bytes { token = Data(bytes: bytes, count: size) }
            }
        } while token != nil
    }

    private static func denied(_ error: Error) -> Bool { (error as? DriverFailure)?.code == CASS_ERROR_SERVER_UNAUTHORIZED }

    /// Every node with its data center, rack, release, tokens, host ID and schema version, and on ScyllaDB the tablets of
    /// each table from system.tablets (README, Cassandra cluster).
    func topology() throws -> CqlCluster.Reading {
        try connect { session in
            var reading = CqlCluster.Reading(engine: engine, keyspace: keyspace)
            func node(_ row: OpaquePointer?, _ address: String, local: Bool) -> CqlCluster.Node {
                var tokens = 0
                if let value = cass_row_get_column_by_name(row, "tokens"), cass_value_is_null(value) == cass_false { tokens = Int(cass_value_item_count(value)) }
                return CqlCluster.Node(address: address, dataCenter: Self.cell(row, "data_center"), rack: Self.cell(row, "rack"), version: Self.cell(row, "release_version"),
                                       tokens: tokens, hostId: Self.cell(row, "host_id"), schemaVersion: Self.cell(row, "schema_version"), local: local)
            }
            try Self.eachRow(session, "SELECT broadcast_address, listen_address, data_center, rack, release_version, tokens, host_id, schema_version FROM system.local WHERE key = 'local'") { row in
                var address = Self.cell(row, "broadcast_address")
                if address.isEmpty { address = Self.cell(row, "listen_address") }
                reading.nodes.append(node(row, address.isEmpty ? host : address, local: true))
            }
            for table in ["system.peers_v2", "system.peers"] {
                do {
                    var peers: [CqlCluster.Node] = []
                    try Self.eachRow(session, "SELECT peer, data_center, rack, release_version, tokens, host_id, schema_version FROM \(table)", limit: 1000) { row in
                        peers.append(node(row, Self.cell(row, "peer"), local: false))
                    }
                    reading.nodes += peers
                    break
                } catch is Failure { continue }
            }
            guard engine == "ScyllaDB" else { reading.tabletNote = CqlCluster.cassandraTablets; return reading }
            do {
                var tablets: [String: CqlCluster.TabletTable] = [:]
                try Self.eachRow(session, "SELECT keyspace_name, table_name, replicas FROM system.tablets", limit: 200_000) { row in
                    let space = Self.cell(row, "keyspace_name"), name = Self.cell(row, "table_name")
                    let key = space + "\u{1}" + name
                    var entry = tablets[key] ?? CqlCluster.TabletTable(keyspace: space, table: name, tablets: 0, replicas: [:])
                    entry.tablets += 1
                    if let replicas = cass_row_get_column_by_name(row, "replicas"), cass_value_is_null(replicas) == cass_false,
                       let items = cass_iterator_from_collection(replicas) {
                        defer { cass_iterator_free(items) }
                        while cass_iterator_next(items) == cass_true {
                            guard let pair = cass_iterator_from_tuple(cass_iterator_get_value(items)) else { continue }
                            defer { cass_iterator_free(pair) }
                            if cass_iterator_next(pair) == cass_true { entry.replicas[Self.display(cass_iterator_get_value(pair)), default: 0] += 1 }
                        }
                    }
                    tablets[key] = entry
                }
                reading.tablets = tablets.keys.sorted().compactMap { tablets[$0] }
                if reading.tablets.isEmpty { reading.tabletNote = CqlCluster.noTablets }
            } catch let error where Self.denied(error) {
                reading.tabletNote = CqlCluster.denied("system.tablets")
            } catch is Failure {
                reading.tabletNote = "This ScyllaDB has no system.tablets; tablets need ScyllaDB 6.0 or later."
            }
            return reading
        }
    }

    /// ScyllaDB's records of large partitions, rows and cells in this keyspace (README, Cassandra hot spots).
    func hotSpots() throws -> CqlCluster.Spots {
        var spots = CqlCluster.Spots(engine: engine, keyspace: keyspace)
        guard engine == "ScyllaDB" else { return spots }
        return try connect { session in
            var refused: [String] = []
            for (table, kind, size) in [("large_partitions", "partition", "partition_size"), ("large_rows", "row", "row_size"), ("large_cells", "cell", "cell_size")] {
                do {
                    try Self.eachRow(session, "SELECT * FROM system.\(table)", limit: 5000) { row in
                        guard Self.cell(row, "keyspace_name") == keyspace else { spots.elsewhere += 1; return }
                        spots.items.append(CqlCluster.Spot(kind: kind, table: Self.cell(row, "table_name"), size: Int64(Self.cell(row, size)) ?? 0,
                                                           partition: Self.cell(row, "partition_key"), clustering: Self.cell(row, "clustering_key"),
                                                           column: Self.cell(row, "column_name"), rows: Int64(Self.cell(row, "rows")) ?? 0,
                                                           written: Self.cell(row, "compaction_time")))
                    }
                } catch let error where Self.denied(error) {
                    refused.append("system.\(table)")
                } catch is Failure {
                    spots.note = "This ScyllaDB has no system.\(table)."
                }
            }
            if !refused.isEmpty { spots.note = CqlCluster.denied(refused.joined(separator: ", ")) }
            return spots
        }
    }

    /// Thread pools, caches, running compactions and clients from Cassandra 4.0+ virtual tables, or ScyllaDB's
    /// system.clients and system.runtime_info (README, Cassandra node health).
    func health() throws -> CqlCluster.Health {
        try connect { session in
            var health = CqlCluster.Health(engine: engine)
            func read(_ key: String, _ source: String, _ columns: String) throws -> QueryResult? {
                do {
                    var rows = QueryResult()
                    var token: Data?
                    repeat {
                        let page = try Self.execute(session, "SELECT \(columns) FROM \(source)", token: token)
                        rows.columns = page.rows.columns
                        rows.rows += page.rows.rows
                        rows.nullColumns += page.rows.nullColumns
                        token = page.next
                    } while token != nil && rows.rows.count < 100_000
                    return rows
                } catch let error where Self.denied(error) {
                    health.notes[key] = CqlCluster.denied(source)
                } catch is Failure {
                    health.notes[key] = CqlCluster.missing(source, engine: engine)
                }
                return nil
            }
            if engine == "ScyllaDB" {
                health.notes["pools"] = "ScyllaDB has no thread pool table: it runs one thread per core and schedules work itself."
                health.notes["caches"] = "ScyllaDB has no caches table; its row cache counters are under Runtime."
                health.notes["tasks"] = "ScyllaDB has no virtual table of running compactions; nodetool compactionstats lists them."
                // ScyllaDB's system.clients has no request counts.
                health.clients = try read("clients", "system.clients", "username, driver_name, driver_version, shard_id")
                health.runtime = try read("runtime", "system.runtime_info", "group, item, value")
            } else {
                health.pools = try read("pools", "system_views.thread_pools", "name, active_tasks, active_tasks_limit, blocked_tasks, blocked_tasks_all_time, completed_tasks, pending_tasks")
                health.caches = try read("caches", "system_views.caches", "name, capacity_bytes, entry_count, hit_ratio, request_count, size_bytes")
                health.tasks = try read("tasks", "system_views.sstable_tasks", "keyspace_name, table_name, kind, progress, total, unit")
                health.clients = try read("clients", "system_views.clients", "username, driver_name, driver_version, request_count")
            }
            return health
        }
    }

    /// A table's options from system_schema.tables (and scylla_tables), with its keyspace's replication (README,
    /// Cassandra schema).
    func options(_ table: String) throws -> CqlSchema.Options {
        try connect { session in
            var options = CqlSchema.Options(engine: engine, keyspace: keyspace, table: table)
            func add(_ source: String, _ label: String) throws {
                let page = try Self.execute(session, "SELECT * FROM \(source) WHERE keyspace_name = ? AND table_name = ?", bindings: [keyspace, table])
                guard let row = page.rows.rows.first else { return }
                for (index, name) in page.rows.columns.enumerated() where name != "keyspace_name" && name != "table_name" {
                    let value = page.rows.isNull(row: 0, column: index) ? "" : row[index]
                    options.values.append(CqlSchema.Option(name: name, value: value, source: label))
                }
            }
            try add("system_schema.tables", "")
            guard !options.values.isEmpty else { throw Failure("\(table) is no longer in system_schema.tables.") }
            let space = try Self.execute(session, "SELECT replication, durable_writes FROM system_schema.keyspaces WHERE keyspace_name = ?", bindings: [keyspace])
            if let row = space.rows.rows.first {
                options.replication = row[0]
                options.durableWrites = row[1] == "true" ? "Yes" : "No"
            }
            if engine == "ScyllaDB" {
                do {
                    try add("system_schema.scylla_tables", "ScyllaDB")
                    let tablets = try Self.execute(session, "SELECT initial_tablets FROM system_schema.scylla_keyspaces WHERE keyspace_name = ?", bindings: [keyspace])
                    if let row = tablets.rows.rows.first, !tablets.rows.isNull(row: 0, column: 0) {
                        options.tablets = row[0] == "0" ? "On" : "On, starting with \(row[0])"
                    } else {
                        options.tablets = "Off: this keyspace uses vnodes"
                    }
                } catch is Failure {}
            }
            return options
        }
    }

    /// The keyspace's types, materialized views, functions and aggregates, and its DESCRIBE output (README, Cassandra schema).
    func objects() throws -> CqlSchema.Objects {
        try connect { session in
            var objects = CqlSchema.Objects(engine: engine, keyspace: keyspace)
            func rows(_ source: String) throws -> [[String]] { try Self.all(session, source, bindings: [keyspace]) }
            for row in try rows("SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?") {
                objects.types.append(CqlSchema.UserType(name: row[0], fields: CqlSchema.pairs(CqlSchema.items(row[1]), CqlSchema.items(row[2]))))
            }
            for row in try rows("SELECT view_name, base_table_name, where_clause, include_all_columns FROM system_schema.views WHERE keyspace_name = ?") {
                objects.views.append(CqlSchema.View(name: row[0], base: row[1], whereClause: row[2], allColumns: row[3] == "true"))
            }
            let functionQuery = "SELECT function_name, argument_names, argument_types, return_type, language, called_on_null_input, body FROM system_schema.functions WHERE keyspace_name = ?"
            for row in try rows(functionQuery) {
                objects.functions.append(CqlSchema.Function(name: row[0], arguments: CqlSchema.pairs(CqlSchema.items(row[1]), CqlSchema.items(row[2])),
                                                            returns: row[3], language: row[4], calledOnNull: row[5] == "true", body: row[6]))
            }
            let aggregateQuery = "SELECT aggregate_name, argument_types, state_func, state_type, final_func, initcond, return_type FROM system_schema.aggregates WHERE keyspace_name = ?"
            for row in try rows(aggregateQuery) {
                let shown = row.map { $0 == "NULL" ? "" : $0 }
                objects.aggregates.append(CqlSchema.Aggregate(name: shown[0], arguments: CqlSchema.items(shown[1]).joined(separator: ", "), stateFunction: shown[2],
                                                              stateType: shown[3], finalFunction: shown[4], initialState: shown[5], returns: shown[6]))
            }
            do {
                try Self.eachRow(session, "DESCRIBE KEYSPACE \(identifier(keyspace))", limit: 2000) { row in
                    objects.describe.append(CqlSchema.Statement(kind: Self.cell(row, "type"), name: Self.cell(row, "name"), text: Self.cell(row, "create_statement")))
                }
            } catch let error where Self.denied(error) {
                objects.describeNote = "This account may not run DESCRIBE on this keyspace."
            } catch is Failure {
                objects.describeNote = CqlSchema.noDescribe
            }
            return objects
        }
    }

    /// Each cell's write time and remaining TTL for one row of a result, found again by its primary key (README,
    /// Cassandra cells). value gives a column's shown text, or nil when the result lacks it.
    func cellTimes(_ table: String, value: (String) -> String?) throws -> (key: String, cells: [CqlCells.Cell]) {
        let shape = try model(table)
        guard !shape.columns.isEmpty else { throw Failure("\(table) is not a table in \(keyspace).") }
        let plan = CqlCells.lookup(keyspace: keyspace, model: shape, value: value)
        guard plan.problem.isEmpty else { throw Failure(plan.problem) }
        let page = try connect { session in try Self.execute(session, plan.statement, consistency: Self.consistency(readConsistency)) }
        guard let row = page.rows.rows.first else { throw Failure("No row has this key any more; it may have been deleted or expired since it was read.") }
        var cells = plan.others.filter { $0.kind == "Partition key" || $0.kind == "Clustering" }
        for (i, c) in plan.read.enumerated() {
            var found = CqlCells.Cell(column: c.name, kind: c.kind == "static" ? "Static" : "Regular", type: c.type, value: row[i * 3 + 2], writeTime: nil, ttl: nil, note: "")
            if !page.rows.isNull(row: 0, column: i * 3) { found.writeTime = Int64(row[i * 3]) }
            if !page.rows.isNull(row: 0, column: i * 3 + 1) { found.ttl = Int(row[i * 3 + 1]) }
            cells.append(found)
        }
        cells += plan.others.filter { $0.kind != "Partition key" && $0.kind != "Clustering" }
        return (plan.key, cells)
    }

    /// The cluster, schema and cell views against the cowboy_extras keyspace (cql-extras.cql); ScyllaDB has tablets in
    /// cowboy_tablets and large partition records after a flush.
    private static func checkExtras(_ session: CqlWorkspace, _ address: String) throws {
        let scylla = session.engine == "ScyllaDB"
        let topology = try session.topology()
        let card = CqlCluster.report(topology)
        guard topology.nodes.count == 1, let local = topology.nodes.first, local.local, local.tokens > 0, local.hostId.count == 36,
              local.schemaVersion.count == 36, local.dataCenter == "datacenter1", card.caption.contains("report the same schema version"), card.figure != nil else {
            throw Failure("The CQL cluster card was wrong: \(topology.nodes)")
        }
        let tabletsRead = topology.tablets.contains { $0.keyspace == "cowboy_tablets" && $0.table == "parcels" && $0.tablets > 0 && $0.replicas[local.hostId] != nil }
        guard scylla ? tabletsRead && card.sections[1].table.rows.count == topology.tablets.count
                     : topology.tablets.isEmpty && topology.tabletNote == CqlCluster.cassandraTablets else {
            throw Failure("The CQL cluster's tablets were wrong: \(topology.tabletNote)")
        }
        var extras = try CqlWorkspace(address.replacingOccurrences(of: "/cowboy_cql_fixture", with: "/cowboy_extras"))
        guard try extras.discover().tables.map(\.name) == ["depot_visits", "depots", "events", "readings"] else { throw Failure("cowboy_extras tables were wrong.") }
        let spots = try extras.hotSpots()
        let spotReport = CqlCluster.hotSpots(spots)
        let recorded = spots.items.contains { $0.kind == "partition" && $0.table == "readings" && $0.partition == "probe-1" && $0.rows == 60 && $0.size > 0 }
        guard scylla ? spots.note.isEmpty && recorded && !spotReport.sections[0].table.rows.isEmpty && spotReport.figure != nil
                     : spotReport.caption == CqlCluster.scyllaOnly && spots.items.isEmpty else {
            throw Failure("CQL hot spots were wrong: \(spots.note)")
        }
        let health = try extras.health()
        let healthReport = CqlCluster.nodeHealth(health)
        let facts = Set(healthReport.facts.map(\.name))
        if scylla {
            guard let runtime = health.runtime, !runtime.rows.isEmpty, let clients = health.clients, !clients.rows.isEmpty, facts.contains("Memory used"),
                  healthReport.sections.contains(where: { $0.title == "Runtime" && !$0.table.rows.isEmpty }),
                  health.notes["pools"]?.contains("one thread per core") == true else { throw Failure("ScyllaDB node health was wrong: \(health.notes)") }
        } else {
            guard let pools = health.pools, pools.rows.count > 5, let caches = health.caches, caches.rows.contains(where: { $0.first == "keys" }),
                  health.tasks != nil, let clients = health.clients, !clients.rows.isEmpty, health.notes.isEmpty, healthReport.figure != nil,
                  facts.contains("Pending tasks") else { throw Failure("Cassandra node health was wrong: \(health.notes)") }
        }
        let options = try extras.options("events")
        let optionReport = CqlSchema.optionsReport(options)
        func fact(_ report: InsightReport, _ name: String) -> String { report.facts.first { $0.name == name }?.value ?? "" }
        func option(_ name: String) -> String { options.values.first { $0.name == name }?.value ?? "" }
        let windowUnit = optionReport.sections[1].table.rows.contains { $0 == ["compaction.compaction_window_unit", "HOURS"] }
        guard fact(optionReport, "Compaction") == "TimeWindowCompactionStrategy", fact(optionReport, "Default TTL") == "7 days 0 h",
              fact(optionReport, "Tombstones kept for") == "1 h 0 min", fact(optionReport, "Caching") == "keys ALL, rows per partition 10",
              fact(optionReport, "Speculative retry").hasPrefix("95"), option("bloom_filter_fp_chance") == "0.05", option("memtable_flush_period_in_ms") == "60000",
              option("comment") == "Six-hour windows, kept a week", options.replication.contains("SimpleStrategy"), options.durableWrites == "Yes",
              optionReport.sections[0].table.rows.first?.first == "compaction", windowUnit,
              !scylla || (options.values.contains { $0.source == "ScyllaDB" } && fact(optionReport, "Tablets") == "Off: this keyspace uses vnodes") else {
            throw Failure("CQL table options were wrong: \(optionReport.facts.map { "\($0.name)=\($0.value)" }) bloom \(option("bloom_filter_fp_chance"))")
        }
        let objects = try extras.objects()
        let objectReport = CqlSchema.objectsReport(objects)
        guard objects.types == [CqlSchema.UserType(name: "address", fields: "street text, city text, zip int")], objects.views.count == 1,
              objects.views[0].name == "depots_by_manager", objects.views[0].base == "depots", !objects.views[0].allColumns,
              objects.views[0].whereClause.lowercased().contains("manager is not") else { throw Failure("CQL types or views were wrong: \(objects.types) \(objects.views)") }
        if scylla {
            guard objects.functions.isEmpty, objects.aggregates.isEmpty, objectReport.sections[2].note.contains(CqlSchema.scyllaFunctions) else {
                throw Failure("ScyllaDB functions were wrong.")
            }
        } else {
            guard let function = objects.functions.first, objects.functions.count == 1, function.name == "capacity_add", function.arguments == "total int, value int",
                  function.returns == "int", function.language == "java", function.calledOnNull, let aggregate = objects.aggregates.first, objects.aggregates.count == 1,
                  aggregate.name == "total_capacity", aggregate.arguments == "int", aggregate.stateFunction == "capacity_add", aggregate.initialState == "0",
                  !objects.describe.isEmpty else { throw Failure("Cassandra functions or DESCRIBE were wrong: \(objects.functions) \(objects.aggregates) \(objects.describeNote)") }
        }
        guard objects.describeNote.isEmpty, objects.describe.contains(where: { $0.text.contains("CREATE MATERIALIZED VIEW") }) else {
            throw Failure("CQL DESCRIBE missed the materialized view.")
        }
        func shown(_ rows: QueryResult, _ r: Int) -> (String) -> String? {
            { column in
                guard let c = rows.columns.firstIndex(of: column) else { return nil }
                return rows.isNull(row: r, column: c) ? "NULL" : rows.rows[r][c]
            }
        }
        let depots = try extras.read(.rows, source: "depots").rows
        guard let betaRow = depots.rows.firstIndex(where: { $0[1] == "beta" }) else { throw Failure("The beta depot is missing.") }
        let beta = try extras.cellTimes("depots", value: shown(depots, betaRow))
        func cellOf(_ cells: [CqlCells.Cell], _ name: String) -> CqlCells.Cell? { cells.first { $0.column == name } }
        guard beta.key == "region = west, name = beta", cellOf(beta.cells, "region")?.kind == "Partition key",
              let manager = cellOf(beta.cells, "manager"), manager.writeTime == 1_700_000_100_000_000, let managerTtl = manager.ttl, managerTtl > 0, managerTtl <= 86400,
              manager.value == "Lee", let capacity = cellOf(beta.cells, "capacity"), capacity.writeTime == 1_700_000_000_000_000, capacity.ttl == nil,
              let street = cellOf(beta.cells, "address"), street.writeTime == nil, street.value == "NULL",
              cellOf(beta.cells, "tags")?.note.contains("collection") == true,
              CqlCells.report(table: "depots", key: beta.key, cells: beta.cells, now: CqlCells.now()).sections[0].table.rows.count == 6 else {
            throw Failure("CQL write times were wrong: \(beta.cells)")
        }
        let events = try extras.read(.rows, source: "events").rows
        guard let kind = cellOf(try extras.cellTimes("events", value: shown(events, 0)).cells, "kind"), kind.writeTime == 1_709_274_600_000_000,
              let kindTtl = kind.ttl, kindTtl > 0, kindTtl <= 604_800 else { throw Failure("CQL write times by date and timestamp keys were wrong.") }
        do {
            _ = try extras.cellTimes("depot_visits") { $0 == "name" ? "alpha" : $0 == "visits" ? "3" : nil }
            throw Failure("A counter table offered write times.")
        } catch let error as Failure where error.localizedDescription.contains("no columns with a write time") {}
        // Read consistency: one node can answer QUORUM (a majority of one) but not TWO.
        extras.readConsistency = "QUORUM"
        guard try extras.read(.query, source: "SELECT name FROM depots WHERE region = 'west'").rows.rows.count == 2 else { throw Failure("A QUORUM read failed on one node.") }
        extras.readConsistency = "TWO"
        do {
            _ = try extras.read(.query, source: "SELECT name FROM depots WHERE region = 'west'")
            throw Failure("A read at TWO succeeded on one node.")
        } catch let error as Failure where error.localizedDescription.lowercased().contains("consistency") {}
    }

    /// The parts of the cluster, schema and cell views that don't need a server.
    private static func checkExtrasOffline(_ composite: CqlModel.Model) throws {
        guard CqlCells.literal("timestamp", "2024-03-01T06:30:00.0000000+00:00") == "1709274600000", CqlCells.literal("timestamp", "1709274600000") == "1709274600000",
              CqlCells.literal("date", "1709251200") == "'2024-03-01'", CqlCells.literal("date", "2024-03-01") == "'2024-03-01'",
              CqlCells.literal("blob", "0xFF0009 · 3 bytes") == "0xFF0009", CqlCells.literal("blob", "0xFF00… · 40 bytes") == nil,
              CqlCells.literal("text", "O'Hara") == "'O''Hara'", CqlCells.literal("int", "12; DROP") == nil, CqlCells.literal("boolean", "True") == "true",
              CqlCells.literal("uuid", "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac") == "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac",
              CqlCells.literal("frozen<list<int>>", "[1]") == nil else { throw Failure("CQL key literals were wrong.") }
        guard CqlCells.unreadable("counter").contains("Counters"), CqlCells.unreadable("set<text>").contains("collection"),
              CqlCells.unreadable("address").contains("user-defined"), CqlCells.unreadable("frozen<address>").isEmpty,
              CqlCells.unreadable("vector<float, 3>").isEmpty, CqlCells.unreadable("text").isEmpty else { throw Failure("CQL write time eligibility was wrong.") }
        let known = ["a": "1", "b": "2", "c1": "3", "c2": "4", "note": "x"]
        let lookup = CqlCells.lookup(keyspace: "fleet", model: composite) { known[$0] }
        let expected = #"SELECT WRITETIME("s"), TTL("s"), "s", WRITETIME("note"), TTL("note"), "note", WRITETIME("tagged"), TTL("tagged"), "tagged" FROM "fleet"."legs" WHERE "a" = 1 AND "b" = 2 AND "c1" = 3 AND "c2" = 4"#
        guard lookup.problem.isEmpty, lookup.statement == expected, lookup.key == "a = 1, b = 2, c1 = 3, c2 = 4", lookup.others.count == 4,
              CqlCells.lookup(keyspace: "fleet", model: composite, value: { $0 == "a" ? "1" : nil }).problem.contains("doesn't include b") else {
            throw Failure("The CQL write time lookup was wrong: \(lookup.statement) \(lookup.problem)")
        }
        let cellReport = CqlCells.report(table: "legs", key: "a = 1", cells: [
            CqlCells.Cell(column: "note", kind: "Regular", type: "text", value: "x", writeTime: 1_700_000_000_000_000, ttl: 60, note: ""),
            CqlCells.Cell(column: "tagged", kind: "Regular", type: "int", value: "NULL", writeTime: nil, ttl: nil, note: "")], now: 1_700_000_060_000_000)
        let untimed = CqlCells.Cell(column: "note", kind: "Regular", type: "text", value: "x", writeTime: 1_700_000_000_000_000, ttl: nil, note: "")
        guard cellReport.facts.contains(where: { $0.name == "Newest write" && $0.value == "note: 2023-11-14 22:13:20 UTC" }),
              cellReport.sections[0].table.rows[0][6] == "1 min 0 s left",
              CqlCells.describe(untimed, now: 1_700_000_060_000_000) == "Written 2023-11-14 22:13:20 UTC (1 min 0 s ago) · No TTL",
              CqlCells.levels[0].name == "LOCAL_ONE", CqlCells.explain("QUORUM").contains("majority") else {
            throw Failure("The CQL cell report or consistency levels were wrong.")
        }
        let split = CqlCluster.Reading(engine: "Cassandra", keyspace: "fleet", nodes: [
            CqlCluster.Node(address: "10.0.0.1", dataCenter: "dc1", rack: "r1", version: "5.0.2", tokens: 16, hostId: "h1", schemaVersion: "s1", local: true),
            CqlCluster.Node(address: "10.0.0.2", dataCenter: "dc1", rack: "r2", version: "5.0.2", tokens: 16, hostId: "h2", schemaVersion: "s1", local: false),
            CqlCluster.Node(address: "10.0.0.3", dataCenter: "dc2", rack: "r1", version: "5.0.2", tokens: 16, hostId: "h3", schemaVersion: "s2", local: false)])
        let splitReport = CqlCluster.report(split)
        guard splitReport.caption.hasPrefix("Warning: nodes disagree about the schema. 10.0.0.3 reports"),
              splitReport.figure?.marks.filter({ $0.role == "accent" }).count == 1, splitReport.sections[0].table.rows.count == 3,
              splitReport.facts.contains(where: { $0.name == "Data centers" && $0.value == "dc1 (2), dc2 (1)" }) else {
            throw Failure("The CQL cluster card missed a schema disagreement.")
        }
        guard CqlCluster.hotSpots(CqlCluster.Spots(engine: "Cassandra", keyspace: "fleet")).caption == CqlCluster.scyllaOnly,
              CqlCluster.hitRatio("0.877193") == "87.7%", CqlCluster.hitRatio("NaN").isEmpty,
              CqlSchema.entry("{class: org.apache.cassandra.db.compaction.TimeWindowCompactionStrategy, compaction_window_size: 6}", "compaction_window_size") == "6",
              CqlSchema.shortClass("org.apache.cassandra.io.compress.LZ4Compressor") == "LZ4Compressor",
              CqlSchema.pairs(CqlSchema.items("[a, b]"), CqlSchema.items("[int, map<text, int>]")) == "a int, b map<text, int>" else {
            throw Failure("CQL hot spot, cache or option helpers were wrong.")
        }
    }

    /// Runs one read-only query with tracing on and reads back what the server recorded in system_traces (README,
    /// Cassandra tracing), waiting briefly for the trace to be written.
    func trace(_ source: String) throws -> CqlTrace.Trace {
        try Self.validate(source)
        return try connect { session in
            _ = try Self.execute(session, "USE \(identifier(keyspace))")
            guard let statement = cass_statement_new_n(source, source.utf8.count, 0) else { throw Failure("Unable to initialize the CQL statement.") }
            defer { cass_statement_free(statement) }
            try Self.require(cass_statement_set_paging_size(statement, 100))
            try Self.require(cass_statement_set_consistency(statement, Self.consistency(readConsistency)))
            try Self.fallThrough(statement, Self.consistency(readConsistency))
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
                return try browse(session, source, token: token)
            case .columns:
                return try Self.execute(session, "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
                                        bindings: [keyspace, source], token: token)
            case .indexes:
                return try Self.execute(session, #"SELECT index_name AS "Index", kind AS "Kind", options AS "Target and options" FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?"#,
                                        bindings: [keyspace, source], token: token)
            case .query:
                _ = try Self.execute(session, "USE \(identifier(keyspace))")
                return try Self.execute(session, source, token: token, consistency: Self.consistency(readConsistency))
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
        try checkExtrasOffline(composite)
        // Reviewed row edits: types, literals and statements (README, Cassandra and ScyllaDB row edits).
        try CqlEditChecks.offline()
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
        try checkExtras(session, address)
        // DBCOWBOY_TEST_EDITS=1: reviewed row edits on cowboy_edits (cql-edits.cql) as cowboy_writer, and refused as the reader.
        let edits = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_EDITS"] == "1" ? ", " + (try CqlEditChecks.live(address)) : ""
        print("\(session.engine) table discovery, key metadata, paging, typed values, data model, tracing, search, cluster, hot spots, node health, table options, schema objects, write times, read consistency\(edits) passed.")
    }
}

/// Each table's columns, kinds and types as row edits last read them, shared by every copy of a CqlWorkspace.
final class CqlShapeCache: @unchecked Sendable {
    private let lock = NSLock()
    private var shapes: [String: CqlEdits.Shape] = [:]

    func set(_ shape: CqlEdits.Shape) {
        lock.lock()
        defer { lock.unlock() }
        shapes[shape.table] = shape
    }

    func get(_ table: String) -> CqlEdits.Shape? {
        lock.lock()
        defer { lock.unlock() }
        return shapes[table]
    }
}

// MARK: Reviewed row edits (README, Cassandra and ScyllaDB row edits)

/// Browsing stays read-only; only apply writes, one change at a time, each as a lightweight transaction, stopping at the
/// first conflict or error. Values are exact CQL literals (CqlEdits.swift): originals are read with toJson(), typed values
/// are checked against the column's type.
extension CqlWorkspace {
    /// The strings of a list<text> cell, as system_schema.types keeps field names and types.
    private static func strings(_ row: OpaquePointer?, _ column: String) -> [String] {
        guard let value = cass_row_get_column_by_name(row, column), cass_value_is_null(value) == cass_false,
              let items = cass_iterator_from_collection(value) else { return [] }
        defer { cass_iterator_free(items) }
        var out: [String] = []
        while cass_iterator_next(items) == cass_true {
            var chars: UnsafePointer<CChar>?
            var length = 0
            if cass_value_get_string(cass_iterator_get_value(items), &chars, &length) == CASS_OK, let chars {
                out.append(String(decoding: UnsafeRawBufferPointer(start: chars, count: length), as: UTF8.self))
            }
        }
        return out
    }

    /// A table's columns in SELECT *'s order with their kinds and types, and the keyspace's types; nil when it has none.
    private func editShape(_ session: OpaquePointer, _ table: String) throws -> CqlEdits.Shape? {
        var raw: [(name: String, kind: String, position: Int, type: String)] = []
        try Self.eachRow(session, "SELECT column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
                         bindings: [keyspace, table]) { row in
            raw.append((name: Self.cell(row, "column_name"), kind: Self.cell(row, "kind"), position: Int(Self.cell(row, "position")) ?? -1,
                        type: Self.cell(row, "type")))
        }
        guard !raw.isEmpty else { return nil }
        var types: CqlEdits.UserTypes = [:]
        try Self.eachRow(session, "SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?", bindings: [keyspace]) { row in
            let names = Self.strings(row, "field_names")
            let fieldTypes = Self.strings(row, "field_types")
            var fields: [CqlEdits.Field] = []
            for (name, type) in zip(names, fieldTypes) {
                guard let parsed = try? CqlEdits.parseType(type) else { return }
                fields.append(CqlEdits.Field(name: name, type: parsed))
            }
            types[Self.cell(row, "type_name")] = fields
        }
        guard let columns = try? CqlEdits.Shape.ordered(raw) else { return nil }
        return CqlEdits.Shape(table: table, columns: columns, types: types)
    }

    /// A browsed page with each row's primary key, read exactly with toJson() after the table's own columns (in
    /// SELECT *'s order) and kept in rowKeys as literals ("null" for none) instead of the grid.
    fileprivate func browse(_ session: OpaquePointer, _ table: String, token: Data?) throws -> Page {
        let level = Self.consistency(readConsistency)
        guard let shape = try editShape(session, table) else {
            return try Self.execute(session, "SELECT * FROM \(identifier(keyspace)).\(identifier(table))", token: token, consistency: level)
        }
        let key = shape.primaryKey
        let select = (shape.columns.map { identifier($0.name) } + key.map { "toJson(\(identifier($0.name)))" }).joined(separator: ", ")
        var page = try Self.execute(session, "SELECT \(select) FROM \(identifier(keyspace)).\(identifier(table))", token: token, consistency: level)
        let shown = shape.columns.count
        page.rows.columns = Array(page.rows.columns.prefix(shown))
        var keys: [[String]] = []
        for index in page.rows.rows.indices {
            let row = page.rows.rows[index]
            var literals: [String] = []
            for (offset, column) in key.enumerated() {
                let json: String? = page.rows.isNull(row: index, column: shown + offset) ? nil : row[shown + offset]
                literals.append((try? CqlEdits.fromJson(json, column.type, shape.types)) ?? "")
            }
            keys.append(literals)
            page.rows.rows[index] = Array(row.prefix(shown))
            if index < page.rows.nullColumns.count { page.rows.nullColumns[index] = page.rows.nullColumns[index].filter { $0 < shown } }
        }
        page.rows.rowKeys = keys
        return page
    }

    private func inspect(_ session: OpaquePointer, _ name: String) throws -> (table: EngineChanges.Table, shape: CqlEdits.Shape?) {
        guard let shape = try editShape(session, name) else {
            let reason = "\(name) is no longer in \(keyspace), or its column types can't be read. Refresh the schema."
            return (EngineChanges.Table(name: name, columns: [], key: [], keyLabel: "", readOnly: reason, keyNote: nil), nil)
        }
        let columns = shape.columns.map { EngineChanges.Column(name: $0.name, type: $0.typeName, nullable: !$0.isKey, hasDefault: false) }
        let key = shape.primaryKey.map(\.name)
        var reason: String?
        if keyspace.hasPrefix("system") {
            reason = "\(keyspace) is a system keyspace, so its tables are read-only here."
        } else if shape.columns.contains(where: { $0.type.name == "counter" }) {
            reason = "\(name) is a counter table. Counters can't be edited this way: they only change by increments (UPDATE … SET c = c + 1), which can't be shown as before → after or checked for conflicts."
        } else {
            for column in shape.columns {
                let why = CqlEdits.unsupported(column.type, shape.types)
                if !why.isEmpty {
                    reason = "\(name)'s column \(column.name) uses \(why), so the table is read-only here."
                    break
                }
            }
        }
        shapes.set(shape)
        let table = EngineChanges.Table(name: name, columns: columns, key: key, keyLabel: "The primary key (\(key.joined(separator: ", ")))",
                                        readOnly: reason, keyNote: nil)
        return (table, shape)
    }

    /// What row edits may do to a table: its columns and primary key, or why it is read-only.
    func editTable(_ name: String) throws -> EngineChanges.Table {
        try connect { session in try inspect(session, name).table }
    }

    /// The row with this key (literals, from a browsed page's rowKeys) as it is now: every column as its edited form,
    /// text columns as their text and the rest as literals, all kept as text cells; the key as literal text cells.
    func originalRow(_ table: EngineChanges.Table, key: [String]) throws -> (fields: [EngineChanges.Field], key: [EngineChanges.Cell]) {
        try connect { session in
            guard let shape = try editShape(session, table.name) else { throw Failure("\(table.name) is no longer in \(keyspace).") }
            let primary = shape.primaryKey
            guard key.count == primary.count, primary.map(\.name) == table.key else { throw Failure("Read the table again before staging a change to this row.") }
            var conditions: [String] = []
            for (column, literal) in zip(primary, key) {
                if literal == "null" {
                    throw Failure("This row has no clustering value: it holds only its partition's static columns, so it can't be staged as a row.")
                }
                guard let checked = try? CqlEdits.normalize(literal, column.type, shape.types) else {
                    throw Failure("Read the table again before staging a change to this row.")
                }
                conditions.append(identifier(column.name) + " = " + checked)
            }
            let select = shape.columns.map { "toJson(\(identifier($0.name)))" }.joined(separator: ", ")
            let found = try Self.execute(session, "SELECT \(select) FROM \(identifier(keyspace)).\(identifier(table.name)) WHERE \(conditions.joined(separator: " AND "))",
                                         consistency: Self.consistency(readConsistency))
            guard let row = found.rows.rows.first else { throw Failure("This row is no longer in the table. Read the table again.") }
            var fields: [EngineChanges.Field] = []
            for (index, column) in shape.columns.enumerated() {
                let json: String? = found.rows.isNull(row: 0, column: index) ? nil : row[index]
                do {
                    let edited = CqlEdits.editForm(try CqlEdits.fromJson(json, column.type, shape.types), column.type)
                    fields.append(EngineChanges.Field(name: column.name, value: edited.map { EngineChanges.Cell.text($0) } ?? EngineChanges.Cell.null))
                } catch {
                    throw Failure("\(column.name)'s value couldn't be read back exactly (\(error.localizedDescription)), so this row can't be staged.")
                }
            }
            shapes.set(shape)
            return (fields, key.map { EngineChanges.Cell.text($0) })
        }
    }

    private func knownShape(_ table: String) throws -> CqlEdits.Shape {
        guard let shape = shapes.get(table) else { throw Failure("Turn row edits on for \(table) again to see its statements.") }
        return shape
    }

    /// The statement a change runs, exactly as apply runs it.
    func statements(_ change: EngineChanges.Change, table: EngineChanges.Table) throws -> [EngineChanges.Statement] {
        [EngineChanges.Statement(sql: try CqlEdits.statement(keyspace, try knownShape(table.name), change), parameters: [])]
    }

    /// Why a change can't be staged as a whole (an insert without its whole key, or a value that doesn't fit), or nil.
    func checkChange(_ change: EngineChanges.Change, table: EngineChanges.Table) -> String? {
        do { _ = try statements(change, table: table) } catch { return error.localizedDescription }
        return nil
    }

    /// Before → after as the statement writes it, for the review.
    func reviewValues(_ change: EngineChanges.Change, table: EngineChanges.Table) -> String {
        guard let shape = shapes.get(table.name) else { return change.reviewValues }
        return CqlEdits.reviewValues(engine, shape, change)
    }

    /// The original row as literals, for the review.
    func reviewOriginal(_ change: EngineChanges.Change, table: EngineChanges.Table) -> String {
        guard let shape = shapes.get(table.name) else { return change.reviewOriginal }
        return CqlEdits.reviewOriginal(shape, change)
    }

    /// Writes the changes in order, each one lightweight transaction at the read consistency with SERIAL (or LOCAL_SERIAL
    /// for a LOCAL_ level) for its condition. The first conflict or error stops the batch; the outcome says how many were
    /// written. A statement already sent is never abandoned: cancelling stops before the next one.
    func apply(_ changes: [EngineChanges.Change]) -> CqlEdits.Outcome {
        guard !changes.isEmpty else { return CqlEdits.Outcome(applied: 0, failure: nil) }
        guard changes.count <= EngineChanges.Session.limit else {
            return CqlEdits.Outcome(applied: 0, failure: "Apply at most 1,000 changes in one batch. Nothing was written.")
        }
        var applied = 0
        let total = changes.count
        do {
            return try connect { session in
                // The tables as they are now: one whose columns, kinds or types changed since staging stops the batch first.
                var now: [String: CqlEdits.Shape] = [:]
                for change in changes where now[change.table] == nil {
                    let before = shapes.get(change.table)
                    let (table, shape) = try inspect(session, change.table)
                    guard table.readOnly == nil, let shape else {
                        return CqlEdits.Outcome(applied: 0, failure: (table.readOnly ?? "") + " Nothing was written.")
                    }
                    let same = before.map { old in
                        old.columns.map { [$0.name, $0.kind, $0.typeName] } == shape.columns.map { [$0.name, $0.kind, $0.typeName] }
                    } ?? false
                    guard same else {
                        return CqlEdits.Outcome(applied: 0, failure: "\(change.table) changed after the batch was staged. Discard the staged changes and read the table again. Nothing was written.")
                    }
                    now[change.table] = shape
                }
                var statements: [String] = []
                for change in changes {
                    do { statements.append(try CqlEdits.statement(keyspace, now[change.table]!, change)) } catch {
                        return CqlEdits.Outcome(applied: 0, failure: error.localizedDescription + " Nothing was written.")
                    }
                }
                let serial = readConsistency.hasPrefix("LOCAL_") ? CASS_CONSISTENCY_LOCAL_SERIAL : CASS_CONSISTENCY_SERIAL
                for (index, change) in changes.enumerated() {
                    let shape = now[change.table]!
                    if Task.isCancelled { return CqlEdits.Outcome(applied: applied, failure: CqlEdits.stopped(applied, total)) }
                    if let failure = try Self.write(session, statements[index], level: Self.consistency(readConsistency), serial: serial,
                                                     shape: shape, change: change, index: index, total: total, levelName: readConsistency, engine: engine) {
                        return CqlEdits.Outcome(applied: applied, failure: failure)
                    }
                    applied += 1
                }
                return CqlEdits.Outcome(applied: applied, failure: nil)
            }
        } catch {
            if Task.isCancelled || error is CancellationError { return CqlEdits.Outcome(applied: applied, failure: CqlEdits.stopped(applied, total)) }
            var what = error.localizedDescription
            while what.hasSuffix(".") { what.removeLast() }
            return CqlEdits.Outcome(applied: applied, failure: what + ". " + CqlEdits.written(applied) + " " + CqlEdits.kept(applied, total))
        }
    }

    /// Runs one change's statement and waits for it to finish; returns why it stopped the batch, or nil when it was applied.
    private static func write(_ session: OpaquePointer, _ source: String, level: CassConsistency, serial: CassConsistency, shape: CqlEdits.Shape,
                              change: EngineChanges.Change, index: Int, total: Int, levelName: String, engine: String) throws -> String? {
        guard let statement = cass_statement_new_n(source, source.utf8.count, 0) else { throw Failure("Unable to initialize the CQL statement.") }
        defer { cass_statement_free(statement) }
        try require(cass_statement_set_consistency(statement, level))
        try require(cass_statement_set_serial_consistency(statement, serial))
        if let policy = cass_retry_policy_fallthrough_new() {
            defer { cass_retry_policy_free(policy) }
            try require(cass_statement_set_retry_policy(statement, policy))
        }
        guard let pending = cass_session_execute(session, statement) else { throw Failure("Unable to execute CQL.") }
        defer { cass_future_free(pending) }
        // Never abandoned once sent: the request timeout bounds the wait.
        cass_future_wait(pending)
        let code = cass_future_error_code(pending)
        if code != CASS_OK {
            var message: UnsafePointer<CChar>?
            var length = 0
            cass_future_error_message(pending, &message, &length)
            var detail = string(message, length)
            while detail.hasSuffix(".") { detail.removeLast() }
            if code == CASS_ERROR_SERVER_UNAUTHORIZED { return CqlEdits.denied(shape, change, index, total, detail) }
            if code == CASS_ERROR_SERVER_WRITE_TIMEOUT || code == CASS_ERROR_SERVER_READ_TIMEOUT || code == CASS_ERROR_LIB_REQUEST_TIMED_OUT {
                return CqlEdits.failed(shape, change, index, total,
                                       "timed out waiting for the replicas, so it may or may not have been written: read the table before you apply it again (if it was written, its condition will refuse it)")
            }
            if code == CASS_ERROR_SERVER_UNAVAILABLE {
                return CqlEdits.failed(shape, change, index, total, "was not written: not enough replicas are up for \(levelName); choose a lower read consistency")
            }
            return CqlEdits.failed(shape, change, index, total, "was refused by \(engine): \(detail)")
        }
        guard let result = cass_future_get_result(pending) else { return nil }
        defer { cass_result_free(result) }
        guard let row = cass_result_first_row(result) else { return nil }
        var names: [String] = []
        var appliedColumn: Int?
        for column in 0..<cass_result_column_count(result) {
            var name: UnsafePointer<CChar>?
            var size = 0
            cass_result_column_name(result, column, &name, &size)
            names.append(string(name, size))
            if names.last == "[applied]" { appliedColumn = column }
        }
        guard let appliedColumn else { return nil }
        var ok = cass_true
        cass_value_get_bool(cass_row_get_column(row, appliedColumn), &ok)
        if ok == cass_true { return nil }
        // What the checked columns hold now, as the server returned them with the refusal.
        var current: [String] = []
        for (column, name) in names.enumerated() where column != appliedColumn {
            guard let known = shape.find(name), !known.isKey else { continue }
            current.append(name + " = " + display(cass_row_get_column(row, column)))
        }
        return CqlEdits.conflict(shape, change, index, total, now: current.joined(separator: ", "))
    }
}
