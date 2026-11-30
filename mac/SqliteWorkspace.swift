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

    private func openConnection() throws -> Connection {
        func requireOriginalFile() throws {
            guard Self.fileIdentity(file) == openedIdentity else {
                throw Failure("The SQLite file changed on disk. Reopen it to continue.")
            }
        }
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
        return try connection.read("SELECT * FROM main.\(Self.identifier(object.name))\(order) LIMIT 101 OFFSET \(page * Self.pageSize)",
                                   limit: Self.pageSize)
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
