import Foundation

/// A table's options and the keyspace's other schema objects (README, Cassandra schema): compaction, compression,
/// caching, TTL, tombstone and retry settings from system_schema.tables (and system_schema.scylla_tables on ScyllaDB),
/// each with a plain explanation; user-defined types, materialized views, functions and aggregates; and the server's own
/// DESCRIBE output where it has one (Cassandra 4.0+, ScyllaDB).
enum CqlSchema {
    /// What each table option does, in a line.
    static let explanations: [String: String] = [
        "compaction": "How SSTables are merged: SizeTiered suits heavy writes, Leveled suits reads, TimeWindow suits time series with TTLs, Unified (Cassandra 5.0) adapts between them.",
        "compression": "How SSTable data is compressed on disk and in what chunk size; smaller chunks read less to fetch one row, larger ones compress better.",
        "caching": "What this table keeps in the key cache (ALL or NONE) and how many rows per partition go in the row cache.",
        "bloom_filter_fp_chance": "Chance that an SSTable's bloom filter wrongly says it may hold a partition. Lower costs memory but saves disk reads.",
        "gc_grace_seconds": "How long tombstones are kept before compaction may drop them. Repair must reach every replica within this time, or deleted data can come back.",
        "default_time_to_live": "Seconds until newly written cells expire when a write sets no TTL; 0 means they don't expire.",
        "speculative_retry": "When a read asks one more replica because the first is slow: at a latency percentile (99p), after a fixed time, ALWAYS or NONE.",
        "additional_write_policy": "When a write is also sent to another replica because one is slow (Cassandra 4.0+), like speculative_retry for writes.",
        "memtable_flush_period_in_ms": "Flush the memtable to an SSTable at least this often; 0 flushes only when memory or the commit log need it.",
        "memtable": "Which memtable configuration from cassandra.yaml this table uses (Cassandra 5.0).",
        "read_repair": "BLOCKING repairs replicas that disagree before answering a read at QUORUM or above; NONE leaves it to repair (Cassandra 4.0+).",
        "read_repair_chance": "Old chance-based read repair across data centers; removed in Cassandra 4.0.",
        "dclocal_read_repair_chance": "Old chance-based read repair within the data center; removed in Cassandra 4.0.",
        "crc_check_chance": "Chance that a read verifies the checksum of the compressed chunk it reads.",
        "min_index_interval": "The densest the partition index summary gets: one entry per this many partitions.",
        "max_index_interval": "The sparsest the partition index summary may get when memory is short.",
        "comment": "A free-text description of the table.",
        "cdc": "Whether change data capture keeps a log of changes to this table.",
        "extensions": "Server extensions to the table's schema; ScyllaDB keeps tombstone_gc here.",
        "flags": "How the table is stored: compound (has clustering columns or several columns), counter, dense, super.",
        "id": "The table's ID, which also names its data directory.",
        "incremental_backups": "Whether each flushed SSTable is also hard-linked into the backups directory (Cassandra 5.0).",
        "allow_auto_snapshot": "Whether a snapshot is taken automatically before the table is dropped or truncated (Cassandra 5.0).",
        "partitioner": "A per-table partitioner, when it differs from the cluster's (ScyllaDB).",
        "version": "The version of this table's schema (ScyllaDB).",
        "committed_by_group0": "Whether the schema change went through ScyllaDB's Raft group 0 (ScyllaDB).",
        "tombstone_gc": "When ScyllaDB may drop tombstones: after gc_grace_seconds (timeout), after repair, immediately, or never (ScyllaDB)."
    ]

    private static let order = ["compaction", "compression", "caching", "bloom_filter_fp_chance", "gc_grace_seconds", "default_time_to_live",
                                "speculative_retry", "additional_write_policy", "memtable_flush_period_in_ms", "memtable", "read_repair", "crc_check_chance",
                                "min_index_interval", "max_index_interval", "comment", "cdc"]

    struct Option: Sendable { var name: String, value: String, source: String }

    struct Options: Sendable {
        var engine = "", keyspace = "", table = ""
        var values: [Option] = []
        var replication = "", durableWrites = "", tablets = ""
    }

    /// The entries of a map as the workspace prints it: {class: …, max_threshold: 32}.
    static func entries(_ map: String) -> [(String, String)] {
        let inner = map.trimmingCharacters(in: CharacterSet(charactersIn: "{}"))
        return inner.components(separatedBy: ", ").compactMap { part in
            guard let colon = part.range(of: ": "), colon.lowerBound > part.startIndex else { return nil }
            return (String(part[..<colon.lowerBound]), String(part[colon.upperBound...]))
        }
    }

