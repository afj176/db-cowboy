import CMySql
import Foundation

struct MySqlWorkspace: Sendable {
    struct Failure: LocalizedError {
        let errorDescription: String?
        let code: UInt32?
        init(_ detail: String, code: UInt32? = nil) {
            errorDescription = detail
            self.code = code
        }
    }

    struct Relation: Identifiable, Sendable {
        let name: String
        let kind: String
        let engine: String
        var id: String { name }
        var hasVersionHistory: Bool { kind == "SYSTEM VERSIONED" }
        var hasTableMetadata: Bool { kind == "BASE TABLE" || hasVersionHistory }
    }

    struct Overview: Sendable {
        let engine: String
        let version: String
        let relations: [Relation]
    }

    struct VersionPair: Sendable, Identifiable {
        let newer: Int
        let older: Int
        let changes: String
        var id: Int { newer }
    }

    struct History: Sendable {
        var preview: QueryResult
        var pairs: [VersionPair] = []

        func difference(_ pair: VersionPair) -> QueryResult {
            var result = QueryResult(columns: ["Column", "Older value", "Newer value", "Preview"])
            for (column, flag) in pair.changes.enumerated() where flag == "1" {
                let older = preview.rows[pair.older][column], newer = preview.rows[pair.newer][column]
                let oldNull = preview.isNull(row: pair.older, column: column)
                let newNull = preview.isNull(row: pair.newer, column: column)
                result.rows.append([preview.columns[column], older, newer,
                    older == newer && oldNull == newNull ? "Changed beyond this preview" : ""])
                var nulls: Set<Int> = []
                if oldNull { nulls.insert(1) }
                if newNull { nulls.insert(2) }
                result.nullColumns.append(nulls)
            }
            return result
        }
    }

    private enum Driver {
        static let initialized = cowboy_mysql_initialize() == 0
        #if os(macOS)
        static let trust = "/etc/ssl/cert.pem"
        #else
        static let trust = "/etc/ssl/certs/ca-certificates.crt"
        #endif
    }

    private struct Endpoint: Sendable {
        let host: String
        let port: UInt32
        let database: String
        let user: String
        let password: String
        let tls: Bool
        let local: Bool
    }

    private let endpoint: Endpoint
    private static let resultLimit = 2000
    private static let pageSize = 100

    init(address: String) throws {
        guard let uri = URLComponents(string: address), let scheme = uri.scheme?.lowercased(),
              scheme == "mysql" || scheme == "mariadb", let host = uri.host, !host.isEmpty,
              uri.fragment == nil, uri.query == nil || uri.query == "tls=verify-full" || uri.query == "tls=disable",
              let port = UInt16(exactly: uri.port ?? 3306), port > 0
        else { throw Failure("Use a mysql:// or mariadb:// URI with an optional TLS setting.") }
        let address = host.hasPrefix("[") && host.hasSuffix("]") ? String(host.dropFirst().dropLast()) : host
        let octets = address.split(separator: ".")
        let local = address.lowercased() == "localhost" || address == "::1" ||
            (octets.count == 4 && octets.first == "127" && octets.allSatisfy { UInt8($0) != nil })
        guard let user = uri.user, !user.isEmpty, uri.path.hasPrefix("/") else {
            throw Failure("Include a username and database name in the URI.")
        }
        let database = String(uri.path.dropFirst())
        let password = uri.password ?? ""
        guard !database.isEmpty, !database.contains("/"), !database.contains("\0"), !user.contains("\0"),
              !password.contains("\0") else { throw Failure("Include one valid database name and username in the URI.") }
        if uri.query == "tls=disable", !local { throw Failure("Use verified TLS for a remote MySQL or MariaDB server.") }
        endpoint = Endpoint(host: address, port: UInt32(port), database: database, user: user, password: password,
                            tls: uri.query == "tls=verify-full" || !local, local: local)
    }

    var identity: String {
        let host = endpoint.host.contains(":") ? "[\(endpoint.host)]" : endpoint.host
        return "\(host):\(endpoint.port)/\(endpoint.database)"
    }

    private struct Connection {
        let handle: UnsafeMutablePointer<MYSQL>

        func statement(_ sql: String) throws {
            try Task.checkCancellation()
            guard mysql_real_query(handle, sql, UInt(sql.utf8.count)) == 0 else {
                throw Failure(String(cString: mysql_error(handle)), code: mysql_errno(handle))
            }
        }

        /// Runs one staged statement as a prepared statement with its parameters bound, and returns the rows it affected.
        func execute(_ statement: EngineChanges.Statement) throws -> UInt64 {
            try Task.checkCancellation()
            var texts: [String?] = []
            for parameter in statement.parameters {
                let text = parameter.editText
                if let text, text.contains("\0") { throw Failure("A value contains a NUL character, which can't be sent.") }
                texts.append(text)
            }
            let copies: [UnsafeMutablePointer<CChar>?] = texts.map { text in text.map { strdup($0) } }
            defer { for copy in copies { free(copy) } }
            let pointers: [UnsafePointer<CChar>?] = copies.map { copy in copy.map { UnsafePointer($0) } }
            let lengths: [UInt] = texts.map { UInt($0?.utf8.count ?? 0) }
            var affected: UInt64 = 0
            let capacity = 1024
            var message = [CChar](repeating: 0, count: capacity)
            let code = cowboy_mysql_execute(handle, statement.sql, UInt(statement.sql.utf8.count), UInt32(texts.count),
                                            pointers, lengths, &affected, &message, capacity)
            guard code == 0 else { throw Failure(String(cString: message), code: code) }
            return affected
        }

        func quote(_ value: String) throws -> String {
            var storage = [CChar](repeating: 0, count: 2 * value.utf8.count + 1)
            let count = storage.withUnsafeMutableBufferPointer {
                mysql_real_escape_string_quote(handle, $0.baseAddress, value, UInt(value.utf8.count), CChar(39))
            }
            guard count < storage.count else { throw Failure("Could not bind a MySQL identifier.") }
            return "'\(String(cString: storage))'"
        }

        func read(_ sql: String, limit: Int, textLimit: Int = 4_000) throws -> QueryResult {
            try statement(sql)
            guard let response = mysql_use_result(handle) else {
                throw Failure(String(cString: mysql_error(handle)))
            }
            defer { mysql_free_result(response) }
            guard let fields = mysql_fetch_fields(response) else { throw Failure("The server returned no result columns.") }
            let count = Int(mysql_num_fields(response))
            var result = QueryResult()
            result.columns = (0..<count).map { String(cString: fields[$0].name) }
            while let row = mysql_fetch_row(response), let lengths = mysql_fetch_lengths(response) {
                try Task.checkCancellation()
                if result.rows.count == limit { result.truncated = true; return result }
                var values: [String] = []
                var nulls: Set<Int> = []
                for column in 0..<count {
                    guard let value = row[column] else {
                        nulls.insert(column)
                        values.append("NULL")
                        continue
                    }
                    let length = Int(lengths[column])
                    let bytes = UnsafeRawPointer(value).assumingMemoryBound(to: UInt8.self)
                    if cowboy_mysql_binary(fields.advanced(by: column)) {
                        let preview = UnsafeBufferPointer(start: bytes, count: min(32, length))
                        let hex = preview.map { String(format: "%02X", $0) }.joined()
                        values.append("X'\(hex)'\(length > 32 ? "…" : "") · \(length) bytes")
                    } else {
                        var visible = min(textLimit, length)
                        while visible < length && visible > 0 && bytes[visible] & 0xc0 == 0x80 { visible -= 1 }
                        let contents = UnsafeBufferPointer(start: bytes, count: visible)
                        let text = String(decoding: contents, as: UTF8.self).replacingOccurrences(of: "\0", with: "\\0")
                        values.append(text + (visible < length ? "…" : ""))
                    }
                }
                result.rows.append(values)
                result.nullColumns.append(nulls)
            }
            if mysql_errno(handle) != 0 { throw Failure(String(cString: mysql_error(handle))) }
            return result
        }
    }

    private func read<T>(_ action: (Connection) throws -> T) throws -> T {
        try connect(flags: 0) { connection in
            try connection.statement("SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED")
            try connection.statement("START TRANSACTION READ ONLY")
            return try action(connection)
        }
    }

    /// A connection of its own for applying a reviewed batch (README, Row edits), never the read-only browse transaction.
    /// UPDATE reports the rows it found, so one that sets a column to its current value still counts its row.
    private func write<T>(_ action: (Connection) throws -> T) throws -> T {
        try connect(flags: cowboy_mysql_found_rows(), action)
    }

    private func connect<T>(flags: UInt, _ action: (Connection) throws -> T) throws -> T {
        try Task.checkCancellation()
        guard Driver.initialized, !mysql_thread_init() else { throw Failure("Could not initialize the MySQL worker.") }
        defer { mysql_thread_end() }
        guard let handle = mysql_init(nil) else { throw Failure("Could not initialize the MySQL connection.") }
        defer { mysql_close(handle) }
        guard cowboy_mysql_configure(handle, endpoint.tls, endpoint.local && !endpoint.tls, Driver.trust) == 0 else {
            throw Failure("Could not configure the MySQL connection.")
        }
        guard mysql_real_connect(handle, endpoint.host, endpoint.user, endpoint.password, endpoint.database,
                                 endpoint.port, nil, flags) != nil
        else { throw Failure("Could not connect. Check the database, credentials, TLS and permissions.") }
        return try action(Connection(handle: handle))
    }

    func discover() throws -> Overview {
        try read { connection in
            let catalog = try connection.read("""
                SELECT table_name,table_type,coalesce(engine,'') FROM information_schema.tables
                WHERE table_schema = \(connection.quote(endpoint.database)) ORDER BY table_type,table_name
                """, limit: 10_000)
            let version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
            return Overview(engine: version.localizedCaseInsensitiveContains("MariaDB") ? "MariaDB" : "MySQL", version: version,
                            relations: catalog.rows.map { Relation(name: $0[0], kind: $0[1], engine: $0[2]) })
        }
    }

    func structure(_ relation: Relation) throws -> QueryResult {
        try read { connection in
            try connection.read("""
                SELECT column_name AS `Column`,column_type AS `Type`,is_nullable AS `Nullable`,column_default AS `Default`,
                       column_key AS `Key`,extra AS `Extra`,generation_expression AS `Expression`
                FROM information_schema.columns WHERE table_schema = \(connection.quote(endpoint.database))
                    AND table_name = \(connection.quote(relation.name)) ORDER BY ordinal_position
                """, limit: Self.resultLimit)
        }
    }

    func indexes(_ relation: Relation) throws -> QueryResult {
        try read { connection in
            try connection.read("SHOW INDEX FROM \(Self.identifier(endpoint.database)).\(Self.identifier(relation.name))", limit: Self.resultLimit)
        }
    }

    func foreignKeys(_ relation: Relation) throws -> QueryResult {
        try read { connection in
            try connection.read("""
                SELECT k.constraint_name AS `Constraint`, k.ordinal_position AS `Position`, k.column_name AS `Column`,
                       k.referenced_table_schema AS `Target schema`, k.referenced_table_name AS `Target table`,
                       k.referenced_column_name AS `Target column`, r.update_rule AS `On update`, r.delete_rule AS `On delete`
                FROM information_schema.key_column_usage k
                LEFT JOIN information_schema.referential_constraints r
                  ON CAST(r.constraint_schema AS BINARY) = CAST(k.constraint_schema AS BINARY)
                 AND CAST(r.table_name AS BINARY) = CAST(k.table_name AS BINARY)
                 AND CAST(r.constraint_name AS BINARY) = CAST(k.constraint_name AS BINARY)
                WHERE CAST(k.table_schema AS BINARY) = CAST(DATABASE() AS BINARY)
                  AND CAST(k.table_name AS BINARY) = CAST(\(connection.quote(relation.name)) AS BINARY)
                  AND k.referenced_table_name IS NOT NULL
                ORDER BY CAST(k.constraint_name AS BINARY), k.ordinal_position
                LIMIT 2001
                """, limit: Self.resultLimit)
        }
    }

    func browse(_ relation: Relation, page: Int) throws -> QueryResult {
        guard (0...(Int.max / Self.pageSize)).contains(page) else { throw Failure("The row page is out of range.") }
        return try read { connection in
            let keys = try connection.read("""
                SELECT column_name FROM information_schema.statistics WHERE table_schema = \(connection.quote(endpoint.database))
                  AND table_name = \(connection.quote(relation.name)) AND index_name = 'PRIMARY' ORDER BY seq_in_index
                """, limit: 100)
            let order = keys.rows.isEmpty ? "" : " ORDER BY " + keys.rows.map { "t." + Self.identifier($0[0]) }.joined(separator: ", ")
            // Each row's edit key in the exact form staging re-reads it by (README, Row edits), split off below.
            var keyTerms: [String] = []
            if relation.hasTableMetadata, let table = try? Self.editTable(connection, database: endpoint.database, name: relation.name) {
                keyTerms = table.key.compactMap { name in table.column(name).map { Self.textForm($0) } }
            }
            let extra = keyTerms.isEmpty ? "" : ", " + keyTerms.joined(separator: ", ")
            var result = try connection.read("SELECT t.*\(extra) FROM \(Self.identifier(endpoint.database)).\(Self.identifier(relation.name)) AS t\(order) " +
                                             "LIMIT 101 OFFSET \(page * Self.pageSize)", limit: Self.pageSize)
            if !keyTerms.isEmpty { Self.splitKeys(&result, count: keyTerms.count) }
            return result
        }
    }

    /// The system-period columns of a versioned table: from information_schema on MariaDB 11.4+, else from SHOW CREATE
    /// TABLE (ROW_START and ROW_END when the period is implicit). predicate selects the table's rows in information_schema.
    private static func systemPeriod(_ connection: Connection, table: String, predicate: String) throws -> (start: String, end: String) {
        var namedPeriod: (String, String)?
        do {
            let metadata = try connection.read("""
                SELECT COLUMN_NAME, IS_SYSTEM_TIME_PERIOD_START, IS_SYSTEM_TIME_PERIOD_END
                FROM information_schema.columns \(predicate)
                AND (IS_SYSTEM_TIME_PERIOD_START = 'YES' OR IS_SYSTEM_TIME_PERIOD_END = 'YES')
                """, limit: 2)
            let start = metadata.rows.first { $0[1] == "YES" }?.first
            let end = metadata.rows.first { $0[2] == "YES" }?.first
            switch (start, end) {
            case (nil, nil): break
            case let (.some(start), .some(end)): namedPeriod = (start, end)
            default: throw Failure("This account cannot read both system-period columns.")
            }
        } catch let error as Failure where error.code == 1054 {
            // MariaDB before 11.4 does not expose the period flags.
        }
        if let namedPeriod { return namedPeriod }
        // The absence of visible flags may mean implicit periods or column-level grants.
        let definition: QueryResult
        do { definition = try connection.read("SHOW CREATE TABLE " + table, limit: 1, textLimit: 1024 * 1024) }
        catch let error as Failure where [1044, 1142, 1143].contains(error.code ?? 0) {
            throw Failure("This account cannot verify the system-period columns.")
        }
        guard let ddl = definition.rows.first?.last, !ddl.hasSuffix("…") else {
            throw Failure("MariaDB did not return the complete versioned table definition.")
        }
        return try legacySystemPeriod(ddl)
    }

