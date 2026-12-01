import Foundation

/// The MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel over a
/// system-versioned table, replication, schema objects and activity. Each part is read in the workspace's read-only
/// transaction; this file turns what was read into reports and draws their figures, which only these views use.
enum MySqlExtras {
    static func ident(_ name: String) -> String { "`" + name.replacingOccurrences(of: "`", with: "``") + "`" }
    static func n(_ value: Int64) -> String { MySqlHealth.grouped(value) }
    static func n(_ value: Int) -> String { MySqlHealth.grouped(Int64(value)) }

    /// "12.5%", "0.25%": one decimal from 10%, two below, as the other editions write it.
    static func percent(_ share: Double) -> String {
        var text = String(format: share >= 0.1 || share == 0 ? "%.1f" : "%.2f", share * 100)
        while text.contains("."), let last = text.last, last == "0" || last == "." {
            text.removeLast()
            if last == "." { break }
        }
        return text + "%"
    }

    static func shortText(_ text: String, _ length: Int) -> String { MySqlHealth.shortText(text, length) }

    static func addRow(_ table: inout QueryResult, _ row: [String]) {
        table.rows.append(row)
        table.nullColumns.append([])
    }

    /// Major and minor version numbers from text such as 8.4.3 or 11.8.2-MariaDB, or (0, 0).
    static func versionNumber(_ version: String) -> (major: Int, minor: Int) {
        let parts = version.split(whereSeparator: { !$0.isNumber && $0 != "." }).first?.split(separator: ".") ?? []
        guard parts.count >= 2, let major = Int(parts[0]), let minor = Int(parts[1]) else { return (0, 0) }
        return (major, minor)
    }

    // MARK: - Column histograms

    /// One bucket: the values it covers, its share of the table's rows, and its distinct values (-1 when unknown).
    struct Bucket: Sendable, Equatable {
        var from: String
        var to: String
        var share: Double
        var distinct: Int64
    }

    struct Histogram: Sendable {
        var table: String
        var column: String
        var type: String
        var buckets: [Bucket]
        var sampling: String
        var updated: String
        var nulls: Double
        var requested: Int
        var dataType: String
        var name: String { "\(table).\(column)" }
    }

    struct HistogramReading: Sendable {
        var version = ""
        var mariaDb = false
        var histograms: [Histogram] = []
        /// Columns of this database's tables without a histogram: table, column, data type.
        var without: [(table: String, column: String, type: String)] = []
        var tableRows: [String: Int64] = [:]
        /// Why histograms couldn't be read, or empty.
        var note = ""
        var chosen = ""
    }

    static let mySqlHistogramQuery = "SELECT TABLE_NAME, COLUMN_NAME, HISTOGRAM FROM information_schema.COLUMN_STATISTICS " +
        "WHERE SCHEMA_NAME = DATABASE() ORDER BY TABLE_NAME, COLUMN_NAME LIMIT 1000"
    /// MariaDB's histograms; the older binary types come back as hex so they survive the text protocol.
    static let mariaDbHistogramQuery = "SELECT table_name, column_name, COALESCE(hist_type, ''), IF(hist_type = 'JSON_HB', CONVERT(histogram USING utf8mb4), HEX(histogram)), " +
        "COALESCE(min_value, ''), COALESCE(max_value, ''), COALESCE(nulls_ratio, 0), COALESCE(hist_size, 0) " +
        "FROM mysql.column_stats WHERE db_name = DATABASE() ORDER BY table_name, column_name LIMIT 1000"
    static let histogramColumnQuery = "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE FROM information_schema.COLUMNS c JOIN information_schema.TABLES t " +
        "ON t.TABLE_SCHEMA = c.TABLE_SCHEMA AND t.TABLE_NAME = c.TABLE_NAME AND t.TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED') " +
        "WHERE c.TABLE_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000"
    static let tableRowsQuery = "SELECT TABLE_NAME, COALESCE(TABLE_ROWS, 0) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() " +
        "AND TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED')"

    struct ParseFailure: Error {}

    private static func object(_ json: String) throws -> [String: Any] {
        guard let data = json.data(using: .utf8), let value = try? JSONSerialization.jsonObject(with: data, options: [.fragmentsAllowed]),
              let object = value as? [String: Any] else { throw ParseFailure() }
        return object
    }

    private static func number(_ value: Any?) -> Double? {
        guard let number = value as? NSNumber else { return nil }
        return number.doubleValue
    }

    /// A histogram value: MySQL writes strings and dates as base64:typeNN:… and numbers as they are.
    static func histogramValue(_ value: Any?) -> String {
        if let text = value as? String {
            guard text.hasPrefix("base64:"), let colon = text.dropFirst(7).firstIndex(of: ":"),
                  let data = Data(base64Encoded: String(text[text.index(after: colon)...])) else { return text }
            if let decoded = String(data: data, encoding: .utf8),
               !decoded.unicodeScalars.contains(where: { $0.value < 32 && $0 != "\t" && $0 != "\n" }) { return decoded }
            return "0x" + data.map { String(format: "%02X", $0) }.joined()
        }
        if let number = value as? NSNumber { return number.stringValue }
        return value == nil || value is NSNull ? "NULL" : "\(value!)"
    }

    /// A MySQL histogram from information_schema.COLUMN_STATISTICS: equi-height buckets are [lower, upper, cumulative
    /// frequency, distinct values] and singleton buckets [value, cumulative frequency].
    static func parseMySql(table: String, column: String, json: String) throws -> Histogram {
        let root = try object(json)
        func text(_ name: String) -> String {
            guard let value = root[name] else { return "" }
            return value as? String ?? histogramValue(value)
        }
        let type = text("histogram-type")
        var buckets: [Bucket] = []
        var previous = 0.0
        for case let parts as [Any] in root["buckets"] as? [Any] ?? [] {
            if type == "singleton", parts.count >= 2 {
                let cumulative = number(parts[1]) ?? 0
                let value = histogramValue(parts[0])
                buckets.append(Bucket(from: value, to: value, share: max(0, cumulative - previous), distinct: 1))
                previous = cumulative
            } else if parts.count >= 4 {
                let cumulative = number(parts[2]) ?? 0
                buckets.append(Bucket(from: histogramValue(parts[0]), to: histogramValue(parts[1]), share: max(0, cumulative - previous),
                                      distinct: Int64(number(parts[3]) ?? 0)))
                previous = cumulative
            }
        }
        let sampling = number(root["sampling-rate"]).map { percent($0) + " of rows" } ?? ""
        return Histogram(table: table, column: column, type: type, buckets: buckets, sampling: sampling, updated: text("last-updated"),
                         nulls: number(root["null-values"]) ?? 0, requested: Int(number(root["number-of-buckets-specified"]) ?? 0),
                         dataType: text("data-type"))
    }