    static func entry(_ map: String, _ key: String) -> String { entries(map).first { $0.0 == key }?.1 ?? "" }

    /// A Java class name without its package: TimeWindowCompactionStrategy.
    static func shortClass(_ name: String) -> String { name.split(separator: ".").last.map(String.init) ?? name }

    static func optionsReport(_ options: Options) -> InsightReport {
        func value(_ name: String) -> String { options.values.first { $0.name == name }?.value ?? "" }
        let compression = value("compression")
        var compressor = shortClass(entry(compression, "class"))
        if compressor.isEmpty { compressor = shortClass(entry(compression, "sstable_compression")) }
        let chunk = entry(compression, "chunk_length_in_kb")
        var compressionFact = ""
        if !compression.isEmpty { compressionFact = compressor.isEmpty ? "Off" : compressor + (chunk.isEmpty ? "" : ", \(chunk) KB chunks") }
        let caching = value("caching")
        let cachingFact = caching.isEmpty ? "" : "keys \(entry(caching, "keys")), rows per partition \(entry(caching, "rows_per_partition"))"
        let ttl = Double(value("default_time_to_live")) ?? 0
        let ttlFact = ttl > 0 ? ServerFacts.uptime(ttl) : (value("default_time_to_live").isEmpty ? "" : "None")
        let facts = ServerFacts.kept([
            ("Table", "\(options.keyspace).\(options.table)"), ("Compaction", shortClass(entry(value("compaction"), "class"))),
            ("Compression", compressionFact), ("Caching", cachingFact), ("Default TTL", ttlFact),
            ("Tombstones kept for", ServerFacts.uptime(Double(value("gc_grace_seconds")))), ("Speculative retry", value("speculative_retry")),
            ("Replication", options.replication), ("Durable writes", options.durableWrites), ("Tablets", options.tablets)
        ])
        func rank(_ name: String) -> Int { order.firstIndex(of: name) ?? 1000 }
        let sorted = options.values.filter { $0.name != "keyspace_name" && $0.name != "table_name" }.sorted { a, b in
            if rank(a.name) != rank(b.name) { return rank(a.name) < rank(b.name) }
            if a.source != b.source { return a.source < b.source }
            return a.name < b.name
        }
        let table = SearchHits.table(["Option", "Value", "What it does"], sorted.map { o in
            [o.source.isEmpty ? o.name : "\(o.name) (\(o.source))", o.value, explanations[o.name] ?? ""]
        })
        var parts: [[String]] = []
        for name in ["compaction", "compression", "caching"] {
            for (key, setting) in entries(value(name)) { parts.append(["\(name).\(key)", setting]) }
        }
        let caption = options.engine == "ScyllaDB"
            ? "Options from system_schema.tables, with ScyllaDB's own from system_schema.scylla_tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them."
            : "Options from system_schema.tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them."
        return InsightReport(facts: facts, figure: nil, caption: caption, sections: [
            InsightSection(title: "Options", note: "Every option the server stores for this table, the important ones first.", table: table),
            InsightSection(title: "Compaction and compression", note: "The sub-options of the compaction, compression and caching maps.", table: SearchHits.table(["Setting", "Value"], parts))
        ])
    }

    // MARK: Types, views and functions

    struct UserType: Sendable, Equatable { var name: String, fields: String }
    struct View: Sendable { var name: String, base: String, whereClause: String, allColumns: Bool }
    struct Function: Sendable { var name: String, arguments: String, returns: String, language: String, calledOnNull: Bool, body: String }
    struct Aggregate: Sendable { var name: String, arguments: String, stateFunction: String, stateType: String, finalFunction: String, initialState: String, returns: String }
    struct Statement: Sendable { var kind: String, name: String, text: String }

    struct Objects: Sendable {
        var engine = "", keyspace = ""
        var types: [UserType] = []
        var views: [View] = []
        var functions: [Function] = []
        var aggregates: [Aggregate] = []
        var describe: [Statement] = []
        var describeNote = ""
    }

    static let scyllaFunctions = "ScyllaDB 6 keeps user-defined functions and aggregates behind the experimental udf feature (Lua or WebAssembly) and enable_user_defined_functions."
    static let cassandraFunctions = "Cassandra creates user-defined functions only when user_defined_functions_enabled is true in cassandra.yaml."
    static let noDescribe = "This server has no server-side DESCRIBE; it needs Cassandra 4.0 or later, or ScyllaDB 5.4 or later."

