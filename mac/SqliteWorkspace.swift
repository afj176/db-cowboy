import CSqlite
import Foundation

struct SqliteWorkspace: Sendable {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
    }

    struct Object: Identifiable, Sendable {
        let name: String
        let kind: String
        let definition: String
        var id: String { name }
    }

    struct Overview: Sendable {
        let version: String
        let journal: String
        let bytes: Int
        let objects: [Object]
    }

    private final class Connection {
        let db: OpaquePointer
        var deadline = ContinuousClock.now.advanced(by: .seconds(12))
        var denied = false

        init(_ file: URL) throws {
            try Task.checkCancellation()
            var connection: OpaquePointer?
            let rc = sqlite3_open_v2(file.path, &connection, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nil)
            guard rc == SQLITE_OK, let connection else {
                let message = connection.map { String(cString: sqlite3_errmsg($0)) } ?? "Could not open the SQLite file."
                if let connection { sqlite3_close_v2(connection) }
                throw Failure(message)
            }
            db = connection
            sqlite3_busy_timeout(db, 4_000)
            sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 16 * 1024 * 1024)
            try check(sqlite3_exec(db, "PRAGMA trusted_schema=OFF; PRAGMA query_only=ON", nil, nil, nil))
            sqlite3_progress_handler(db, 2000, { context in
                guard let context else { return 1 }
                let connection = Unmanaged<Connection>.fromOpaque(context).takeUnretainedValue()
                return Task.isCancelled || ContinuousClock.now >= connection.deadline ? 1 : 0
            }, Unmanaged.passUnretained(self).toOpaque())
        }

        deinit { sqlite3_close_v2(db) }

        func check(_ status: Int32) throws {
            if status == SQLITE_OK { return }
            if denied { throw Failure("The read-only SQLite workspace allows SELECT and EXPLAIN.") }
            if status == SQLITE_INTERRUPT {
                try Task.checkCancellation()
                throw Failure("SQLite read timed out.")
            }
            throw Failure(String(cString: sqlite3_errmsg(db)))
        }

        func read(_ sql: String, limit: Int, textLimit: Int = 800, singleStatement: Bool = false, bindings: [String] = []) throws -> QueryResult {
            try sql.withCString { pointer in
                var statement: OpaquePointer?
                var tail: UnsafePointer<CChar>?
                let status = sqlite3_prepare_v2(db, pointer, -1, &statement, &tail)
                defer { sqlite3_finalize(statement) }
                try check(status)
                guard let statement else { throw Failure("Enter one SQLite SELECT statement.") }
                // Bound values are copied (SQLITE_TRANSIENT), so the Swift strings needn't outlive the call.
                for (index, value) in bindings.enumerated() {
                    try check(sqlite3_bind_text(statement, Int32(index + 1), value, -1, unsafeBitCast(-1, to: sqlite3_destructor_type.self)))
                }
                if singleStatement {
                    guard sqlite3_stmt_readonly(statement) != 0 else { throw Failure("Enter one SQLite SELECT statement.") }
                    if let tail, tail.pointee != 0 {
                        var extra: OpaquePointer?
                        let status = sqlite3_prepare_v2(db, tail, -1, &extra, nil)
                        defer { sqlite3_finalize(extra) }
                        guard status == SQLITE_OK, extra == nil else { throw Failure("Run one SQLite statement at a time.") }
                    }
                }

                let columnCount = sqlite3_column_count(statement)
                var result = QueryResult()
                result.columns = (0..<columnCount).map { String(cString: sqlite3_column_name(statement, $0)) }
                var next = sqlite3_step(statement)
                while next == SQLITE_ROW {
                    if result.rows.count == limit {
                        result.truncated = true
                        return result
                    }
                    var values: [String] = []
                    var nulls: Set<Int> = []
                    for column in 0..<columnCount {
                        let type = sqlite3_column_type(statement, column)
                        if type == SQLITE_NULL {
                            values.append("NULL")
                            nulls.insert(Int(column))
                        } else if type == SQLITE_BLOB {
                            let bytes = sqlite3_column_blob(statement, column)?.assumingMemoryBound(to: UInt8.self)
                            let length = Int(sqlite3_column_bytes(statement, column))
                            let prefix = UnsafeBufferPointer(start: bytes, count: min(length, 32))
                            let hex = prefix.map { String(format: "%02X", $0) }.joined()
                            values.append("X'\(hex)'\(length > 32 ? "…" : "") · \(length) bytes")
                        } else if let bytes = sqlite3_column_text(statement, column) {
                            let length = Int(sqlite3_column_bytes(statement, column))
                            var count = min(length, textLimit)
                            while count < length && count > 0 && bytes[count] & 0xc0 == 0x80 { count -= 1 }
                            var decoded = String(decoding: UnsafeBufferPointer(start: bytes, count: count), as: UTF8.self)
                            decoded = decoded.replacingOccurrences(of: "\0", with: "\\0")
                            values.append(decoded + (count < length ? "…" : ""))
                        } else {
                            values.append("")
                        }
                    }
                    result.rows.append(values)
                    result.nullColumns.append(nulls)
                    next = sqlite3_step(statement)
                }
                if next != SQLITE_DONE { try check(next) }
                try Task.checkCancellation()
                return result
            }
        }
    }

    private static let pageSize = 100
    let file: URL
    private let openedFile: URL
    private let openedIdentity: FileIdentity

    private struct FileIdentity: Equatable, Sendable {
        let device: UInt64
        let inode: UInt64
    }

    private static func fileIdentity(_ file: URL) -> FileIdentity? {
        guard let attributes = try? FileManager.default.attributesOfItem(atPath: file.resolvingSymlinksInPath().path),
              attributes[.type] as? FileAttributeType == .typeRegular,
              let device = attributes[.systemNumber] as? NSNumber,
              let inode = attributes[.systemFileNumber] as? NSNumber else { return nil }
        return FileIdentity(device: device.uint64Value, inode: inode.uint64Value)
    }

    init(file: URL) throws {
        guard file.isFileURL, let identity = Self.fileIdentity(file) else {
            throw Failure("Choose an existing SQLite database file.")
        }
        self.file = file
        openedFile = file.resolvingSymlinksInPath()
        openedIdentity = identity
    }

    private func requireOriginalFile() throws {
        guard Self.fileIdentity(file) == openedIdentity else {
            throw Failure("The SQLite file changed on disk. Reopen it to continue.")
        }
    }

    private func openConnection() throws -> Connection {
        try requireOriginalFile()
        let connection = try Connection(file)
        try requireOriginalFile()
        return connection
    }

    private static func identifier(_ name: String) -> String {
        "\"" + name.replacingOccurrences(of: "\"", with: "\"\"") + "\""
    }

    private func columns(_ object: Object, connection: Connection) throws -> QueryResult {
        try connection.read("PRAGMA main.table_xinfo(\(Self.identifier(object.name)))", limit: 2000, textLimit: .max)
    }

    func discover() throws -> Overview {
        let connection = try openConnection()
        let relations = try connection.read("""
            SELECT name, type, coalesce(sql, '')
            FROM main.sqlite_schema
            WHERE type IN ('table','view') AND substr(name,1,7) <> 'sqlite_'
            ORDER BY name COLLATE NOCASE, name
            """, limit: 10_000, textLimit: .max)
        let journal = try connection.read("PRAGMA main.journal_mode", limit: 1).rows.first?.first ?? ""
        let bytes = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
        return Overview(version: String(cString: sqlite3_libversion()), journal: journal, bytes: bytes,
                        objects: relations.rows.map { Object(name: $0[0], kind: $0[1], definition: $0[2]) })
    }

    func structure(_ object: Object) throws -> QueryResult {
        let raw = try columns(object, connection: openConnection())
        var result = QueryResult(columns: ["Column", "Declared type", "NOT NULL", "Default", "PK", "Storage"])
        for (index, row) in raw.rows.enumerated() {
            let storage = ["1": "Hidden", "2": "Virtual generated", "3": "Stored generated"][row[6]] ?? "Stored"
            result.rows.append([row[1], row[2], row[3] == "0" ? "False" : "True", row[4], row[5], storage])
            result.nullColumns.append(raw.isNull(row: index, column: 4) ? [3] : [])
        }
        return result
    }

    func indexes(_ object: Object) throws -> QueryResult {
        let connection = try openConnection()
        try connection.check(sqlite3_exec(connection.db, "BEGIN", nil, nil, nil))
        let list = try connection.read("PRAGMA main.index_list(\(Self.identifier(object.name)))", limit: 2000, textLimit: .max)
        var result = QueryResult(columns: ["Index", "Position", "Column or expression", "Order", "Collation", "Unique", "Origin", "Partial"])
        result.truncated = list.truncated
        for index in list.rows {
            let origin = index[3] == "pk" ? "Primary key" : index[3] == "u" ? "Unique constraint" : "Explicit"
            let terms = try connection.read("PRAGMA main.index_xinfo(\(Self.identifier(index[1])))", limit: 4000, textLimit: .max)
            for (position, term) in terms.rows.enumerated() where term[5] == "1" {
                guard result.rows.count < 2000 else { result.truncated = true; return result }
                let column = terms.isNull(row: position, column: 2) ? (term[1] == "-1" ? "(rowid)" : "(expression)") : term[2]
                result.rows.append([index[1], String((Int(term[0]) ?? 0) + 1), column, term[3] == "1" ? "DESC" : "ASC",
                                    term[4], index[2] == "1" ? "Yes" : "No", origin, index[4] == "1" ? "Yes" : "No"])
                result.nullColumns.append(terms.isNull(row: position, column: 4) ? [4] : [])
            }
            result.truncated = result.truncated || terms.truncated
        }
        return result
    }

    func foreignKeys(_ object: Object) throws -> QueryResult {
        let connection = try openConnection()
        let raw = try connection.read("PRAGMA main.foreign_key_list(\(Self.identifier(object.name)))", limit: 2000, textLimit: .max)
        var result = QueryResult(columns: ["Constraint", "Position", "Column", "Target table", "Target column", "On update", "On delete"])
        result.truncated = raw.truncated
        for (position, row) in raw.rows.enumerated() {
            let target = raw.isNull(row: position, column: 4) ? "(parent primary key)" : row[4]
            result.rows.append([row[0], String((Int(row[1]) ?? 0) + 1), row[3], row[2], target, row[5], row[6]])
        }
        return result
    }

    func browse(_ object: Object, page: Int) throws -> QueryResult {
        guard (0...(Int.max / Self.pageSize)).contains(page) else { throw Failure("The row page is out of range.") }
        let connection = try openConnection()
        let keyColumns = try columns(object, connection: connection).rows.compactMap { row -> (Int, String)? in
            guard let rank = Int(row[5]), rank > 0 else { return nil }
            return (rank, Self.identifier(row[1]))
        }.sorted { $0.0 < $1.0 }.map(\.1)
        let order = keyColumns.isEmpty ? "" : " ORDER BY " + keyColumns.joined(separator: ", ")
        // Each row's edit key as an SQL literal (README, Row edits), split off below.
        var keyTerms: [String] = []
        if object.kind == "table", let table = try? Self.editTable(connection, object), table.readOnly == nil {
            keyTerms = table.key.map { "quote(\(Self.keyTerm($0, table)))" }
        }
        let extra = keyTerms.isEmpty ? "" : ", " + keyTerms.joined(separator: ", ")
        var result = try connection.read("SELECT *\(extra) FROM main.\(Self.identifier(object.name))\(order) LIMIT 101 OFFSET \(page * Self.pageSize)",
                                         limit: Self.pageSize)
        if !keyTerms.isEmpty { Self.splitKeys(&result, count: keyTerms.count) }
        return result
    }

    func query(_ sql: String, explain: Bool) throws -> QueryResult {
        guard !sql.contains("\0"), sql.utf8.count <= 128 * 1024 else { throw Failure("Enter a SQLite SELECT statement under 128 KB.") }
        let connection = try openConnection()
        try connection.check(sqlite3_set_authorizer(connection.db, { context, action, _, function, _, _ in
            if action == SQLITE_SELECT || action == SQLITE_READ || action == SQLITE_RECURSIVE { return SQLITE_OK }
            if action == SQLITE_FUNCTION, function.map({ String(cString: $0).lowercased() }) != "load_extension" { return SQLITE_OK }
            if let context { Unmanaged<Connection>.fromOpaque(context).takeUnretainedValue().denied = true }
            return SQLITE_DENY
        }, Unmanaged.passUnretained(connection).toOpaque()))
        return try connection.read(explain ? "EXPLAIN QUERY PLAN \(sql)" : sql, limit: 200, singleStatement: true)
    }

    func protectsExportDestination(_ destination: URL) -> Bool {
        let target = destination.resolvingSymlinksInPath()
        let targetIdentity = Self.fileIdentity(destination)
        if targetIdentity == openedIdentity { return true }
        for suffix in ["", "-wal", "-shm", "-journal"] {
            let source = URL(fileURLWithPath: openedFile.path + suffix).resolvingSymlinksInPath()
            if destination.standardizedFileURL.path == file.standardizedFileURL.path + suffix || source.path == target.path {
                return true
            }
            if let targetIdentity, Self.fileIdentity(source) == targetIdentity {
                return true
            }
        }
        return false
    }

    /// Pages per table and index from dbstat, or counted from the file's pages when this build has no dbstat, plus the
    /// file's page totals (README, SQLite space). countPages skips dbstat, so checks can compare the two.
    func space(countPages: Bool = false) throws -> SqliteSpace.Measure {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        // The read transaction holds a shared lock from the first read, so no writer commits while pages are counted.
        try connection.check(sqlite3_exec(connection.db, "BEGIN", nil, nil, nil))
        let catalog = try connection.read("SELECT name, type, tbl_name, rootpage FROM main.sqlite_schema WHERE type IN ('table', 'index')",
                                          limit: 100_000, textLimit: .max)
        var owners: [String: (kind: String, table: String)] = ["sqlite_schema": ("internal", ""), "sqlite_master": ("internal", "")]
        var roots: [(root: Int64, name: String)] = [(1, "sqlite_schema")]
        for row in catalog.rows {
            let kind = row[0].hasPrefix("sqlite_") && row[1] == "table" ? "internal" : row[1]
            owners[row[0]] = (kind, kind == "internal" ? "" : row[2])
            if let root = Int64(row[3]), root > 0 { roots.append((root, row[0])) }
        }
        func pragma(_ name: String) throws -> Int64 {
            let value = try connection.read("PRAGMA main.\(name)", limit: 1).rows.first?.first ?? ""
            return Int64(value) ?? 0
        }
        var measure = SqliteSpace.Measure()
        measure.pageSize = try pragma("page_size")
        measure.pageCount = try pragma("page_count")
        measure.freePages = try pragma("freelist_count")
        measure.journal = try connection.read("PRAGMA main.journal_mode", limit: 1).rows.first?.first ?? ""
        let vacuum = try pragma("auto_vacuum")
        measure.autoVacuum = SqliteSpace.autoVacuumName(vacuum)
        let size = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
        measure.fileBytes = Int64(size)
        if !countPages, let measured = try? connection.read(SqliteSpace.dbstatQuery, limit: 1_000_000, textLimit: .max) {
            for row in measured.rows {
                let owner = owners[row[0]] ?? ("internal", "")
                measure.items.append(SqliteSpace.Item(name: row[0], kind: owner.kind, table: owner.table, pages: Int64(row[1]) ?? 0,
                                                      bytes: Int64(row[2]) ?? 0, unused: Int64(row[3]) ?? 0, payload: Int64(row[4]) ?? 0))
            }
            return measure
        }
        // No dbstat in this build: count each b-tree's pages from the file itself, unless a write-ahead log still holds
        // pages the file doesn't have yet.
        let wal = URL(fileURLWithPath: file.path + "-wal")
        if let size = try? wal.resourceValues(forKeys: [.fileSizeKey]).fileSize, size > 0 {
            measure.measured = false
            measure.reason = "The write-ahead log holds changes the file doesn't have yet, so per-table sizes can't be counted until it is checkpointed. File totals are shown."
            return measure
        }
        let handle = try FileHandle(forReadingFrom: file)
        defer { try? handle.close() }
        guard let header = try handle.read(upToCount: 100), header.count == 100 else { throw Failure("Could not read the SQLite file header.") }
        let counted = try SqliteSpace.walkPages(handle, pageSize: measure.pageSize, reserved: Int64(header[20]),
                                                roots: roots.map(\.root), pageCount: measure.pageCount)
        for (root, name) in roots {
            let owner = owners[name] ?? ("internal", "")
            let count = counted[root] ?? SqliteSpace.Counted()
            measure.items.append(SqliteSpace.Item(name: name, kind: owner.kind, table: owner.table, pages: count.pages,
                                                  bytes: count.pages * measure.pageSize, unused: count.unused, payload: count.payload))
        }
        return measure
    }

    /// The build's features, the file's settings and virtual tables, and the quick and foreign-key checks (README,
    /// SQLite capabilities).
    func capabilities() throws -> SqliteCapabilities.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteCapabilities.Reading()
        reading.version = String(cString: sqlite3_libversion())
        reading.options = try connection.read("PRAGMA compile_options", limit: 1000).rows.map { $0[0] }
        for name in SqliteCapabilities.settingNames {
            reading.settings[name] = try connection.read("PRAGMA main.\(name)", limit: 1).rows.first?.first ?? ""
        }
        reading.virtualTables = try connection.read(
            "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name",
            limit: 10_000, textLimit: .max).rows.map { SqliteCapabilities.VirtualTable(name: $0[0], module: SqliteCapabilities.moduleOf($0[1])) }
        reading.quickCheck = try connection.read("PRAGMA main.quick_check(20)", limit: 20).rows.map { $0[0] }
        reading.foreignKeyProblems = try connection.read("PRAGMA main.foreign_key_check", limit: 200).rows.map {
            SqliteCapabilities.Problem(table: $0[0], row: $0[1], parent: $0[2], key: $0[3])
        }
        return reading
    }

    private func searchColumns(_ connection: Connection, _ table: String) throws -> [String] {
        try connection.read("PRAGMA main.table_info(\(Self.identifier(table)))", limit: 2000, textLimit: .max).rows.map { $0[1] }
    }

    /// The file's full-text tables and whether this build has FTS5 (README, SQLite search).
    func searchTables() throws -> SqliteSearch.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteSearch.Reading()
        reading.fts5 = try connection.read("PRAGMA compile_options", limit: 1000).rows.contains { $0[0] == "ENABLE_FTS5" }
        let found = try connection.read("SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name",
                                        limit: 10_000, textLimit: .max).rows
        for row in found {
            let module = SqliteCapabilities.moduleOf(row[1])
            guard ["fts5", "fts4", "fts3"].contains(module) else { continue }
            var columns: [String] = []
            var count: Int64 = -1
            do {
                columns = try searchColumns(connection, row[0])
                count = Int64(try connection.read("SELECT count(*) FROM main.\(Self.identifier(row[0]))", limit: 1).rows.first?.first ?? "") ?? -1
            } catch is CancellationError {
                throw CancellationError()
            } catch {}
            reading.tables.append(SqliteSearch.Table(name: row[0], module: module, columns: columns,
                                                     tokenizer: SqliteSearch.option(row[1], "tokenize") ?? (module == "fts5" ? "unicode61" : "simple"),
                                                     content: SqliteSearch.option(row[1], "content"), rows: count))
        }
        return reading
    }

    /// An FTS5 MATCH query on one table, best match first by bm25, with snippet() marking the matched terms in brackets
    /// (README, SQLite search). The query text is bound, never spliced into the SQL.
    func fullText(_ table: String, _ query: String, limit: Int) throws -> SearchHits.Search {
        guard !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty, !query.contains("\0") else { throw Failure("Enter what to search for.") }
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        let columns = try searchColumns(connection, table)
        guard !columns.isEmpty else { throw Failure("\(table) isn't a full-text table in this file.") }
        let id = Self.identifier(table)
        let shown = Array(columns.prefix(4))
        let started = ContinuousClock.now
        let sql = "SELECT rowid, bm25(\(id)), snippet(\(id), -1, '[', ']', '…', 12)" + shown.map { ", " + Self.identifier($0) }.joined() +
            " FROM main.\(id) WHERE \(id) MATCH ?1 ORDER BY rank LIMIT \(min(max(limit, 1), 200))"
        let result: QueryResult
        do {
            result = try connection.read(sql, limit: 200, textLimit: 4000, bindings: [query])
        } catch let error as Failure {
            let message = error.errorDescription ?? ""
            if message.hasPrefix("SQLite read timed out") || message.hasPrefix("The read-only") { throw error }
            throw Failure("SQLite couldn't read that search: \(message)")
        }
        let hits = result.rows.enumerated().map { index, row -> SearchHits.Hit in
            func value(_ column: Int) -> String { result.isNull(row: index, column: column) ? "" : row[column] }
            let fields = shown.enumerated().map { (name: $1, value: SearchHits.clipped(value(3 + $0))) }
            let first = fields.map(\.value).first { !$0.isEmpty } ?? ""
            let label = first.isEmpty ? "rowid \(row[0])" : first.count > 48 ? String(first.prefix(48)) + "…" : first
            return SearchHits.Hit(label: label, score: Double(row[1]) ?? 0, snippet: SqliteSearch.marked(value(2)), fields: fields, key: row[0])
        }
        let elapsed = started.duration(to: .now)
        return SearchHits.Search(kind: "Text", target: table, query: query, measure: "bm25", lowerIsCloser: true, hits: hits,
                                 milliseconds: Double(elapsed.components.seconds) * 1000 + Double(elapsed.components.attoseconds) / 1e15)
    }

    /// Full-text search against its own small file: an FTS5 table with external content and porter stemming, an FTS4
    /// table when the build has FTS4, and a contentless FTS5 table. The file must be unchanged afterwards.
    private static func checkSearch(in directory: URL) throws {
        let file = directory.appendingPathComponent("fts.db")
        var writer: OpaquePointer?
        guard sqlite3_open_v2(file.path, &writer, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nil) == SQLITE_OK, let writer else {
            throw Failure("Couldn't create the full-text search fixture.")
        }
        var options: [String] = []
        var statement: OpaquePointer?
        if sqlite3_prepare_v2(writer, "PRAGMA compile_options", -1, &statement, nil) == SQLITE_OK {
            while sqlite3_step(statement) == SQLITE_ROW { options.append(String(cString: sqlite3_column_text(statement, 0))) }
        }
        sqlite3_finalize(statement)
        let fts4 = options.contains("ENABLE_FTS4") || options.contains("ENABLE_FTS3")
        guard options.contains("ENABLE_FTS5") else {
            sqlite3_close_v2(writer)
            let reading = try SqliteWorkspace(file: file).searchTables()
            guard !reading.fts5, reading.tables.isEmpty, SqliteSearch.report(reading, search: nil, note: "").caption.contains("no full-text tables") else {
                throw Failure("A SQLite build without FTS5 was reported wrongly.")
            }
            return
        }
        let seed = #"""
            CREATE TABLE notes (id INTEGER PRIMARY KEY, title TEXT, body TEXT);
            INSERT INTO notes (title, body) VALUES
              ('Harbour delay', 'The parcel shipment waits at the harbour for customs.'),
              ('Rail freight', 'A shipment of parcels left by rail; the parcel count matched.'),
              ('Warehouse', 'Nothing to report from the warehouse.'),
              ('Customs', 'Customs cleared the parcel shipment after a shipment check and a parcel check.');
            CREATE VIRTUAL TABLE "note ""search""" USING fts5(title, body, content='notes', content_rowid='id', tokenize = 'porter unicode61');
            INSERT INTO "note ""search""" (rowid, title, body) SELECT id, title, body FROM notes;
            CREATE VIRTUAL TABLE bare USING fts5(body, content='');
            """# + (fts4 ? "CREATE VIRTUAL TABLE old_search USING fts4(body);" : "")
        let seeded = sqlite3_exec(writer, seed, nil, nil, nil)
        let seedError = String(cString: sqlite3_errmsg(writer))
        sqlite3_close_v2(writer)
        guard seeded == SQLITE_OK else { throw Failure("Couldn't create the full-text search fixture: \(seedError)") }
        let before = try Data(contentsOf: file)
        let searching = try SqliteWorkspace(file: file)
        let fts = try searching.searchTables()
        let noted = fts.tables.first { $0.name == "note \"search\"" }
        guard fts.fts5, fts.tables.count == (fts4 ? 3 : 2), let noted, noted.module == "fts5", noted.tokenizer == "porter unicode61",
              noted.content == "notes", noted.rows == 4, noted.columns == ["title", "body"],
              !fts4 || fts.tables.contains(where: { $0.name == "old_search" && $0.module == "fts4" && $0.tokenizer == "simple" && $0.content == nil }),
              fts.tables.contains(where: { $0.name == "bare" && $0.content == "" }) else {
            throw Failure("SQLite full-text tables were read wrongly: \(fts.tables.map { "\($0.name):\($0.module):\($0.tokenizer):\($0.content ?? "nil"):\($0.rows)" }.joined(separator: " / "))")
        }
        // Porter stemming finds "parcels" for "parcel"; the customs note mentions both words most, so it ranks first.
        let found = try searching.fullText("note \"search\"", "parcel shipment", limit: 20)
        let report = SqliteSearch.report(fts, search: found, note: "")
        let ordered = zip(found.hits, found.hits.dropFirst()).allSatisfy { $0.score <= $1.score }
        guard found.hits.count == 3, found.hits[0].label == "Customs", found.hits.allSatisfy({ $0.score < 0 }), ordered,
              found.hits.contains(where: { $0.label == "Rail freight" }), found.hits[0].snippet.contains("[parcel]"),
              found.hits[0].fields.contains(where: { $0.name == "body" && $0.value.hasPrefix("Customs cleared") }),
              report.sections.first?.title == "Matches", report.sections.first?.table.rows.count == 3,
              report.figure?.marks.filter({ $0.kind == "Rect" && ($0.role == "accent" || $0.role == "teal") }).count == 3,
              report.caption.contains("bm25") else {
            throw Failure("SQLite full-text search was wrong: \(found.hits.map { "\($0.label):\($0.score):\($0.snippet)" }.joined(separator: " / "))")
        }
        guard try searching.fullText("note \"search\"", "title:warehouse", limit: 20).hits.map(\.label) == ["Warehouse"],
              try searching.fullText("note \"search\"", "zebra", limit: 20).hits.isEmpty else {
            throw Failure("SQLite full-text column filters or empty searches were wrong.")
        }
        do {
            _ = try searching.fullText("note \"search\"", "AND OR (", limit: 20)
            throw Failure("SQLite accepted a malformed full-text search.")
        } catch let error as Failure where error.errorDescription?.hasPrefix("SQLite couldn't read that search") == true {}
        guard try SearchHits.parseVector("[1, -2.5e-1, 3]") == [1, -0.25, 3], try SearchHits.parseVector("0.5 0.25").count == 2,
              SearchHits.vectorText([0.5, -1]) == "[0.5,-1]", SearchHits.float32([1.0]) == [0, 0, 0x80, 0x3F] else {
            throw Failure("Pasted vectors were read wrongly.")
        }
        for bad in ["", "[1, x]", "[1, NaN]"] {
            if (try? SearchHits.parseVector(bad)) != nil { throw Failure("A malformed vector was accepted: \(bad)") }
        }
        guard try Data(contentsOf: file) == before else { throw Failure("Searching changed the SQLite file.") }
    }

    private struct TableKind { var name: String, type: String, columns: Int64, withoutRowid: Bool, strict: Bool }

    private static func tableSql(_ connection: Connection) throws -> [String: String] {
        var sql: [String: String] = [:]
        for row in try connection.read("SELECT name, coalesce(sql, '') FROM main.sqlite_schema WHERE type = 'table' AND substr(name, 1, 7) <> 'sqlite_'",
                                       limit: 100_000, textLimit: .max).rows { sql[row[0]] = row[1] }
        return sql
    }

    /// The file's tables as PRAGMA table_list names them (table, virtual or shadow), or from sqlite_schema before SQLite 3.37.
    private static func tableKinds(_ connection: Connection, _ sqlOf: [String: String]) throws -> (tables: [TableKind], tableList: Bool) {
        func ordered(_ list: [TableKind]) -> [TableKind] { list.sorted { $0.name.lowercased() != $1.name.lowercased() ? $0.name.lowercased() < $1.name.lowercased() : $0.name < $1.name } }
        if sqlite3_libversion_number() >= 3_037_000, let listed = try? connection.read("PRAGMA main.table_list", limit: 100_000, textLimit: .max) {
            let tables = listed.rows.filter { !$0[1].hasPrefix("sqlite_") && $0[2] != "view" }.map {
                TableKind(name: $0[1], type: $0[2], columns: Int64($0[3]) ?? -1, withoutRowid: $0[4] != "0", strict: $0[5] != "0")
            }
            return (ordered(tables), true)
        }
        let tables = sqlOf.map { name, sql -> TableKind in
            let options = SqliteTraits.options(sql)
            return TableKind(name: name, type: sql.uppercased().hasPrefix("CREATE VIRTUAL") ? "virtual" : "table", columns: -1,
                             withoutRowid: options.withoutRowid, strict: options.strict)
        }
        return (ordered(tables), false)
    }

    /// The file's JSON columns, found with json_valid over a sample of each table, and when a column is given, the value
    /// at `position` among its JSON values as json_tree nodes (README, SQLite JSON).
    func json(table: String?, column: String?, position: Int64) throws -> SqliteJson.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteJson.Reading()
        reading.version = String(cString: sqlite3_libversion())
        do {
            _ = try connection.read("SELECT json_valid('[]')", limit: 1)
        } catch let error as Failure where error.errorDescription?.contains("no such function") == true {
            reading.available = false
            return reading
        }
        let sqlOf = try Self.tableSql(connection)
        for kind in try Self.tableKinds(connection, sqlOf).tables where kind.type == "table" && reading.columns.count < 400 {
            let columns = try connection.read("PRAGMA main.table_xinfo(\(Self.identifier(kind.name)))", limit: 2000, textLimit: .max).rows.filter { $0[6] != "1" }
            for column in columns {
                try Task.checkCancellation()
                let counts = try connection.read(SqliteJson.sampleQuery(table: Self.identifier(kind.name), column: Self.identifier(column[1])), limit: 1).rows.first ?? []
                func count(_ i: Int) -> Int64 { i < counts.count ? Int64(counts[i]) ?? 0 : 0 }
                reading.columns.append(SqliteJson.Column(table: kind.name, name: column[1], declaredType: column[2], sampled: count(0), valid: count(1), structured: count(2)))
            }
        }
        guard let table, let column else { return reading }
        reading.chosen = reading.columns.first { $0.table == table && $0.name == column }
            ?? SqliteJson.Column(table: table, name: column, declaredType: "", sampled: 0, valid: 0, structured: 0)
        reading.position = max(0, position)
        let values = try connection.read("SELECT v FROM (SELECT \(Self.identifier(column)) AS v FROM main.\(Self.identifier(table))) WHERE typeof(v) = 'text' AND json_valid(v) LIMIT 2 OFFSET \(reading.position)",
                                         limit: 2, textLimit: .max)
        reading.moreValues = values.rows.count > 1
        guard let value = values.rows.first?.first else { return reading }
        reading.valueBytes = value.utf8.count
        let tree = try connection.read("SELECT id, coalesce(parent, -1), coalesce(key, ''), type, coalesce(atom, ''), fullkey FROM json_tree(?1) ORDER BY id LIMIT \(SqliteJson.nodeLimit + 1)",
                                       limit: SqliteJson.nodeLimit, textLimit: .max, bindings: [value])
        reading.truncated = tree.truncated
        reading.nodes = tree.rows.map { SqliteJson.Node(id: Int64($0[0]) ?? 0, parent: Int64($0[1]) ?? -1, key: $0[2], type: $0[3], atom: $0[4], path: $0[5]) }
        return reading
    }

    /// The file's R*Tree tables from their definitions, and when this build has R*Tree, the entries of one table (README,
    /// SQLite R*Tree). x and y are the dimensions to draw.
    func rtree(table: String?, x: Int, y: Int) throws -> SqliteRtree.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteRtree.Reading()
        reading.compiled = try connection.read("PRAGMA compile_options", limit: 1000).rows.contains { $0[0] == "ENABLE_RTREE" }
        for row in try connection.read("SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name",
                                       limit: 10_000, textLimit: .max).rows {
            let module = SqliteCapabilities.moduleOf(row[1])
            if module == "rtree" || module == "rtree_i32" { reading.tables.append(SqliteRtree.parse(name: row[0], module: module, sql: row[1])) }
        }
        var i = 0
        while i < reading.tables.count && reading.compiled {
            try Task.checkCancellation()
            if reading.tables[i].problem.isEmpty {
                do {
                    reading.tables[i].rows = Int64(try connection.read("SELECT count(*) FROM main.\(Self.identifier(reading.tables[i].name))", limit: 1).rows.first?.first ?? "") ?? -1
                } catch let error as Failure {
                    let message = error.errorDescription ?? ""
                    if message.contains("no such module") { reading.compiled = false } else { reading.tables[i].problem = message }
                }
            }
            i += 1
        }
        reading.chosen = reading.tables.first { $0.name == table } ?? reading.tables.first
        guard let chosen = reading.chosen, chosen.problem.isEmpty, reading.compiled else { return reading }
        let dimensions = chosen.dimensions.count
        reading.x = min(max(x, 0), dimensions - 1)
        if dimensions < 2 {
            reading.y = 0
        } else {
            let picked = min(max(y, 0), dimensions - 1)
            reading.y = picked != reading.x ? picked : (reading.x + 1) % dimensions
        }
        let columns = ([chosen.id] + chosen.dimensions.flatMap { [$0.min, $0.max] }).map(Self.identifier).joined(separator: ", ")
        let entries = try connection.read("SELECT \(columns) FROM main.\(Self.identifier(chosen.name)) ORDER BY 1 LIMIT \(SqliteRtree.entryLimit + 1)",
                                          limit: SqliteRtree.entryLimit, textLimit: .max)
        reading.truncated = entries.truncated
        reading.entries = entries.rows.map { row in
            SqliteRtree.Entry(id: Int64(row[0]) ?? 0, min: (0..<dimensions).map { Double(row[1 + 2 * $0]) ?? 0 },
                              max: (0..<dimensions).map { Double(row[2 + 2 * $0]) ?? 0 })
        }
        return reading
    }

    /// Each table's traits (STRICT, WITHOUT ROWID, generated columns, AUTOINCREMENT) and each index's sqlite_stat1
    /// statistics when ANALYZE has run (README, SQLite table traits).
    func traits() throws -> SqliteTraits.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteTraits.Reading()
        let sqlOf = try Self.tableSql(connection)
        let (tables, tableList) = try Self.tableKinds(connection, sqlOf)
        reading.tableList = tableList
        let internals = Set(try connection.read("SELECT name FROM main.sqlite_schema WHERE type = 'table' AND substr(name, 1, 7) = 'sqlite_'",
                                                limit: 1000, textLimit: .max).rows.map { $0[0] })
        var sequences: [String: Int64] = [:]
        if internals.contains("sqlite_sequence") {
            let read = try connection.read("SELECT name, seq FROM main.sqlite_sequence", limit: 100_000, textLimit: .max)
            for (index, row) in read.rows.enumerated() where !read.isNull(row: index, column: 0) { sequences[row[0]] = Int64(row[1]) ?? 0 }
        }
        for kind in tables {
            try Task.checkCancellation()
            var generatedVirtual: [String] = [], generatedStored: [String] = []
            var columns = kind.columns
            if kind.type != "virtual" {
                columns = 0
                for row in try connection.read("PRAGMA main.table_xinfo(\(Self.identifier(kind.name)))", limit: 2000, textLimit: .max).rows where row[6] != "1" {
                    columns += 1
                    if row[6] == "2" { generatedVirtual.append(row[1]) }
                    if row[6] == "3" { generatedStored.append(row[1]) }
                }
            }
            let autoincrement = kind.type == "table" && (SqliteTraits.declaresAutoincrement(sqlOf[kind.name] ?? "") || sequences[kind.name] != nil)
            reading.tables.append(SqliteTraits.TableTraits(name: kind.name, type: kind.type, strict: kind.strict, withoutRowid: kind.withoutRowid,
                                                           virtualColumns: generatedVirtual, storedColumns: generatedStored,
                                                           autoincrement: autoincrement, sequence: sequences[kind.name], columns: columns))
        }
        reading.analyzed = internals.contains("sqlite_stat1")
        var stats: [String: String] = [:]
        if reading.analyzed {
            let read = try connection.read("SELECT idx, stat FROM main.sqlite_stat1 WHERE idx IS NOT NULL", limit: 100_000, textLimit: .max)
            for (index, row) in read.rows.enumerated() where !read.isNull(row: index, column: 1) { stats[row[0]] = row[1] }
        }
        for index in try connection.read("SELECT name, tbl_name FROM main.sqlite_schema WHERE type = 'index' ORDER BY tbl_name, name", limit: 100_000, textLimit: .max).rows {
            let info = try connection.read("PRAGMA main.index_info(\(Self.identifier(index[0])))", limit: 2000, textLimit: .max)
            let columns = info.rows.enumerated().map { info.isNull(row: $0.offset, column: 2) ? "(expression)" : $0.element[2] }.joined(separator: ", ")
            if let stat = stats[index[0]] {
                let parsed = SqliteTraits.parseStat(stat)
                reading.indexes.append(SqliteTraits.IndexStat(table: index[1], index: index[0], columns: columns, rows: parsed.rows, perValue: parsed.perValue))
            } else {
                reading.unanalyzed.append(SqliteTraits.Unanalyzed(table: index[1], index: index[0], columns: columns))
            }
        }
        return reading
    }

    private final class ReadLog {
        var reads: [(table: String, origin: String)] = []
    }

    /// Every trigger and view with its definition, and the tables each view reads: SQLite reports each table it would
    /// read to the authorizer while preparing SELECT * from the view, which is never run (README, SQLite triggers and views).
    func triggersAndViews() throws -> SqliteTriggers.Reading {
        let connection = try openConnection()
        connection.deadline = ContinuousClock.now.advanced(by: .seconds(60))
        var reading = SqliteTriggers.Reading()
        let objects = try connection.read("SELECT type, name, tbl_name, coalesce(sql, '') FROM main.sqlite_schema WHERE type IN ('trigger', 'view', 'table') ORDER BY name COLLATE NOCASE, name",
                                          limit: 100_000, textLimit: .max).rows
        reading.tables = objects.filter { $0[0] == "table" && !$0[1].hasPrefix("sqlite_") }.map { $0[1] }
        let viewNames = Set(objects.filter { $0[0] == "view" }.map { $0[1].lowercased() })
        reading.triggers = objects.filter { $0[0] == "trigger" }.map { SqliteTriggers.parseTrigger(name: $0[1], table: $0[2], sql: $0[3]) }
        let log = ReadLog()
        try connection.check(sqlite3_set_authorizer(connection.db, { context, action, first, function, _, origin in
            if action == SQLITE_READ, let context {
                Unmanaged<ReadLog>.fromOpaque(context).takeUnretainedValue().reads.append((first.map { String(cString: $0) } ?? "", origin.map { String(cString: $0) } ?? ""))
            }
            if action == SQLITE_SELECT || action == SQLITE_READ || action == SQLITE_RECURSIVE { return SQLITE_OK }
            if action == SQLITE_FUNCTION, function.map({ String(cString: $0).lowercased() }) != "load_extension" { return SQLITE_OK }
            return SQLITE_DENY
        }, Unmanaged.passUnretained(log).toOpaque()))
        defer { _ = sqlite3_set_authorizer(connection.db, nil, nil) }
        for object in objects where object[0] == "view" {
            try Task.checkCancellation()
            log.reads.removeAll()
            var statement: OpaquePointer?
            let status = sqlite3_prepare_v2(connection.db, "SELECT * FROM main.\(Self.identifier(object[1]))", -1, &statement, nil)
            let problem = status == SQLITE_OK ? "" : String(cString: sqlite3_errmsg(connection.db))
            sqlite3_finalize(statement)
            var reads: [String] = [], through: [String] = []
            func add(_ name: String, to list: inout [String]) {
                if !name.isEmpty, !list.contains(where: { $0.lowercased() == name.lowercased() }) { list.append(name) }
            }
            for read in log.reads where !viewNames.contains(read.table.lowercased()) { add(read.table, to: &reads) }
            for name in log.reads.map(\.origin) + log.reads.map(\.table).filter({ viewNames.contains($0.lowercased()) })
                where name.lowercased() != object[1].lowercased() { add(name, to: &through) }
            reading.views.append(SqliteTriggers.View(name: object[1], sql: object[3], select: SqliteTriggers.viewSelect(object[3]),
                                                     reads: reads, through: through, problem: problem))
        }
        withExtendedLifetime(log) {}
        return reading
    }

    /// JSON columns, R*Tree, table traits, triggers and views against their own small file, analysed. R*Tree tables are
    /// made when this build has the module; otherwise only a definition is written, as a file made elsewhere would have
    /// it. The file must be unchanged afterwards. Also checks the recent-files list.
    private static func checkExtras(in directory: URL) throws {
        let file = directory.appendingPathComponent("extras.db")
        var writer: OpaquePointer?
        guard sqlite3_open_v2(file.path, &writer, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nil) == SQLITE_OK, let writer else {
            throw Failure("Couldn't create the extras fixture.")
        }
        let seed = #"""
            CREATE TABLE orders (id INTEGER PRIMARY KEY AUTOINCREMENT, customer TEXT NOT NULL, payload TEXT, total REAL,
              total_cents INTEGER GENERATED ALWAYS AS (CAST(total * 100 AS INTEGER)) VIRTUAL,
              label TEXT GENERATED ALWAYS AS (upper(customer)) STORED);
            INSERT INTO orders (customer, payload, total) VALUES
              ('ada', '{"items":[{"sku":"A-1","qty":2},{"sku":"B-7","qty":1}],"ship":{"city":"Leeds","express":true},"note":null}', 12.5),
              ('bo', '{"items":[],"ship":{"city":"York","express":false}}', 3),
              ('cy', '[1,2,3]', 7),
              ('di', NULL, 1);
            CREATE TABLE plain (id INTEGER PRIMARY KEY, word TEXT, number TEXT);
            INSERT INTO plain (word, number) VALUES ('hello', '5'), ('x', '6'), ('y', '7');
            CREATE TABLE readings (sensor TEXT, at INTEGER, value REAL, PRIMARY KEY (sensor, at)) STRICT, WITHOUT ROWID;
            INSERT INTO readings VALUES ('s1', 1, 0.5), ('s1', 2, 0.7), ('s2', 1, 0.1);
            CREATE TABLE "kind""s" (k TEXT) STRICT;
            CREATE INDEX orders_customer ON orders (customer);
            CREATE INDEX orders_total ON orders (total, customer);
            CREATE VIEW big_orders AS SELECT id, customer FROM orders WHERE total > 5;
            CREATE VIEW big_names AS SELECT b.customer, p.word FROM big_orders b JOIN plain p ON p.id = b.id;
            CREATE TRIGGER orders_audit AFTER INSERT ON orders FOR EACH ROW WHEN NEW.total > 100 BEGIN INSERT INTO plain (word) VALUES (NEW.customer); END;
            CREATE TRIGGER "keep readings" BEFORE DELETE ON readings BEGIN SELECT RAISE(ABORT, 'readings are kept'); END;
            CREATE TRIGGER big_orders_insert INSTEAD OF INSERT ON big_orders BEGIN
              INSERT INTO orders (customer, total) VALUES (NEW.customer, 10);
              UPDATE plain SET word = CASE WHEN id = 1 THEN 'x' ELSE word END WHERE id = 1;
            END;
            CREATE TRIGGER orders_touch AFTER UPDATE OF total, customer ON orders BEGIN UPDATE "plain" SET number = '0' WHERE id = NEW.id; END;
            ANALYZE;
            CREATE INDEX plain_word ON plain (word);
            """#
        guard sqlite3_exec(writer, seed, nil, nil, nil) == SQLITE_OK else {
            let message = String(cString: sqlite3_errmsg(writer))
            sqlite3_close_v2(writer)
            throw Failure("Couldn't create the extras fixture: \(message)")
        }
        let rtreeBuilt = sqlite3_exec(writer, """
            CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name);
            INSERT INTO zones VALUES (1, 0, 10, 0, 10, 'north'), (2, 5, 15, 5, 15, 'middle'), (3, 20, 30, 0, 5, 'east');
            CREATE VIRTUAL TABLE spans USING rtree_i32(id, lo, hi);
            INSERT INTO spans VALUES (1, 0, 4), (2, 2, 6), (3, 10, 12);
            CREATE VIRTUAL TABLE cubes USING rtree(id, x0, x1, y0, y1, z0, z1);
            INSERT INTO cubes VALUES (7, 0, 1, 0, 1, 0, 1);
            """, nil, nil, nil) == SQLITE_OK
        if !rtreeBuilt {
            // No R*Tree in this build: write the definition alone, as a file made elsewhere would have it.
            let defined = sqlite3_exec(writer, """
                PRAGMA writable_schema=ON;
                INSERT INTO sqlite_schema VALUES ('table', 'zones', 'zones', 0, 'CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name)');
                PRAGMA writable_schema=OFF;
                """, nil, nil, nil)
            guard defined == SQLITE_OK else {
                let message = String(cString: sqlite3_errmsg(writer))
                sqlite3_close_v2(writer)
                throw Failure("Couldn't write the R*Tree definition: \(message)")
            }
        }
        sqlite3_close_v2(writer)
        let before = try Data(contentsOf: file)
        let extras = try SqliteWorkspace(file: file)

        // JSON: only orders.payload holds objects or arrays; plain.number holds numbers that are valid JSON but not structured.
        let json = try extras.json(table: nil, column: nil, position: 0)
        func describe(_ columns: [SqliteJson.Column]) -> String { columns.map { "\($0.label):\($0.sampled):\($0.valid):\($0.structured)" }.joined(separator: " / ") }
        guard json.available, json.columns.filter(SqliteJson.isJson).map(\.label) == ["orders.payload"],
              json.columns.contains(where: { $0.label == "plain.number" && $0.sampled == 3 && $0.valid == 3 && $0.structured == 0 }),
              json.columns.contains(where: { $0.label == "orders.payload" && $0.sampled == 3 && $0.valid == 3 && $0.structured == 3 }) else {
            throw Failure("SQLite JSON columns were found wrongly: \(describe(json.columns))")
        }
        let value = try extras.json(table: "orders", column: "payload", position: 0)
        let sku = value.nodes.first { $0.path == "$.items[0].sku" }
        guard value.moreValues, value.nodes.first?.path == "$", value.nodes.first?.type == "object",
              sku?.atom == "A-1", sku?.type == "text", sku?.key == "sku",
              value.nodes.contains(where: { $0.path == "$.ship.express" && $0.type == "true" }),
              value.nodes.contains(where: { $0.path == "$.note" && $0.type == "null" }), !value.truncated, value.valueBytes > 50, let sku else {
            throw Failure("The SQLite JSON tree was wrong: \(value.nodes.map { "\($0.id)<\($0.parent):\($0.path):\($0.type):\($0.atom)" }.joined(separator: " / "))")
        }
        let expression = SqliteJson.extract("payload", sku.path)
        guard expression == "\"payload\" ->> '$.items[0].sku'",
              try extras.query("SELECT \(expression) FROM orders WHERE id = 1", explain: false).rows.first?.first == "A-1" else {
            throw Failure("The copied ->> expression didn't read the node's value.")
        }
        var byId: [Int64: SqliteJson.Node] = [:]
        for node in value.nodes { byId[node.id] = node }
        let tree = SqliteJson.tree(value.nodes, width: 860)
        guard tree.marks.filter({ $0.kind == "Dot" }).count == value.nodes.count, tree.marks.contains(where: { $0.kind == "Dot" && $0.key == "$.items[0].sku" }),
              let second = value.nodes.first(where: { $0.path == "$.items[1]" }), SqliteJson.nodeLabel(second, byId) == "[1]",
              SqliteJson.nodeLabel(value.nodes[0], byId) == "$", tree.marks.filter({ $0.kind == "Line" }).count == 2 * (value.nodes.count - 1) else {
            throw Failure("The SQLite JSON tree figure was drawn wrongly.")
        }
        let third = try extras.json(table: "orders", column: "payload", position: 2)
        let jsonReport = SqliteJson.report(third)
        guard !third.moreValues, third.nodes.first?.type == "array", third.nodes.count == 4, jsonReport.sections[0].table.rows.count == 4,
              jsonReport.sections[1].table.rows.count >= 2, jsonReport.figure != nil else {
            throw Failure("The last SQLite JSON value or its report was wrong.")
        }

        // R*Tree: definitions always; entries, overlap and coverage only when this build has the module.
        let parsed = SqliteRtree.parse(name: "t", module: "rtree", sql: "CREATE VIRTUAL TABLE t USING rtree(id, \"min x\", maxX, [min y], maxY, +label, +\"two words\")")
        guard parsed.id == "id", parsed.problem.isEmpty, parsed.dimensions == [.init(min: "min x", max: "maxX"), .init(min: "min y", max: "maxY")],
              parsed.auxiliary == ["label", "two words"], !SqliteRtree.parse(name: "u", module: "rtree", sql: "CREATE VIRTUAL TABLE u USING rtree(id, a)").problem.isEmpty else {
            throw Failure("R*Tree definitions were parsed wrongly.")
        }
        let boxes = [SqliteRtree.Entry(id: 1, min: [0, 0], max: [10, 10]), SqliteRtree.Entry(id: 2, min: [5, 5], max: [15, 15]), SqliteRtree.Entry(id: 3, min: [20, 0], max: [30, 5])]
        let measured = SqliteRtree.overlap(boxes, x: 0, y: 1)
        let boxFigure = SqliteRtree.boxes(boxes, table: parsed, x: 0, y: 1, width: 860, height: 320)
        guard measured.pairs == 1, abs(measured.coverage - 225.0 / 450) < 0.03, abs(measured.overlapped - 25.0 / 225) < 0.03,
              boxFigure.marks.filter({ $0.role == "accent" }).count == 1, boxFigure.marks.filter({ $0.kind == "Line" }).count == 12 else {
            throw Failure("R*Tree overlap was measured wrongly: \(measured.pairs) pairs, \(measured.coverage) covered, \(measured.overlapped) overlapped.")
        }
        // What a build without R*Tree or JSON shows, whichever build runs this.
        var withoutRtree = SqliteRtree.Reading()
        withoutRtree.chosen = parsed
        withoutRtree.tables = [parsed]
        let missing = SqliteRtree.report(withoutRtree)
        var noJson = SqliteJson.Reading()
        noJson.available = false
        let withoutJson = SqliteJson.report(noJson)
        guard missing.figure == nil, missing.caption.contains("no R*Tree module"), missing.sections[1].table.rows.count == 1,
              withoutJson.caption.contains("no JSON functions"), withoutJson.facts.contains(where: { $0.name == "JSON in this build" && $0.value == "No" }) else {
            throw Failure("A build without R*Tree or JSON didn't say so.")
        }
        let rtree = try extras.rtree(table: "zones", x: 0, y: 1)
        if rtreeBuilt {
            guard let zones = rtree.tables.first(where: { $0.name == "zones" }), rtree.compiled, rtree.tables.map(\.name) == ["cubes", "spans", "zones"],
                  zones.rows == 3, zones.module == "rtree", zones.auxiliary == ["name"], rtree.chosen == zones, rtree.entries.count == 3,
                  rtree.entries[1].min == [5, 5], SqliteRtree.report(rtree).facts.contains(where: { $0.name == "Overlapping pairs" && $0.value == "1" }) else {
                throw Failure("R*Tree entries were read wrongly: \(rtree.tables.map { "\($0.name):\($0.rows):\($0.problem)" }.joined(separator: " / "))")
            }
            let cubes = try extras.rtree(table: "cubes", x: 0, y: 2)
            let spans = try extras.rtree(table: "spans", x: 0, y: 1)
            guard cubes.x == 0, cubes.y == 2, cubes.entries.map(\.id) == [7], try extras.rtree(table: "cubes", x: 1, y: 1).y == 2,
                  spans.chosen?.module == "rtree_i32", spans.chosen?.dimensions.count == 1, spans.entries.count == 3,
                  SqliteRtree.report(spans).figure?.marks.filter({ $0.role == "accent" }).count == 2 else {
                throw Failure("Other R*Tree dimensions or a one-dimensional table were drawn wrongly.")
            }
        } else {
            let report = SqliteRtree.report(rtree)
            guard !rtree.compiled, rtree.tables.map(\.name) == ["zones"], rtree.tables[0].rows == -1, rtree.entries.isEmpty,
                  report.figure == nil, report.caption.contains("no R*Tree module") else {
                throw Failure("A build without R*Tree didn't say so.")
            }
        }

        // Table traits and index statistics.
        let traits = try extras.traits()
        guard let orders = traits.tables.first(where: { $0.name == "orders" }), let readings = traits.tables.first(where: { $0.name == "readings" }),
              let plain = traits.tables.first(where: { $0.name == "plain" }), let totalIndex = traits.indexes.first(where: { $0.index == "orders_total" }),
              traits.tableList, traits.analyzed,
              orders.autoincrement, orders.sequence == 4, !orders.strict, !orders.withoutRowid, orders.virtualColumns == ["total_cents"], orders.storedColumns == ["label"],
              readings.strict, readings.withoutRowid, !readings.autoincrement, traits.tables.contains(where: { $0.name == "kind\"s" && $0.strict }),
              !plain.strict, !plain.withoutRowid, !plain.autoincrement, SqliteTraits.badges(readings).map(\.text) == ["STRICT", "WITHOUT ROWID"],
              totalIndex.rows == 4, totalIndex.columns == "total, customer", totalIndex.perValue == [1, 1],
              traits.indexes.contains(where: { $0.index == "orders_customer" }), traits.unanalyzed.contains(where: { $0.index == "plain_word" }) else {
            throw Failure("SQLite table traits were wrong: \(traits.tables.map { "\($0.name):\($0.type):\($0.strict):\($0.withoutRowid):\($0.autoincrement):\($0.sequence ?? -1)" }.joined(separator: " / ")); " +
                          "indexes \(traits.indexes.map { "\($0.index):\($0.rows):\($0.perValue)" }.joined(separator: " / "))")
        }
        if rtreeBuilt, !(traits.tables.contains { $0.name == "zones" && $0.type == "virtual" } && traits.tables.contains { $0.name == "zones_node" && $0.type == "shadow" }) {
            throw Failure("Virtual and shadow tables weren't told apart.")
        }
        let stat = SqliteTraits.IndexStat(table: "t", index: "i", columns: "a", rows: 1000, perValue: [250, 1])
        var unique = stat, high = stat
        unique.perValue = [1]
        high.perValue = [5]
        let parsedStat = SqliteTraits.parseStat("1000 250 1 unordered")
        let options = SqliteTraits.options("CREATE TABLE t (a) strict, without  rowid")
        guard parsedStat.rows == 1000, parsedStat.perValue == [250, 1], SqliteTraits.selectivity(stat).verdict.hasPrefix("Low"),
              SqliteTraits.selectivity(stat).verdict.hasSuffix("the full key finds one row"), SqliteTraits.selectivity(unique).verdict.hasPrefix("Unique"),
              SqliteTraits.selectivity(high).verdict == "High", options.strict, options.withoutRowid,
              SqliteTraits.declaresAutoincrement("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)"),
              !SqliteTraits.declaresAutoincrement("CREATE TABLE \"autoincrement\" (a DEFAULT 'AUTOINCREMENT')") else {
            throw Failure("SQLite index statistics or CREATE TABLE options were read wrongly.")
        }
        let traitsReport = SqliteTraits.report(traits)
        guard traitsReport.figure?.marks.contains(where: { $0.kind == "Label" && $0.text == "AUTOINCREMENT" && $0.key == "orders" }) == true,
              traitsReport.sections[0].table.rows.count == traits.indexes.count + traits.unanalyzed.count else {
            throw Failure("The SQLite table traits report was wrong.")
        }

        // Triggers and views.
        let logic = try extras.triggersAndViews()
        func trigger(_ name: String) -> SqliteTriggers.Trigger? { logic.triggers.first { $0.name == name } }
        guard logic.triggers.count == 4,
              let audit = trigger("orders_audit"), let keep = trigger("keep readings"), let instead = trigger("big_orders_insert"), let touch = trigger("orders_touch"),
              audit.timing == "AFTER", audit.event == "INSERT", audit.table == "orders", audit.forEachRow, audit.when == "NEW.total > 100",
              audit.writes == ["plain"], audit.body.hasPrefix("INSERT INTO plain"),
              keep.timing == "BEFORE", keep.event == "DELETE", keep.table == "readings", !keep.forEachRow, keep.writes.isEmpty,
              instead.timing == "INSTEAD OF", instead.event == "INSERT", instead.table == "big_orders", instead.writes == ["orders", "plain"],
              instead.body.hasSuffix("WHERE id = 1;"),
              touch.timing == "AFTER", touch.event == "UPDATE", touch.columns == "total, customer", touch.writes == ["plain"] else {
            throw Failure("SQLite triggers were read wrongly: \(logic.triggers.map { "\($0.name):\($0.timing):\($0.event):\($0.columns):\($0.table):\($0.when):\($0.writes)" }.joined(separator: " / "))")
        }
        guard let bigOrders = logic.views.first(where: { $0.name == "big_orders" }), let bigNames = logic.views.first(where: { $0.name == "big_names" }),
              bigOrders.reads == ["orders"], bigOrders.through.isEmpty, bigOrders.problem.isEmpty,
              bigOrders.select.hasPrefix("SELECT id, customer FROM orders"),
              bigNames.reads.sorted() == ["orders", "plain"], bigNames.through == ["big_orders"] else {
            throw Failure("SQLite view reads were wrong: \(logic.views.map { "\($0.name):\($0.reads):\($0.through):\($0.problem)" }.joined(separator: " / "))")
        }
        let logicReport = SqliteTriggers.report(logic)
        guard (logicReport.figure?.marks.filter { $0.kind == "Dot" }.count ?? 0) >= 8, logicReport.sections[0].table.rows.count == 4,
              logicReport.sections[1].table.rows.count == 2 else {
            throw Failure("The SQLite triggers and views report was wrong.")
        }
        guard try Data(contentsOf: file) == before else { throw Failure("Reading JSON, R*Tree, traits, triggers or views changed the SQLite file.") }
        print(rtreeBuilt ? "This SQLite build has R*Tree; entries were read and drawn." : "This SQLite build has no R*Tree; the definitions-only path was checked.")

        // Recent files: newest first, one per path, at most twelve; a drop opens the first dropped file.
        let now = Date()
        var recent = SqliteRecent.add([], path: "/data/a.db", bytes: 10, opened: now.addingTimeInterval(-3 * 3600))
        recent = SqliteRecent.add(recent, path: "/data/b.db", bytes: 2048, opened: now.addingTimeInterval(-2 * 3600))
        recent = SqliteRecent.add(recent, path: "/data/a.db", bytes: 4096, opened: now)
        for i in 0..<20 { recent = SqliteRecent.add(recent, path: "/old/\(i).db", bytes: Int64(i), opened: now.addingTimeInterval(-86_400 * Double(10 + i))) }
        let encoded = try JSONEncoder().encode(recent)
        let time = DateFormatter()
        time.locale = Locale(identifier: "en_US_POSIX")
        time.dateFormat = "HH:mm"
        guard recent.count == SqliteRecent.kept, recent[0].path == "/data/a.db", recent[0].bytes == 4096, recent[1].path == "/data/b.db",
              recent.filter({ $0.path == "/data/a.db" }).count == 1, try JSONDecoder().decode([SqliteRecentFile].self, from: encoded) == recent,
              String(decoding: encoded, as: UTF8.self).contains("\"opened\""),
              SqliteRecent.label(recent[0], now: now) == "a.db · 4.0 KB · today \(time.string(from: now))",
              SqliteRecent.label(recent[1], now: now, savedName: "Bees").hasPrefix("Bees (b.db) · 2.0 KB"),
              SqliteRecent.dropped(["/nowhere/missing.db", directory.path, file.path]) == file.path,
              SqliteRecent.dropped(["/nowhere/missing.db"]) == nil else {
            throw Failure("SQLite recent files were kept wrongly: \(recent.map { SqliteRecent.label($0, now: now) }.joined(separator: " / "))")
        }
    }

    func checkIntegrity() throws -> QueryResult {
        let result = try openConnection().read("PRAGMA main.integrity_check(21)", limit: 20)
        guard !result.rows.isEmpty else { throw Failure("SQLite returned no integrity result.") }
        return result
    }

    static func check() throws {
        guard let path = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SQLITE_FILE"] else {
            throw Failure("Set DBCOWBOY_TEST_SQLITE_FILE to the disposable SQLite fixture.")
        }
        let session = try SqliteWorkspace(file: URL(fileURLWithPath: path))
        guard session.protectsExportDestination(session.file),
              session.protectsExportDestination(URL(fileURLWithPath: path + "-wal")),
              !session.protectsExportDestination(URL(fileURLWithPath: path + ".csv")) else {
            throw Failure("SQLite export destination protection rejected the wrong file.")
        }
        if let alias = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SQLITE_FILE_ALIAS"],
           !session.protectsExportDestination(URL(fileURLWithPath: alias)) {
            throw Failure("SQLite export destination protection missed a hard link.")
        }
        let overview = try session.discover()
        guard overview.objects.count == 4, overview.bytes > 0,
              let table = overview.objects.first(where: { $0.name == "ship\"ments" }),
              let lanes = overview.objects.first(where: { $0.name == "shipping lanes" }),
              let notes = overview.objects.first(where: { $0.name == "lane notes" }) else {
            throw Failure("SQLite schema and file metadata checks failed.")
        }
        let manager = FileManager.default
        let directory = manager.temporaryDirectory.appendingPathComponent("dbcowboy-sqlite-\(UUID())", isDirectory: true)
        try manager.createDirectory(at: directory, withIntermediateDirectories: false)
        defer { try? manager.removeItem(at: directory) }
        let selected = directory.appendingPathComponent("selected.db")
        let original = directory.appendingPathComponent("original.db")
        try manager.copyItem(at: session.file, to: selected)
        let opened = try SqliteWorkspace(file: selected)
        try manager.linkItem(at: selected, to: original)
        try manager.removeItem(at: selected)
        try manager.copyItem(at: original, to: selected)
        do {
            _ = try opened.discover()
            throw Failure("The SQLite workspace followed a replacement file without reopening.")
        } catch let error as Failure where error.errorDescription?.contains("Reopen it to continue.") == true {}
        let replacement = try SqliteWorkspace(file: selected)
        guard opened.protectsExportDestination(original), !replacement.protectsExportDestination(original),
              try replacement.discover().objects.count == 4 else {
            throw Failure("SQLite export protection or explicit reopen lost the selected file identity.")
        }
        // Space: dbstat and the page walk agree on every b-tree, and the dropped scratch table left free pages.
        let measured = try session.space(), counted = try session.space(countPages: true)
        let spaceReport = SqliteSpace.report(measured)
        func describe(_ items: [SqliteSpace.Item]) -> String {
            items.map { "\($0.name):\($0.pages)/\($0.unused)/\($0.payload)" }.joined(separator: ", ")
        }
        guard measured.measured, counted.measured, measured.items.count == counted.items.count,
              measured.items.allSatisfy({ item in counted.items.contains { $0.name == item.name && $0.pages == item.pages && $0.unused == item.unused && $0.payload == item.payload } }) else {
            throw Failure("The SQLite page walk disagreed with dbstat. dbstat: \(describe(measured.items)); walk: \(describe(counted.items)); reserved bytes may differ.")
        }
        guard measured.items.contains(where: { $0.name == "shipment\"sort" && $0.kind == "index" && $0.table == "ship\"ments" }),
              spaceReport.sections.first?.table.rows.count == measured.items.count else {
            throw Failure("The SQLite space report lost a table or index: \(describe(measured.items))")
        }
        // The dropped scratch table leaves free pages, unless the system sqlite3 that made the fixture vacuums automatically.
        guard measured.autoVacuum != "None" || (measured.freePages > 50 && spaceReport.caption.contains("VACUUM") &&
              spaceReport.figure?.marks.contains(where: { $0.kind == "Rect" && $0.role == "accent" }) == true) else {
            throw Failure("The SQLite fixture's free pages weren't reported: \(measured.freePages) free of \(measured.pageCount), auto-vacuum \(measured.autoVacuum).")
        }
        // Capabilities: the build's features, the file's settings, and clean quick and foreign-key checks.
        let capable = try session.capabilities()
        let capableReport = SqliteCapabilities.report(capable, file: "fixture.db")
        // The system SQLite's options vary by macOS release, so FTS5 is checked for agreement rather than presence.
        guard !capable.version.isEmpty, capable.settings["journal_mode"] == "delete",
              capable.settings["encoding"] == "UTF-8", capable.virtualTables.isEmpty, capable.quickCheck == ["ok"], capable.foreignKeyProblems.isEmpty,
              SqliteCapabilities.has(capable, SqliteCapabilities.features[2]),
              capableReport.figure?.marks.filter({ $0.kind == "Rect" }).count == SqliteCapabilities.features.count,
              SqliteCapabilities.moduleOf("CREATE VIRTUAL TABLE docs USING FTS5(body)") == "fts5",
              (SqliteCapabilities.readable(capable, "fts5") == "Yes") == capable.options.contains("ENABLE_FTS5"),
              SqliteCapabilities.readable(capable, "vec0").hasPrefix("Needs") else {
            throw Failure("SQLite capabilities were read wrongly.")
        }
        try checkSearch(in: directory)
        try checkExtras(in: directory)
        try checkEdits(in: directory)
        // A file without ANALYZE says so; the fixture's view and its traits are read without changing the file.
        let unanalysed = try session.traits()
        guard !unanalysed.analyzed, unanalysed.indexes.isEmpty, !unanalysed.unanalyzed.isEmpty,
              SqliteTraits.report(unanalysed).facts.contains(where: { $0.value == "ANALYZE hasn't run on this file" }),
              unanalysed.tables.first(where: { $0.name == "shipping lanes" })?.withoutRowid == true,
              unanalysed.tables.first(where: { $0.name == "ship\"ments" })?.storedColumns == ["copy"],
              try session.triggersAndViews().views.map(\.name) == ["outbound"] else {
            throw Failure("A file without ANALYZE didn't say so, or its traits were read wrongly.")
        }
        let healthy = try session.checkIntegrity()
        guard !healthy.truncated, healthy.rows == [["ok"]] else { throw Failure("SQLite did not report a healthy file.") }
        if let path = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SQLITE_FAULTY_FILE"] {
            let faulty = try SqliteWorkspace(file: URL(fileURLWithPath: path)).checkIntegrity()
            guard faulty.truncated, faulty.rows.count == 20,
                  faulty.rows.allSatisfy({ $0[0].contains("NULL value in ") }) else {
                throw Failure("SQLite integrity errors were hidden or unbounded.")
            }
        }
        let structure = try session.structure(table)
        let indexes = try session.indexes(table)
        let primary = try session.indexes(lanes)
        let keys = try session.foreignKeys(notes)
        guard !indexes.truncated, indexes.rows.count == 2,
              indexes.rows.first == ["shipment\"sort", "1", "(expression)", "DESC", "NOCASE", "Yes", "Explicit", "Yes"],
              indexes.rows.last?[2] == "id", primary.rows.count == 2, primary.rows.allSatisfy({ $0[6] == "Primary key" }),
              keys.rows.count == 4, keys.rows.filter({ $0[6] == "RESTRICT" }).map({ Array($0[1...5]) }) ==
                  [["1", "zone", "shipping lanes", "zone", "CASCADE"], ["2", "code", "shipping lanes", "code", "CASCADE"]],
              keys.rows.filter({ $0[6] == "SET NULL" }).allSatisfy({ $0[4] == "(parent primary key)" }) else {
            throw Failure("SQLite index or foreign-key metadata lost the declared key order and options.")
        }
        let first = try session.browse(table, page: 0)
        let second = try session.browse(table, page: 1)
        guard structure.rows.last?.last == "Stored generated", first.truncated, first.rows.count == 100,
              first.isNull(row: 0, column: 1), first.rows[0][2] == "X'FF0009' · 3 bytes",
              !second.truncated, second.rows.count == 21, second.rows.first?.first == "101"
        else { throw Failure("SQLite structure, paging or typed preview checks failed.") }
        guard first.rowKeys.count == 100, first.columns.count == structure.rows.count else { throw Failure("SQLite pages lost their row keys for staged edits.") }
        let read = try session.query("SELECT id AS value,note AS value FROM outbound WHERE id = 2; -- one statement", explain: false)
        let plan = try session.query("SELECT * FROM outbound WHERE id = 9", explain: true)
        guard read.columns == ["value", "value"], read.rows.first?.last == "Shipment 2", plan.rows.count == 1
        else { throw Failure("SQLite SELECT or query plan checks failed.") }
        for sql in ["DELETE FROM \"ship\"\"ments\"", "ATTACH ':memory:' AS other", "SELECT load_extension('disabled')",
                    "PRAGMA query_only=OFF", "PRAGMA main.integrity_check", "SELECT 1; SELECT 2"] {
            if (try? session.query(sql, explain: false)) != nil {
                throw Failure("SQLite accepted a blocked statement.")
            }
        }
    }
}

// MARK: Row edits (README, Row edits)

extension SqliteWorkspace {
    private static let rowidNames = ["rowid", "_rowid_", "oid"]

    /// A key column as SQL: a quoted column, or the bare rowid alias the table doesn't shadow.
    private static func keyTerm(_ name: String, _ table: EngineChanges.Table) -> String {
        table.column(name) == nil ? name : identifier(name)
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

    /// The value an SQL literal from quote() stands for, or nil when it isn't one (for example a truncated preview).
    static func literalCell(_ literal: String) -> EngineChanges.Cell? {
        if literal == "NULL" { return .null }
        if let number = Int64(literal) { return .integer(number) }
        if literal.count >= 3, literal.hasPrefix("X'"), literal.hasSuffix("'") {
            let hex = Array(literal.utf8.dropFirst(2).dropLast())
            guard hex.count % 2 == 0 else { return nil }
            var bytes: [UInt8] = []
            var index = 0
            while index < hex.count {
                guard let byte = UInt8(String(decoding: hex[index...index + 1], as: UTF8.self), radix: 16) else { return nil }
                bytes.append(byte)
                index += 2
            }
            return .blob(bytes)
        }
        if literal.count >= 2, literal.hasPrefix("'"), literal.hasSuffix("'") {
            let inner = String(literal.dropFirst().dropLast())
            let text = inner.replacingOccurrences(of: "''", with: "'")
            guard text.replacingOccurrences(of: "'", with: "''") == inner else { return nil }
            return .text(text)
        }
        if let number = Double(literal), number.isFinite { return .real(number) }
        return nil
    }

    /// Binds typed values: each value with the storage class it was read with, so `IS ?` compares like with like.
    private static func bind(_ statement: OpaquePointer, _ cells: [EngineChanges.Cell]) -> Int32 {
        let transient = unsafeBitCast(-1, to: sqlite3_destructor_type.self)
        for (offset, cell) in cells.enumerated() {
            let index = Int32(offset + 1)
            var status = SQLITE_OK
            switch cell {
            case .null: status = sqlite3_bind_null(statement, index)
            case .integer(let number): status = sqlite3_bind_int64(statement, index, number)
            case .real(let number): status = sqlite3_bind_double(statement, index, number)
            case .text(let text): status = sqlite3_bind_text(statement, index, text, Int32(text.utf8.count), transient)
            case .blob(let bytes):
                if bytes.isEmpty {
                    status = sqlite3_bind_zeroblob(statement, index, 0)
                } else {
                    status = bytes.withUnsafeBytes { sqlite3_bind_blob(statement, index, $0.baseAddress, Int32(bytes.count), transient) }
                }
            }
            if status != SQLITE_OK { return status }
        }
        return SQLITE_OK
    }

    private static func cell(_ statement: OpaquePointer, _ column: Int32) -> EngineChanges.Cell {
        switch sqlite3_column_type(statement, column) {
        case SQLITE_INTEGER: return .integer(sqlite3_column_int64(statement, column))
        case SQLITE_FLOAT: return .real(sqlite3_column_double(statement, column))
        case SQLITE_TEXT:
            guard let text = sqlite3_column_text(statement, column) else { return .text("") }
            let count = Int(sqlite3_column_bytes(statement, column))
            return .text(String(decoding: UnsafeBufferPointer(start: text, count: count), as: UTF8.self))
        case SQLITE_BLOB:
            guard let blob = sqlite3_column_blob(statement, column) else { return .blob([]) }
            let count = Int(sqlite3_column_bytes(statement, column))
            return .blob(Array(UnsafeRawBufferPointer(start: blob, count: count)))
        default: return .null
        }
    }

    /// The columns, key and editability of a table or view for staged row edits.
    func editTable(_ object: Object) throws -> EngineChanges.Table {
        try Self.editTable(openConnection(), object)
    }

    private static func editTable(_ connection: Connection, _ object: Object) throws -> EngineChanges.Table {
        let name = object.name
        if object.kind == "view" {
            return EngineChanges.Table(name: name, columns: [], key: [], keyLabel: "",
                                       readOnly: "\(name) is a view. Views are read-only here; open a table to stage row edits.", keyNote: nil)
        }
        let info = try connection.read("PRAGMA main.table_xinfo(\(identifier(name)))", limit: 2000, textLimit: .max)
        var columns: [EngineChanges.Column] = []
        var ranked: [(rank: Int, name: String, type: String)] = []
        for (index, row) in info.rows.enumerated() where row[6] != "1" {
            let generated = row[6] == "2" || row[6] == "3"
            let nullable = row[3] == "0"
            let hasDefault = !info.isNull(row: index, column: 4) || nullable || generated
            if let rank = Int(row[5]), rank > 0 { ranked.append((rank, row[1], row[2])) }
            columns.append(EngineChanges.Column(name: row[1], type: row[2].isEmpty ? "(no declared type)" : row[2], nullable: nullable,
                                                hasDefault: hasDefault, generated: generated))
        }
        let primary = ranked.sorted { $0.rank < $1.rank }
        var type = object.definition.uppercased().hasPrefix("CREATE VIRTUAL") ? "virtual" : "table"
        var withoutRowid = SqliteTraits.options(object.definition).withoutRowid
        if sqlite3_libversion_number() >= 3_037_000,
           let listed = try? connection.read("PRAGMA main.table_list(\(identifier(name)))", limit: 2, textLimit: .max),
           let row = listed.rows.first(where: { $0[0] == "main" }) {
            type = row[2]
            withoutRowid = row[4] != "0"
        }
        if type == "virtual" {
            return EngineChanges.Table(name: name, columns: columns, key: [], keyLabel: "",
                                       readOnly: "\(name) is a virtual table. Its module stores the rows, so they are read-only here.", keyNote: nil)
        }
        if type == "shadow" {
            return EngineChanges.Table(name: name, columns: columns, key: [], keyLabel: "",
                                       readOnly: "\(name) holds a virtual table's own data, so its rows are read-only here.", keyNote: nil)
        }
        var key: [String] = []
        var keyLabel = ""
        if withoutRowid {
            key = primary.map(\.name)
            keyLabel = "Primary key (" + key.joined(separator: ", ") + ")"
        } else if primary.count == 1, primary[0].type.uppercased() == "INTEGER" {
            key = [primary[0].name]
            keyLabel = "Primary key (\(primary[0].name)), the rowid"
            // An INTEGER PRIMARY KEY is the rowid: SQLite assigns it when an insert leaves it out.
            if let index = columns.firstIndex(where: { $0.name == primary[0].name }) { columns[index].autoIncrement = true }
        } else if let alias = rowidNames.first(where: { alias in !columns.contains { $0.name.lowercased() == alias } }) {
            key = [alias]
            keyLabel = "rowid"
        }
        let keyNote = key.isEmpty ? "\(name) has columns named rowid, _rowid_ and oid, so its rows can't be found by rowid and can't be edited or deleted here. Inserts can still be staged." : nil
        return EngineChanges.Table(name: name, columns: columns, key: key, keyLabel: keyLabel, readOnly: nil, keyNote: keyNote)
    }

    /// Re-reads a row by its key with each value's storage class (integer, real, text, blob or NULL), the values the
    /// apply binds to compare. `key` holds the row's key literals from the browse page.
    func originalRow(_ table: EngineChanges.Table, key: [String]) throws -> (fields: [EngineChanges.Field], key: [EngineChanges.Cell]) {
        guard !table.key.isEmpty, key.count == table.key.count else { throw Failure("This row's key wasn't read. Reload the page and try again.") }
        var cells: [EngineChanges.Cell] = []
        for literal in key {
            guard let cell = Self.literalCell(literal) else { throw Failure("This row's key is too long to find again. Its rows can't be edited here.") }
            cells.append(cell)
        }
        let connection = try openConnection()
        let projection = (table.columns.map { Self.identifier($0.name) } + table.key.map { Self.keyTerm($0, table) }).joined(separator: ", ")
        let terms = table.key.map { "\(Self.keyTerm($0, table)) = ?" }.joined(separator: " AND ")
        let sql = "SELECT \(projection) FROM main.\(Self.identifier(table.name)) WHERE \(terms) LIMIT 2"
        var rows: [[EngineChanges.Cell]] = []
        try sql.withCString { pointer in
            var statement: OpaquePointer?
            let status = sqlite3_prepare_v2(connection.db, pointer, -1, &statement, nil)
            defer { sqlite3_finalize(statement) }
            try connection.check(status)
            guard let statement else { throw Failure("SQLite could not read the row.") }
            try connection.check(Self.bind(statement, cells))
            var next = sqlite3_step(statement)
            while next == SQLITE_ROW {
                rows.append((0..<sqlite3_column_count(statement)).map { Self.cell(statement, $0) })
                next = sqlite3_step(statement)
            }
            if next != SQLITE_DONE { try connection.check(next) }
        }
        guard rows.count == 1 else {
            throw Failure(rows.isEmpty ? "The row is no longer in \(table.name). Reload the page." : "More than one row in \(table.name) matched the key.")
        }
        let row = rows[0]
        var fields: [EngineChanges.Field] = []
        for (index, column) in table.columns.enumerated() { fields.append(EngineChanges.Field(name: column.name, value: row[index])) }
        return (fields, Array(row[table.columns.count...]))
    }

    /// The statements a staged change runs, with their parameters; the review shows exactly these. Entered values are
    /// bound as text so the column's affinity stores them; originals are bound with the storage class they were read with.
    static func statements(_ change: EngineChanges.Change, table: EngineChanges.Table) throws -> [EngineChanges.Statement] {
        let target = "main." + identifier(table.name)
        var parameters: [EngineChanges.Cell] = []
        var names: [String] = []
        for value in change.values {
            guard let column = table.column(value.name) else { throw Failure("\(table.name) has no column \(value.name).") }
            if column.generated { throw Failure("\(value.name) is a generated column, so its value can't be set.") }
            names.append(identifier(column.name))
            let cell: EngineChanges.Cell = value.text.map { .text($0) } ?? .null
            parameters.append(cell)
        }
        if change.kind == .insert {
            if names.isEmpty { return [EngineChanges.Statement(sql: "INSERT INTO \(target) DEFAULT VALUES", parameters: [])] }
            let slots = Array(repeating: "?", count: names.count).joined(separator: ", ")
            return [EngineChanges.Statement(sql: "INSERT INTO \(target) (\(names.joined(separator: ", "))) VALUES (\(slots))", parameters: parameters)]
        }
        guard !table.key.isEmpty, change.key.count == table.key.count, !change.original.isEmpty else {
            throw Failure("Editing or deleting a row in \(table.name) needs its key and original values.")
        }
        // The key finds the row; every original column, compared with IS and its original type, proves it unchanged.
        var terms: [String] = []
        for (name, cell) in zip(table.key, change.key) {
            terms.append("\(keyTerm(name, table)) = ?")
            parameters.append(cell)
        }
        for field in change.original {
            guard table.column(field.name) != nil else { throw Failure("\(table.name) has no column \(field.name) any more.") }
            terms.append("\(identifier(field.name)) IS ?")
            parameters.append(field.value)
        }
        let predicate = terms.joined(separator: " AND ")
        if change.kind == .delete {
            return [EngineChanges.Statement(sql: "DELETE FROM \(target) WHERE \(predicate)", parameters: parameters)]
        }
        let assignments = names.map { "\($0) = ?" }.joined(separator: ", ")
        return [EngineChanges.Statement(sql: "UPDATE \(target) SET \(assignments) WHERE \(predicate)", parameters: parameters)]
    }

    /// Whether the current user may write `path` and its permissions allow writing at all; a file marked read-only is
    /// refused even for an account that could override it.
    private static func writable(_ path: String) -> Bool {
        let manager = FileManager.default
        guard manager.isWritableFile(atPath: path), let attributes = try? manager.attributesOfItem(atPath: path),
              let permissions = attributes[.posixPermissions] as? NSNumber else { return false }
        return permissions.intValue & 0o222 != 0
    }

    private final class Writer {
        let db: OpaquePointer
        init(_ db: OpaquePointer) { self.db = db }
        deinit { sqlite3_close_v2(db) }
        var message: String { String(cString: sqlite3_errmsg(db)) }
    }

    /// Applies a reviewed batch: opens the same file read-write for this batch only, checks it's still the file the
    /// workspace opened, and runs every statement in one BEGIN IMMEDIATE transaction. Each must change exactly one row.
    func apply(_ session: EngineChanges.Session) throws -> Int {
        if let note = session.applyNote { throw Failure(note) }
        var plan: [(change: EngineChanges.Change, statements: [EngineChanges.Statement])] = []
        for change in session.changes {
            guard let table = session.tables[change.table] else { throw Failure("The batch lost the table for a change to \(change.table).") }
            plan.append((change, try Self.statements(change, table: table)))
        }
        try requireOriginalFile()
        let path = file.path
        guard Self.writable(path) else { throw Failure("The SQLite file isn't writable, so the batch can't be applied. Nothing was written.") }
        // SQLite writes its journal next to the file, so a probe file must be creatable in the folder.
        let probe = file.deletingLastPathComponent().appendingPathComponent(".dbcowboy-probe-\(UUID().uuidString)")
        guard FileManager.default.createFile(atPath: probe.path, contents: nil) else {
            throw Failure("The folder holding the SQLite file isn't writable, so SQLite can't keep its journal. Nothing was written.")
        }
        try? FileManager.default.removeItem(at: probe)
        var handle: OpaquePointer?
        let opened = sqlite3_open_v2(path, &handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nil)
        guard opened == SQLITE_OK, let handle else {
            let message = handle.map { String(cString: sqlite3_errmsg($0)) } ?? "SQLite could not open the file for writing."
            if let handle { sqlite3_close_v2(handle) }
            throw Failure(message)
        }
        let writer = Writer(handle)
        try requireOriginalFile()
        if sqlite3_db_readonly(writer.db, "main") != 0 {
            throw Failure("SQLite opened the file read-only (for example a WAL file on read-only storage), so the batch can't be applied. Nothing was written.")
        }
        sqlite3_busy_timeout(writer.db, 5_000)
        guard sqlite3_exec(writer.db, "PRAGMA trusted_schema=OFF", nil, nil, nil) == SQLITE_OK else { throw Failure(writer.message) }
        let began = sqlite3_exec(writer.db, "BEGIN IMMEDIATE", nil, nil, nil)
        if began == SQLITE_BUSY { throw Failure("Another program is writing to the file. Nothing was written; try again in a moment.") }
        guard began == SQLITE_OK else { throw Failure(writer.message + " Nothing was written.") }
        do {
            // With the write lock held nobody else can change the schema; each table is inspected again under it.
            let inspector = try openConnection()
            for (name, staged) in session.tables {
                let schema = try inspector.read("SELECT type, coalesce(sql, '') FROM main.sqlite_schema WHERE name = ?1",
                                                limit: 2, textLimit: .max, bindings: [name])
                guard schema.rows.count == 1 else { throw EngineChanges.changedTable(name) }
                let object = Object(name: name, kind: schema.rows[0][0], definition: schema.rows[0][1])
                guard try Self.editTable(inspector, object) == staged else { throw EngineChanges.changedTable(name) }
            }
            for step in plan {
                for statement in step.statements {
                    let changed = try Self.run(statement, writer)
                    guard changed == 1 else { throw EngineChanges.conflict(step.change, matched: changed) }
                }
            }
            guard sqlite3_exec(writer.db, "COMMIT", nil, nil, nil) == SQLITE_OK else {
                throw Failure(writer.message + " The entire batch was rolled back.")
            }
        } catch {
            if sqlite3_get_autocommit(writer.db) == 0 { sqlite3_exec(writer.db, "ROLLBACK", nil, nil, nil) }
            if error is CancellationError { throw Failure("Applying was stopped. The entire batch was rolled back.") }
            throw error
        }
        return plan.count
    }

    private static func run(_ statement: EngineChanges.Statement, _ writer: Writer) throws -> Int {
        try Task.checkCancellation()
        return try statement.sql.withCString { pointer in
            var prepared: OpaquePointer?
            let status = sqlite3_prepare_v2(writer.db, pointer, -1, &prepared, nil)
            defer { sqlite3_finalize(prepared) }
            guard status == SQLITE_OK, let prepared else { throw Failure(writer.message + " The entire batch was rolled back.") }
            guard bind(prepared, statement.parameters) == SQLITE_OK else { throw Failure(writer.message + " The entire batch was rolled back.") }
            let stepped = sqlite3_step(prepared)
            if stepped == SQLITE_READONLY {
                throw Failure("The SQLite file is read-only, so this account can't write to the table. The entire batch was rolled back.")
            }
            guard stepped == SQLITE_DONE else { throw Failure(writer.message + " The entire batch was rolled back.") }
            return Int(sqlite3_changes(writer.db))
        }
    }

    // MARK: Row edit checks

    /// Runs SQL on a plain read-write connection, as another program would: building the check's file and changing a
    /// row behind a staged batch.
    private static func writeForCheck(_ path: String, _ sql: String) throws {
        var handle: OpaquePointer?
        defer { sqlite3_close_v2(handle) }
        guard sqlite3_open_v2(path, &handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nil) == SQLITE_OK, let handle else {
            throw Failure("The check could not open its SQLite file.")
        }
        guard sqlite3_exec(handle, sql, nil, nil, nil) == SQLITE_OK else { throw Failure(String(cString: sqlite3_errmsg(handle))) }
    }

    /// Row edits on a file of its own: keys and refusals, a batch with typed values, a conflict that rolls back and
    /// leaves the file unchanged, a read-only file, a replaced file, and a file untouched while edits are off.
    private static func checkEdits(in directory: URL) throws {
        let file = directory.appendingPathComponent("edits.db")
        try writeForCheck(file.path, """
            CREATE TABLE crates(id INTEGER PRIMARY KEY, label TEXT NOT NULL, weight REAL, size INTEGER, payload BLOB, note TEXT DEFAULT 'none',
              label_upper TEXT GENERATED ALWAYS AS (upper(label)) VIRTUAL, label_length INTEGER GENERATED ALWAYS AS (length(label)) STORED);
            INSERT INTO crates(id, label, weight, size, payload, note) VALUES
              (1, 'Saddle', 0.1, 3, X'00FF', 'x'), (2, 'Lasso', 2.5, NULL, NULL, NULL), (3, 'Spurs', 1e-7, 12, X'', NULL);
            CREATE TABLE lanes(zone INTEGER NOT NULL, code TEXT NOT NULL, name TEXT, PRIMARY KEY(zone, code)) WITHOUT ROWID;
            INSERT INTO lanes VALUES (1, 'a', 'North'), (1, 'b''s', 'North east'), (2, 'a', 'South');
            CREATE TABLE notes(body TEXT);
            INSERT INTO notes VALUES ('first');
            CREATE TABLE shadowed(rowid TEXT, _rowid_ TEXT, oid TEXT);
            CREATE VIEW crate_labels AS SELECT id, label FROM crates;
            CREATE VIRTUAL TABLE spots USING rtree(id, x0, x1);
            """)
        let workspace = try SqliteWorkspace(file: file)
        let objects = try workspace.discover().objects
        func object(_ name: String) throws -> Object {
            guard let found = objects.first(where: { $0.name == name }) else { throw Failure("The edits file has no \(name).") }
            return found
        }
        let crates = try workspace.editTable(object("crates"))
        let lanes = try workspace.editTable(object("lanes"))
        let notes = try workspace.editTable(object("notes"))
        let shadowed = try workspace.editTable(object("shadowed"))
        let view = try workspace.editTable(object("crate_labels"))
        let spots = try workspace.editTable(object("spots"))
        guard crates.key == ["id"], crates.canChangeRows, crates.column("label_upper")?.generated == true,
              crates.column("label_length")?.generated == true, crates.column("label")?.nullable == false,
              crates.column("note")?.hasDefault == true else {
            throw Failure("SQLite crates metadata was wrong: \(crates.key) \(crates.columns.map { "\($0.name):\($0.notes)" })")
        }
        guard lanes.key == ["zone", "code"], lanes.canChangeRows, notes.key == ["rowid"], notes.canChangeRows,
              shadowed.canInsert, !shadowed.canChangeRows else {
            throw Failure("SQLite keys were wrong: \(lanes.key) \(notes.key) \(shadowed.keyNote ?? "-")")
        }
        guard view.readOnly?.contains("is a view") == true, spots.readOnly?.contains("virtual table") == true else {
            throw Failure("SQLite refusals were wrong: \(view.readOnly ?? "-") / \(spots.readOnly ?? "-")")
        }
        let page = try workspace.browse(object("crates"), page: 0)
        let lanePage = try workspace.browse(object("lanes"), page: 0)
        let notePage = try workspace.browse(object("notes"), page: 0)
        guard page.columns.count == 8, page.rows[0].count == 8, page.rowKeys == [["1"], ["2"], ["3"]],
              lanePage.rowKeys.count == 3, lanePage.rowKeys[1] == ["1", "'b''s'"], notePage.rowKeys == [["1"]] else {
            throw Failure("SQLite pages lost their columns or row keys: \(page.rowKeys) \(lanePage.rowKeys) \(notePage.rowKeys)")
        }
        let saddle = try workspace.originalRow(crates, key: page.rowKeys[0])
        let lasso = try workspace.originalRow(crates, key: page.rowKeys[1])
        let spurs = try workspace.originalRow(crates, key: page.rowKeys[2])
        let northEast = try workspace.originalRow(lanes, key: lanePage.rowKeys[1])
        let first = try workspace.originalRow(notes, key: notePage.rowKeys[0])
        guard saddle.fields[2].value == .real(0.1), saddle.fields[3].value == .integer(3), saddle.fields[4].value == .blob([0, 255]),
              spurs.fields[2].value == .real(1e-7), spurs.fields[4].value == .blob([]), saddle.key == [.integer(1)],
              northEast.key == [.integer(1), .text("b's")], first.key == [.integer(1)] else {
            throw Failure("SQLite did not read the original rows with their types: \(saddle.fields) \(spurs.fields) \(northEast.key)")
        }

        typealias Change = EngineChanges.Change
        typealias Value = EngineChanges.Value
        let before = try Data(contentsOf: file)
        var session = EngineChanges.Session()
        let bridle = Change(table: "crates", kind: .insert, values: [Value(name: "label", text: "Bridle"), Value(name: "size", text: "7"),
                                                                     Value(name: "weight", text: "1.5")])
        do {
            try session.stage(bridle, in: crates)
            throw Failure("SQLite staged a change with row edits off.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("Enable row edits") == true {}
        do {
            _ = try workspace.apply(session)
            throw Failure("SQLite applied an empty batch.")
        } catch let error where error.localizedDescription.contains("no pending changes") {}
        guard try Data(contentsOf: file) == before else { throw Failure("Reading for row edits changed the SQLite file.") }

        session.enabled = true
        let saddleEdit = [Value(name: "label", text: "Saddle bag"), Value(name: "weight", text: "0.25")]
        try session.stage(Change(table: "crates", kind: .update, values: saddleEdit, original: saddle.fields, key: saddle.key), in: crates)
        try session.stage(Change(table: "crates", kind: .delete, original: lasso.fields, key: lasso.key), in: crates)
        try session.stage(Change(table: "crates", kind: .update, values: [Value(name: "note", text: "tiny")], original: spurs.fields, key: spurs.key), in: crates)
        try session.stage(bridle, in: crates)
        try session.stage(Change(table: "lanes", kind: .update, values: [Value(name: "name", text: "North-east")],
                                 original: northEast.fields, key: northEast.key), in: lanes)
        try session.stage(Change(table: "notes", kind: .update, values: [Value(name: "body", text: nil)], original: first.fields, key: first.key), in: notes)
        try session.stage(Change(table: "notes", kind: .insert, values: [Value(name: "body", text: "second")]), in: notes)
        let generated = Change(table: "crates", kind: .insert, values: [Value(name: "label", text: "X"), Value(name: "label_length", text: "1")])
        let refusals: [(Change, EngineChanges.Table, String)] = [
            (generated, crates, "generated column"),
            (Change(table: "crate_labels", kind: .insert, values: [Value(name: "label", text: "x")]), view, "is a view"),
            (Change(table: "spots", kind: .insert, values: [Value(name: "id", text: "1")]), spots, "virtual table"),
            (Change(table: "crates", kind: .delete, original: saddle.fields, key: saddle.key), crates, "already has a pending change")
        ]
        for (change, table, expected) in refusals {
            do {
                try session.stage(change, in: table)
                throw Failure("SQLite staged a change it should refuse (\(expected)).")
            } catch let error as EngineChanges.Failure where error.errorDescription?.contains(expected) == true {}
        }
        let preview = try statements(session.changes[0], table: crates)
        guard preview.count == 1, preview[0].sql.hasPrefix("UPDATE main.\"crates\" SET \"label\" = ?, \"weight\" = ? WHERE \"id\" = ? AND \"id\" IS ?"),
              preview[0].parameters.count == 3 + crates.columns.count, preview[0].review.contains("2: '0.25'") else {
            throw Failure("The reviewed SQLite statement was wrong: \(preview.map(\.review))")
        }
        guard session.summary == "7 pending changes · 2 inserts · 4 edits · 1 delete · nothing has been written yet" else {
            throw Failure("The SQLite batch summary was wrong: \(session.summary)")
        }
        guard try Data(contentsOf: file) == before else { throw Failure("Staging changed the SQLite file.") }
        session.enabled = false
        do {
            _ = try workspace.apply(session)
            throw Failure("SQLite applied a batch with row edits off.")
        } catch let error where error.localizedDescription.contains("Enable row edits") {}
        guard try Data(contentsOf: file) == before else { throw Failure("The SQLite file changed while row edits were off.") }

        // A file marked read-only is refused before anything is opened for writing.
        session.enabled = true
        let manager = FileManager.default
        try manager.setAttributes([.posixPermissions: 0o444], ofItemAtPath: file.path)
        do {
            _ = try workspace.apply(session)
            throw Failure("SQLite applied a batch to a read-only file.")
        } catch let error where error.localizedDescription.contains("isn't writable") {}
        try manager.setAttributes([.posixPermissions: 0o644], ofItemAtPath: file.path)
        guard try Data(contentsOf: file) == before else { throw Failure("The refused batch changed the SQLite file.") }

        guard try workspace.apply(session) == 7 else { throw Failure("SQLite did not report the applied changes.") }
        let crateRows = try workspace.query("""
            SELECT id, label, typeof(weight), weight, typeof(size), size, label_length, note FROM crates ORDER BY id
            """, explain: false).rows
        guard crateRows.count == 3, crateRows[0] == ["1", "Saddle bag", "real", "0.25", "integer", "3", "10", "x"],
              crateRows[1][1] == "Spurs", crateRows[1][7] == "tiny",
              Array(crateRows[2][1...6]) == ["Bridle", "real", "1.5", "integer", "7", "6"] else {
            throw Failure("SQLite did not apply the batch with column affinity: \(crateRows)")
        }
        let other = try workspace.query("""
            SELECT (SELECT name FROM lanes WHERE zone = 1 AND code = 'b''s'), (SELECT count(*) FROM notes), (SELECT count(*) FROM notes WHERE body IS NULL)
            """, explain: false).rows
        guard other == [["North-east", "2", "1"]] else { throw Failure("SQLite lanes or notes were wrong after the batch: \(other)") }

        // A row changed by another program between staging and apply: the whole batch rolls back, the file unchanged.
        let current = try workspace.originalRow(crates, key: ["1"])
        var stale = EngineChanges.Session()
        stale.enabled = true
        try stale.stage(Change(table: "notes", kind: .insert, values: [Value(name: "body", text: "rolled back")]), in: notes)
        try stale.stage(Change(table: "crates", kind: .update, values: [Value(name: "label", text: "Saddle blanket")],
                               original: current.fields, key: current.key), in: crates)
        try writeForCheck(file.path, "UPDATE crates SET note = 'changed' WHERE id = 1")
        let changed = try Data(contentsOf: file)
        do {
            _ = try workspace.apply(stale)
            throw Failure("SQLite applied a batch over a row that changed.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("a row may have changed; the entire batch was rolled back") == true {}
        guard try Data(contentsOf: file) == changed else { throw Failure("A rolled-back SQLite batch changed the file.") }

        // A table whose columns changed after staging is inspected again inside the transaction and stops the batch.
        var altered = EngineChanges.Session()
        altered.enabled = true
        try altered.stage(Change(table: "notes", kind: .insert, values: [Value(name: "body", text: "after alter")]), in: notes)
        try writeForCheck(file.path, "ALTER TABLE notes ADD COLUMN extra TEXT")
        let alteredFile = try Data(contentsOf: file)
        do {
            _ = try workspace.apply(altered)
            throw Failure("SQLite applied a batch to a table that changed.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("changed since the batch was staged") == true {}
        guard try Data(contentsOf: file) == alteredFile else { throw Failure("A refused SQLite batch changed the file.") }
        do {
            try session.stage(Change(table: "crates", kind: .update, values: [Value(name: "id", text: "9")], original: saddle.fields, key: [.integer(9)]), in: crates)
            throw Failure("SQLite staged an edit to a key column.")
        } catch let error as EngineChanges.Failure where error.errorDescription?.contains("part of the key") == true {}
        guard crates.column("id")?.autoIncrement == true else { throw Failure("SQLite's INTEGER PRIMARY KEY wasn't auto-assigned.") }

        // A file replaced on disk is not the file the workspace opened: the batch is refused.
        let kept = directory.appendingPathComponent("edits-kept.db")
        try manager.linkItem(at: file, to: kept)
        try manager.removeItem(at: file)
        try manager.copyItem(at: kept, to: file)
        do {
            _ = try workspace.apply(stale)
            throw Failure("SQLite applied a batch to a replaced file.")
        } catch let error where error.localizedDescription.contains("Reopen it to continue") {}
        guard try Data(contentsOf: file) == alteredFile else { throw Failure("The refused batch changed the replacement file.") }
        guard literalCell("'it''s'") == .text("it's"), literalCell("'it's'") == nil, literalCell("X'0A'") == .blob([10]),
              literalCell("'trunc…") == nil, literalCell("2.5") == .real(2.5) else {
            throw Failure("SQLite key literals were read wrongly.")
        }
        print("SQLite row edits: batch, typed values, conflict, read-only, replaced-file and edits-off checks passed")
    }
}