    /// A MariaDB histogram from mysql.column_stats. JSON_HB (10.8+) lists each bucket's start, share and distinct
    /// values; SINGLE_PREC_HB and DOUBLE_PREC_HB store bucket edges as fractions of the range from min to max, one or
    /// two bytes each, with an equal share of the rows in every bucket.
    static func parseMariaDb(table: String, column: String, type: String, histogram: String, min: String, max: String,
                             nulls: Double, sampling: String) throws -> Histogram {
        var buckets: [Bucket] = []
        var updated = ""
        if type == "JSON_HB" {
            let root = try object(histogram)
            updated = root["collected_at"] as? String ?? ""
            let items = (root["histogram_hb"] as? [Any] ?? []).compactMap { $0 as? [String: Any] }
            for (i, item) in items.enumerated() {
                let start = item["start"].map(histogramValue) ?? ""
                var end = max
                if let last = item["end"] { end = histogramValue(last) } else if i + 1 < items.count, let next = items[i + 1]["start"] { end = histogramValue(next) }
                let share = (number(item["size"]) ?? 0) * (1 - nulls)
                buckets.append(Bucket(from: start, to: end, share: share, distinct: number(item["ndv"]).map { Int64($0) } ?? -1))
            }
        } else if type == "SINGLE_PREC_HB" || type == "DOUBLE_PREC_HB", histogram.count % 2 == 0 {
            var bytes: [Int] = []
            var index = histogram.startIndex
            while index < histogram.endIndex {
                let next = histogram.index(index, offsetBy: 2)
                guard let byte = Int(histogram[index..<next], radix: 16) else { bytes = []; break }
                bytes.append(byte)
                index = next
            }
            let width = type == "SINGLE_PREC_HB" ? 1 : 2
            let scale = width == 1 ? 255.0 : 65535.0
            var edges: [Double] = [0]
            var i = 0
            while i + width <= bytes.count {
                edges.append(Double(width == 1 ? bytes[i] : bytes[i] | bytes[i + 1] << 8) / scale)
                i += width
            }
            edges.append(1)
            let low = Double(min), high = Double(max)
            func at(_ fraction: Double) -> String {
                if fraction == 0 { return min }
                if fraction == 1 { return max }
                if let low, let high { return String(format: "%.6g", low + fraction * (high - low)) }
                return percent(fraction) + " of the range"
            }
            let share = (1 - nulls) / Double(edges.count - 1)
            for j in 0..<(edges.count - 1) { buckets.append(Bucket(from: at(edges[j]), to: at(edges[j + 1]), share: share, distinct: -1)) }
        }
        return Histogram(table: table, column: column, type: type, buckets: buckets, sampling: sampling, updated: updated, nulls: nulls,
                         requested: buckets.count, dataType: "")
    }

    /// The statement that would build a histogram for a column; DB Cowboy only shows it.
    static func createHistogram(mariaDb: Bool, table: String, column: String) -> String {
        mariaDb ? "ANALYZE TABLE \(ident(table)) PERSISTENT FOR COLUMNS (\(ident(column))) INDEXES ();"
            : "ANALYZE TABLE \(ident(table)) UPDATE HISTOGRAM ON \(ident(column)) WITH 32 BUCKETS;"
    }

    /// Whether the server can keep a histogram for a column of this type (MySQL has none for JSON or spatial columns).
    static func histogrammable(mariaDb: Bool, dataType: String) -> Bool {
        let never: Set<String> = ["json", "geometry", "point", "linestring", "polygon", "multipoint", "multilinestring", "multipolygon",
                                  "geometrycollection", "vector"]
        let blobs: Set<String> = ["blob", "tinyblob", "mediumblob", "longblob"]
        return !never.contains(dataType) && (mariaDb || !blobs.contains(dataType))
    }

    /// The histogram as columns, one per bucket, each as tall as its share of the rows; the lowest value of each bucket
    /// is written under it. Its own layout: no other view draws vertical bars.
    static func histogramColumns(_ buckets: [Bucket], rows: Int64, width: Double = 860, height: Double = 250) -> Figure {
        let left = 52.0, top = 16.0, bottom = 30.0, right = 12.0
        var marks: [FigureMark] = []
        let plotWidth = width - left - right, plotHeight = height - top - bottom
        let most = buckets.isEmpty ? 1 : Swift.max(1e-9, buckets.map(\.share).max() ?? 1)
        for tick in 0...2 {
            let y = top + plotHeight - plotHeight * Double(tick) / 2
            marks.append(FigureMark(kind: "Line", x: left, y: y, w: plotWidth, h: 0, role: "line"))
            marks.append(FigureMark(kind: "Text", x: 0, y: y - 7, w: left - 6, h: 0, role: "muted", text: percent(most * Double(tick) / 2), size: 10))
        }
        let slot = plotWidth / Double(Swift.max(1, buckets.count))
        let every = Swift.max(1, Int((70 / slot).rounded(.up)))
        for (i, bucket) in buckets.enumerated() {
            let h = bucket.share / most * plotHeight, x = left + Double(i) * slot
            let range = bucket.from == bucket.to ? bucket.from : "\(bucket.from) to \(bucket.to)"
            var tip = "\(range) · \(percent(bucket.share)) of rows"
            if rows > 0 { tip += " (about \(n(Int64((bucket.share * Double(rows)).rounded()))))" }
            if bucket.distinct >= 0 { tip += " · \(n(bucket.distinct)) distinct" }
            marks.append(FigureMark(kind: "Rect", x: x + slot * 0.1, y: top + plotHeight - h, w: Swift.max(1, slot * 0.8), h: Swift.max(1, h),
                                    role: Figures.series(0), key: String(i), tip: tip))
            if i % every == 0 {
                let label = shortText(bucket.from, Swift.max(4, Int(slot * Double(every) / 7)))
                marks.append(FigureMark(kind: "Label", x: x, y: top + plotHeight + 6, w: slot * Double(every), h: 0, role: "muted", text: label, tip: tip, size: 10))
            }
        }
        return Figure(width: width, height: height, marks: marks)
    }

