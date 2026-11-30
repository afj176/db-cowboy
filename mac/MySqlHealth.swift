import Foundation

/// Health from the server's own instrumentation (README, MySQL and MariaDB health): the statements that took the most
/// time from performance_schema's statement digests, statements that scan whole tables, indexes no query has used
/// since the server started, indexes another index already covers, table I/O, lock waits, and the latest deadlock from
/// SHOW ENGINE INNODB STATUS. Like Statement digests, the lists cover the connected database only; the counters are
/// the server's. Each part says what it needs when the server or account can't provide it.
enum MySqlHealth {
    static let digestQuery = """
        SELECT COALESCE(SCHEMA_NAME, ''), DIGEST_TEXT, COUNT_STAR, SUM_TIMER_WAIT, AVG_TIMER_WAIT, SUM_ROWS_EXAMINED, SUM_ROWS_SENT,
               SUM_NO_INDEX_USED, SUM_NO_GOOD_INDEX_USED, SUM_CREATED_TMP_DISK_TABLES
        FROM performance_schema.events_statements_summary_by_digest
        WHERE DIGEST_TEXT IS NOT NULL AND CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY SUM_TIMER_WAIT DESC, DIGEST LIMIT 50
        """

    static let unusedIndexQuery = """
        SELECT OBJECT_SCHEMA AS `Schema`, OBJECT_NAME AS `Table`, INDEX_NAME AS `Index` FROM performance_schema.table_io_waits_summary_by_index_usage
        WHERE INDEX_NAME IS NOT NULL AND INDEX_NAME <> 'PRIMARY' AND COUNT_STAR = 0
          AND CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY OBJECT_NAME, INDEX_NAME LIMIT 200
        """

    static let tableIoQuery = """
        SELECT OBJECT_SCHEMA, OBJECT_NAME, COUNT_READ, COUNT_WRITE, SUM_TIMER_WAIT FROM performance_schema.table_io_waits_summary_by_table
        WHERE CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND COUNT_STAR > 0
        ORDER BY SUM_TIMER_WAIT DESC LIMIT 25
        """

    static let indexColumnsQuery = """
        SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, NON_UNIQUE, SEQ_IN_INDEX, COALESCE(COLUMN_NAME, ''), COALESCE(SUB_PART, 0), INDEX_TYPE
        FROM information_schema.STATISTICS
        WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY TABLE_NAME, INDEX_NAME, SEQ_IN_INDEX LIMIT 20000
        """

    /// MySQL 8 keeps lock waits in performance_schema; MariaDB in information_schema.
    static let mySqlLockWaitQuery = """
        SELECT w.REQUESTING_ENGINE_TRANSACTION_ID AS `Waiting`, w.BLOCKING_ENGINE_TRANSACTION_ID AS `Blocking`, l.OBJECT_SCHEMA AS `Schema`,
               l.OBJECT_NAME AS `Table`, l.INDEX_NAME AS `Index`, l.LOCK_MODE AS `Mode`
        FROM performance_schema.data_lock_waits w JOIN performance_schema.data_locks l ON l.ENGINE_LOCK_ID = w.REQUESTING_ENGINE_LOCK_ID
        WHERE CAST(l.OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) LIMIT 50
        """

    static let mariaDbLockWaitQuery = """
        SELECT w.requesting_trx_id AS `Waiting`, w.blocking_trx_id AS `Blocking`, DATABASE() AS `Schema`, l.lock_table AS `Table`,
               l.lock_index AS `Index`, l.lock_mode AS `Mode`
        FROM information_schema.INNODB_LOCK_WAITS w JOIN information_schema.INNODB_LOCKS l ON l.lock_id = w.requested_lock_id
        WHERE l.lock_table LIKE CONCAT('`', REPLACE(DATABASE(), '`', '``'), '`.%') LIMIT 50
        """

    struct Digest: Sendable {
        var schema: String, text: String
        var count: Int64
        var total: Double, average: Double
        var examined: Int64, sent: Int64, noIndex: Int64, noGoodIndex: Int64, tmpDisk: Int64
    }

    struct IndexColumn: Sendable {
        var schema: String, table: String, index: String
        var unique: Bool
        var position: Int
        var column: String
        var subPart: Int64
        var type: String
    }

    struct RedundantIndex: Sendable, Equatable { var schema: String, table: String, redundant: String, covering: String }

    /// What was read; each part is nil when it couldn't be, with the reason in its note.
    struct Reading: Sendable {
        var performanceSchema = false
        var status: [String: String] = [:]
        var digests: [Digest]?
        var digestNote = ""
        var unused: QueryResult?
        var unusedNote = ""
        var indexes: [IndexColumn]?
        var indexNote = ""
        var tableIo: QueryResult?
        var tableIoNote = ""
        var lockWaits: QueryResult?
        var lockNote = ""
        var innodbStatus: String?
        var innodbNote = ""
    }