    func versionHistory(_ relation: Relation) throws -> History {
        guard relation.hasVersionHistory else { throw Failure("Select a MariaDB system-versioned table.") }
        return try read { connection in
            let table = "\(Self.identifier(endpoint.database)).\(Self.identifier(relation.name))"
            let predicate = "WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(\(try connection.quote(relation.name)) AS BINARY)"
            let period = try Self.systemPeriod(connection, table: table, predicate: predicate)
            let columns = try connection.read("""
                SELECT COLUMN_NAME FROM information_schema.columns \(predicate)
                AND EXTRA NOT LIKE '%INVISIBLE%' ORDER BY ORDINAL_POSITION
                """, limit: 4096)
            let fields = columns.rows.map { $0[0] }.filter { name in
                name.caseInsensitiveCompare(period.start) != .orderedSame && name.caseInsensitiveCompare(period.end) != .orderedSame
            }
            let from = "t." + Self.identifier(period.start)
            let until = "t." + Self.identifier(period.end)
            let keys = try connection.read("""
                SELECT COLUMN_NAME FROM information_schema.statistics \(predicate)
                AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX
                """, limit: 4096).rows.map { $0[0] }.filter { name in
                    name.caseInsensitiveCompare(period.start) != .orderedSame && name.caseInsensitiveCompare(period.end) != .orderedSame
                }
            let indices = keys.compactMap { name in fields.firstIndex { $0.caseInsensitiveCompare(name) == .orderedSame } }
            if keys.isEmpty || indices.count != keys.count || fields.count > 4000 {
                let projection = fields.map { "t." + Self.identifier($0) } + ["\(from) AS 'Valid from'", "\(until) AS 'Valid until'"]
                return History(preview: try connection.read("""
                    SELECT \(projection.joined(separator: ", "))
                    FROM \(table) FOR SYSTEM_TIME ALL AS t ORDER BY \(from) DESC, \(until) DESC LIMIT 101
                    """, limit: 100))
            }
            let source = fields.enumerated().map { "t.\(Self.identifier($0.element)) AS v\($0.offset)" } +
                ["\(from) AS period_start", "\(until) AS period_end"]
            let output = fields.enumerated().map { "v\($0.offset) AS \(Self.identifier($0.element))" } +
                ["period_start AS 'Valid from'", "period_end AS 'Valid until'"]
            let partition = indices.map { "CAST(numbered.v\($0) AS BINARY)" }.joined(separator: ", ")
            let order = "period_start DESC, period_end DESC, " + indices.map { "CAST(v\($0) AS BINARY)" }.joined(separator: ", ")
            let sourceOrder = "\(from) DESC, \(until) DESC, " + indices.map { "CAST(t.\(Self.identifier(fields[$0])) AS BINARY)" }.joined(separator: ", ")
            let flags = fields.indices.map { index -> String in
                let bytes = "CAST(v\(index) AS BINARY)"
                return "IF(\(bytes) <=> LEAD(\(bytes)) OVER versions_of_key, '0', '1')"
            }.joined(separator: ", ")
            var result = History(preview: try connection.read("""
                WITH preview AS (
                    SELECT \(source.joined(separator: ", "))
                    FROM \(table) FOR SYSTEM_TIME ALL AS t ORDER BY \(sourceOrder) LIMIT 101
                ), numbered AS (
                    SELECT preview.*, ROW_NUMBER() OVER (ORDER BY \(order)) AS row_number_in_preview FROM preview
                )
                SELECT \(output.joined(separator: ", ")),
                       LEAD(numbered.row_number_in_preview) OVER versions_of_key AS older_row, CONCAT(\(flags)) AS changed_fields
                FROM numbered
                WINDOW versions_of_key AS (PARTITION BY \(partition) ORDER BY numbered.row_number_in_preview)
                ORDER BY numbered.row_number_in_preview
                """, limit: 100))
            let width = fields.count + 2
            for index in result.preview.rows.indices {
                let row = result.preview.rows[index]
                if let number = Int(row[width]), number > index + 1, number <= result.preview.rows.count,
                   row[width + 1].count == fields.count {
                    result.pairs.append(VersionPair(newer: index, older: number - 1, changes: row[width + 1]))
                }
                result.preview.rows[index].removeLast(2)
                result.preview.nullColumns[index].remove(width)
                result.preview.nullColumns[index].remove(width + 1)
            }
            result.preview.columns.removeLast(2)
            return result
        }
    }

    private static func legacySystemPeriod(_ ddl: String) throws -> (String, String) {
        let token = #"(?:\x60(?:[^\x60\r\n]|\x60\x60){1,128}\x60|"(?:[^"\r\n]|""){1,128}"|[^\x60"\s,()]{1,128})"#
        let pattern = #"^[ \t]*PERIOD[ \t]+FOR[ \t]+SYSTEM_TIME[ \t]*\([ \t]*("# + token +
            #")[ \t]*,[ \t]*("# + token + #")[ \t]*\)[ \t]*,?[ \t]*\r?$"#
        let parser = try NSRegularExpression(pattern: pattern, options: [.caseInsensitive, .anchorsMatchLines])
        guard let match = parser.firstMatch(in: ddl, range: NSRange(ddl.startIndex..., in: ddl)),
              let first = Range(match.range(at: 1), in: ddl), let second = Range(match.range(at: 2), in: ddl) else {
            if ddl.localizedCaseInsensitiveContains("PERIOD FOR SYSTEM_TIME") {
                throw Failure("MariaDB returned an unrecognized system-period definition.")
            }
            return ("ROW_START", "ROW_END")
        }
        func unquote(_ value: Substring) -> String {
            guard let delimiter = value.first, delimiter == "\u{60}" || delimiter == "\"" else { return String(value) }
            return value.dropFirst().dropLast().replacingOccurrences(of: String(repeating: delimiter, count: 2), with: String(delimiter))
        }
        return (unquote(ddl[first]), unquote(ddl[second]))
    }

    /// Version, uptime, connections, query rate and InnoDB buffer pool hit rate, and the connections running something
    /// now. Without the PROCESS privilege the list holds only this account's connections.
    func serverStatus() throws -> ServerOverview {
        try read { connection in
            let statusRows = try connection.read("""
                SHOW GLOBAL STATUS WHERE Variable_name IN ('Uptime','Threads_connected','Threads_running','Questions',
                  'Slow_queries','Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Aborted_connects')
                """, limit: 20).rows
            var status: [String: String] = [:]
            for row in statusRows where row.count == 2 { status[row[0].lowercased()] = row[1] }
            let server = try connection.read("SELECT VERSION(), @@version_comment, @@max_connections", limit: 1).rows.first ?? []
            func get(_ name: String) -> String { status[name.lowercased()] ?? "" }
            let uptime = Double(get("Uptime"))
            let questions = Double(get("Questions"))
            let requests = Double(get("Innodb_buffer_pool_read_requests")), reads = Double(get("Innodb_buffer_pool_reads"))
            let facts = ServerFacts.kept([
                ("Version", server.prefix(2).filter { !$0.isEmpty }.joined(separator: " · ")),
                ("Up for", ServerFacts.uptime(uptime)),
                ("Connections", get("Threads_connected").isEmpty ? "" : "\(get("Threads_connected")) of \(server.count > 2 ? server[2] : "?") allowed"),
                ("Running now", get("Threads_running")),
                ("Queries per second", uptime.flatMap { up in questions.map { up > 0 ? String(format: "%.1f", $0 / up) : "" } } ?? ""),
                ("Slow queries", get("Slow_queries")),
                ("Buffer pool hit rate", requests.flatMap { r in reads.map { ServerFacts.hitRate(r - $0, $0) } } ?? ""),
                ("Failed connection attempts", get("Aborted_connects"))
            ])
            // The same connections the Activity view reads (README, MySQL and MariaDB extras), running ones only.
            let (_, note, connections) = try Self.readConnections(connection)
            return ServerOverview(facts: facts, activity: MySqlExtras.runningTable(connections),
                                  note: "Connections running something now, longest first. Sleeping connections and server threads are hidden; Activity lists every connection. " + note)
        }
    }

    /// Reads the server's health instrumentation (README, MySQL and MariaDB health). Each part is read on its own, so a
    /// missing privilege or a server with performance_schema off costs only that part, with the reason in its note.
    func health() throws -> MySqlHealth.Reading {
        try read { connection in
            var reading = MySqlHealth.Reading()
            func part(_ read: () throws -> Void) -> String {
                do { try read(); return "" }
                catch let error as Failure {
                    // 1044, 1142, 1143: no access to the database, table or column; 1227: a privilege such as PROCESS is missing.
                    let message = error.errorDescription ?? ""
                    return [1044, 1142, 1143, 1227].contains(error.code ?? 0) ? "This account can't read it: \(message)" : message
                } catch { return error.localizedDescription }
            }
            for row in try connection.read("""
                SHOW GLOBAL STATUS WHERE Variable_name IN ('Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Select_scan',
                  'Select_full_join','Created_tmp_tables','Created_tmp_disk_tables','Slow_queries')
                """, limit: 20).rows where row.count == 2 {
                reading.status[row[0].lowercased()] = row[1]
            }
            let enabled = try connection.read("SELECT @@performance_schema", limit: 1).rows.first?.first
            reading.performanceSchema = enabled == "1" || enabled == "ON"
            let off = "performance_schema is off on this server, so there are no statement or index statistics. Start the server with performance_schema=ON to collect them."
            func number(_ text: String) -> Double { Double(text) ?? 0 }
            if reading.performanceSchema {
                reading.digestNote = part {
                    reading.digests = try connection.read(MySqlHealth.digestQuery, limit: 50, textLimit: 20_000).rows.map { row in
                        MySqlHealth.Digest(schema: row[0], text: row[1], count: Int64(number(row[2])), total: number(row[3]), average: number(row[4]),
                                           examined: Int64(number(row[5])), sent: Int64(number(row[6])), noIndex: Int64(number(row[7])),
                                           noGoodIndex: Int64(number(row[8])), tmpDisk: Int64(number(row[9])))
                    }
                }
                reading.unusedNote = part { reading.unused = try connection.read(MySqlHealth.unusedIndexQuery, limit: 200) }
                reading.tableIoNote = part {
                    var table = Figures.table(["Schema", "Table", "Reads", "Writes", "Time"])
                    for row in try connection.read(MySqlHealth.tableIoQuery, limit: 25).rows {
                        table.rows.append([row[0], row[1], MySqlHealth.grouped(Int64(number(row[2]))), MySqlHealth.grouped(Int64(number(row[3]))),
                                           MySqlHealth.picos(number(row[4]))])
                        table.nullColumns.append([])
                    }
                    reading.tableIo = table
                }
            } else {
                reading.digestNote = off; reading.unusedNote = off; reading.tableIoNote = off
            }
            reading.indexNote = part {
                reading.indexes = try connection.read(MySqlHealth.indexColumnsQuery, limit: 20_000).rows.map { row in
                    MySqlHealth.IndexColumn(schema: row[0], table: row[1], index: row[2], unique: row[3] == "0", position: Int(row[4]) ?? 0,
                                            column: row[5], subPart: Int64(row[6]) ?? 0, type: row[7])
                }
            }
            let version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
            reading.lockNote = part {
                reading.lockWaits = try connection.read(version.contains("MariaDB") ? MySqlHealth.mariaDbLockWaitQuery : MySqlHealth.mySqlLockWaitQuery, limit: 50)
            }
            reading.innodbNote = part {
                let status = try connection.read("SHOW ENGINE INNODB STATUS", limit: 1, textLimit: 1_000_000)
                if let row = status.rows.first, row.count > 2 { reading.innodbStatus = row[2] }
            }
            if !reading.innodbNote.isEmpty { reading.innodbNote = "The latest deadlock needs the PROCESS privilege. " + reading.innodbNote }
            return reading
        }
    }

    /// Plugins, storage engines and components (README, MySQL plugins). MariaDB lists the plugins it could load too;
    /// components need SELECT on mysql.component, and their absence is noted rather than failing the view.
    func plugins() throws -> MySqlPlugins.Reading {
        try read { connection in
            var reading = MySqlPlugins.Reading()
            reading.version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
            reading.mariaDb = reading.version.contains("MariaDB")
            reading.listsAvailable = reading.mariaDb
            reading.plugins = try connection.read(MySqlPlugins.pluginQuery(allPlugins: reading.mariaDb), limit: 2000).rows.map { row in
                MySqlPlugins.Plugin(name: row[0], version: row[1], status: row[2], type: row[3], library: row[4], author: row[5],
                                    description: row[6], license: row[7], load: row[8], maturity: row[9])
            }
            do { reading.engines = try connection.read(MySqlPlugins.engineQuery, limit: 100) }
            catch { reading.engineNote = error.localizedDescription }
            if !reading.mariaDb {
                do { reading.components = try connection.read(MySqlPlugins.componentQuery, limit: 200) }
                catch let error as Failure where [1142, 1044, 1146].contains(error.code ?? 0) {
                    reading.componentNote = error.code == 1146 ? "This server has no component table." : "Listing components needs SELECT on mysql.component for this account."
                }
            }
            return reading
        }
    }

    /// FULLTEXT indexes, VECTOR columns with their vector index and distance, and primary keys for labels (README, MySQL search).
    func searchTargets() throws -> MySqlSearch.Reading {
        try read { connection in
            var reading = MySqlSearch.Reading()
            reading.version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
            reading.mariaDb = reading.version.contains("MariaDB")
            reading.vectorNote = MySqlSearch.vectorSupport(reading.version, mariaDb: reading.mariaDb)
            reading.fullTexts = try connection.read(MySqlSearch.fullTextQuery, limit: 200, textLimit: .max).rows.map {
                MySqlSearch.FullText(table: $0[0], index: $0[1], columns: $0[2].components(separatedBy: "\n"))
            }
            var created: [String: String] = [:]
            for row in try connection.read(MySqlSearch.vectorQuery, limit: 200, textLimit: .max).rows {
                var distance = ""
                if !row[3].isEmpty {
                    if created[row[0]] == nil {
                        created[row[0]] = try connection.read("SHOW CREATE TABLE \(Self.identifier(row[0]))", limit: 1, textLimit: .max).rows.first?[1] ?? ""
                    }
                    distance = MySqlSearch.indexDistance(created[row[0]] ?? "", row[3])
                }
                reading.vectors.append(MySqlSearch.VectorColumn(table: row[0], column: row[1], dimensions: MySqlSearch.dimensions(row[2]), index: row[3], distance: distance))
            }
            for row in try connection.read(MySqlSearch.keyQuery, limit: 10_000, textLimit: .max).rows { reading.keys[row[0]] = row[1].components(separatedBy: "\n") }
            return reading
        }
    }

    private static func elapsed(_ start: ContinuousClock.Instant) -> Double {
        let duration = start.duration(to: .now)
        return Double(duration.components.seconds) * 1000 + Double(duration.components.attoseconds) / 1e15
    }

