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
        try Task.checkCancellation()
        guard Driver.initialized, !mysql_thread_init() else { throw Failure("Could not initialize the MySQL worker.") }
        defer { mysql_thread_end() }
        guard let handle = mysql_init(nil) else { throw Failure("Could not initialize the MySQL connection.") }
        defer { mysql_close(handle) }
        guard cowboy_mysql_configure(handle, endpoint.tls, endpoint.local && !endpoint.tls, Driver.trust) == 0 else {
            throw Failure("Could not configure the MySQL connection.")
        }
        guard mysql_real_connect(handle, endpoint.host, endpoint.user, endpoint.password, endpoint.database,
                                 endpoint.port, nil, 0) != nil
        else { throw Failure("Could not connect. Check the database, credentials, TLS and permissions.") }
        let connection = Connection(handle: handle)
        try connection.statement("SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED")
        try connection.statement("START TRANSACTION READ ONLY")
        return try action(connection)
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
            let order = keys.rows.isEmpty ? "" : " ORDER BY " + keys.rows.map { Self.identifier($0[0]) }.joined(separator: ", ")
            return try connection.read("SELECT * FROM \(Self.identifier(endpoint.database)).\(Self.identifier(relation.name))\(order) " +
                                       "LIMIT 101 OFFSET \(page * Self.pageSize)", limit: Self.pageSize)
        }
    }

    func versionHistory(_ relation: Relation) throws -> History {
        guard relation.hasVersionHistory else { throw Failure("Select a MariaDB system-versioned table.") }
        return try read { connection in
            let table = "\(Self.identifier(endpoint.database)).\(Self.identifier(relation.name))"
            let predicate = "WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(\(try connection.quote(relation.name)) AS BINARY)"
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
            let period: (start: String, end: String)
            if let namedPeriod {
                period = namedPeriod
            } else {
                // The absence of visible flags may mean implicit periods or column-level grants.
                let definition: QueryResult
                do { definition = try connection.read("SHOW CREATE TABLE " + table, limit: 1, textLimit: 1024 * 1024) }
                catch let error as Failure where [1044, 1142, 1143].contains(error.code ?? 0) {
                    throw Failure("This account cannot verify the system-period columns.")
                }
                guard let ddl = definition.rows.first?.last, !ddl.hasSuffix("…") else {
                    throw Failure("MariaDB did not return the complete versioned table definition.")
                }
                period = try Self.legacySystemPeriod(ddl)
            }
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
            let activity = try connection.read("""
                SELECT ID AS `Connection`, USER AS `User`, HOST AS `Host`, DB AS `Database`, COMMAND AS `Command`,
                       TIME AS `Seconds`, STATE AS `State`, LEFT(INFO, 300) AS `Statement`
                FROM information_schema.PROCESSLIST WHERE COMMAND NOT IN ('Sleep', 'Daemon', 'Binlog Dump')
                ORDER BY TIME DESC LIMIT 100
                """, limit: 100)
            return ServerOverview(facts: facts, activity: activity,
                                  note: "Connections running something now, longest first. Idle connections are hidden. Without the PROCESS privilege only this account's connections are listed.")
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
    }
}