    /// "2.4 s", "18 ms" or "640 µs" from picoseconds, the unit performance_schema timers use.
    static func picos(_ value: Double) -> String { value.isFinite ? Figures.micros(value / 1_000_000) : "" }

    static func shortText(_ text: String, _ length: Int = 90) -> String {
        let single = text.split(whereSeparator: { $0 == "\n" || $0 == "\r" || $0 == "\t" || $0 == " " }).joined(separator: " ")
        return single.count > length ? String(single.prefix(length)) + "…" : single
    }

    static func grouped(_ value: Int64) -> String {
        let formatter = NumberFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.numberStyle = .decimal
        formatter.groupingSeparator = ","
        formatter.usesGroupingSeparator = true
        return formatter.string(from: NSNumber(value: value)) ?? String(value)
    }

    /// Indexes another index on the same table already covers: its columns are a leading prefix of the other's (or the
    /// same columns), and it doesn't enforce uniqueness the other lacks. Full-text and spatial indexes are left out.
    static func redundant(_ columns: [IndexColumn]) -> [RedundantIndex] {
        struct Index { var name: String; var unique: Bool; var columns: [String] }
        var tables: [String: [String: Index]] = [:]
        var keys: [String: (String, String)] = [:]
        for column in columns where column.type == "BTREE" || column.type == "HASH" {
            let key = column.schema + "\u{1}" + column.table
            keys[key] = (column.schema, column.table)
            var index = tables[key]?[column.index] ?? Index(name: column.index, unique: column.unique, columns: [])
            if index.columns.count < column.position { index.columns += Array(repeating: "", count: column.position - index.columns.count) }
            index.columns[column.position - 1] = column.column + (column.subPart > 0 ? "(\(column.subPart))" : "")
            tables[key, default: [:]][column.index] = index
        }
        var result: [RedundantIndex] = []
        func before(_ a: String, _ b: String) -> Bool { a.utf8.lexicographicallyPrecedes(b.utf8) }
        for key in tables.keys.sorted(by: before) {
            let indexes = tables[key]!
            for name in indexes.keys.sorted(by: before) {
                let index = indexes[name]!
                guard name != "PRIMARY", !index.columns.contains("") else { continue }
                let candidates = indexes.values.filter { other in
                    guard other.name != name, other.columns.count >= index.columns.count,
                          Array(other.columns.prefix(index.columns.count)) == index.columns else { return false }
                    if index.unique && !(other.unique && other.columns.count == index.columns.count) { return false }
                    // Of two identical indexes, only the later name is reported, so one of them stays.
                    return other.columns.count > index.columns.count || other.name == "PRIMARY" || (other.unique && !index.unique) ||
                        (other.unique == index.unique && before(other.name, name))
                }
                guard let best = candidates.sorted(by: { a, b in
                    if a.columns.count != b.columns.count { return a.columns.count > b.columns.count }
                    if (a.name == "PRIMARY") != (b.name == "PRIMARY") { return a.name == "PRIMARY" }
                    return before(a.name, b.name)
                }).first else { continue }
                let (schema, table) = keys[key]!
                result.append(RedundantIndex(schema: schema, table: table, redundant: name,
                                             covering: "\(best.name) (\(best.columns.joined(separator: ", ")))"))
            }
        }
        return result
    }

    /// The LATEST DETECTED DEADLOCK section of SHOW ENGINE INNODB STATUS, or empty when there has been none.
    static func latestDeadlock(_ status: String) -> String {
        guard let start = status.range(of: "LATEST DETECTED DEADLOCK"),
              let line = status[start.upperBound...].firstIndex(of: "\n") else { return "" }
        let afterRule = status.index(after: line)
        guard let body = status[afterRule...].firstIndex(of: "\n") else { return "" }
        let rest = status[status.index(after: body)...]
        let end = rest.range(of: "\n------------\nTRANSACTIONS")?.lowerBound ?? rest.endIndex
        return rest[..<end].trimmingCharacters(in: .whitespacesAndNewlines)
    }