    /// A hit from a search row: the score first, then the shown columns, then the label columns.
    private static func hit(_ result: QueryResult, _ index: Int, shown: [String], labels: Int) -> SearchHits.Hit {
        let row = result.rows[index]
        func value(_ column: Int) -> String { result.isNull(row: index, column: column) ? "" : row[column] }
        let fields = shown.enumerated().map { (name: $1, value: SearchHits.clipped(value(1 + $0))) }
        let label = (0..<labels).map { value(1 + shown.count + $0) }.joined(separator: " · ")
        return SearchHits.Hit(label: label.count > 60 ? String(label.prefix(60)) + "…" : label, score: Double(row[0]) ?? 0, fields: fields, key: label)
    }

    /// MATCH … AGAINST on a FULLTEXT index, most relevant first, in natural language mode, or boolean mode when the
    /// search uses its operators (README, MySQL search). The search text is escaped by the client library.
    func searchFullText(_ target: MySqlSearch.FullText, key: [String], text: String, limit: Int) throws -> SearchHits.Search {
        let query = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty, !query.contains("\0") else { throw Failure("Enter words to search for.") }
        let labels = key.isEmpty ? [target.columns[0]] : key
        var shown: [String] = []
        for column in target.columns + key where !shown.contains(column) && shown.count < 6 { shown.append(column) }
        let started = ContinuousClock.now
        let result: QueryResult = try read { connection in
            let match = "MATCH(\(target.columns.map(Self.identifier).joined(separator: ", "))) AGAINST (\(try connection.quote(query)) \(MySqlSearch.mode(query)))"
            do {
                return try connection.read("SELECT \(match) AS `__score`, \((shown + labels).map(Self.identifier).joined(separator: ", ")) FROM \(Self.identifier(target.table)) " +
                                           "WHERE \(match) ORDER BY `__score` DESC LIMIT \(min(max(limit, 1), 200))", limit: 200)
            } catch let error as Failure where [1064, 1191, 1214].contains(error.code ?? 0) {
                throw Failure("The server couldn't run that search: \(error.errorDescription ?? "")")
            }
        }
        return SearchHits.Search(kind: "Text", target: "\(target.table) (\(target.index))", query: query, measure: "relevance", lowerIsCloser: false,
                                 hits: result.rows.indices.map { Self.hit(result, $0, shown: shown, labels: labels.count) }, milliseconds: Self.elapsed(started))
    }

    /// The rows nearest a vector on MariaDB, by VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN as the column's vector index
    /// uses (cosine when it has none), closest first (README, MySQL search).
    func searchVector(_ reading: MySqlSearch.Reading, _ target: MySqlSearch.VectorColumn, text: String, limit: Int) throws -> SearchHits.Search {
        if !reading.vectorNote.isEmpty { throw Failure(reading.vectorNote) }
        let values = try SearchHits.parseVector(text)
        if target.dimensions > 0 && values.count != target.dimensions {
            throw Failure("\(target.column) holds vectors of \(SearchHits.grouped(target.dimensions)) numbers; this one has \(SearchHits.grouped(values.count)).")
        }
        let distance = target.index.isEmpty ? "cosine" : target.distance
        let key = reading.keys[target.table] ?? []
        let started = ContinuousClock.now
        let (result, shown, labels): (QueryResult, [String], Int) = try read { connection in
            let others = try connection.read("SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = \(try connection.quote(target.table)) " +
                                              "AND DATA_TYPE NOT IN ('vector', 'blob', 'longblob', 'mediumblob') ORDER BY ORDINAL_POSITION LIMIT 8", limit: 8).rows.map { $0[0] }
            let labels = key.isEmpty ? Array(others.prefix(1)) : key
            let shown = Array(others.prefix(6))
            let result = try connection.read(
                "SELECT \(MySqlSearch.distanceFunction(distance))(\(Self.identifier(target.column)), VEC_FromText(\(try connection.quote(SearchHits.vectorText(values))))) AS `__distance`" +
                (shown + labels).map { ", " + Self.identifier($0) }.joined() + " FROM \(Self.identifier(target.table)) WHERE \(Self.identifier(target.column)) IS NOT NULL " +
                "ORDER BY `__distance` LIMIT \(min(max(limit, 1), 200))", limit: 200)
            return (result, shown, labels.count)
        }
        return SearchHits.Search(kind: "Vector", target: "\(target.table).\(target.column)", query: text.trimmingCharacters(in: .whitespacesAndNewlines),
                                 measure: distance + " distance", lowerIsCloser: true,
                                 hits: result.rows.indices.map { Self.hit(result, $0, shown: shown, labels: labels) }, milliseconds: Self.elapsed(started))
    }

    /// The Search sheet's read: full-text indexes and vector columns, and a search of the chosen one when there's text.
    func search(target: String, text: String) throws -> SearchRead {
        let reading = try searchTargets()
        let names = reading.fullTexts.map(MySqlSearch.targetName) + reading.vectors.map(MySqlSearch.targetName)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        if let chosen, !text.isEmpty {
            if let fullText = reading.fullTexts.first(where: { MySqlSearch.targetName($0) == chosen }) {
                found = try searchFullText(fullText, key: reading.keys[fullText.table] ?? [], text: text, limit: SearchHits.defaultLimit)
            } else if let column = reading.vectors.first(where: { MySqlSearch.targetName($0) == chosen }) {
                found = try searchVector(reading, column, text: text, limit: SearchHits.defaultLimit)
            }
        }
        return SearchRead(targets: names, target: chosen ?? "", report: MySqlSearch.report(reading, search: found, note: ""))
    }

    // MARK: - Extras (README, MySQL and MariaDB extras): histograms, time travel, replication, schema objects and activity.
    // Every read runs in the read-only transaction; a part the account or server can't provide is noted with what it
    // needs, and the rest is still read.

    private static func denied(_ error: Failure) -> Bool { [1044, 1142, 1143, 1227].contains(error.code ?? 0) }

    private static func serverVersion(_ connection: Connection) throws -> (String, Bool) {
        let version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
        return (version, version.contains("MariaDB"))
    }

    /// Column histograms: MySQL 8.0+ from information_schema.COLUMN_STATISTICS, MariaDB from mysql.column_stats, which
    /// needs SELECT on it. Columns without one are listed with the statement that would build it.
    func histograms(chosen: String) throws -> MySqlExtras.HistogramReading {
        try read { connection in
            var reading = MySqlExtras.HistogramReading()
            reading.chosen = chosen
            (reading.version, reading.mariaDb) = try Self.serverVersion(connection)
            do {
                if reading.mariaDb {
                    let share = Double(try connection.read("SELECT @@analyze_sample_percentage", limit: 1).rows.first?.first ?? "")
                    var sampling = ""
                    if let share { sampling = share == 0 ? "Chosen by the server (analyze_sample_percentage = 0)" : MySqlExtras.percent(share / 100) + " of rows (analyze_sample_percentage)" }
                    for row in try connection.read(MySqlExtras.mariaDbHistogramQuery, limit: 1000, textLimit: 4_000_000).rows {
                        if let histogram = try? MySqlExtras.parseMariaDb(table: row[0], column: row[1], type: row[2], histogram: row[3], min: row[4], max: row[5],
                                                                         nulls: Double(row[6]) ?? 0, sampling: sampling) {
                            reading.histograms.append(histogram)
                        }
                    }
                } else if MySqlExtras.versionNumber(reading.version).major < 8 {
                    reading.note = "Histograms need MySQL 8.0 or later; this server is MySQL \(reading.version)."
                } else {
                    for row in try connection.read(MySqlExtras.mySqlHistogramQuery, limit: 1000, textLimit: 4_000_000).rows {
                        if let histogram = try? MySqlExtras.parseMySql(table: row[0], column: row[1], json: row[2]) { reading.histograms.append(histogram) }
                    }
                }
            } catch let error as Failure where Self.denied(error) {
                reading.note = reading.mariaDb ? "Reading MariaDB's histograms needs SELECT on mysql.column_stats, which this account doesn't have."
                    : "This account can't read information_schema.COLUMN_STATISTICS: \(error.errorDescription ?? "")"
            } catch let error as Failure where [1109, 1146].contains(error.code ?? 0) {
                reading.note = "This server keeps no column histograms; they need MySQL 8.0 or MariaDB 10.0 or later."
            }
            let have = Set(reading.histograms.map { "\($0.table)\u{0}\($0.column)" })
            for row in try connection.read(MySqlExtras.histogramColumnQuery, limit: 2000).rows
            where !have.contains("\(row[0])\u{0}\(row[1])") && MySqlExtras.histogrammable(mariaDb: reading.mariaDb, dataType: row[2].lowercased()) {
                reading.without.append((row[0], row[1], row[2]))
            }
            for row in try connection.read(MySqlExtras.tableRowsQuery, limit: 10_000).rows { reading.tableRows[row[0]] = Int64(row[1]) ?? 0 }
            return reading
        }
    }

    /// A system-versioned table as it was at a moment: FOR SYSTEM_TIME AS OF, at a slider position between the earliest
    /// row_start and now, or at one of the recorded changes (moment, when it is set).
    func timeTravel(table: String, fraction: Double, moment: String) throws -> MySqlExtras.TimeTravelReading {
        try read { connection in
            var reading = MySqlExtras.TimeTravelReading()
            (reading.version, reading.mariaDb) = try Self.serverVersion(connection)
            guard reading.mariaDb else {
                reading.note = "Time travel reads system-versioned tables (WITH SYSTEM VERSIONING), which MariaDB has and MySQL doesn't."
                return reading
            }
            reading.tables = try connection.read("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() " +
                "AND TABLE_TYPE = 'SYSTEM VERSIONED' ORDER BY TABLE_NAME", limit: 500).rows.map { $0[0] }
            guard let first = reading.tables.first else {
                reading.note = "This database has no system-versioned tables. A table keeps its history once it has ADD SYSTEM VERSIONING; DB Cowboy is read-only, so it doesn't add it."
                return reading
            }
            reading.table = reading.tables.contains(table) ? table : first
            let name = "\(Self.identifier(endpoint.database)).\(Self.identifier(reading.table))"
            let predicate = "WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(\(try connection.quote(reading.table)) AS BINARY)"
            (reading.start, reading.end) = try Self.systemPeriod(connection, table: name, predicate: predicate)
            let type = try connection.read("SELECT DATA_TYPE FROM information_schema.COLUMNS \(predicate) AND COLUMN_NAME = \(try connection.quote(reading.start))", limit: 1)
            if (type.rows.first?.first ?? "").lowercased().contains("int") {
                reading.note = "\(reading.table) records its history by transaction id, not by time, so it has no moments to travel between."
                return reading
            }
            let start = Self.identifier(reading.start), end = Self.identifier(reading.end), format = "'\(MySqlExtras.momentFormat)'"
            let range = try connection.read("SELECT DATE_FORMAT(MIN(\(start)), \(format)), DATE_FORMAT(NOW(6), \(format)), " +
                "TIMESTAMPDIFF(MICROSECOND, MIN(\(start)), NOW(6)) FROM \(name) FOR SYSTEM_TIME ALL", limit: 1)
            guard let bounds = range.rows.first, !range.isNull(row: 0, column: 0) else {
                reading.note = "\(reading.table) has no rows and no history yet."
                return reading
            }
            reading.earliest = bounds[0]
            reading.now = bounds[1]
            reading.span = Int64(bounds[2]) ?? 0
            let earliest = try connection.quote(reading.earliest)
            reading.changes = try connection.read("SELECT DATE_FORMAT(m, \(format)), TIMESTAMPDIFF(MICROSECOND, \(earliest), m) FROM (SELECT \(start) AS m FROM \(name) " +
                "FOR SYSTEM_TIME ALL UNION SELECT \(end) FROM \(name) FOR SYSTEM_TIME ALL) AS changes WHERE m <= NOW(6) ORDER BY m", limit: 1000).rows
                .map { MySqlExtras.Change(moment: $0[0], offset: Int64($0[1]) ?? 0) }
            if !moment.isEmpty, MySqlExtras.isMoment(moment) {
                let literal = try connection.quote(moment)
                let at = try connection.read("SELECT DATE_FORMAT(\(literal), \(format)), TIMESTAMPDIFF(MICROSECOND, \(earliest), \(literal))", limit: 1).rows[0]
                reading.moment = at[0]
                reading.fraction = reading.span > 0 ? min(1, max(0, Double(Int64(at[1]) ?? 0) / Double(reading.span))) : 1
            } else {
                let offset = MySqlExtras.offset(fraction, span: reading.span)
                reading.moment = try connection.read("SELECT DATE_FORMAT(TIMESTAMPADD(MICROSECOND, \(offset), \(earliest)), \(format))", limit: 1).rows[0][0]
                reading.fraction = reading.span > 0 ? Double(offset) / Double(reading.span) : 1
            }
            guard MySqlExtras.isMoment(reading.moment) else { throw Failure("MariaDB returned an unexpected moment.") }
            let asOf = "\(name) FOR SYSTEM_TIME AS OF TIMESTAMP \(try connection.quote(reading.moment))"
            reading.count = Int64(try connection.read("SELECT COUNT(*) FROM \(asOf)", limit: 1).rows[0][0]) ?? 0
            reading.currentCount = Int64(try connection.read("SELECT COUNT(*) FROM \(name)", limit: 1).rows[0][0]) ?? 0
            let keys = try connection.read("SELECT COLUMN_NAME FROM information_schema.STATISTICS \(predicate) AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX", limit: 64)
                .rows.map { $0[0] }.filter { $0.caseInsensitiveCompare(reading.end) != .orderedSame }
            let order = keys.isEmpty ? "" : " ORDER BY " + keys.map(Self.identifier).joined(separator: ", ")
            reading.rows = try connection.read("SELECT * FROM \(asOf)\(order) LIMIT 201", limit: 200)
            return reading
        }
    }