    static func histogramReport(_ reading: HistogramReading) -> InsightReport {
        let chosen = reading.histograms.first { $0.name == reading.chosen } ?? reading.histograms.first
        let rows = chosen.flatMap { reading.tableRows[$0.table] } ?? 0
        var distinct = ""
        if let chosen, !chosen.buckets.contains(where: { $0.distinct < 0 }) { distinct = n(chosen.buckets.reduce(Int64(0)) { $0 + $1.distinct }) }
        var buckets = ""
        if let chosen {
            buckets = n(chosen.buckets.count)
            if chosen.requested > 0 && chosen.requested != chosen.buckets.count { buckets += " of \(n(chosen.requested)) requested" }
        }
        let typeFact = chosen.map { $0.type + ($0.dataType.isEmpty ? "" : " · \($0.dataType) values") } ?? ""
        let analyzed = chosen.map { $0.updated.isEmpty ? "Not recorded for this histogram type" : $0.updated } ?? ""
        let facts = ServerFacts.kept([
            ("Server", reading.version),
            ("Histograms", !reading.note.isEmpty && reading.histograms.isEmpty ? "" : n(reading.histograms.count)),
            ("Column", chosen?.name ?? ""), ("Histogram type", typeFact), ("Buckets", buckets), ("Sampling rate", chosen?.sampling ?? ""),
            ("Last analyzed", analyzed), ("Null values", chosen.map { percent($0.nulls) } ?? ""), ("Distinct values", distinct),
            ("Rows (estimate)", chosen != nil && rows > 0 ? n(rows) : "")])
        var bucketTable = Figures.table(["Bucket", "From", "To", "Share of rows", "Rows (estimate)", "Distinct values", "Cumulative"])
        var cumulative = 0.0
        for (i, b) in (chosen?.buckets ?? []).enumerated() {
            cumulative += b.share
            let estimate = rows > 0 ? n(Int64((b.share * Double(rows)).rounded())) : ""
            addRow(&bucketTable, [String(i + 1), b.from, b.to, percent(b.share), estimate, b.distinct >= 0 ? n(b.distinct) : "", percent(cumulative)])
        }
        var all = Figures.table(["Table", "Column", "Type", "Buckets", "Sampling rate", "Last analyzed"])
        for h in reading.histograms { addRow(&all, [h.table, h.column, h.type, n(h.buckets.count), h.sampling, h.updated]) }
        var without = Figures.table(["Table", "Column", "Data type", "To create one"])
        for c in reading.without { addRow(&without, [c.table, c.column, c.type, createHistogram(mariaDb: reading.mariaDb, table: c.table, column: c.column)]) }
        let how = reading.mariaDb
            ? "MariaDB builds histograms with ANALYZE TABLE … PERSISTENT FOR COLUMNS (…) INDEXES (); histogram_type and histogram_size set their kind and size, and the optimizer uses them when use_stat_tables allows it and optimizer_use_condition_selectivity is 3 or more."
            : "MySQL builds histograms with ANALYZE TABLE … UPDATE HISTOGRAM ON … WITH n BUCKETS (MySQL 8.0 or later) and drops them with DROP HISTOGRAM."
        let caption: String
        if let chosen {
            let kind = chosen.type == "singleton" ? "A singleton histogram has one bucket per distinct value."
                : "Equal-height buckets hold about the same share of rows, so narrow value ranges mark common values."
            caption = "\(chosen.name): each column is a bucket, as tall as its share of the rows; its lowest value is written under it. " + kind
        } else {
            caption = !reading.note.isEmpty ? reading.note : "No column in this database has a histogram yet. \(how) DB Cowboy is read-only, so run it from a client that writes."
        }
        let figure = chosen.flatMap { $0.buckets.isEmpty ? nil : histogramColumns($0.buckets, rows: rows) }
        let bucketNote = chosen.map { "The buckets of \($0.name), lowest values first." } ?? (!reading.note.isEmpty ? reading.note : "Choose a column with a histogram.")
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Buckets", note: bucketNote, table: bucketTable),
            InsightSection(title: "Histograms", note: !reading.note.isEmpty ? reading.note : "Every histogram in this database.", table: all),
            InsightSection(title: "Without a histogram", note: reading.without.isEmpty ? "Every column that can have a histogram has one."
                : how + " The statements below are shown, not run: DB Cowboy is read-only.", table: without)
        ])
    }

    // MARK: - Time travel

    struct Change: Sendable, Equatable { var moment: String; var offset: Int64 }

    struct TimeTravelReading: Sendable {
        var version = ""
        var mariaDb = false
        var tables: [String] = []
        var table = ""
        var start = ""
        var end = ""
        var earliest = ""
        var now = ""
        var span: Int64 = 0
        /// Every moment a row began or stopped being current, with its offset from the earliest in microseconds.
        var changes: [Change] = []
        var moment = ""
        var fraction = 0.0
        var count: Int64 = 0
        var currentCount: Int64 = 0
        var rows: QueryResult?
        var note = ""
    }

    /// The moment format both servers write and read back: 2024-06-01 00:00:00.000000.
    static let momentFormat = "%Y-%m-%d %H:%i:%s.%f"

    /// Whether text is a moment as the server formats it, safe to use as a literal.
    static func isMoment(_ text: String) -> Bool {
        text.range(of: #"^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}(\.\d{1,6})?$"#, options: .regularExpression) != nil
    }

    /// The offset in microseconds for a slider position between 0 and 1 over a span.
    static func offset(_ fraction: Double, span: Int64) -> Int64 {
        let clamped = Swift.min(1, Swift.max(0, fraction.isFinite ? fraction : 1))
        return Int64((clamped * Double(Swift.max(0, span))).rounded())
    }

    /// The history as a slider: a line from the earliest row_start to now, a tick at every change (click one to go
    /// there), and a dot at the chosen moment.
    static func timeTravelLine(_ reading: TimeTravelReading, width: Double = 860) -> Figure {
        let left = 20.0, right = 20.0, line = 34.0
        var marks: [FigureMark] = []
        let span = Swift.max(1, Double(reading.span)), length = width - left - right
        marks.append(FigureMark(kind: "Rect", x: left, y: line - 2, w: length, h: 4, role: "track"))
        for (i, change) in reading.changes.enumerated() {
            let x = left + Swift.min(1, Swift.max(0, Double(change.offset) / span)) * length
            marks.append(FigureMark(kind: "Rect", x: x - 3, y: line - 9, w: 6, h: 18, role: "strong", key: "change:\(i)",
                                    tip: "A change at \(change.moment). Click to see the table then."))
        }
        let at = left + Swift.min(1, Swift.max(0, reading.fraction)) * length
        marks.append(FigureMark(kind: "Dot", x: at - 7, y: line - 7, w: 14, h: 14, role: "accent", tip: "Showing the table as of \(reading.moment)"))
        marks.append(FigureMark(kind: "Label", x: Swift.min(Swift.max(at - 120, 0), width - 240), y: 4, w: 240, h: 0, role: "ink", text: reading.moment, size: 11, bold: true))
        marks.append(FigureMark(kind: "Text", x: left, y: line + 14, w: 260, h: 0, role: "muted", text: "Earliest · \(reading.earliest)", size: 10))
        marks.append(FigureMark(kind: "Text", x: width - right - 200, y: line + 14, w: 200, h: 0, role: "muted", text: "Now · \(reading.now)", size: 10))
        return Figure(width: width, height: line + 34, marks: marks)
    }

    static func timeTravelReport(_ reading: TimeTravelReading) -> InsightReport {
        let shown = reading.rows != nil
        let recorded = n(reading.changes.count) + (reading.changes.count >= 1000 ? "+" : "")
        let facts = ServerFacts.kept([
            ("Server", reading.version), ("Versioned tables", reading.mariaDb ? n(reading.tables.count) : ""), ("Table", reading.table),
            ("As of", reading.moment), ("Rows then", shown ? n(reading.count) : ""), ("Rows now", shown ? n(reading.currentCount) : ""),
            ("History from", reading.earliest), ("Changes recorded", shown ? recorded : ""),
            ("Period columns", reading.start.isEmpty ? "" : "\(reading.start), \(reading.end)")])
        let caption = !shown ? reading.note
            : "Drag the slider to a moment between the earliest row_start and now, or click a tick to jump to a change. The rows below are \(ident(reading.table)) FOR SYSTEM_TIME AS OF TIMESTAMP '\(reading.moment)'."
        var changes = Figures.table(["Moment", "Offset from the earliest"])
        for change in reading.changes { addRow(&changes, [change.moment, Figures.micros(Double(change.offset))]) }
        let rowsNote = !shown ? reading.note
            : "\(n(reading.count)) rows were current at \(reading.moment)" + (reading.rows?.truncated == true ? "; the first 200 are shown." : ".")
        return InsightReport(facts: facts, figure: shown ? timeTravelLine(reading) : nil, caption: caption, sections: [
            InsightSection(title: "Rows as of", note: rowsNote, table: reading.rows ?? Figures.table(["Rows"])),
            InsightSection(title: "Changes", note: !shown ? reading.note : "Every moment a row version began or ended, earliest first.", table: changes)
        ])
    }

    // MARK: - Replication

    /// One replication channel this server reads from (MariaDB calls it a connection).
    struct Channel: Sendable, Equatable {
        var name, source, io, sql, lag, gtid, state, ioError, sqlError: String
    }

    struct ReplicationReading: Sendable {
        var version = ""
        var mariaDb = false
        var variables: [String: String] = [:]
        var channels: [Channel]?
        var channelNote = ""
        var replicas: QueryResult?
        var replicaNote = ""
        var binaryLog: QueryResult?
        var binaryLogNote = ""
        var wsrep: [String: String] = [:]
        var galera: Bool { wsrep["wsrep_on"] == "ON" || wsrep["wsrep_on"] == "1" }
        func get(_ name: String) -> String { variables[name] ?? "" }
    }

    /// The channels from SHOW REPLICA STATUS (MySQL) or SHOW ALL SLAVES STATUS (MariaDB), read by column name so either
    /// server's names work: Source_* and Replica_* on MySQL 8.0.22+, Master_* and Slave_* elsewhere.
    static func channels(_ status: QueryResult) -> [Channel] {
        status.rows.indices.map { row in
            func get(_ names: String...) -> String {
                for name in names {
                    if let column = status.columns.firstIndex(of: name) { return status.isNull(row: row, column: column) ? "" : status.rows[row][column] }
                }
                return ""
            }
            func join(_ number: String, _ message: String) -> String {
                message.isEmpty ? "" : number.isEmpty || number == "0" ? message : "\(number): \(message)"
            }
            let host = get("Source_Host", "Master_Host"), port = get("Source_Port", "Master_Port")
            let applied = get("Executed_Gtid_Set", "Gtid_Slave_Pos"), received = get("Retrieved_Gtid_Set", "Gtid_IO_Pos")
            var position: [String] = []
            if !received.isEmpty { position.append("received " + received) }
            if !applied.isEmpty { position.append("applied " + applied) }
            let source = host + (!port.isEmpty && port != "3306" ? ":" + port : "")
            return Channel(name: get("Channel_Name", "Connection_name"), source: source, io: get("Replica_IO_Running", "Slave_IO_Running"),
                           sql: get("Replica_SQL_Running", "Slave_SQL_Running"), lag: get("Seconds_Behind_Source", "Seconds_Behind_Master"),
                           gtid: position.joined(separator: " · ").replacingOccurrences(of: "\n", with: ""),
                           state: get("Replica_SQL_Running_State", "Slave_SQL_Running_State"),
                           ioError: join(get("Last_IO_Errno"), get("Last_IO_Error")), sqlError: join(get("Last_SQL_Errno"), get("Last_SQL_Error")))
        }
    }

    static func healthy(_ channel: Channel) -> Bool { channel.io == "Yes" && channel.sql == "Yes" && channel.ioError.isEmpty && channel.sqlError.isEmpty }

    /// The server's part in replication, from what could be read.
    static func role(_ reading: ReplicationReading) -> String {
        var parts: [String] = []
        if reading.galera { parts.append("Galera node (\(reading.wsrep["wsrep_cluster_size"] ?? "?") in the cluster)") }
        if let channels = reading.channels, !channels.isEmpty {
            var sources: [String] = []
            for c in channels where !sources.contains(c.source) { sources.append(c.source) }
            parts.append("Replica of " + sources.joined(separator: ", "))
        }
        let logBin = reading.get("log_bin") == "1" || reading.get("log_bin") == "ON"
        if let replicas = reading.replicas, !replicas.rows.isEmpty {
            parts.append("Source for \(n(replicas.rows.count)) \(replicas.rows.count == 1 ? "replica" : "replicas")")
        } else if logBin && !(reading.channels.map { !$0.isEmpty } ?? false) {
            parts.append(reading.replicas == nil ? "Writes a binary log, so it can be a source" : "Writes a binary log; no replica is connected")
        }
        if parts.isEmpty {
            return reading.channels == nil ? "Not a source (no binary log); whether it is a replica needs the privilege below"
                : "Standalone: not a replica, and no binary log"
        }
        return parts.joined(separator: "; ")
    }

    static func field(_ table: QueryResult, _ row: Int, _ names: String...) -> String {
        for name in names {
            if let column = table.columns.firstIndex(of: name), !table.isNull(row: row, column: column), !table.rows[row][column].isEmpty {
                return table.rows[row][column]
            }
        }
        return ""
    }

    /// Replication as a picture: the sources this server reads from on the left, this server in the middle, and the
    /// replicas reading from it on the right. Copper marks a channel that is stopped or has an error.
    static func topology(_ reading: ReplicationReading, width: Double = 860) -> Figure {
        let boxWidth = 190.0, boxHeight = 46.0, gap = 16.0, top = 8.0
        let sources = reading.channels ?? []
        let replicaCount = reading.replicas?.rows.count ?? 0
        let rows = Double(Swift.max(1, Swift.max(sources.count, replicaCount)))
        let height = top * 2 + rows * (boxHeight + gap)
        let middle = (width - boxWidth) / 2, selfY = (height - boxHeight) / 2
        var marks: [FigureMark] = []
        func box(_ x: Double, _ y: Double, _ role: String, _ title: String, _ detail: String, _ tip: String) {
            marks.append(FigureMark(kind: "Rect", x: x, y: y, w: boxWidth, h: boxHeight, role: role, tip: tip))
            marks.append(FigureMark(kind: "Text", x: x + 10, y: y + 6, w: boxWidth - 20, h: 0, role: "on", text: title, tip: tip, bold: true))
            marks.append(FigureMark(kind: "Text", x: x + 10, y: y + 24, w: boxWidth - 20, h: 0, role: "on", text: detail, tip: tip, size: 11))
        }
        for (i, c) in sources.enumerated() {
            let y = top + Double(i) * (boxHeight + gap) + (rows - Double(sources.count)) * (boxHeight + gap) / 2
            let ok = healthy(c)
            let lag = c.lag.isEmpty ? "lag unknown" : "\(c.lag) s behind"
            marks.append(FigureMark(kind: "Line", x: 20 + boxWidth, y: y + boxHeight / 2, w: middle - 20 - boxWidth, h: selfY - y, role: ok ? "strong" : "accent", tip: lag))
            marks.append(FigureMark(kind: "Text", x: 26 + boxWidth, y: y + boxHeight / 2 - 16, w: middle - 32 - boxWidth, h: 0,
                                    role: ok ? "muted" : "accent", text: lag, size: 10))
            var tip = "\(c.source): IO thread \(c.io), SQL thread \(c.sql), \(lag)"
            if !c.ioError.isEmpty { tip += " · " + c.ioError }
            if !c.sqlError.isEmpty { tip += " · " + c.sqlError }
            box(20, y, ok ? "teal" : "accent", c.source.isEmpty ? "Source" : c.source, (c.name.isEmpty ? "" : c.name + " · ") + "IO \(c.io), SQL \(c.sql)", tip)
        }
        let readOnly = reading.get("read_only") == "1" || reading.get("read_only") == "ON"
        box(middle, selfY, "series:1", "This server" + (reading.get("server_id").isEmpty ? "" : " · id \(reading.get("server_id"))"),
            readOnly ? "read only" : "accepts writes", role(reading))
        if let replicas = reading.replicas {
            for i in 0..<replicaCount {
                let y = top + Double(i) * (boxHeight + gap) + (rows - Double(replicaCount)) * (boxHeight + gap) / 2
                let host = field(replicas, i, "Host")
                marks.append(FigureMark(kind: "Line", x: middle + boxWidth, y: selfY + boxHeight / 2, w: width - 20 - boxWidth - middle - boxWidth, h: y - selfY, role: "strong"))
                box(width - 20 - boxWidth, y, "series:0", "Replica · id " + field(replicas, i, "Server_Id", "Server_id"),
                    host.isEmpty ? "host not reported" : host, "A replica reading this server's binary log")
            }
        }
        return Figure(width: width, height: height, marks: marks)
    }

    static func replicationReport(_ reading: ReplicationReading) -> InsightReport {
        var position = ""
        if reading.mariaDb {
            let parts = [("binlog", "gtid_binlog_pos"), ("current", "gtid_current_pos"), ("replica", "gtid_slave_pos")]
            position = parts.filter { !reading.get($0.1).isEmpty }.map { "\($0.0) \(reading.get($0.1))" }.joined(separator: " · ")
        } else {
            position = reading.get("gtid_executed").replacingOccurrences(of: "\n", with: "")
        }
        let lags = (reading.channels ?? []).compactMap { Double($0.lag) }
        let readOnly = reading.get("read_only"), logBin = reading.get("log_bin")
        var binaryLog = logBin.isEmpty ? "" : "Off"
        if logBin == "1" || logBin == "ON" { binaryLog = "On" + (reading.get("binlog_format").isEmpty ? "" : " (\(reading.get("binlog_format")))") }
        let facts = ServerFacts.kept([
            ("Role", role(reading)), ("Server", reading.version), ("Server id", reading.get("server_id")),
            ("Read only", readOnly == "1" || readOnly == "ON" ? "Yes" : readOnly.isEmpty ? "" : "No"), ("Binary log", binaryLog),
            ("GTID mode", reading.mariaDb ? "" : reading.get("gtid_mode")), ("GTID position", position),
            ("Replication channels", reading.channels.map { n($0.count) } ?? ""),
            ("Largest lag", lags.max().map { "\(n(Int64($0.rounded()))) s" } ?? ""),
            ("Connected replicas", reading.replicas.map { n($0.rows.count) } ?? "")])
        var table = Figures.table(["Channel", "Source", "IO thread", "SQL thread", "Seconds behind", "GTID", "SQL thread state", "Last IO error", "Last SQL error"])
        for c in reading.channels ?? [] {
            addRow(&table, [c.name.isEmpty ? "(default)" : c.name, c.source, c.io, c.sql, c.lag.isEmpty ? "Unknown (SQL thread not running)" : c.lag,
                            c.gtid, c.state, c.ioError, c.sqlError])
        }
        var wsrep = Figures.table(["Status", "Value"])
        for (name, value) in reading.wsrep.sorted(by: { $0.key < $1.key }) { addRow(&wsrep, [name, value]) }
        let monitor = reading.mariaDb ? "SLAVE MONITOR (also called REPLICA MONITOR)" : "REPLICATION CLIENT"
        let channelNote = !reading.channelNote.isEmpty ? reading.channelNote : reading.channels?.isEmpty == true
            ? "This server is not a replica: it has no replication channels."
            : "Each source this server replicates from, from \(reading.mariaDb ? "SHOW ALL SLAVES STATUS" : "SHOW REPLICA STATUS")."
        let replicaNote = !reading.replicaNote.isEmpty ? reading.replicaNote : reading.replicas?.rows.isEmpty == true
            ? "No replica is connected to this server."
            : "Replicas connected to this server, from \(reading.mariaDb ? "SHOW SLAVE HOSTS" : "SHOW REPLICAS")."
        var sections = [
            InsightSection(title: "Channels", note: channelNote, table: table),
            InsightSection(title: "Replicas", note: replicaNote, table: reading.replicas ?? Figures.table(["Server id", "Host", "Port"])),
            InsightSection(title: "Binary log", note: !reading.binaryLogNote.isEmpty ? reading.binaryLogNote
                : "The binary log file and position this server is writing, which replicas read.", table: reading.binaryLog ?? Figures.table(["File", "Position"]))
        ]
        if reading.galera { sections.append(InsightSection(title: "Galera", note: "The node's wsrep status from SHOW GLOBAL STATUS LIKE 'wsrep_%'.", table: wsrep)) }
        let caption = reading.channels == nil && reading.replicas == nil
            ? "Reading replication needs the \(monitor) privilege" + (reading.mariaDb ? ", and BINLOG MONITOR for the binary log." : ".")
            : "Sources this server replicates from on the left, this server in the middle, its replicas on the right. Copper marks a stopped channel or one with an error."
        return InsightReport(facts: facts, figure: topology(reading), caption: caption, sections: sections)
    }

    // MARK: - Schema objects

    struct Parameter: Sendable { var routine: String; var position: Int; var mode: String; var name: String; var type: String }

    struct ObjectReading: Sendable {
        var version = ""
        var mariaDb = false
        var routines: QueryResult?
        var parameters: [Parameter] = []
        var routineNote = ""
        var triggers: QueryResult?
        var triggerNote = ""
        var events: QueryResult?
        var eventNote = ""
        var scheduler = ""
        var sequences: QueryResult?
        var sequenceNote = ""
        var invisible: QueryResult?
        var invisibleNote = ""
        var generated: QueryResult?
        var generatedNote = ""
        var json: QueryResult?
        var jsonNote = ""
    }

    static let routineQuery = "SELECT ROUTINE_NAME, ROUTINE_TYPE, COALESCE(DTD_IDENTIFIER, ''), COALESCE(ROUTINE_DEFINITION, ''), IS_DETERMINISTIC, SQL_DATA_ACCESS, " +
        "SECURITY_TYPE, DEFINER, CAST(CREATED AS CHAR), CAST(LAST_ALTERED AS CHAR), COALESCE(ROUTINE_COMMENT, '') " +
        "FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = DATABASE() ORDER BY ROUTINE_TYPE, ROUTINE_NAME LIMIT 1000"
    static let parameterQuery = "SELECT SPECIFIC_NAME, ORDINAL_POSITION, COALESCE(PARAMETER_MODE, ''), COALESCE(PARAMETER_NAME, ''), COALESCE(DTD_IDENTIFIER, '') " +
        "FROM information_schema.PARAMETERS WHERE SPECIFIC_SCHEMA = DATABASE() AND ORDINAL_POSITION > 0 ORDER BY SPECIFIC_NAME, ORDINAL_POSITION LIMIT 5000"
    static let triggerQuery = "SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER, ACTION_STATEMENT, DEFINER, CAST(CREATED AS CHAR) " +
        "FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE() ORDER BY EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER LIMIT 1000"
    static let eventQuery = "SELECT EVENT_NAME, EVENT_TYPE, COALESCE(CAST(EXECUTE_AT AS CHAR), ''), COALESCE(INTERVAL_VALUE, ''), COALESCE(INTERVAL_FIELD, ''), " +
        "COALESCE(CAST(STARTS AS CHAR), ''), COALESCE(CAST(ENDS AS CHAR), ''), STATUS, ON_COMPLETION, COALESCE(CAST(LAST_EXECUTED AS CHAR), ''), " +
        "EVENT_DEFINITION, DEFINER, TIME_ZONE FROM information_schema.EVENTS WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME LIMIT 1000"
    static let mySqlInvisibleQuery = "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(COALESCE(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`'), CONCAT('(', EXPRESSION, ')')) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, " +
        "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND IS_VISIBLE = 'NO' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000"
    static let mariaDbInvisibleQuery = "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`', IF(SUB_PART IS NULL, '', CONCAT('(', SUB_PART, ')'))) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, " +
        "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND IGNORED = 'YES' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000"
    static let generatedQuery = "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IF(EXTRA LIKE '%STORED%', 'Stored', 'Virtual') AS `Kind`, " +
        "GENERATION_EXPRESSION AS `Expression` FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND COALESCE(GENERATION_EXPRESSION, '') <> '' " +
        "ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000"
    static let mySqlJsonQuery = "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IS_NULLABLE AS `Nullable`, 'Native JSON type' AS `Definition` " +
        "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND DATA_TYPE = 'json' ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000"
    /// MariaDB's JSON is LONGTEXT with a json_valid check, so JSON columns are found by their check.
    static let mariaDbJsonQuery = "SELECT c.TABLE_NAME AS `Table`, c.COLUMN_NAME AS `Column`, c.COLUMN_TYPE AS `Type`, c.IS_NULLABLE AS `Nullable`, CONCAT('CHECK (', k.CHECK_CLAUSE, ')') AS `Definition` " +
        "FROM information_schema.CHECK_CONSTRAINTS k JOIN information_schema.COLUMNS c ON c.TABLE_SCHEMA = k.CONSTRAINT_SCHEMA AND c.TABLE_NAME = k.TABLE_NAME " +
        "AND k.CHECK_CLAUSE = CONCAT('json_valid(`', REPLACE(c.COLUMN_NAME, '`', '``'), '`)') WHERE k.CONSTRAINT_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000"
    static let sequenceListQuery = "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'SEQUENCE' ORDER BY TABLE_NAME LIMIT 200"

    /// A routine's signature from its parameters: PROCEDURE p(IN a int, OUT b int) or FUNCTION f(a int) RETURNS int.
    static func signature(_ name: String, type: String, returns: String, parameters: [Parameter]) -> String {
        let list = parameters.sorted { $0.position < $1.position }.map { p in
            (type == "PROCEDURE" && !p.mode.isEmpty ? p.mode + " " : "") + ident(p.name) + " " + p.type
        }.joined(separator: ", ")
        return "\(type) \(ident(name))(\(list))" + (type == "FUNCTION" && !returns.isEmpty ? " RETURNS " + returns : "")
    }

    /// An event's schedule in CREATE EVENT's words: EVERY 1 DAY STARTS '…' or AT '…'.
    static func schedule(type: String, at: String, value: String, field: String, starts: String, ends: String) -> String {
        if type == "ONE TIME" { return "AT '\(at)'" }
        let digits = !value.isEmpty && value.allSatisfy(\.isNumber)
        return "EVERY \(digits ? value : "'\(value)'") \(field)" + (starts.isEmpty ? "" : " STARTS '\(starts)'") + (ends.isEmpty ? "" : " ENDS '\(ends)'")
    }

    static func objectReport(_ reading: ObjectReading) -> InsightReport {
        var kinds: [(name: String, table: QueryResult?, note: String)] = [
            ("Routines", reading.routines, reading.routineNote), ("Triggers", reading.triggers, reading.triggerNote), ("Events", reading.events, reading.eventNote)]
        if reading.mariaDb { kinds.append(("Sequences", reading.sequences, reading.sequenceNote)) }
        kinds.append(("Invisible indexes", reading.invisible, reading.invisibleNote))
        kinds.append(("Generated columns", reading.generated, reading.generatedNote))
        kinds.append(("JSON columns", reading.json, reading.jsonNote))
        var facts = [ServerFact(name: "Server", value: reading.version)]
        for k in kinds { facts.append(ServerFact(name: k.name, value: k.table.map { n($0.rows.count) } ?? "Not readable")) }
        if !reading.scheduler.isEmpty { facts.append(ServerFact(name: "Event scheduler", value: reading.scheduler)) }
        let most = Swift.max(1, kinds.map { $0.table?.rows.count ?? 0 }.max() ?? 1)
        let rows = kinds.enumerated().map { i, k -> Figures.BarRow in
            let count = k.table?.rows.count ?? 0
            return Figures.BarRow(label: k.name, segments: [Figures.Segment(share: Double(count) / Double(most), role: Figures.series(i % 8), tip: "\(k.name): \(n(count))")],
                                  right: k.table == nil ? "not readable" : n(count), key: k.name)
        }
        let invisibleWord = reading.mariaDb ? "IGNORED" : "INVISIBLE"
        let usable = reading.mariaDb ? "NOT IGNORED" : "VISIBLE"
        let routineAccess = reading.mariaDb ? "SHOW CREATE ROUTINE (MariaDB 11.3+) or SELECT on mysql.proc." : "SHOW_ROUTINE (MySQL 8.0.20+) or global SELECT."
        let schedulerOff = reading.scheduler == "OFF" || reading.scheduler == "DISABLED"
        let notes: [String: String] = [
            "Routines": "Stored procedures and functions with their parameters and bodies, from information_schema.ROUTINES and PARAMETERS. A body is empty unless this account defined the routine or has " + routineAccess,
            "Triggers": "Triggers on this database's tables, from information_schema.TRIGGERS. The TRIGGER privilege on a table is needed to see its triggers.",
            "Events": "Scheduled events with their schedule and status, from information_schema.EVENTS (the EVENT privilege is needed to list them)." +
                (schedulerOff ? " The event scheduler is off, so no event runs until event_scheduler is ON." : ""),
            "Sequences": "Sequences with their settings (SHOW CREATE SEQUENCE) and the next value not yet cached.",
            "Invisible indexes": "Indexes the optimizer ignores (\(invisibleWord)). They are still maintained on every write; make one usable with ALTER TABLE … ALTER INDEX … \(usable), or drop it.",
            "Generated columns": "Columns computed from an expression: virtual ones when read, stored ones when the row is written.",
            "JSON columns": reading.mariaDb ? "MariaDB stores JSON as LONGTEXT with a json_valid check; these are the columns that have one." : "Columns of the native JSON type."]
        let sections = kinds.map { k -> InsightSection in
            let note = notes[k.name] ?? ""
            let count = k.table?.rows.count ?? 0
            let text = !k.note.isEmpty ? k.note : count == 0 ? "This database has no \(k.name.lowercased()). " + note : note
            return InsightSection(title: k.name, note: text, table: k.table ?? Figures.table([k.name]))
        }
        return InsightReport(facts: facts, figure: Figures.bars(rows, width: 860, labelWidth: 170, rightWidth: 120),
                             caption: "The objects in this database besides tables and views, by kind. Each list shows its definition.", sections: sections)
    }

    // MARK: - Activity

    struct Connection: Sendable, Equatable {
        var id: Int64
        var user, host, database, command: String
        var seconds: Int64
        var state, statement, kind: String
    }

    struct ActivityReading: Sendable {
        var version = ""
        /// performance_schema.threads or information_schema.PROCESSLIST.
        var source = ""
        var note = ""
        var connections: [Connection] = []
        var hideSleeping = true
        var selfId: Int64 = 0
    }

    static let threadQuery = "SELECT PROCESSLIST_ID, COALESCE(PROCESSLIST_USER, ''), COALESCE(PROCESSLIST_HOST, ''), COALESCE(PROCESSLIST_DB, ''), COALESCE(PROCESSLIST_COMMAND, ''), " +
        "COALESCE(PROCESSLIST_TIME, 0), COALESCE(PROCESSLIST_STATE, ''), COALESCE(LEFT(PROCESSLIST_INFO, 2000), ''), COALESCE(CONNECTION_TYPE, '') " +
        "FROM performance_schema.threads WHERE TYPE = 'FOREGROUND' AND PROCESSLIST_ID IS NOT NULL ORDER BY PROCESSLIST_TIME DESC, PROCESSLIST_ID LIMIT 1000"
    static let processListQuery = "SELECT ID, COALESCE(USER, ''), COALESCE(HOST, ''), COALESCE(DB, ''), COALESCE(COMMAND, ''), COALESCE(TIME, 0), COALESCE(STATE, ''), " +
        "COALESCE(LEFT(INFO, 2000), ''), '' FROM information_schema.PROCESSLIST ORDER BY TIME DESC, ID LIMIT 1000"

    static func sleeping(_ c: Connection) -> Bool { c.command == "Sleep" }
    /// Server threads that show in the list but run no client's statements.
    static func background(_ c: Connection) -> Bool {
        let daemon = ["Daemon", "Binlog Dump", "Binlog Dump GTID", "Connect"].contains(c.command)
        return (daemon && c.statement.isEmpty) || c.user == "event_scheduler" || c.user == "system user"
    }

    /// The Server view's activity: connections running a statement (not sleeping, not server threads), longest first.
    static func runningTable(_ connections: [Connection]) -> QueryResult {
        let running = connections.filter { !sleeping($0) && !background($0) }
            .sorted { $0.seconds != $1.seconds ? $0.seconds > $1.seconds : $0.id < $1.id }
        var table = Figures.table(["Connection", "User", "Host", "Database", "Command", "Seconds", "State", "Statement"])
        for c in running.prefix(100) {
            addRow(&table, [String(c.id), c.user, c.host, c.database, c.command, String(c.seconds), c.state, String(c.statement.prefix(300))])
        }
        return table
    }

    static func activityReport(_ reading: ActivityReading) -> InsightReport {
        let shown = reading.connections.filter { !(reading.hideSleeping && sleeping($0)) }
        let running = reading.connections.filter { !sleeping($0) && !background($0) }
        let longest = running.filter { $0.id != reading.selfId }.max { $0.seconds < $1.seconds }
        let longestText = longest.map { "\(ServerFacts.uptime(Double($0.seconds))) · connection \($0.id) (\($0.user))" } ?? "Nothing but this view"
        let facts = ServerFacts.kept([
            ("Connections", n(reading.connections.count)), ("Running a statement", n(running.count)),
            ("Sleeping", n(reading.connections.filter(sleeping).count)),
            ("Server threads", n(reading.connections.filter { background($0) && !sleeping($0) }.count)),
            ("Longest running", longestText), ("Read from", reading.source)])
        // Server threads (the event scheduler and the like) run for as long as the server has; they'd hide everything else.
        var top = shown.filter { $0.id != reading.selfId && !background($0) }
        top.sort { $0.seconds > $1.seconds }
        top = Array(top.prefix(12))
        let most = Swift.max(1, top.map(\.seconds).max() ?? 1)
        let bars = top.map { c -> Figures.BarRow in
            let time = ServerFacts.uptime(Double(c.seconds))
            let role = sleeping(c) ? "muted" : c.seconds >= 60 ? "accent" : Figures.series(0)
            var tip = "\(c.command) for \(time)"
            if !c.state.isEmpty { tip += " · \(c.state)" }
            if !c.statement.isEmpty { tip += " · " + shortText(c.statement, 160) }
            return Figures.BarRow(label: "\(c.id) · \(c.user)", segments: [Figures.Segment(share: Double(Swift.max(c.seconds, 0)) / Double(most), role: role, tip: tip)],
                                  right: "\(time) · \(c.state.isEmpty ? c.command : c.state)", key: String(c.id))
        }
        var table = Figures.table(["Connection", "User", "Host", "Database", "Command", "Time", "State", "Statement", "Connection type"])
        for c in shown {
            addRow(&table, [String(c.id), c.user, c.host, c.database, c.command, ServerFacts.uptime(Double(c.seconds)), c.state, c.statement, c.kind])
        }
        var groups: [String: [Connection]] = [:]
        for c in reading.connections { groups[c.user.isEmpty ? "(server)" : c.user, default: []].append(c) }
        var users = Figures.table(["User", "Connections", "Running", "Sleeping", "Longest"])
        for (user, list) in groups.sorted(by: { $0.value.count != $1.value.count ? $0.value.count > $1.value.count : $0.key < $1.key }) {
            let busy = list.filter { !sleeping($0) && !background($0) }.count
            addRow(&users, [user, n(list.count), n(busy), n(list.filter(sleeping).count), ServerFacts.uptime(Double(list.map(\.seconds).max() ?? 0))])
        }
        let caption = top.isEmpty ? (reading.hideSleeping ? "Nothing else is running; sleeping connections are hidden." : "No other connection is open.")
            : "The connections in their current command longest, besides this one and the server's own threads. Green is running a statement, copper has run for a minute or more and grey is sleeping (idle)."
        let note = [reading.note, reading.hideSleeping ? "Sleeping (idle) connections are hidden." : ""].filter { !$0.isEmpty }.joined(separator: " ")
        return InsightReport(facts: facts, figure: top.isEmpty ? nil : Figures.bars(bars, width: 860, labelWidth: 170, rightWidth: 220), caption: caption, sections: [
            InsightSection(title: "Connections", note: note, table: table),
            InsightSection(title: "By user", note: "Connections grouped by account.", table: users)
        ])
    }
}