    static func report(_ reading: Reading) -> InsightReport {
        func get(_ name: String) -> String { reading.status[name.lowercased()] ?? "" }
        let requests = Double(get("Innodb_buffer_pool_read_requests")), reads = Double(get("Innodb_buffer_pool_reads"))
        let tmp = Double(get("Created_tmp_tables")), tmpDisk = Double(get("Created_tmp_disk_tables"))
        let deadlock = reading.innodbStatus.map(latestDeadlock)
        let covered = reading.indexes.map(redundant)
        var tmpText = ""
        if let tmp, let tmpDisk, tmp > 0 { tmpText = "\(grouped(Int64(tmpDisk))) of \(grouped(Int64(tmp))) (\(Figures.percent(tmpDisk / tmp)))" }
        let facts = ServerFacts.kept([
            ("performance_schema", reading.performanceSchema ? "On" : "Off"),
            ("Statement digests", reading.digests.map { "\($0.count)" + ($0.count == 50 ? "+" : "") } ?? ""),
            ("Buffer pool hit rate", requests.flatMap { r in reads.map { ServerFacts.hitRate(r - $0, $0) } } ?? ""),
            ("Full table scans", get("Select_scan")),
            ("Joins without an index", get("Select_full_join")),
            ("Temporary tables on disk", tmpText),
            ("Slow queries", get("Slow_queries")),
            ("Unused indexes", reading.unused.map { "\($0.rows.count)" } ?? ""),
            ("Redundant indexes", covered.map { "\($0.count)" } ?? ""),
            ("Latest deadlock", deadlock.map { $0.isEmpty ? "None since the server started" : shortText(String($0.split(separator: "\n").first ?? ""), 60) } ?? "")
        ])
        var figure: Figure?
        let caption: String
        if let top = reading.digests, !top.isEmpty {
            let total = top.reduce(0) { $0 + $1.total }
            let rows = top.prefix(10).enumerated().map { i, d in
                Figures.BarRow(label: shortText(d.text, 34),
                               segments: [Figures.Segment(share: top[0].total > 0 ? d.total / top[0].total : 0, role: d.noIndex > 0 ? "accent" : Figures.series(0),
                                                          tip: "\(shortText(d.text, 200)) · \(grouped(d.count)) runs · \(picos(d.total)) in all")],
                               right: "\(picos(d.total)) · \(Figures.percent(total > 0 ? d.total / total : 0))", key: "\(i)")
            }
            figure = Figures.bars(Array(rows), width: 860, labelWidth: 260, rightWidth: 130)
            caption = "The statements that took the most time since the server started, longest first. Copper bars ran without an index. Click one to copy it into the editor."
        } else {
            caption = reading.digests == nil ? reading.digestNote : "No statements have been recorded yet."
        }
        var statements = Figures.table(["Statement", "Schema", "Runs", "Total time", "Average", "Rows examined", "Rows sent", "Without index", "Disk temp tables"])
        var scans = Figures.table(["Statement", "Schema", "Runs", "Without index", "Without a good index", "Rows examined"])
        for d in reading.digests ?? [] {
            statements.rows.append([shortText(d.text, 400), d.schema, grouped(d.count), picos(d.total), picos(d.average), grouped(d.examined),
                                    grouped(d.sent), grouped(d.noIndex), grouped(d.tmpDisk)])
            statements.nullColumns.append([])
            if d.noIndex > 0 || d.noGoodIndex > 0 {
                scans.rows.append([shortText(d.text, 400), d.schema, grouped(d.count), grouped(d.noIndex), grouped(d.noGoodIndex), grouped(d.examined)])
                scans.nullColumns.append([])
            }
        }
        var redundantTable = Figures.table(["Schema", "Table", "Index", "Covered by"])
        for item in covered ?? [] {
            redundantTable.rows.append([item.schema, item.table, item.redundant, item.covering])
            redundantTable.nullColumns.append([])
        }
        var deadlockTable = Figures.table(["Latest deadlock"])
        for line in (deadlock ?? "").split(separator: "\n").prefix(400) {
            let trimmed = String(line).replacingOccurrences(of: "\\s+$", with: "", options: .regularExpression)
            guard !trimmed.isEmpty else { continue }
            deadlockTable.rows.append([trimmed])
            deadlockTable.nullColumns.append([])
        }
        func note(_ reason: String, _ fallback: String) -> String { reason.isEmpty ? fallback : reason }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Top statements", note: note(reading.digestNote, "This database's statement digests since the server started (or since they were last reset), by total time."), table: statements),
            InsightSection(title: "Full scans", note: note(reading.digestNote, "Statements that read rows without using an index. An index on their filter columns usually fixes this."), table: scans),
            InsightSection(title: "Unused indexes", note: note(reading.unusedNote, "Indexes no query has used since the server started. Check after the server has run a normal workload; a recent restart makes every index look unused."),
                           table: reading.unused ?? Figures.table(["Schema", "Table", "Index"])),
            InsightSection(title: "Redundant indexes", note: note(reading.indexNote, "Indexes whose columns lead another index on the same table, so the other index can serve their queries."), table: redundantTable),
            InsightSection(title: "Table I/O", note: note(reading.tableIoNote, "Tables by the time spent reading and writing their rows."),
                           table: reading.tableIo ?? Figures.table(["Schema", "Table", "Reads", "Writes", "Time"])),
            InsightSection(title: "Lock waits", note: note(reading.lockNote, "Transactions waiting for a lock another transaction holds, right now."),
                           table: reading.lockWaits ?? Figures.table(["Waiting", "Blocking", "Schema", "Table", "Index", "Mode"])),
            InsightSection(title: "Latest deadlock", note: note(reading.innodbNote, deadlock == "" ? "InnoDB has not detected a deadlock since the server started." : "From SHOW ENGINE INNODB STATUS."),
                           table: deadlockTable)
        ])
    }
}