    /// Replication: the channels this server replicates from, the replicas reading from it, its binary log position and,
    /// on a Galera node, its wsrep status. Each part says which privilege it needs when the account lacks it.
    func replication() throws -> MySqlExtras.ReplicationReading {
        try read { connection in
            var reading = MySqlExtras.ReplicationReading()
            (reading.version, reading.mariaDb) = try Self.serverVersion(connection)
            let (major, minor) = MySqlExtras.versionNumber(reading.version)
            let patch = Int(reading.version.split(whereSeparator: { !$0.isNumber && $0 != "." }).first?.split(separator: ".").dropFirst(2).first ?? "") ?? 0
            let replicaWords = !reading.mariaDb && (major > 8 || (major == 8 && minor >= 1) || (major == 8 && minor == 0 && patch >= 22))
            for row in try connection.read("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('server_id','log_bin','read_only','super_read_only','binlog_format'," +
                "'gtid_mode','gtid_executed','gtid_binlog_pos','gtid_current_pos','gtid_slave_pos','wsrep_on')", limit: 50, textLimit: 1_000_000).rows {
                reading.variables[row[0]] = row[1]
            }
            if let on = reading.variables["wsrep_on"] { reading.wsrep["wsrep_on"] = on }
            do {
                let sql = reading.mariaDb ? "SHOW ALL SLAVES STATUS" : replicaWords ? "SHOW REPLICA STATUS" : "SHOW SLAVE STATUS"
                reading.channels = MySqlExtras.channels(try connection.read(sql, limit: 100, textLimit: 1_000_000))
            } catch let error as Failure where Self.denied(error) {
                reading.channelNote = reading.mariaDb
                    ? "Reading replication channels needs the SLAVE MONITOR privilege (also called REPLICA MONITOR), which this account doesn't have."
                    : "Reading replication channels needs the REPLICATION CLIENT privilege, which this account doesn't have."
            }
            do { reading.replicas = try connection.read(replicaWords ? "SHOW REPLICAS" : "SHOW SLAVE HOSTS", limit: 200) }
            catch let error as Failure where Self.denied(error) {
                reading.replicaNote = reading.mariaDb
                    ? "Listing connected replicas needs the REPLICATION MASTER ADMIN privilege, which this account doesn't have."
                    : "Listing connected replicas needs the REPLICATION SLAVE privilege, which this account doesn't have."
            }
            if reading.get("log_bin") == "1" || reading.get("log_bin") == "ON" {
                do {
                    let sql = reading.mariaDb ? "SHOW BINLOG STATUS" : major > 8 || (major == 8 && minor >= 2) ? "SHOW BINARY LOG STATUS" : "SHOW MASTER STATUS"
                    do { reading.binaryLog = try connection.read(sql, limit: 10, textLimit: 1_000_000) }
                    catch let error as Failure where error.code == 1064 {
                        // MariaDB before 10.5.2 knows only SHOW MASTER STATUS.
                        reading.binaryLog = try connection.read("SHOW MASTER STATUS", limit: 10, textLimit: 1_000_000)
                    }
                } catch let error as Failure where Self.denied(error) {
                    reading.binaryLogNote = reading.mariaDb
                        ? "Reading the binary log position needs the BINLOG MONITOR privilege, which this account doesn't have."
                        : "Reading the binary log position needs the REPLICATION CLIENT privilege, which this account doesn't have."
                }
            } else {
                reading.binaryLogNote = "This server doesn't write a binary log (log_bin is off), so no replica can read from it."
            }
            if reading.galera {
                for row in try connection.read("SHOW GLOBAL STATUS LIKE 'wsrep\\_%'", limit: 500).rows { reading.wsrep[row[0]] = row[1] }
            }
            return reading
        }
    }

    /// Routines with parameters and bodies, triggers, events with their schedule, MariaDB sequences, invisible indexes,
    /// generated columns and JSON columns in this database, each with its definition.
    func objects() throws -> MySqlExtras.ObjectReading {
        try read { connection in
            var reading = MySqlExtras.ObjectReading()
            (reading.version, reading.mariaDb) = try Self.serverVersion(connection)
            func part(_ read: () throws -> Void) -> String {
                do { try read(); return "" }
                catch let error as Failure {
                    let message = error.errorDescription ?? ""
                    return Self.denied(error) ? "This account can't read it: \(message)" : message
                } catch { return error.localizedDescription }
            }
            reading.routineNote = part {
                reading.parameters = try connection.read(MySqlExtras.parameterQuery, limit: 5000).rows.map {
                    MySqlExtras.Parameter(routine: $0[0], position: Int($0[1]) ?? 0, mode: $0[2], name: $0[3], type: $0[4])
                }
                var table = Figures.table(["Name", "Kind", "Signature", "Deterministic", "Data access", "Security", "Definer", "Created", "Last altered", "Definition", "Comment"])
                for row in try connection.read(MySqlExtras.routineQuery, limit: 1000, textLimit: 1_000_000).rows {
                    let signature = MySqlExtras.signature(row[0], type: row[1], returns: row[2], parameters: reading.parameters.filter { $0.routine == row[0] })
                    let definition = row[3].isEmpty ? "Hidden: this account can't read the body" : "CREATE \(signature)\n\(row[3])"
                    MySqlExtras.addRow(&table, [row[0], row[1], signature, row[4] == "YES" ? "Yes" : "No", row[5], row[6], row[7], row[8], row[9], definition, row[10]])
                }
                reading.routines = table
            }
            reading.triggerNote = part {
                var table = Figures.table(["Name", "Table", "Fires", "Order", "Definer", "Created", "Definition"])
                for row in try connection.read(MySqlExtras.triggerQuery, limit: 1000, textLimit: 1_000_000).rows {
                    let definition = "CREATE TRIGGER \(MySqlExtras.ident(row[0])) \(row[2]) \(row[3]) ON \(MySqlExtras.ident(row[1])) FOR EACH ROW\n\(row[5])"
                    MySqlExtras.addRow(&table, [row[0], row[1], "\(row[2]) \(row[3])", row[4], row[6], row[7], definition])
                }
                reading.triggers = table
            }
            reading.eventNote = part {
                reading.scheduler = try connection.read("SELECT @@event_scheduler", limit: 1).rows.first?.first ?? ""
                var table = Figures.table(["Name", "Schedule", "Status", "On completion", "Last run", "Definer", "Time zone", "Definition"])
                for row in try connection.read(MySqlExtras.eventQuery, limit: 1000, textLimit: 1_000_000).rows {
                    let schedule = MySqlExtras.schedule(type: row[1], at: row[2], value: row[3], field: row[4], starts: row[5], ends: row[6])
                    let status = row[7] == "ENABLED" ? "ENABLE" : row[7] == "DISABLED" ? "DISABLE" : row[7]
                    let definition = "CREATE EVENT \(MySqlExtras.ident(row[0])) ON SCHEDULE \(schedule) \(status)\nDO \(row[10])"
                    MySqlExtras.addRow(&table, [row[0], schedule, row[7], row[8], row[9].isEmpty ? "Never" : row[9], row[11], row[12], definition])
                }
                reading.events = table
            }
            if reading.mariaDb {
                reading.sequenceNote = part {
                    var table = Figures.table(["Name", "Next value not cached", "Minimum", "Maximum", "Increment", "Cache", "Cycles", "Definition"])
                    for row in try connection.read(MySqlExtras.sequenceListQuery, limit: 200).rows {
                        let name = "\(Self.identifier(endpoint.database)).\(Self.identifier(row[0]))"
                        let create = try connection.read("SHOW CREATE SEQUENCE \(name)", limit: 1, textLimit: 1_000_000)
                        let state = try connection.read("SELECT next_not_cached_value, minimum_value, maximum_value, increment, cache_size, cycle_option FROM \(name)", limit: 1)
                        let s = state.rows.first ?? Array(repeating: "", count: 6)
                        MySqlExtras.addRow(&table, [row[0], s[0], s[1], s[2], s[3], s[4], s[5] == "1" ? "Yes" : "No", create.rows.first?[1] ?? ""])
                    }
                    reading.sequences = table
                }
            }
            reading.invisibleNote = part {
                var table = try connection.read(reading.mariaDb ? MySqlExtras.mariaDbInvisibleQuery : MySqlExtras.mySqlInvisibleQuery, limit: 1000)
                table.columns.append("To use it again")
                for i in table.rows.indices {
                    table.rows[i][3] = table.rows[i][3] == "1" ? "Yes" : "No"
                    let alter = "ALTER TABLE \(MySqlExtras.ident(table.rows[i][0])) ALTER INDEX \(MySqlExtras.ident(table.rows[i][1])) \(reading.mariaDb ? "NOT IGNORED" : "VISIBLE");"
                    table.rows[i].append(alter)
                }
                reading.invisible = table
            }
            if reading.mariaDb && reading.invisibleNote.contains("IGNORED") { reading.invisibleNote = "Ignored indexes need MariaDB 10.6 or later." }
            reading.generatedNote = part { reading.generated = try connection.read(MySqlExtras.generatedQuery, limit: 2000) }
            reading.jsonNote = part { reading.json = try connection.read(reading.mariaDb ? MySqlExtras.mariaDbJsonQuery : MySqlExtras.mySqlJsonQuery, limit: 2000) }
            return reading
        }
    }

    /// What each connection is running, for how long and in what state: from performance_schema.threads when the account
    /// may read it, which lists every connection, else from information_schema.PROCESSLIST, which without the PROCESS
    /// privilege lists only this account's.
    func activity(hideSleeping: Bool) throws -> MySqlExtras.ActivityReading {
        try read { connection in
            var reading = MySqlExtras.ActivityReading()
            reading.hideSleeping = hideSleeping
            reading.version = try Self.serverVersion(connection).0
            reading.selfId = Int64(try connection.read("SELECT CONNECTION_ID()", limit: 1).rows.first?.first ?? "") ?? 0
            (reading.source, reading.note, reading.connections) = try Self.readConnections(connection)
            return reading
        }
    }

    /// Every connection, for Activity and the Server view: where it was read from, a note on what that covers, and the list.
    private static func readConnections(_ connection: Connection) throws -> (String, String, [MySqlExtras.Connection]) {
        var why = "", source = "", note = ""
        var rows: QueryResult?
        let enabled = try connection.read("SELECT @@performance_schema", limit: 1).rows.first?.first
        if enabled == "1" || enabled == "ON" {
            do {
                rows = try connection.read(MySqlExtras.threadQuery, limit: 1000)
                source = "performance_schema.threads"
                note = "Every client connection and server thread, from performance_schema.threads."
            } catch let error as Failure where Self.denied(error) {
                why = "Reading performance_schema.threads needs SELECT on it, so this list comes from information_schema.PROCESSLIST."
            }
        } else {
            why = "performance_schema is off, so this list comes from information_schema.PROCESSLIST."
        }
        if rows == nil {
            rows = try connection.read(MySqlExtras.processListQuery, limit: 1000)
            source = "information_schema.PROCESSLIST"
            note = why + " Without the PROCESS privilege it lists only this account's connections."
        }
        let connections = (rows?.rows ?? []).map { row in
            MySqlExtras.Connection(id: Int64(row[0]) ?? 0, user: row[1], host: row[2], database: row[3], command: row[4],
                                   seconds: Int64(row[5]) ?? 0, state: row[6], statement: row[7], kind: row[8])
        }
        return (source, note, connections)
    }

    func statementDigests() throws -> QueryResult {
        try read { connection in
            do {
                let enabled = try connection.read("SELECT @@performance_schema", limit: 1).rows.first?.first
                guard enabled == "1" || enabled == "ON" else { throw Failure("Performance Schema is disabled on this server.") }
                return try connection.read("""
                    SELECT DIGEST_TEXT AS 'Normalized statement', COUNT_STAR AS 'Calls',
                           ROUND(SUM_TIMER_WAIT / 1000000000.0, 3) AS 'Total ms',
                           ROUND(AVG_TIMER_WAIT / 1000000000.0, 3) AS 'Average ms',
                           SUM_ROWS_EXAMINED AS 'Rows examined', SUM_ERRORS AS 'Errors', LAST_SEEN AS 'Last seen'
                    FROM performance_schema.events_statements_summary_by_digest
                    WHERE CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
                      AND DIGEST IS NOT NULL AND DIGEST_TEXT IS NOT NULL
                    ORDER BY SUM_TIMER_WAIT DESC, DIGEST
                    LIMIT 101
                    """, limit: 100)
            } catch let error as Failure {
                switch error.code {
                case 1044, 1142, 1143, 1227:
                    throw Failure("This account cannot read statement digests. Ask for SELECT on performance_schema.events_statements_summary_by_digest.")
                case 1109, 1146, 1193:
                    throw Failure("This server does not expose Performance Schema statement digests.")
                default: throw error
                }
            }
        }
    }

    func query(_ sql: String, explain: Bool) throws -> QueryResult {
        try read { connection in
            let mode = try connection.read("SELECT @@SESSION.sql_mode", limit: 1).rows.first?.first ?? ""
            try Self.validate(sql, mode: mode)
            return try connection.read(explain ? "EXPLAIN FORMAT=JSON \(sql)" : sql, limit: Self.resultLimit)
        }
    }

    private static func identifier(_ text: String) -> String {
        "`" + text.replacingOccurrences(of: "`", with: "``") + "`"
    }

    private static let blocked: Set<String> = [
        "INTO", "LOCK", "UPDATE", "DELETE", "INSERT", "REPLACE", "CREATE", "ALTER", "DROP", "LOAD", "CALL",
        "SET", "GRANT", "REVOKE", "TRUNCATE", "HANDLER", "KILL", "USE", "ANALYZE", "OPTIMIZE", "REPAIR",
        "GET_LOCK", "RELEASE_LOCK", "RELEASE_ALL_LOCKS", "LOAD_FILE"
    ]

    private static func validate(_ sql: String, mode: String) throws {
        let bytes = Array(sql.utf8)
        let invalid = Failure("Run one read-only MySQL or MariaDB SELECT statement.")
        guard !bytes.isEmpty, bytes.count <= 128 * 1024, !bytes.contains(0) else { throw invalid }
        let options = Set(mode.split(separator: ","))
        let allowEscape = !options.contains("NO_BACKSLASH_ESCAPES")
        func word(_ byte: UInt8) -> Bool {
            (48...57).contains(byte) || (65...90).contains(byte) || (97...122).contains(byte) || byte == 95 || byte == 36 || byte >= 128
        }
        var index = 0
        var depth = 0
        var began = false, read = false, ended = false
        while index < bytes.count {
            let char = bytes[index]
            let next = index + 1 < bytes.count ? bytes[index + 1] : 0
            if char == 32 || (9...13).contains(char) { index += 1; continue }
            if char == 35 || (char == 45 && next == 45 && (index + 2 == bytes.count || bytes[index + 2] <= 32 || bytes[index + 2] == 127)) {
                while index < bytes.count && bytes[index] != 10 && bytes[index] != 13 { index += 1 }
                continue
            }
            if char == 47 && next == 42 {
                let marker = bytes.dropFirst(index + 2).prefix(2)
                if marker.first == 33 || marker.first == 43 || marker.elementsEqual([77, 33]) || marker.elementsEqual([109, 33]) {
                    throw invalid
                }
                index += 2
                while index + 1 < bytes.count && !(bytes[index] == 42 && bytes[index + 1] == 47) { index += 1 }
                guard index + 1 < bytes.count else { throw invalid }
                index += 2
                continue
            }
            if ended || (char == 58 && next == 61) { throw invalid }
            if char == 59 { ended = true; index += 1; continue }
            if char == 39 || char == 34 || char == 96 {
                guard began else { throw invalid }
                let escapes = allowEscape && (char == 39 || (char == 34 && !options.contains("ANSI_QUOTES")))
                var closed = false
                index += 1
                while index < bytes.count {
                    let current = bytes[index]
                    index += 1
                    if escapes && current == 92 { index += 1; continue }
                    if current != char { continue }
                    if index < bytes.count && bytes[index] == char { index += 1; continue }
                    closed = true
                    break
                }
                guard closed else { throw invalid }
                continue
            }
            if word(char) {
                let start = index
                while index < bytes.count && word(bytes[index]) { index += 1 }
                let token = String(decoding: bytes[start..<index], as: UTF8.self).uppercased()
                guard (began || token == "SELECT" || token == "WITH"), !blocked.contains(token) else { throw invalid }
                began = true
                if depth == 0 && token == "SELECT" { read = true }
                continue
            }
            guard began else { throw invalid }
            if char == 40 { depth += 1 }
            if char == 41 { depth -= 1; if depth < 0 { throw invalid } }
            index += 1
        }
        guard read, depth == 0 else { throw invalid }
    }