    /// The items of a list as the workspace prints it, [a, map<text, int>], split only at top-level commas.
    static func items(_ list: String) -> [String] {
        var inner = Substring(list)
        if inner.hasPrefix("[") { inner = inner.dropFirst() }
        if inner.hasSuffix("]") { inner = inner.dropLast() }
        var result: [String] = []
        var current = ""
        var depth = 0
        var skip = false
        let characters = Array(inner)
        for (i, c) in characters.enumerated() {
            if skip { skip = false; continue }
            if c == "<" || c == "(" { depth += 1 }
            if c == ">" || c == ")" { depth -= 1 }
            if depth == 0, c == ",", i + 1 < characters.count, characters[i + 1] == " " {
                result.append(current)
                current = ""
                skip = true
                continue
            }
            current.append(c)
        }
        if !current.isEmpty { result.append(current) }
        return result
    }

    /// "street text, city text" from parallel lists of names and types.
    static func pairs(_ names: [String], _ types: [String]) -> String {
        (0..<max(names.count, types.count)).map { i -> String in
            if i < names.count && i < types.count { return names[i] + " " + types[i] }
            return i < names.count ? names[i] : types[i]
        }.joined(separator: ", ")
    }

    static func objectsReport(_ objects: Objects) -> InsightReport {
        let count = CqlCluster.count
        let facts = ServerFacts.kept([
            ("Keyspace", objects.keyspace), ("User-defined types", count(objects.types.count)), ("Materialized views", count(objects.views.count)),
            ("Functions", count(objects.functions.count)), ("Aggregates", count(objects.aggregates.count)),
            ("DESCRIBE", objects.describe.isEmpty ? "" : "\(count(objects.describe.count)) statements")
        ])
        let types = SearchHits.table(["Type", "Fields"], objects.types.map { [$0.name, $0.fields] })
        let views = SearchHits.table(["View", "Base table", "Where", "Columns"], objects.views.map { [$0.name, $0.base, $0.whereClause, $0.allColumns ? "All" : "Selected"] })
        let functions = SearchHits.table(["Function", "Returns", "Language", "On null input", "Body"], objects.functions.map { f in
            ["\(f.name)(\(f.arguments))", f.returns, f.language, f.calledOnNull ? "Called" : "Returns null", f.body]
        })
        let aggregates = SearchHits.table(["Aggregate", "State function", "State type", "Final function", "Initial state", "Returns"], objects.aggregates.map { a in
            ["\(a.name)(\(a.arguments))", a.stateFunction, a.stateType, a.finalFunction, a.initialState, a.returns]
        })
        let describe = SearchHits.table(["Kind", "Name", "Statement"], objects.describe.map { [$0.kind, $0.name, $0.text] })
        let functionNote = objects.engine == "ScyllaDB" ? scyllaFunctions : cassandraFunctions
        var caption = "\(objects.keyspace): \(count(objects.types.count)) types, \(count(objects.views.count)) materialized views, "
        caption += "\(count(objects.functions.count)) functions and \(count(objects.aggregates.count)) aggregates, from system_schema."
        if !objects.views.isEmpty { caption += " A materialized view is kept up to date by the server from its base table; reads from it need no ALLOW FILTERING." }
        let typesNote = objects.types.isEmpty ? "This keyspace has no user-defined types." : "From system_schema.types. Columns of these types need frozen<…> to be used in keys or collections."
        let viewsNote = objects.views.isEmpty ? "This keyspace has no materialized views. Cassandra creates them only when materialized_views_enabled is true."
            : "From system_schema.views: each view's base table and the rows it selects."
        let functionsNote = objects.functions.isEmpty ? "This keyspace has no user-defined functions. " + functionNote : "From system_schema.functions."
        let aggregatesNote = objects.aggregates.isEmpty ? "This keyspace has no user-defined aggregates. " + functionNote
            : "From system_schema.aggregates: the state function runs once per row, the final function once at the end."
        let describeNote = objects.describeNote.isEmpty ? "The server's own DESCRIBE KEYSPACE output: the CQL that recreates each object." : objects.describeNote
        return InsightReport(facts: facts, figure: nil, caption: caption, sections: [
            InsightSection(title: "Types", note: typesNote, table: types),
            InsightSection(title: "Views", note: viewsNote, table: views),
            InsightSection(title: "Functions", note: functionsNote, table: functions),
            InsightSection(title: "Aggregates", note: aggregatesNote, table: aggregates),
            InsightSection(title: "DESCRIBE", note: describeNote, table: describe)
        ])
    }
}