    /// Search: the cowboy_search database (mysql-search.sql) has a FULLTEXT index; MariaDB 11.7+ also has vector tables
    /// (mariadb-vectors.sql), and anything older says what vectors need.
    private static func checkSearch(_ uri: String, engine: String) throws {
        let session = try MySqlWorkspace(address: uri.replacingOccurrences(of: "/cowboy_fixture", with: "/cowboy_search"))
        let targets = try session.searchTargets()
        guard targets.fullTexts == [MySqlSearch.FullText(table: "notes", index: "notes_text", columns: ["title", "body"])], targets.keys["notes"] == ["id"] else {
            throw Failure("\(engine) FULLTEXT indexes were read wrongly: \(targets.fullTexts.map { "\($0.table).\($0.index)" })")
        }
        let words = try session.searchFullText(targets.fullTexts[0], key: ["id"], text: "parcel shipment", limit: 10)
        let must = try session.searchFullText(targets.fullTexts[0], key: ["id"], text: "+customs -harbour", limit: 10)
        guard words.kind == "Text", words.measure == "relevance", words.hits.count == 3, words.hits[0].label == "4", words.hits.allSatisfy({ $0.score > 0 }),
              zip(words.hits, words.hits.dropFirst()).allSatisfy({ $0.score >= $1.score }),
              words.hits[0].fields.contains(where: { $0.name == "title" && $0.value == "Customs" }), must.hits.map(\.label) == ["4"],
              MySqlSearch.mode("+a -b") == "IN BOOLEAN MODE", MySqlSearch.mode("plain words") == "IN NATURAL LANGUAGE MODE" else {
            throw Failure("\(engine) full-text search was wrong: \(words.hits.map { "\($0.label)=\($0.score)" }) / \(must.hits.map(\.label))")
        }
        if targets.vectorNote.isEmpty {
            guard targets.vectors == [MySqlSearch.VectorColumn(table: "cargo", column: "embedding", dimensions: 3, index: "cargo_embedding", distance: "cosine"),
                                      MySqlSearch.VectorColumn(table: "loose", column: "embedding", dimensions: 2, index: "", distance: "")] else {
                throw Failure("\(engine) vector columns were read wrongly: \(targets.vectors)")
            }
            let near = try session.searchVector(targets, targets.vectors[0], text: "[0, 1, 0]", limit: 3)
            let loose = try session.searchVector(targets, targets.vectors[1], text: "[1, 0.1]", limit: 5)
            let report = MySqlSearch.report(targets, search: near, note: "")
            guard near.kind == "Vector", near.measure == "cosine distance", near.lowerIsCloser, near.hits.map(\.label) == ["east", "northeast", "north"],
                  abs(near.hits[0].score) < 1e-6, near.hits.allSatisfy({ $0.fields.contains { $0.name == "title" } && !$0.fields.contains { $0.name == "embedding" } }),
                  loose.hits.map(\.label) == ["1", "2"], report.sections[0].table.rows.count == 3, report.sections[2].table.rows.count == 2 else {
                throw Failure("\(engine) vector search was wrong: \(near.hits.map { "\($0.label)=\($0.score)" }) / \(loose.hits.map(\.label))")
            }
            do {
                _ = try session.searchVector(targets, targets.vectors[0], text: "[1, 0]", limit: 3)
                throw Failure("A 2-number vector searched a 3-dimensional column.")
            } catch let error as Failure where error.errorDescription?.contains("3 numbers") == true {}
        } else if !targets.vectors.isEmpty || !targets.vectorNote.contains(engine == "MariaDB" ? "MariaDB 11.7" : "MySQL") {
            throw Failure("\(engine) without vectors was reported wrongly: \(targets.vectorNote)")
        }
        guard MySqlSearch.dimensions("vector(768)") == 768, MySqlSearch.indexDistance("  VECTOR KEY `v` (`e`) `DISTANCE`='cosine'", "v") == "cosine",
              MySqlSearch.indexDistance("  VECTOR KEY `v` (`e`) `M`=8", "v") == "euclidean", MySqlSearch.vectorSupport("11.8.2-MariaDB", mariaDb: true).isEmpty,
              MySqlSearch.vectorSupport("11.4.5-MariaDB", mariaDb: true).contains("11.7"), MySqlSearch.vectorSupport("9.1.0", mariaDb: false).contains("HeatWave") else {
            throw Failure("MySQL vector metadata was read wrongly.")
        }
    }

    static func check() throws {
        for input in ["SELECT 1; SELECT 2", "SELECT 1 INTO OUTFILE 'disabled'", "SELECT * FROM shipments FOR UPDATE",
                      "WITH sample AS (SELECT 1) DELETE FROM shipments", "SELECT 1 /*! INTO @a */", "SELECT 1 /*M! INTO @a */",
                      "SELECT /*+ SET_VAR(max_execution_time=100) */ 1", "SELECT GET_LOCK('disabled', 1)", "SELECT @var := 1"] {
            do { try validate(input, mode: "") }
            catch { continue }
            throw Failure("A blocked SQL statement was accepted.")
        }
        try validate("WITH sample AS (SELECT 1) SELECT * FROM sample; # comment", mode: "")
        guard let uri = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_MYSQL_URI"] else { return }
        let session = try MySqlWorkspace(address: uri)
        let engine = uri.hasPrefix("mariadb:") ? "MariaDB" : "MySQL"
        let catalog = try session.discover()
        let checkHistory = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_MARIADB_HISTORY"] == "1"
        guard catalog.engine == engine, catalog.relations.count == (checkHistory ? 6 : 4),
              let relation = catalog.relations.first(where: { $0.name == "shipments" })
        else { throw Failure("MySQL or MariaDB schema discovery failed.") }
        guard !relation.hasVersionHistory else { throw Failure("A regular table was marked as system-versioned.") }
        if checkHistory {
            guard let explicit = catalog.relations.first(where: { $0.name == "temporal\u{60}orders" }), explicit.hasVersionHistory,
                  let implicit = catalog.relations.first(where: { $0.name == "temporal_implicit" }), implicit.hasVersionHistory
            else { throw Failure("MariaDB versioned table discovery failed.") }
            let snapshot = try session.versionHistory(explicit)
            let history = snapshot.preview
            let implicitHistory = try session.versionHistory(implicit).preview
            let current = try session.browse(explicit, page: 0)
            guard history.columns == ["id", "note", "payload", "optional_note", "row_number_in_preview", "Valid from", "Valid until"],
                  history.rows.count == 3, history.rows[0][1] == "After update",
                  Set(history.rows.map { $0[1] }) == Set(["After update", "Before update", "Deleted row"]),
                  implicitHistory.rows.map({ $0[1] }) == ["Current value", "Initial value"],
                  current.rows.map({ $0[1] }) == ["After update"]
            else { throw Failure("MariaDB lost versions, period columns or history order.") }
            guard let pair = snapshot.pairs.first, snapshot.pairs.count == 1, history.rows[pair.older][1] == "Before update" else {
                throw Failure("MariaDB did not pair the matching row versions.")
            }
            let changes = snapshot.difference(pair)
            guard changes.rows.count == 3, changes.rows[0][1] == "Before update", changes.rows[0][2] == "After update",
                  changes.rows[1][3] == "Changed beyond this preview",
                  changes.isNull(row: 2, column: 1), !changes.isNull(row: 2, column: 2), changes.rows[2][2] == "NULL"
            else { throw Failure("MariaDB did not preserve long-value changes or SQL NULL.") }
            if let limitedURI = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI"] {
                let limited = try MySqlWorkspace(address: limitedURI)
                guard let table = try limited.discover().relations.first(where: { $0.name == "limited_history" }) else {
                    throw Failure("The restricted versioned table was missing.")
                }
                do {
                    _ = try limited.versionHistory(table)
                    throw Failure("Ordinary columns were exposed as validity periods.")
                } catch let error as Failure where error.localizedDescription.contains("cannot verify the system-period columns") {}
            }
        }
        let indexes = try session.indexes(relation)
        guard let names = indexes.columns.firstIndex(of: "Key_name"), let sequence = indexes.columns.firstIndex(of: "Seq_in_index"),
              let column = indexes.columns.firstIndex(of: "Column_name"), let length = indexes.columns.firstIndex(of: "Sub_part"),
              let notes = catalog.relations.first(where: { $0.name == "lane`notes" }) else {
            throw Failure("MySQL index or foreign-key fixture metadata is missing.")
        }
        let prefix = indexes.rows.filter { $0[names] == "shipment_prefix" }.sorted { $0[sequence] < $1[sequence] }
        guard prefix.count == 2, prefix[0][column] == "note", prefix[0][length] == "12", prefix[1][column] == "id" else {
            throw Failure("MySQL index term order or prefix length was lost.")
        }
        if engine == "MariaDB" {
            guard let ignored = indexes.columns.firstIndex(of: "Ignored"), prefix[0][ignored] == "YES" else {
                throw Failure("MariaDB ignored index metadata was lost.")
            }
        } else {
            guard let visible = indexes.columns.firstIndex(of: "Visible"), let expression = indexes.columns.firstIndex(of: "Expression"),
                  indexes.rows.contains(where: { $0[names] == "shipment_lower" && $0[visible] == "NO" && $0[expression].lowercased().contains("lower") }) else {
                throw Failure("MySQL invisible functional index metadata was lost.")
            }
        }
        guard try session.foreignKeys(notes).rows == [
            ["lane_lookup", "1", "zone", "cowboy_fixture", "lanes", "zone", "CASCADE", "RESTRICT"],
            ["lane_lookup", "2", "code", "cowboy_fixture", "lanes", "code", "CASCADE", "RESTRICT"]
        ] else { throw Failure("Foreign-key metadata lost table scope, key order, or referential actions.") }
        let columns = try session.structure(relation)
        let first = try session.browse(relation, page: 0), second = try session.browse(relation, page: 1)
        guard columns.rows.count == 4, columns.rows[3][5].contains("GENERATED"), first.rows.count == 100,
              first.truncated, first.isNull(row: 0, column: 1), first.rows[0][2] == "X'FF0009' · 3 bytes",
              !second.truncated, second.rows.count == 21, second.rows.first?.first == "101"
        else { throw Failure("MySQL or MariaDB generated columns, paging or values failed.") }
        let firstKey: [String] = first.rowKeys.first ?? []
        guard first.rowKeys.count == 100, firstKey == ["1"], first.columns.count == 4 else {
            throw Failure("MySQL or MariaDB pages lost their row keys for staged edits.")
        }
        let result = try session.query("WITH sample AS (SELECT id,note FROM outbound WHERE id=2) SELECT id AS value,note AS value FROM sample",
                                       explain: false)
        let plan = try session.query("SELECT * FROM shipments WHERE id=9", explain: true)
        guard result.columns == ["value", "value"], result.rows.first?.last == "Shipment 2",
              plan.rows.first?.first?.contains("query_block") == true
        else { throw Failure("MySQL or MariaDB SELECT or query plan checks failed.") }
        let environment = ProcessInfo.processInfo.environment
        if let digestURI = environment["DBCOWBOY_TEST_MYSQL_DIGEST_URI"] {
            let digests = try MySqlWorkspace(address: digestURI).statementDigests()
            guard digests.columns == ["Normalized statement", "Calls", "Total ms", "Average ms", "Rows examined", "Errors", "Last seen"],
                  digests.rows.contains(where: { $0[0].contains("shipments") && $0[0].contains("note") &&
                      $0[0].contains("?") && !$0[0].contains("42") && (Int($0[1]) ?? 0) > 0 }),
                  !digests.rows.contains(where: { $0[0].contains("outside_digest_probe") })
            else { throw Failure("Statement digests lost normalization, timing metadata, or schema isolation.") }
            do {
                _ = try session.statementDigests()
                throw Failure("A user without the digest grant read statement digests.")
            } catch let error as Failure where error.localizedDescription.contains("cannot read statement digests") {}
        } else if environment["DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"] == "1" {
            do {
                _ = try session.statementDigests()
                throw Failure("A server with Performance Schema disabled reported digest rows.")
            } catch let error as Failure where error.localizedDescription.contains("Performance Schema is disabled") {}
        }
        // Health: redundant indexes come from information_schema, so every account sees them; statement statistics need
        // performance_schema (off on MariaDB by default) and a grant this account lacks.
        let health = try session.health()
        let covered = MySqlHealth.redundant(health.indexes ?? [])
        let disabled = environment["DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED"] == "1"
        guard covered.contains(where: { $0.table == "lanes" && $0.redundant == "lanes_zone" && $0.covering.hasPrefix("PRIMARY") }),
              health.digests == nil, !health.digestNote.isEmpty, health.status["select_scan"] != nil,
              disabled ? (!health.performanceSchema && health.digestNote.contains("performance_schema is off"))
                       : (health.performanceSchema && health.digestNote.contains("can't read")),
              MySqlHealth.report(health).sections.count == 7 else {
            throw Failure("MySQL health notes or redundant indexes were wrong: \(health.digestNote) / \(health.indexNote)")
        }
        if let digestURI = environment["DBCOWBOY_TEST_MYSQL_DIGEST_URI"] {
            // Health with statement and index statistics: the digest reader may read them, though not InnoDB status.
            let healthy = try MySqlWorkspace(address: digestURI).health()
            guard healthy.performanceSchema, let found = healthy.digests, !found.isEmpty, found.contains(where: { $0.text.contains("shipments") }),
                  !found.contains(where: { $0.text.contains("outside_digest_probe") }), healthy.unused != nil, healthy.tableIo != nil,
                  healthy.lockWaits != nil, healthy.innodbNote.contains("PROCESS"), MySqlHealth.report(healthy).figure != nil,
                  MySqlHealth.report(healthy).sections.first?.table.rows.count == found.count else {
                throw Failure("MySQL health with statement statistics failed.")
            }
        }
        // Plugins: every server lists InnoDB and an active authentication plugin; MariaDB also lists plugins it could
        // install, and MySQL components need a grant this account lacks.
        let plugins = try session.plugins()
        let maria = disabled
        let pluginReport = MySqlPlugins.report(plugins)
        guard plugins.mariaDb == maria, plugins.listsAvailable == maria,
              plugins.plugins.contains(where: { $0.name == "InnoDB" && $0.type == "STORAGE ENGINE" && $0.status == "ACTIVE" }),
              plugins.plugins.contains(where: { $0.type == "AUTHENTICATION" && $0.status == "ACTIVE" }),
              !maria || plugins.plugins.contains(where: { $0.status == "NOT INSTALLED" && !$0.library.isEmpty }),
              plugins.engines?.rows.contains(where: { $0[0] == "InnoDB" && $0[1] == "DEFAULT" }) == true,
              maria || (plugins.components == nil && plugins.componentNote.contains("mysql.component")),
              pluginReport.figure != nil, pluginReport.sections.contains(where: { $0.title == "Available" }) == maria else {
            throw Failure("MySQL or MariaDB plugins were read wrongly.")
        }
        try checkSearch(uri, engine: engine)
        // Redundant indexes: a leading prefix is covered; uniqueness is kept; of two identical indexes the later name goes.
        func indexColumn(_ index: String, _ unique: Bool, _ position: Int, _ name: String) -> MySqlHealth.IndexColumn {
            MySqlHealth.IndexColumn(schema: "s", table: "t", index: index, unique: unique, position: position, column: name, subPart: 0, type: "BTREE")
        }
        let rules = MySqlHealth.redundant([indexColumn("PRIMARY", true, 1, "a"), indexColumn("PRIMARY", true, 2, "b"), indexColumn("by_a", false, 1, "a"),
                                           indexColumn("unique_a", true, 1, "a"), indexColumn("by_b", false, 1, "b"), indexColumn("copy_b", false, 1, "b"),
                                           indexColumn("by_ba", false, 1, "b"), indexColumn("by_ba", false, 2, "a")])
        guard rules.map({ "\($0.redundant)>\($0.covering)" }).sorted() == ["by_a>PRIMARY (a, b)", "by_b>by_ba (b, a)", "copy_b>by_ba (b, a)"] else {
            throw Failure("Redundant index rules were wrong.")
        }
        guard MySqlHealth.latestDeadlock("x\n------------------------\nLATEST DETECTED DEADLOCK\n------------------------\n2026-11-30 10:00:00 0x1\n*** (1) TRANSACTION:\n------------\nTRANSACTIONS\n") ==
                "2026-11-30 10:00:00 0x1\n*** (1) TRANSACTION:", MySqlHealth.latestDeadlock("no deadlock here").isEmpty else {
            throw Failure("The latest deadlock was not cut from InnoDB status.")
        }
        try checkExtras(uri, engine: engine, maria: maria)
        if environment["DBCOWBOY_TEST_EDITS"] == "1" { try checkEdits(uri, engine: engine) }
    }

    /// Extras (README, MySQL and MariaDB extras): pure checks first, then the cowboy_extras database (mysql-extras.sql,
    /// and mariadb-extras.sql on MariaDB) when DBCOWBOY_TEST_MYSQL_EXTRAS is 1, then a replica and its source when given.
    private static func checkExtras(_ uri: String, engine: String, maria: Bool) throws {
        let environment = ProcessInfo.processInfo.environment
        let binary = try MySqlExtras.parseMariaDb(table: "t", column: "c", type: "SINGLE_PREC_HB", histogram: "4080C0", min: "0", max: "100", nulls: 0, sampling: "")
        let doubled = try MySqlExtras.parseMariaDb(table: "t", column: "c", type: "DOUBLE_PREC_HB", histogram: "FF7F", min: "a", max: "z", nulls: 0.5, sampling: "")
        guard binary.buckets.count == 4, binary.buckets[0].from == "0", binary.buckets[0].share == 0.25, binary.buckets[0].to.hasPrefix("25.09"),
              binary.buckets[3].to == "100", doubled.buckets.count == 2, doubled.buckets[0].share == 0.25, doubled.buckets[0].to.hasSuffix("of the range") else {
            throw Failure("MariaDB binary histograms were read wrongly: \(binary.buckets)")
        }
        let histogram = try MySqlExtras.parseMySql(table: "t", column: "c", json: #"{"buckets": [[1, 4, 0.25, 4], [5, 9, 0.75, 5], [10, 12, 0.9, 3]], "null-values": 0.1, "last-updated": "2026-01-02 03:04:05.000000", "sampling-rate": 0.5, "histogram-type": "equi-height", "number-of-buckets-specified": 4, "data-type": "int"}"#)
        let singleton = try MySqlExtras.parseMySql(table: "t", column: "c", json: #"{"buckets": [["base64:type254:ZWFzdA==", 0.5], ["base64:type254:d2VzdA==", 1.0]], "histogram-type": "singleton"}"#)
        let drawn = MySqlExtras.histogramColumns(histogram.buckets, rows: 100).marks.filter { $0.kind == "Rect" }.count
        guard histogram.type == "equi-height", histogram.sampling == "50% of rows", histogram.requested == 4, histogram.nulls == 0.1, histogram.buckets.count == 3,
              abs(histogram.buckets[1].share - 0.5) < 1e-9, histogram.buckets[2] == MySqlExtras.Bucket(from: "10", to: "12", share: histogram.buckets[2].share, distinct: 3),
              singleton.buckets.map(\.from) == ["east", "west"], drawn == 3,
              MySqlExtras.createHistogram(mariaDb: false, table: "a`b", column: "c") == "ANALYZE TABLE `a``b` UPDATE HISTOGRAM ON `c` WITH 32 BUCKETS;",
              MySqlExtras.createHistogram(mariaDb: true, table: "t", column: "c") == "ANALYZE TABLE `t` PERSISTENT FOR COLUMNS (`c`) INDEXES ();",
              !MySqlExtras.histogrammable(mariaDb: false, dataType: "json"), MySqlExtras.histogrammable(mariaDb: true, dataType: "longtext") else {
            throw Failure("MySQL histograms were read or drawn wrongly: \(histogram.buckets) \(singleton.buckets)")
        }
        var status = Figures.table(["Connection_name", "Master_Host", "Master_Port", "Slave_IO_Running", "Slave_SQL_Running", "Seconds_Behind_Master",
                                    "Gtid_IO_Pos", "Gtid_Slave_Pos", "Last_IO_Errno", "Last_IO_Error", "Last_SQL_Errno", "Last_SQL_Error", "Slave_SQL_Running_State"])
        status.rows = [["east", "db1", "3307", "Connecting", "Yes", "NULL", "0-1-5", "0-1-4", "2003", "Can't connect", "0", "", ""]]
        status.nullColumns = [[5]]
        let channel = MySqlExtras.channels(status)[0]
        guard channel == MySqlExtras.Channel(name: "east", source: "db1:3307", io: "Connecting", sql: "Yes", lag: "", gtid: "received 0-1-5 · applied 0-1-4",
                                             state: "", ioError: "2003: Can't connect", sqlError: ""), !MySqlExtras.healthy(channel) else {
            throw Failure("Replication channels were read wrongly: \(channel)")
        }
        let function = MySqlExtras.signature("f", type: "FUNCTION", returns: "int", parameters: [MySqlExtras.Parameter(routine: "f", position: 1, mode: "IN", name: "a", type: "int")])
        let procedure = MySqlExtras.signature("p", type: "PROCEDURE", returns: "", parameters: [MySqlExtras.Parameter(routine: "p", position: 2, mode: "OUT", name: "b", type: "int"),
                                                                                                MySqlExtras.Parameter(routine: "p", position: 1, mode: "IN", name: "a", type: "int")])
        guard function == "FUNCTION `f`(`a` int) RETURNS int", procedure == "PROCEDURE `p`(IN `a` int, OUT `b` int)",
              MySqlExtras.schedule(type: "RECURRING", at: "", value: "1", field: "DAY", starts: "2030-01-01 00:00:00", ends: "") == "EVERY 1 DAY STARTS '2030-01-01 00:00:00'",
              MySqlExtras.schedule(type: "RECURRING", at: "", value: "1 2", field: "DAY_HOUR", starts: "", ends: "2031-01-01 00:00:00") == "EVERY '1 2' DAY_HOUR ENDS '2031-01-01 00:00:00'",
              MySqlExtras.schedule(type: "ONE TIME", at: "2030-01-01 00:00:00", value: "", field: "", starts: "", ends: "") == "AT '2030-01-01 00:00:00'",
              MySqlExtras.offset(0.5, span: 1000) == 500, MySqlExtras.offset(2, span: 1000) == 1000, MySqlExtras.offset(.nan, span: 10) == 10,
              MySqlExtras.isMoment("2024-06-01 00:00:00.000000"), !MySqlExtras.isMoment("2024-06-01' OR 1"),
              MySqlExtras.percent(1) == "100%", MySqlExtras.percent(0.125) == "12.5%", MySqlExtras.percent(0.0025) == "0.25%" else {
            throw Failure("Routine signatures, event schedules or the time travel slider were wrong.")
        }
        // Server status reads the same connections as Activity, and lists the running ones: at least this check's own.
        let server = try MySqlWorkspace(address: uri).serverStatus()
        guard let command = server.activity.columns.firstIndex(of: "Command"), !server.activity.rows.isEmpty,
              server.activity.rows.allSatisfy({ $0[command] != "Sleep" && $0[command] != "Daemon" }),
              server.note.contains("Activity lists every connection") else {
            throw Failure("\(engine) server status was read wrongly: \(server.note)")
        }
        if environment["DBCOWBOY_TEST_MYSQL_EXTRAS"] == "1" {
            let session = try MySqlWorkspace(address: uri.replacingOccurrences(of: "/cowboy_fixture", with: "/cowboy_extras"))
            try checkExtrasFixture(session, uri: uri.replacingOccurrences(of: "/cowboy_fixture", with: "/cowboy_extras"), engine: engine, maria: maria)
            if maria, let limited = environment["DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI"] {
                let denied = try MySqlWorkspace(address: limited).histograms(chosen: "")
                guard denied.histograms.isEmpty, denied.note.contains("SELECT on mysql.column_stats") else {
                    throw Failure("MariaDB histograms without the grant were reported wrongly: \(denied.note)")
                }
            }
        }
        // Replication on a real replica and on its source (local only: a source and replica container pair, read with an
        // account that has the monitoring privileges). Each is checked on its own, so each can run where it is reachable.
        if let replicaUri = environment["DBCOWBOY_TEST_MYSQL_REPLICA_URI"] {
            let onReplica = try MySqlWorkspace(address: replicaUri).replication()
            let report = MySqlExtras.replicationReport(onReplica)
            guard let link = onReplica.channels?.first, onReplica.channels?.count == 1, link.io == "Yes", link.sql == "Yes", link.lag == "0",
                  link.ioError.isEmpty, link.sqlError.isEmpty, !link.source.isEmpty, link.gtid.contains("applied"),
                  MySqlExtras.role(onReplica).hasPrefix("Replica of " + link.source),
                  report.facts.contains(where: { $0.name == "Read only" && $0.value == "Yes" }), report.figure?.marks.contains(where: { $0.role == "teal" }) == true,
                  report.sections[0].table.rows.count == 1 else {
                throw Failure("Replication on a real replica was read wrongly: \(MySqlExtras.role(onReplica)) \(onReplica.channelNote)")
            }
        }
        if let sourceUri = environment["DBCOWBOY_TEST_MYSQL_SOURCE_URI"] {
            let onSource = try MySqlWorkspace(address: sourceUri).replication()
            let report = MySqlExtras.replicationReport(onSource)
            guard onSource.channels?.isEmpty == true, onSource.replicas?.rows.count == 1, onSource.binaryLog?.rows.count == 1,
                  MySqlExtras.role(onSource).contains("Source for 1 replica"), report.sections[1].table.rows.count == 1,
                  report.figure?.marks.contains(where: { $0.role == "series:0" }) == true else {
                throw Failure("Replication on a source was read wrongly: \(MySqlExtras.role(onSource)) \(onSource.replicaNote) \(onSource.binaryLogNote)")
            }
        }
    }

    private static func checkExtrasFixture(_ session: MySqlWorkspace, uri: String, engine: String, maria: Bool) throws {
        // Histograms: equi-height and singleton on MySQL, JSON_HB on MariaDB; every other column says how to build one.
        let histograms = try session.histograms(chosen: "parcels.zone")
        guard histograms.note.isEmpty, let weight = histograms.histograms.first(where: { $0.name == "parcels.weight" }),
              let zone = histograms.histograms.first(where: { $0.name == "parcels.zone" }) else {
            throw Failure("\(engine) histograms were missing: \(histograms.note)")
        }
        let report = MySqlExtras.histogramReport(histograms)
        let total = weight.buckets.reduce(0) { $0 + $1.share }
        let typed = maria ? weight.type == "JSON_HB" && weight.sampling.contains("100")
            : weight.type == "equi-height" && weight.sampling == "100% of rows" && zone.type == "singleton"
        let create = MySqlExtras.createHistogram(mariaDb: maria, table: "parcels", column: "id")
        guard weight.buckets.count == 8, weight.buckets.first?.from == "0", weight.buckets.last?.to == "100", abs(total - 1) < 0.02,
              weight.buckets.allSatisfy({ $0.distinct > 0 }), !weight.updated.isEmpty, zone.buckets.map(\.from) == ["east", "north", "south", "west"],
              zone.buckets.allSatisfy({ abs($0.share - 0.25) < 1e-6 }), typed,
              histograms.without.contains(where: { $0.table == "parcels" && $0.column == "id" }), !histograms.without.contains(where: { $0.column == "weight" }),
              histograms.without.contains(where: { $0.column == "details" }) == maria,
              report.facts.contains(where: { $0.name == "Column" && $0.value == "parcels.zone" }),
              report.figure?.marks.filter({ $0.role == "series:0" }).count == 4, report.sections[2].table.rows.contains(where: { $0[3] == create }) else {
            throw Failure("\(engine) histograms were read wrongly: \(histograms.histograms.map { "\($0.name):\($0.type):\($0.buckets)" })")
        }
        // Time travel: MariaDB's prices table at each recorded change; MySQL says it has no system versioning.
        let travel = try session.timeTravel(table: "", fraction: 1, moment: "")
        if maria {
            guard travel.tables == ["prices"], travel.changes.map({ String($0.moment.prefix(10)) }) == ["2024-01-01", "2024-06-01", "2025-01-01"],
                  travel.changes[0].offset == 0, travel.count == 2, travel.currentCount == 2, travel.moment == travel.now, travel.fraction == 1 else {
                throw Failure("MariaDB time travel read the range wrongly: \(travel.note) \(travel.changes)")
            }
            let middle = try session.timeTravel(table: "prices", fraction: 0, moment: travel.changes[1].moment)
            let earliest = try session.timeTravel(table: "prices", fraction: 0, moment: "")
            let halfway = try session.timeTravel(table: "prices", fraction: 0.5, moment: "")
            let travelReport = MySqlExtras.timeTravelReport(middle)
            let prices = middle.rows?.rows.map { "\($0[0]):\($0[2])" } ?? []
            guard middle.count == 3, prices == ["1:5.50", "2:6.00", "3:7.00"],
                  abs(middle.fraction - Double(travel.changes[1].offset) / Double(middle.span)) < 1e-3,
                  earliest.moment == earliest.earliest, earliest.count == 2, earliest.rows?.rows.map({ $0[2] }) == ["5.00", "6.00"],
                  halfway.fraction > 0.49, halfway.fraction < 0.51, halfway.moment > travel.changes[2].moment, halfway.count == 2,
                  travelReport.figure?.marks.filter({ $0.key.hasPrefix("change:") }).count == 3, travelReport.sections[0].table.rows.count == 3 else {
                throw Failure("MariaDB time travel showed the wrong rows: \(prices) \(earliest.moment) \(halfway.moment)")
            }
        } else if travel.rows != nil || !travel.note.contains("MariaDB") || MySqlExtras.timeTravelReport(travel).figure != nil {
            throw Failure("MySQL time travel didn't say it needs MariaDB.")
        }
        // Replication on a server that isn't a replica, for an account without the monitoring privileges.
        let replication = try session.replication()
        let replicationReport = MySqlExtras.replicationReport(replication)
        guard replication.channels == nil, replication.channelNote.contains(maria ? "SLAVE MONITOR" : "REPLICATION CLIENT"),
              replication.replicas == nil, replication.replicaNote.contains(maria ? "REPLICATION MASTER ADMIN" : "REPLICATION SLAVE"),
              replication.binaryLog == nil, replication.binaryLogNote.contains(maria ? "log_bin is off" : "REPLICATION CLIENT"),
              MySqlExtras.role(replication).hasPrefix(maria ? "Not a source" : "Writes a binary log"), !replication.galera,
              replicationReport.sections.count == 3, replicationReport.figure != nil, replicationReport.caption.contains("privilege") else {
            throw Failure("\(engine) replication without privileges was reported wrongly: \(MySqlExtras.role(replication)) / \(replication.channelNote)")
        }
        // Schema objects with their definitions.
        let objects = try session.objects()
        let objectReport = MySqlExtras.objectReport(objects)
        func cell(_ table: QueryResult?, _ column: String, _ row: Int = 0) -> String {
            guard let table, row < table.rows.count, let index = table.columns.firstIndex(of: column) else { return "" }
            return table.rows[row][index]
        }
        let generated = (objects.generated?.rows.indices.map { "\(cell(objects.generated, "Column", $0)):\(cell(objects.generated, "Kind", $0))" }) ?? []
        let sequences = maria ? objects.sequences?.rows.count == 1 && cell(objects.sequences, "Next value not cached") == "1000" &&
            cell(objects.sequences, "Increment") == "10" && cell(objects.sequences, "Definition").contains("increment by 10") : objects.sequences == nil
        guard objects.routines?.rows.count == 2, cell(objects.routines, "Signature").hasPrefix("FUNCTION `is_heavy`(`weight` int"),
              cell(objects.routines, "Definition").hasSuffix("RETURN weight > 50"),
              cell(objects.routines, "Signature", 1).hasPrefix("PROCEDURE `parcels_in_zone`(IN `wanted` varchar(10), OUT `total` int"),
              objects.triggers?.rows.count == 1, cell(objects.triggers, "Definition").contains("BEFORE INSERT ON `parcels` FOR EACH ROW\nSET NEW.weight"),
              objects.events?.rows.count == 1, cell(objects.events, "Schedule") == "EVERY 1 DAY STARTS '2030-01-01 00:00:00'", cell(objects.events, "Status") == "DISABLED",
              objects.invisible?.rows.count == 1, cell(objects.invisible, "Index") == "parcels_weight", cell(objects.invisible, "Columns") == "`weight`",
              cell(objects.invisible, "To use it again").hasSuffix(maria ? "NOT IGNORED;" : "VISIBLE;"),
              generated == ["label:Virtual", "heavy:Stored"], objects.json?.rows.count == 1, cell(objects.json, "Column") == "details", sequences,
              objectReport.sections.count == (maria ? 7 : 6), objectReport.figure != nil, !objects.scheduler.isEmpty else {
            throw Failure("\(engine) schema objects were read wrongly: \(objects.routineNote) \(objects.triggerNote) \(objects.eventNote) \(objects.sequenceNote) \(objects.invisibleNote)")
        }
        // Activity: an idle connection sleeps while the view reads; hiding sleeping connections leaves it out.
        let idle = try MySqlWorkspace(address: uri)
        var activity = MySqlExtras.ActivityReading()
        let idleId: Int64 = try idle.read { connection in
            let id = Int64(try connection.read("SELECT CONNECTION_ID()", limit: 1).rows.first?.first ?? "") ?? 0
            activity = try session.activity(hideSleeping: false)
            return id
        }
        let sleeper = activity.connections.first { $0.id == idleId }
        let shownAll = MySqlExtras.activityReport(activity).sections[0].table.rows.count
        activity.hideSleeping = true
        let hidden = MySqlExtras.activityReport(activity)
        guard let sleeper, sleeper.command == "Sleep", sleeper.user == "cowboy_reader", sleeper.database == "cowboy_extras",
              activity.connections.contains(where: { $0.id == activity.selfId && $0.command == "Query" }),
              activity.source == (maria ? "information_schema.PROCESSLIST" : "performance_schema.threads"),
              maria ? activity.note.contains("performance_schema is off") : !activity.note.contains("PROCESSLIST"),
              !hidden.sections[0].table.rows.contains(where: { $0[4] == "Sleep" }), hidden.sections[0].table.rows.count < shownAll,
              hidden.facts.contains(where: { $0.name == "Sleeping" && $0.value != "0" }) else {
            throw Failure("\(engine) activity was read wrongly: \(activity.source) \(activity.note) \(activity.connections.map { "\($0.id):\($0.user):\($0.command)" })")
        }
    }
}

// MARK: Row edits (README, Row edits)

extension MySqlWorkspace {
    private static let binaryTypes: Set<String> = [
        "binary", "varbinary", "tinyblob", "blob", "mediumblob", "longblob", "bit", "geometry", "point", "linestring",
        "polygon", "multipoint", "multilinestring", "multipolygon", "geometrycollection", "geomcollection"
    ]
    private static let generatedMarkers = ["virtual generated", "stored generated", "persistent generated", "row start", "row end"]

    /// A column in the form staging reads and compares it: server text, or hex for binary columns.
    private static func textForm(_ column: EngineChanges.Column) -> String {
        let name = "t." + identifier(column.name)
        return column.binary ? "HEX(\(name))" : "CAST(\(name) AS CHAR CHARACTER SET utf8mb4)"
    }

    private static func splitKeys(_ result: inout QueryResult, count: Int) {
        let width = result.columns.count - count
        guard width >= 0 else { return }
        result.columns.removeLast(count)
        for index in result.rows.indices {
            result.rowKeys.append(Array(result.rows[index][width...]))
            result.rows[index].removeLast(count)
            if result.nullColumns.indices.contains(index) {
                result.nullColumns[index] = result.nullColumns[index].filter { $0 < width }
            }
        }
    }

    /// The columns, key and editability of a table or view for staged row edits.
    func editTable(_ relation: Relation) throws -> EngineChanges.Table {
        try read { connection in try Self.editTable(connection, database: endpoint.database, name: relation.name) }
    }

    private static func editTable(_ connection: Connection, database: String, name: String) throws -> EngineChanges.Table {
        let predicate = "WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(\(try connection.quote(database)) AS BINARY) " +
            "AND CAST(TABLE_NAME AS BINARY) = CAST(\(try connection.quote(name)) AS BINARY)"
        let tables = try connection.read("SELECT TABLE_TYPE, coalesce(ENGINE,''), coalesce(CREATE_OPTIONS,'') FROM information_schema.TABLES \(predicate)",
                                         limit: 1)
        guard let kind = tables.rows.first else { throw Failure("\(name) is no longer in this database. Refresh the schema.") }
        let described = try connection.read("""
            SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, IF(COLUMN_DEFAULT IS NULL, '0', '1'), LOWER(EXTRA), LOWER(DATA_TYPE)
            FROM information_schema.COLUMNS \(predicate) ORDER BY ORDINAL_POSITION
            """, limit: 4096, textLimit: 1024)
        var columns: [EngineChanges.Column] = []
        for row in described.rows {
            let extra = row[4]
            let generated = generatedMarkers.contains { extra.contains($0) }
            let autoIncrement = extra.contains("auto_increment")
            let nullable = row[2] == "YES"
            let hasDefault = row[3] == "1" || nullable || autoIncrement || generated
            columns.append(EngineChanges.Column(name: row[0], type: row[1], nullable: nullable, hasDefault: hasDefault,
                                                generated: generated, binary: binaryTypes.contains(row[5]), autoIncrement: autoIncrement))
        }
        let unique = try connection.read("""
            SELECT INDEX_NAME, COLUMN_NAME, coalesce(SUB_PART, 0) FROM information_schema.STATISTICS \(predicate) AND NON_UNIQUE = 0
            ORDER BY INDEX_NAME = 'PRIMARY' DESC, INDEX_NAME, SEQ_IN_INDEX
            """, limit: 4096, textLimit: 1024)
        // The primary key, else the first unique key whose parts are whole NOT NULL columns.
        var candidates: [(name: String, columns: [String], usable: Bool)] = []
        for (index, row) in unique.rows.enumerated() {
            let column = columns.first { $0.name == row[1] }
            let whole = !unique.isNull(row: index, column: 1) && row[2] == "0"
            let usable = whole && column?.nullable == false
            if let last = candidates.last, last.name == row[0] {
                candidates[candidates.count - 1].columns.append(row[1])
                candidates[candidates.count - 1].usable = last.usable && usable
            } else {
                candidates.append((row[0], [row[1]], usable))
            }
        }
        let key = candidates.first { $0.usable }
        var keyLabel = ""
        if let key {
            keyLabel = (key.name == "PRIMARY" ? "Primary key" : "Unique key \(key.name)") + " (" + key.columns.joined(separator: ", ") + ")"
        }
        let engine = kind[1]
        let lowered = engine.lowercased()
        let transactional = lowered == "innodb" || lowered == "rocksdb" || (lowered == "aria" && kind[2].lowercased().contains("transactional=1"))
        var readOnly: String?
        if kind[0] == "VIEW" {
            readOnly = "\(name) is a view. Views are read-only here; open a base table to stage row edits."
        } else if kind[0] != "BASE TABLE" && kind[0] != "SYSTEM VERSIONED" {
            readOnly = "\(name) isn't a base table, so its rows are read-only here."
        } else if !transactional {
            let shown = engine.isEmpty ? "an unknown" : "the \(engine)"
            readOnly = "\(name) uses \(shown) storage engine, which can't roll back a batch, so its rows are read-only here. Row edits need a transactional engine such as InnoDB."
        }
        var keyNote: String?
        if key == nil {
            keyNote = "\(name) has no primary key or unique key on NOT NULL columns, so its rows can't be edited or deleted here. Inserts can still be staged."
        }
        return EngineChanges.Table(name: name, columns: columns, key: key?.columns ?? [], keyLabel: keyLabel, readOnly: readOnly, keyNote: keyNote)
    }

    /// Re-reads a row by its key in server text form (binary columns as hex), the form the apply compares, so floats,
    /// dates, JSON and bytes don't conflict with themselves. `key` is the row's key from the browse page.
    func originalRow(_ table: EngineChanges.Table, key: [String]) throws -> (fields: [EngineChanges.Field], key: [EngineChanges.Cell]) {
        guard !table.key.isEmpty, key.count == table.key.count else { throw Failure("This row's key wasn't read. Reload the page and try again.") }
        return try read { connection in
            var terms: [String] = []
            for (name, value) in zip(table.key, key) {
                guard let column = table.column(name) else { throw Failure("\(table.name) has no key column \(name).") }
                let literal = try connection.quote(value)
                let field = "t." + Self.identifier(name)
                if column.binary {
                    terms.append("\(field) = UNHEX(\(literal))")
                } else {
                    terms.append("\(field) = \(literal) AND CAST(\(field) AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin = \(literal)")
                }
            }
            let projection = table.columns.map { Self.textForm($0) }.joined(separator: ", ")
            let target = Self.identifier(endpoint.database) + "." + Self.identifier(table.name)
            let found = try connection.read("SELECT \(projection) FROM \(target) AS t WHERE \(terms.joined(separator: " AND ")) LIMIT 2",
                                            limit: 2, textLimit: Int.max)
            guard found.rows.count == 1 else {
                throw Failure(found.rows.isEmpty ? "The row is no longer in \(table.name). Reload the page." : "More than one row in \(table.name) matched the key.")
            }
            var fields: [EngineChanges.Field] = []
            for (index, column) in table.columns.enumerated() {
                let value: EngineChanges.Cell = found.isNull(row: 0, column: index) ? .null : .text(found.rows[0][index])
                fields.append(EngineChanges.Field(name: column.name, value: value))
            }
            let cells: [EngineChanges.Cell] = table.key.map { name in fields.first { $0.name == name }?.value ?? .null }
            return (fields, cells)
        }
    }

    /// The statements a staged change runs, with their parameters; the review shows exactly these.
    func statements(_ change: EngineChanges.Change, table: EngineChanges.Table) throws -> [EngineChanges.Statement] {
        try Self.statements(change, table: table, database: endpoint.database)
    }

    private static func statements(_ change: EngineChanges.Change, table: EngineChanges.Table, database: String) throws -> [EngineChanges.Statement] {
        let target = identifier(database) + "." + identifier(table.name)
        var parameters: [EngineChanges.Cell] = []
        var names: [String] = []
        var slots: [String] = []
        for value in change.values {
            guard let column = table.column(value.name) else { throw Failure("\(table.name) has no column \(value.name).") }
            if column.generated { throw Failure("\(value.name) is a generated column, so its value can't be set.") }
            names.append(identifier(column.name))
            slots.append(column.binary ? "UNHEX(?)" : "?")
            let cell: EngineChanges.Cell = value.text.map { .text($0) } ?? .null
            parameters.append(cell)
        }
        if change.kind == .insert {
            let sql = "INSERT INTO \(target) (\(names.joined(separator: ", "))) VALUES (\(slots.joined(separator: ", ")))"
            return [EngineChanges.Statement(sql: sql, parameters: parameters)]
        }
        guard !table.key.isEmpty, change.key.count == table.key.count, !change.original.isEmpty else {
            throw Failure("Editing or deleting a row in \(table.name) needs its key and original values.")
        }
        // The key finds the row; every original column, compared null-safely in the form it was read, proves it unchanged.
        var terms: [String] = []
        for (name, cell) in zip(table.key, change.key) {
            guard let column = table.column(name) else { throw Failure("\(table.name) has no key column \(name).") }
            terms.append(identifier(name) + (column.binary ? " = UNHEX(?)" : " = ?"))
            parameters.append(cell)
        }
        for field in change.original {
            guard let column = table.column(field.name) else { throw Failure("\(table.name) has no column \(field.name) any more.") }
            let name = identifier(field.name)
            terms.append(column.binary ? "HEX(\(name)) <=> ?" : "CAST(\(name) AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin <=> ?")
            parameters.append(field.value)
        }
        let predicate = terms.joined(separator: " AND ")
        if change.kind == .delete {
            return [EngineChanges.Statement(sql: "DELETE FROM \(target) WHERE \(predicate)", parameters: parameters)]
        }
        let assignments = zip(names, slots).map { "\($0) = \($1)" }.joined(separator: ", ")
        return [EngineChanges.Statement(sql: "UPDATE \(target) SET \(assignments) WHERE \(predicate)", parameters: parameters)]
    }

    /// Applies a reviewed batch in one transaction on a write connection of its own, and returns how many changes it
    /// committed. Each statement must affect exactly one row; anything else rolls the whole batch back.
    func apply(_ session: EngineChanges.Session) throws -> Int {
        if let note = session.applyNote { throw Failure(note) }
        var plan: [(change: EngineChanges.Change, statements: [EngineChanges.Statement])] = []
        for change in session.changes {
            guard let table = session.tables[change.table] else { throw Failure("The batch lost the table for a change to \(change.table).") }
            plan.append((change, try statements(change, table: table)))
        }
        return try write { connection in
            let version = try connection.read("SELECT VERSION()", limit: 1).rows.first?.first ?? ""
            try connection.statement("SET SESSION innodb_lock_wait_timeout = 5")
            // MySQL's max_execution_time covers only SELECT; MariaDB's max_statement_time covers writes too.
            if version.localizedCaseInsensitiveContains("MariaDB") { try connection.statement("SET SESSION max_statement_time = 30") }
            try connection.statement("START TRANSACTION")
            var current = ""
            do {
                // Each table is inspected again inside the transaction; one that changed since staging stops the batch.
                for (name, staged) in session.tables {
                    current = name
                    let now = try Self.editTable(connection, database: endpoint.database, name: name)
                    guard now == staged else { throw EngineChanges.changedTable(name) }
                }
                for step in plan {
                    current = step.change.table
                    for statement in step.statements {
                        let affected = try connection.execute(statement)
                        guard affected == 1 else { throw EngineChanges.conflict(step.change, matched: Int(affected)) }
                    }
                }
            } catch {
                _ = mysql_real_query(connection.handle, "ROLLBACK", 8)
                throw Self.applyFailure(error, table: current)
            }
            do { try connection.statement("COMMIT") } catch let error as Failure {
                if [2006, 2013].contains(error.code ?? 0) {
                    throw Failure("The connection was lost during COMMIT, so the batch's outcome is unknown. Refresh the table before retrying.")
                }
                _ = mysql_real_query(connection.handle, "ROLLBACK", 8)
                throw Failure((error.errorDescription ?? "COMMIT failed.") + " The entire batch was rolled back.")
            }
            return plan.count
        }
    }

    private static func applyFailure(_ error: Error, table: String) -> Error {
        if error is EngineChanges.Failure { return error }
        if error is CancellationError { return Failure("Applying was stopped. The entire batch was rolled back.") }
        guard let failure = error as? Failure else { return error }
        let message = failure.errorDescription ?? "The server refused a statement."
        // 1044, 1142, 1143: no access to the database, table or column; 1227: a missing privilege.
        if [1044, 1045, 1142, 1143, 1227].contains(failure.code ?? 0) { return EngineChanges.permission(table, message) }
        return Failure(message + " The entire batch was rolled back.")
    }

    /// Row edits against cowboy_edits (.github/fixtures/mysql-edits.sql) as cowboy_writer, when DBCOWBOY_TEST_EDITS is 1:
    /// metadata and refusals, a batch across tables, exact round-trips, a conflict that rolls back, and the reader's
    /// permission failure. The rows are reset through the writer first, so the check can run again.
    private static func checkEdits(_ uri: String, engine: String) throws {
        guard var parts = URLComponents(string: uri) else { throw Failure("The MySQL test URI can't be parsed.") }
        parts.path = "/cowboy_edits"
        guard let readerURI = parts.string else { throw Failure("The edits reader URI can't be built.") }
        parts.user = "cowboy_writer"
        parts.password = "cowboy-mysql-writer"
        guard let writerURI = parts.string else { throw Failure("The edits writer URI can't be built.") }
        let writer = try MySqlWorkspace(address: writerURI)
        let reader = try MySqlWorkspace(address: readerURI)
        try writer.resetEditFixture()

        let overview = try writer.discover()
        func relation(_ name: String) throws -> Relation {
            guard let found = overview.relations.first(where: { $0.name == name }) else { throw Failure("cowboy_edits has no \(name).") }
            return found
        }
        let parcels = try writer.editTable(relation("parcels"))
        let routes = try writer.editTable(relation("routes"))
        let badges = try writer.editTable(relation("badges"))
        let loose = try writer.editTable(relation("loose_notes"))
        let archive = try writer.editTable(relation("archive_log"))
        let labels = try writer.editTable(relation("parcel_labels"))
        let notes = parcels.columns.map { "\($0.name):\($0.notes)" }
        guard parcels.key == ["id"], parcels.canChangeRows, parcels.column("label_upper")?.generated == true,
              parcels.column("label_length")?.generated == true, parcels.column("id")?.autoIncrement == true else {
            throw Failure("\(engine) parcels metadata was wrong: \(parcels.key) \(notes)")
        }
        guard parcels.column("tag")?.binary == true, parcels.column("note")?.hasDefault == true,
              parcels.column("label")?.nullable == false, parcels.column("meta")?.binary == false else {
            throw Failure("\(engine) parcels column types were wrong: \(notes)")
        }
        guard routes.key == ["zone", "code"], routes.canChangeRows, badges.key == ["code"], badges.canChangeRows,
              badges.keyLabel == "Unique key badge_code (code)" else {
            throw Failure("\(engine) composite or unique keys were wrong: \(routes.key) \(badges.key) \(badges.keyLabel)")
        }
        guard loose.canInsert, !loose.canChangeRows, loose.keyNote?.contains("no primary key") == true else {
            throw Failure("\(engine) did not refuse edits to a table without a key: \(loose.keyNote ?? "-")")
        }
        guard !archive.canInsert, archive.readOnly?.contains("MyISAM") == true, !labels.canInsert,
              labels.readOnly?.contains("is a view") == true else {
            throw Failure("\(engine) refusals were wrong: \(archive.readOnly ?? "-") / \(labels.readOnly ?? "-")")
        }

        let page = try writer.browse(relation("parcels"), page: 0)
        guard page.columns.count == 10, page.rows.count == 3, page.rows[0].count == 10, page.rowKeys == [["1"], ["2"], ["3"]] else {
            throw Failure("\(engine) parcels page lost its columns or row keys: \(page.columns) \(page.rowKeys)")
        }
        let saddle = try writer.originalRow(parcels, key: page.rowKeys[0])
        let lasso = try writer.originalRow(parcels, key: page.rowKeys[1])
        let spurs = try writer.originalRow(parcels, key: page.rowKeys[2])
        let saddleValues: [String] = saddle.fields.map { $0.value.editText ?? "NULL" }
        guard saddleValues[2] == "2.5", saddleValues[3] == "19.99", saddleValues[4] == "2024-03-01 10:15:30.125",
              saddleValues[5].contains("brown"), saddleValues[6] == "00FF10", saddle.key == [.text("1")] else {
            throw Failure("\(engine) did not read the original row in server text form: \(saddleValues)")
        }
        let routeKeys = try writer.browse(relation("routes"), page: 0).rowKeys
        let badgeKeys = try writer.browse(relation("badges"), page: 0).rowKeys
        guard routeKeys.count == 3, routeKeys[1] == ["1", "2"], badgeKeys.contains(["B-2"]) else {
            throw Failure("\(engine) composite or unique row keys were wrong: \(routeKeys) \(badgeKeys)")
        }
        let northEast = try writer.originalRow(routes, key: routeKeys[1])
        let badge = try writer.originalRow(badges, key: ["B-2"])

        typealias Change = EngineChanges.Change
        typealias Value = EngineChanges.Value
        var session = EngineChanges.Session()
        do {
            try session.stage(Change(table: "parcels", kind: .insert, values: [Value(name: "label", text: "Bridle")]), in: parcels)
            throw Failure("A change was staged with row edits off.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("Enable row edits") == true {}
        session.enabled = true
        let saddleEdit = [Value(name: "label", text: "Saddle bag"), Value(name: "tag", text: "BEEF")]
        try session.stage(Change(table: "parcels", kind: .update, values: saddleEdit, original: saddle.fields, key: saddle.key), in: parcels)
        // An edit to the value a column already has still matches its row.
        let sameNote = [Value(name: "note", text: "coiled")]
        try session.stage(Change(table: "parcels", kind: .update, values: sameNote, original: lasso.fields, key: lasso.key), in: parcels)
        try session.stage(Change(table: "parcels", kind: .delete, original: spurs.fields, key: spurs.key), in: parcels)
        let bridle = [Value(name: "label", text: "Bridle"), Value(name: "weight", text: "1.25"),
                      Value(name: "meta", text: #"{"x": 1}"#), Value(name: "tag", text: "CAFE01")]
        try session.stage(Change(table: "parcels", kind: .insert, values: bridle), in: parcels)
        let west = [Value(name: "zone", text: "3"), Value(name: "code", text: "1"), Value(name: "name", text: "West")]
        try session.stage(Change(table: "routes", kind: .insert, values: west), in: routes)
        let renamed = [Value(name: "name", text: "North-east")]
        try session.stage(Change(table: "routes", kind: .update, values: renamed, original: northEast.fields, key: northEast.key), in: routes)
        try session.stage(Change(table: "badges", kind: .delete, original: badge.fields, key: badge.key), in: badges)
        try session.stage(Change(table: "loose_notes", kind: .insert, values: [Value(name: "body", text: "third")]), in: loose)

        let generated = Change(table: "parcels", kind: .insert, values: [Value(name: "label", text: "X"), Value(name: "label_upper", text: "X")])
        let twice = Change(table: "parcels", kind: .update, values: [Value(name: "label", text: "Again")], original: saddle.fields, key: saddle.key)
        let keyless = Change(table: "loose_notes", kind: .update, values: [Value(name: "body", text: "x")],
                             original: [EngineChanges.Field(name: "body", value: .text("first"))])
        let myisam = Change(table: "archive_log", kind: .insert, values: [Value(name: "id", text: "2")])
        let view = Change(table: "parcel_labels", kind: .insert, values: [Value(name: "label", text: "x")])
        let refusals: [(Change, EngineChanges.Table, String)] = [
            (generated, parcels, "generated column"), (twice, parcels, "already has a pending change"),
            (keyless, loose, "no primary key"), (myisam, archive, "MyISAM"), (view, labels, "is a view"),
            (Change(table: "parcels", kind: .insert, values: [Value(name: "label", text: "X"), Value(name: "tag", text: "XYZ")]), parcels, "hexadecimal digits"),
            (Change(table: "routes", kind: .update, values: [Value(name: "zone", text: "9")], original: northEast.fields, key: [.text("2"), .text("1")]), routes, "part of the key")
        ]
        for (change, target, expected) in refusals {
            do {
                try session.stage(change, in: target)
                throw Failure("\(engine) staged a change it should refuse (\(expected)).")
            } catch let error as EngineChanges.Failure where error.errorDescription?.contains(expected) == true {}
        }
        do {
            _ = try writer.statements(generated, table: parcels)
            throw Failure("A statement assigned a generated column.")
        } catch let error as Failure where error.errorDescription?.contains("generated column") == true {}
        guard session.summary == "8 pending changes · 3 inserts · 3 edits · 2 deletes · nothing has been written yet" else {
            throw Failure("The batch summary was wrong: \(session.summary)")
        }
        let preview = try writer.statements(session.changes[0], table: parcels)
        let expectedStart = "UPDATE `cowboy_edits`.`parcels` SET `label` = ?, `tag` = UNHEX(?) WHERE `id` = ? AND "
        guard preview.count == 1, preview[0].sql.hasPrefix(expectedStart), preview[0].sql.contains("HEX(`tag`) <=> ?"),
              preview[0].parameters.count == 3 + parcels.columns.count, preview[0].parameters[0] == .text("Saddle bag"),
              preview[0].review.contains("1: 'Saddle bag'") else {
            throw Failure("The reviewed statement was wrong: \(preview.map(\.review))")
        }

        // The reader can browse the database but not write: the batch fails with the permission message, nothing written.
        do {
            _ = try reader.apply(session)
            throw Failure("\(engine) applied a batch as the read-only account.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("can't write to the table") == true {}
        let untouched = try writer.query("SELECT label FROM parcels WHERE id = 1", explain: false)
        guard untouched.rows.first == ["Saddle"] else { throw Failure("The reader's failed batch wrote a row.") }

        let applied = try writer.apply(session)
        let after = try writer.query("SELECT label, HEX(tag), note, label_length, CAST(weight AS CHAR) FROM parcels ORDER BY id", explain: false)
        let labelsAfter: [String] = after.rows.map { $0[0] }
        guard applied == 8, labelsAfter == ["Saddle bag", "Lasso", "Bridle"] else {
            throw Failure("\(engine) did not apply the batch as staged: \(after.rows)")
        }
        guard after.rows[0][1] == "BEEF", after.rows[1][2] == "coiled", after.rows[2][1] == "CAFE01", after.rows[2][3] == "6",
              after.rows[2][4] == "1.25" else {
            throw Failure("\(engine) wrote the wrong values: \(after.rows)")
        }
        let others = try writer.query("""
            SELECT (SELECT GROUP_CONCAT(name ORDER BY zone, code) FROM routes), (SELECT COUNT(*) FROM badges), (SELECT COUNT(*) FROM loose_notes)
            """, explain: false)
        guard others.rows.first == ["North,North-east,South,West", "1", "3"] else {
            throw Failure("\(engine) routes, badges or notes were wrong after the batch: \(others.rows)")
        }

        // A row changed between staging and apply: the whole batch rolls back and nothing is written.
        let current = try writer.originalRow(parcels, key: ["1"])
        var stale = EngineChanges.Session()
        stale.enabled = true
        let rolledBack = [Value(name: "zone", text: "4"), Value(name: "code", text: "1"), Value(name: "name", text: "Rolled back")]
        try stale.stage(Change(table: "routes", kind: .insert, values: rolledBack), in: routes)
        let blanket = [Value(name: "label", text: "Saddle blanket")]
        try stale.stage(Change(table: "parcels", kind: .update, values: blanket, original: current.fields, key: current.key), in: parcels)
        try writer.runForCheck(["UPDATE parcels SET weight = 3.5 WHERE id = 1"])
        do {
            _ = try writer.apply(stale)
            throw Failure("\(engine) applied a batch over a row that changed.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("a row may have changed; the entire batch was rolled back") == true {}
        let unchanged = try writer.query("SELECT (SELECT label FROM parcels WHERE id = 1), (SELECT COUNT(*) FROM routes WHERE zone = 4)", explain: false)
        guard unchanged.rows.first == ["Saddle bag", "0"] else {
            throw Failure("\(engine) wrote part of a batch that should have rolled back: \(unchanged.rows)")
        }
        stale.enabled = false
        guard stale.applyNote?.contains("Enable row edits") == true else { throw Failure("A batch could be applied with row edits off.") }
        print("\(engine) row edits: batch, round-trip, conflict, permission and refusal checks passed")
    }

    /// Puts cowboy_edits back to the fixture's rows through the writer, so the edits check can run again.
    private func resetEditFixture() throws {
        try runForCheck([
            "DELETE FROM parcels",
            """
            INSERT INTO parcels (id,label,weight,price,shipped_at,meta,tag,note) VALUES
              (1,'Saddle',2.5,19.99,'2024-03-01 10:15:30.125','{"color": "brown", "sizes": [1, 2]}',X'00FF10',NULL),
              (2,'Lasso',0.1,5.00,'2024-03-02 08:00:00.000','{"length": 12}',X'CAFE','coiled'),
              (3,'Spurs',NULL,NULL,NULL,NULL,NULL,DEFAULT)
            """,
            "DELETE FROM routes",
            "INSERT INTO routes VALUES (1,1,'North'),(1,2,'North east'),(2,1,'South')",
            "DELETE FROM badges",
            "INSERT INTO badges VALUES ('B-1','Ada'),('B-2',NULL)",
            "DELETE FROM loose_notes",
            "INSERT INTO loose_notes VALUES ('first'),('second')"
        ])
    }

    /// Statements the edits check runs as the writer outside a reviewed batch, in one transaction.
    private func runForCheck(_ statements: [String]) throws {
        try write { connection in
            try connection.statement("START TRANSACTION")
            for statement in statements { try connection.statement(statement) }
            try connection.statement("COMMIT")
        }
    }
}
