import Foundation

/// The cluster card (README, Cassandra cluster): every node from system.local and system.peers_v2 (or system.peers)
/// with its data center, rack, release, token count, host ID and schema version, a warning when nodes disagree about
/// the schema, and on ScyllaDB 6.0+ how each table's tablets are spread over the nodes (system.tablets). Hot spots
/// (ScyllaDB's large partition, row and cell records) and node health (Cassandra 4.0+ virtual tables, ScyllaDB's
/// runtime_info) read the servers' own instrumentation tables.
enum CqlCluster {
    struct Node: Sendable, Equatable {
        var address: String, dataCenter: String, rack: String, version: String
        var tokens: Int
        var hostId: String, schemaVersion: String
        var local: Bool
    }

    /// One table's tablets and how many tablet replicas each node (by host ID) holds.
    struct TabletTable: Sendable { var keyspace: String, table: String, tablets: Int, replicas: [String: Int] }

    struct Reading: Sendable {
        var engine = "", keyspace = ""
        var nodes: [Node] = []
        var tablets: [TabletTable] = []
        /// Why there are no tablets to show: Cassandra, no grant, or no keyspace uses them.
        var tabletNote = ""
    }

    static let cassandraTablets = "Tablets are a ScyllaDB 6.0+ feature. Cassandra places data by token ranges: each node owns the ranges after its tokens."
    static let noTablets = "No keyspace on this cluster uses tablets. ScyllaDB 6.0+ gives tablets to new NetworkTopologyStrategy keyspaces when enable_tablets is on."

    static func shortId(_ id: String) -> String { id.count > 8 ? String(id.prefix(8)) : id }

    static func count(_ value: Int) -> String { SearchHits.grouped(value) }

    /// The note for a table this account couldn't read, naming the grant.
    static func denied(_ table: String) -> String {
        "This account may not read \(table). A superuser can allow it with GRANT SELECT ON \(table) TO <role>."
    }

    static func missing(_ table: String, engine: String) -> String {
        engine == "ScyllaDB" ? "ScyllaDB has no \(table)." : "This server has no \(table); it needs Cassandra 4.0 or later."
    }

    /// The schema version most nodes report, and the nodes that report another one.
    static func schema(_ nodes: [Node]) -> (common: String, disagreeing: [Node]) {
        var counts: [String: Int] = [:]
        for node in nodes { counts[node.schemaVersion, default: 0] += 1 }
        var common = ""
        var best = -1
        for version in counts.keys.sorted() where counts[version]! > best {
            best = counts[version]!
            common = version
        }
        return (common, nodes.filter { $0.schemaVersion != common })
    }

    static func report(_ reading: Reading) -> InsightReport {
        let nodes = reading.nodes.sorted { a, b in
            if a.dataCenter != b.dataCenter { return a.dataCenter < b.dataCenter }
            if a.rack != b.rack { return a.rack < b.rack }
            return a.address < b.address
        }
        let (common, disagreeing) = schema(nodes)
        var centers: [String] = [], versions: [String] = [], tokens: [String] = [], schemas: [String] = []
        for node in nodes {
            if !centers.contains(node.dataCenter) { centers.append(node.dataCenter) }
            if !versions.contains(node.version) { versions.append(node.version) }
            if !tokens.contains(String(node.tokens)) { tokens.append(String(node.tokens)) }
            if !schemas.contains(node.schemaVersion) { schemas.append(node.schemaVersion) }
        }
        let perCenter = centers.map { dc in "\(dc) (\(nodes.filter { $0.dataCenter == dc }.count))" }
        let offAddresses = disagreeing.map(\.address)
        let tabletTotal = reading.tablets.reduce(0) { $0 + $1.tablets }
        var schemaFact = ""
        if !nodes.isEmpty {
            schemaFact = disagreeing.isEmpty ? "All nodes agree (\(shortId(common)))" : "\(schemas.count) versions: \(offAddresses.joined(separator: ", ")) disagree"
        }
        let tabletFact = reading.tablets.isEmpty ? "" : "\(count(tabletTotal)) in \(count(reading.tablets.count)) tables"
        let facts = ServerFacts.kept([
            ("Engine", reading.engine), ("Nodes", count(nodes.count)), ("Data centers", perCenter.joined(separator: ", ")),
            ("Releases", versions.joined(separator: ", ")), ("Schema", schemaFact), ("Tokens per node", tokens.joined(separator: ", ")), ("Tablets", tabletFact)
        ])

        // The card: one row of node cards per data center, then each table's tablets split by node.
        let width = 860.0, left = 130.0, cardWidth = 230.0, cardHeight = 60.0, gap = 10.0
        let perRow = Int((width - left + gap) / (cardWidth + gap))
        var marks: [FigureMark] = []
        var y = 0.0
        for (index, dc) in centers.enumerated() {
            let here = Array(nodes.filter { $0.dataCenter == dc }.prefix(60))
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 4, w: left - 10, h: 0, role: "ink", text: dc.isEmpty ? "(no data center)" : dc, size: 12.5, bold: true))
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 22, w: left - 10, h: 0, role: "muted", text: here.count == 1 ? "1 node" : "\(here.count) nodes", size: 11.5))
            for (i, node) in here.enumerated() {
                let x = left + Double(i % perRow) * (cardWidth + gap)
                let top = y + Double(i / perRow) * (cardHeight + gap)
                let off = node.schemaVersion != common
                let tip = cardTip(node, off: off)
                let role = off ? "accent" : Figures.series(index % 6)
                marks.append(FigureMark(kind: "Rect", x: x, y: top, w: cardWidth, h: cardHeight, role: role, tip: tip))
                let title = node.local ? node.address + "  · this node" : node.address
                marks.append(FigureMark(kind: "Text", x: x + 10, y: top + 6, w: cardWidth - 16, h: 0, role: "on", text: title, tip: tip, size: 12.5, bold: true))
                let line = "\(node.rack) · \(node.version) · \(node.tokens) tokens"
                marks.append(FigureMark(kind: "Text", x: x + 10, y: top + 24, w: cardWidth - 16, h: 0, role: "on", text: line, tip: tip, size: 11))
                let ids = "host \(shortId(node.hostId)) · schema \(shortId(node.schemaVersion))"
                marks.append(FigureMark(kind: "Text", x: x + 10, y: top + 40, w: cardWidth - 16, h: 0, role: "on", text: ids, tip: tip, size: 11))
            }
            let lines = max(1, (here.count + perRow - 1) / perRow)
            y += Double(lines) * (cardHeight + gap) + 8
        }
        var labels: [String: String] = [:]
        for node in nodes { labels[node.hostId] = node.address }
        let hosts = Set(reading.tablets.flatMap { $0.replicas.keys }).sorted()
        func host(_ id: String) -> String { labels[id] ?? shortId(id) }
        if !reading.tablets.isEmpty {
            marks.append(FigureMark(kind: "Text", x: 0, y: y + 6, w: width, h: 0, role: "ink", text: "Tablet replicas per node, by table", size: 12.5, bold: true))
            var rows: [Figures.BarRow] = []
            for table in reading.tablets.prefix(30) {
                let total = max(1, table.replicas.values.reduce(0, +))
                var segments: [Figures.Segment] = []
                for (h, id) in hosts.enumerated() {
                    guard let held = table.replicas[id] else { continue }
                    let tip = "\(host(id)): \(count(held)) of \(count(total)) tablet replicas"
                    segments.append(Figures.Segment(share: Double(held) / Double(total), role: Figures.series(h % 6), tip: tip))
                }
                let right = table.tablets == 1 ? "1 tablet" : "\(count(table.tablets)) tablets"
                rows.append(Figures.BarRow(label: "\(table.keyspace).\(table.table)", segments: segments, right: right))
            }
            let drawn = Figures.bars(rows, width: width, labelWidth: 240)
            let shift = y + 28
            marks += drawn.marks.map { mark in
                var moved = mark
                moved.y += shift
                return moved
            }
            y += 28 + drawn.height
        }
        let figure: Figure? = nodes.isEmpty ? nil : Figure(width: width, height: y + 4, marks: marks)

        let table = SearchHits.table(["Address", "Data center", "Rack", "Release", "Tokens", "Host ID", "Schema version", "Agrees"], nodes.map { node in
            [node.local ? node.address + " (this node)" : node.address, node.dataCenter, node.rack, node.version, String(node.tokens), node.hostId,
             node.schemaVersion, node.schemaVersion == common ? "Yes" : "No"]
        })
        let tablets = SearchHits.table(["Keyspace", "Table", "Tablets", "Replicas by node"], reading.tablets.map { t in
            let spread = t.replicas.map { (host($0.key), $0.value) }.sorted { $0.0 < $1.0 }
            return [t.keyspace, t.table, count(t.tablets), spread.map { "\($0.0): \(count($0.1))" }.joined(separator: ", ")]
        })
        var caption: String
        if disagreeing.isEmpty {
            caption = "Each card is a node, grouped by data center. All \(count(nodes.count)) \(nodes.count == 1 ? "node" : "nodes") report the same schema version."
        } else {
            let verb = disagreeing.count == 1 ? "reports" : "report"
            caption = "Warning: nodes disagree about the schema. \(offAddresses.joined(separator: ", ")) \(verb) a different schema version from the rest. " +
                "A few seconds of disagreement after a schema change is normal; if it lasts, those nodes are missing schema changes and queries can fail on them."
        }
        if !reading.tablets.isEmpty { caption += " Each tablet bar shows how a table's tablet replicas are spread over the nodes." }
        let tabletNote = reading.tablets.isEmpty ? reading.tabletNote
            : "From system.tablets: one row per tablet, with the nodes (and shards) holding its replicas. Tables in \(reading.keyspace) are listed with the rest of the cluster's."
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Nodes", note: "From system.local (this node) and system.peers_v2 or system.peers (the others), as this node sees them.", table: table),
            InsightSection(title: "Tablets", note: tabletNote, table: tablets)
        ])
    }

    private static func cardTip(_ node: Node, off: Bool) -> String {
        var tip = node.address
        if node.local { tip += " (the node this connection reads)" }
        tip += " · \(node.dataCenter) / \(node.rack) · release \(node.version) · \(node.tokens) tokens · host \(node.hostId) · schema \(node.schemaVersion)"
        if off { tip += " · disagrees with the other nodes" }
        return tip
    }

    // MARK: Hot spots

    struct Spot: Sendable {
        var kind: String, table: String
        var size: Int64
        var partition: String, clustering: String, column: String
        var rows: Int64
        var written: String
    }

    struct Spots: Sendable {
        var engine = "", keyspace = ""
        var items: [Spot] = []
        /// Records for other keyspaces on this node.
        var elsewhere = 0
        var note = ""
    }

    static let scyllaOnly = "system.large_partitions, large_rows and large_cells are ScyllaDB tables. Cassandra reports large partitions as warnings in its log during compaction (compaction_large_partition_warning_threshold), and nodetool tablehistograms shows partition sizes."

    static func hotSpots(_ spots: Spots) -> InsightReport {
        let bySize: (Spot, Spot) -> Bool = { $0.size > $1.size }
        let partitions = spots.items.filter { $0.kind == "partition" }.sorted(by: bySize)
        let rows = spots.items.filter { $0.kind == "row" }.sorted(by: bySize)
        let cells = spots.items.filter { $0.kind == "cell" }.sorted(by: bySize)
        let scylla = spots.engine == "ScyllaDB"
        var largest = ""
        if let top = partitions.first { largest = "\(Figures.bytes(Double(top.size))) in \(top.table) (\(top.partition))" }
        let facts = ServerFacts.kept([
            ("Keyspace", spots.keyspace),
            ("Large partitions", scylla ? count(partitions.count) : ""), ("Large rows", scylla ? count(rows.count) : ""),
            ("Large cells", scylla ? count(cells.count) : ""), ("Largest partition", largest),
            ("In other keyspaces", spots.elsewhere > 0 ? count(spots.elsewhere) : "")
        ])
        var byTable: [(table: String, size: Int64, count: Int)] = []
        for spot in spots.items {
            if let at = byTable.firstIndex(where: { $0.table == spot.table }) {
                byTable[at].size = max(byTable[at].size, spot.size)
                byTable[at].count += 1
            } else {
                byTable.append((spot.table, spot.size, 1))
            }
        }
        byTable = Array(byTable.sorted { $0.size > $1.size }.prefix(20))
        var figure: Figure?
        if let biggest = byTable.first {
            let top = max(1.0, Double(biggest.size))
            figure = Figures.bars(byTable.map { t in
                let size = Figures.bytes(Double(t.size))
                return Figures.BarRow(label: t.table, segments: [Figures.Segment(share: Double(t.size) / top, role: "accent", tip: "\(t.table): largest record \(size)")],
                                      right: "\(size) · \(count(t.count))")
            }, width: 860)
        }
        let caption: String
        if !scylla { caption = scyllaOnly }
        else if !spots.note.isEmpty { caption = spots.note }
        else if spots.items.isEmpty { caption = "Nothing in \(spots.keyspace) is over ScyllaDB's warning thresholds on this node." }
        else { caption = "Each bar is a table's largest recorded partition, row or cell. ScyllaDB records them when it writes an SSTable holding one over its warning thresholds; a record goes when its SSTable is compacted away." }
        let partitionTable = SearchHits.table(["Table", "Partition key", "Size", "Rows", "Written"], partitions.map { s in
            [s.table, s.partition, Figures.bytes(Double(s.size)), s.rows > 0 ? count(Int(s.rows)) : "", s.written]
        })
        let rowTable = SearchHits.table(["Table", "Partition key", "Clustering key", "Size", "Written"], rows.map { s in
            [s.table, s.partition, s.clustering, Figures.bytes(Double(s.size)), s.written]
        })
        let cellTable = SearchHits.table(["Table", "Partition key", "Clustering key", "Column", "Size", "Written"], cells.map { s in
            [s.table, s.partition, s.clustering, s.column, Figures.bytes(Double(s.size)), s.written]
        })
        func note(_ table: String, _ threshold: String) -> String {
            if !scylla { return scyllaOnly }
            if !spots.note.isEmpty { return spots.note }
            return "From system.\(table): records over \(threshold)."
        }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Partitions", note: note("large_partitions", "compaction_large_partition_warning_threshold_mb or compaction_rows_count_warning_threshold"), table: partitionTable),
            InsightSection(title: "Rows", note: note("large_rows", "compaction_large_row_warning_threshold_mb"), table: rowTable),
            InsightSection(title: "Cells", note: note("large_cells", "compaction_large_cell_warning_threshold_mb or compaction_collection_elements_count_warning_threshold"), table: cellTable)
        ])
    }

    // MARK: Node health

    /// What a node's virtual tables said, each table with a note when it couldn't be read.
    struct Health: Sendable {
        var engine = ""
        var pools: QueryResult?
        var caches: QueryResult?
        var tasks: QueryResult?
        var clients: QueryResult?
        var runtime: QueryResult?
        var notes: [String: String] = [:]
    }

    static func field(_ table: QueryResult, _ row: Int, _ column: String) -> String {
        guard let index = table.columns.firstIndex(of: column), row < table.rows.count, index < table.rows[row].count,
              !table.isNull(row: row, column: index) else { return "" }
        return table.rows[row][index]
    }

    static func number(_ table: QueryResult, _ row: Int, _ column: String) -> Double {
        guard let value = Double(field(table, row, column)), value.isFinite else { return 0 }
        return value
    }

    /// "87.7%" from a hit ratio between 0 and 1, or empty when the cache has had no requests (NaN).
    static func hitRatio(_ ratio: String) -> String {
        guard let value = Double(ratio), value.isFinite else { return "" }
        var text = String(format: "%.1f", value * 100)
        if text.hasSuffix(".0") { text.removeLast(2) }
        return text + "%"
    }

    static func nodeHealth(_ health: Health) -> InsightReport {
        let scylla = health.engine == "ScyllaDB"
        let empty = QueryResult()
        let pools = health.pools ?? empty, caches = health.caches ?? empty, tasks = health.tasks ?? empty
        let clients = health.clients ?? empty, runtime = health.runtime ?? empty
        func runtimeValue(_ group: String, _ item: String) -> String {
            for r in runtime.rows.indices where field(runtime, r, "group") == group && field(runtime, r, "item") == item { return field(runtime, r, "value") }
            return ""
        }
        var pending = 0.0, blocked = 0.0
        var waiting: [String] = []
        for r in pools.rows.indices {
            pending += number(pools, r, "pending_tasks")
            blocked += number(pools, r, "blocked_tasks")
            if number(pools, r, "pending_tasks") > 0 { waiting.append(field(pools, r, "name")) }
        }
        func cacheRatio(_ name: String) -> String {
            for r in caches.rows.indices where field(caches, r, "name") == name { return hitRatio(field(caches, r, "hit_ratio")) }
            return ""
        }
        let hits = Double(runtimeValue("cache", "hits")), misses = Double(runtimeValue("cache", "misses"))
        let used = Double(runtimeValue("memory", "used")), total = Double(runtimeValue("memory", "total"))
        var pendingFact = ""
        if health.pools != nil { pendingFact = count(Int(pending)) + (waiting.isEmpty ? "" : " in " + waiting.joined(separator: ", ")) }
        var memoryFact = ""
        if let used, let total { memoryFact = "\(Figures.bytes(used)) of \(Figures.bytes(total))" }
        let facts = ServerFacts.kept([
            ("Engine", health.engine), ("Pending tasks", pendingFact), ("Blocked tasks", health.pools == nil ? "" : count(Int(blocked))),
            ("Key cache hit rate", cacheRatio("keys")), ("Row cache hit rate", cacheRatio("rows")), ("Cache hit rate", ServerFacts.hitRate(hits, misses)),
            ("Memory used", memoryFact), ("Uptime", runtimeValue("generic", "uptime")),
            ("Running compactions", health.tasks == nil ? "" : count(tasks.rows.count)), ("Client connections", health.clients == nil ? "" : count(clients.rows.count))
        ])

        // The figure: cache hit rates, and thread pools that have work waiting.
        var bars: [Figures.BarRow] = []
        for r in caches.rows.indices {
            let name = field(caches, r, "name")
            let shown = hitRatio(field(caches, r, "hit_ratio"))
            let ratio = Double(field(caches, r, "hit_ratio")).flatMap { $0.isFinite ? $0 : nil } ?? 0
            let requests = number(caches, r, "request_count")
            let tip = "\(name) cache: \(shown.isEmpty ? "no requests yet" : shown)"
            bars.append(Figures.BarRow(label: "\(name) cache", segments: [Figures.Segment(share: ratio, role: "teal", tip: tip)],
                                       right: requests > 0 ? "\(shown) of \(count(Int(requests)))" : "no requests"))
        }
        if let hits, let misses, hits + misses > 0 {
            let rate = ServerFacts.hitRate(hits, misses)
            bars.append(Figures.BarRow(label: "Row cache", segments: [Figures.Segment(share: hits / (hits + misses), role: "teal", tip: "Row cache: \(rate) hits")], right: "\(rate) hits"))
        }
        for (group, label) in [("memory", "Memory"), ("cache", "Cache memory")] {
            guard let amount = Double(runtimeValue(group, group == "memory" ? "used" : "memory_used")),
                  let limit = Double(runtimeValue(group, group == "memory" ? "total" : "memory_total")), limit > 0 else { continue }
            let tip = "\(label): \(Figures.bytes(amount)) of \(Figures.bytes(limit))"
            bars.append(Figures.BarRow(label: label, segments: [Figures.Segment(share: amount / limit, role: "series:1", tip: tip)], right: Figures.bytes(amount)))
        }
        let busy = pools.rows.indices.filter { r in
            number(pools, r, "pending_tasks") > 0 || number(pools, r, "blocked_tasks") > 0 || number(pools, r, "active_tasks") > 0
        }.sorted { number(pools, $0, "pending_tasks") > number(pools, $1, "pending_tasks") }.prefix(12)
        for r in busy {
            let active = number(pools, r, "active_tasks"), queued = number(pools, r, "pending_tasks"), stuck = number(pools, r, "blocked_tasks")
            let limit = max(1, number(pools, r, "active_tasks_limit"), active + queued + stuck)
            let segments = [Figures.Segment(share: active / limit, role: "series:0", tip: "\(count(Int(active))) active"),
                            Figures.Segment(share: queued / limit, role: "warn", tip: "\(count(Int(queued))) pending"),
                            Figures.Segment(share: stuck / limit, role: "accent", tip: "\(count(Int(stuck))) blocked")]
            bars.append(Figures.BarRow(label: field(pools, r, "name"), segments: segments, right: "\(count(Int(active))) · \(count(Int(queued))) · \(count(Int(stuck)))"))
        }
        let figure: Figure? = bars.isEmpty ? nil : Figures.bars(bars, width: 860)
        let caption = scylla
            ? "ScyllaDB has no thread pool or compaction virtual tables; its cache and memory counters come from system.runtime_info, and connected clients from system.clients."
            : "Caches are drawn by hit rate. A thread pool with pending or blocked tasks is where this node is falling behind (bars: active, pending, blocked). Read from Cassandra 4.0+ virtual tables in system_views."

        let order = pools.rows.indices.sorted { a, b in
            let pa = number(pools, a, "pending_tasks"), pb = number(pools, b, "pending_tasks")
            if pa != pb { return pa > pb }
            let ba = number(pools, a, "blocked_tasks"), bb = number(pools, b, "blocked_tasks")
            if ba != bb { return ba > bb }
            return field(pools, a, "name") < field(pools, b, "name")
        }
        let poolTable = SearchHits.table(["Pool", "Active", "Pending", "Blocked now", "Blocked all time", "Completed"], order.map { r in
            ["name", "active_tasks", "pending_tasks", "blocked_tasks", "blocked_tasks_all_time", "completed_tasks"].map { field(pools, r, $0) }
        })
        let cacheTable = SearchHits.table(["Cache", "Hit rate", "Requests", "Entries", "Size", "Capacity"], caches.rows.indices.map { r in
            [field(caches, r, "name"), hitRatio(field(caches, r, "hit_ratio")), field(caches, r, "request_count"), field(caches, r, "entry_count"),
             Figures.bytes(number(caches, r, "size_bytes")), Figures.bytes(number(caches, r, "capacity_bytes"))]
        })
        let taskTable = SearchHits.table(["Keyspace", "Table", "Kind", "Progress"], tasks.rows.indices.map { r in
            [field(tasks, r, "keyspace_name"), field(tasks, r, "table_name"), field(tasks, r, "kind"), progress(tasks, r)]
        })
        var groups: [(user: String, driver: String, connections: Int, requests: Double)] = []
        for r in clients.rows.indices {
            let driver = [field(clients, r, "driver_name"), field(clients, r, "driver_version")].filter { !$0.isEmpty }.joined(separator: " ")
            let user = field(clients, r, "username")
            if let at = groups.firstIndex(where: { $0.user == user && $0.driver == driver }) {
                groups[at].connections += 1
                groups[at].requests += number(clients, r, "request_count")
            } else {
                groups.append((user, driver, 1, number(clients, r, "request_count")))
            }
        }
        groups.sort { $0.connections != $1.connections ? $0.connections > $1.connections : $0.user < $1.user }
        let counted = clients.columns.contains("request_count")
        let clientTable = SearchHits.table(["User", "Driver", "Connections", "Requests"], groups.map { g in
            [g.user, g.driver, count(g.connections), counted ? count(Int(g.requests)) : ""]
        })
        let runtimeTable = SearchHits.table(["Group", "Item", "Value"], runtime.rows.indices.map { r in
            [field(runtime, r, "group"), field(runtime, r, "item"), field(runtime, r, "value")]
        })
        func note(_ key: String, _ fallback: String) -> String { health.notes[key] ?? fallback }
        let tasksNote = tasks.rows.isEmpty ? "No compactions or other SSTable tasks are running on this node." : "From system_views.sstable_tasks: compactions and other SSTable work running now."
        var sections = [
            InsightSection(title: "Thread pools", note: note("pools", "From system_views.thread_pools: work each stage is doing, waiting for, and refused."), table: poolTable),
            InsightSection(title: "Caches", note: note("caches", "From system_views.caches: key, row, counter and chunk caches."), table: cacheTable),
            InsightSection(title: "Compactions", note: note("tasks", tasksNote), table: taskTable),
            InsightSection(title: "Clients", note: note("clients", "Connections to this node by user and driver; the Server view lists each one."), table: clientTable)
        ]
        if scylla || health.runtime != nil || health.notes["runtime"] != nil {
            sections.append(InsightSection(title: "Runtime", note: note("runtime", "From system.runtime_info: ScyllaDB's cache, memory, memtable and gossip counters."), table: runtimeTable))
        }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: sections)
    }

    private static func progress(_ tasks: QueryResult, _ r: Int) -> String {
        let done = number(tasks, r, "progress"), all = number(tasks, r, "total")
        let unit = field(tasks, r, "unit")
        func amount(_ value: Double) -> String { unit == "bytes" ? Figures.bytes(value) : (count(Int(value)) + (unit.isEmpty ? "" : " " + unit)) }
        guard all > 0 else { return amount(done) }
        return String(format: "%.0f%%", done / all * 100) + " · \(amount(done)) of \(amount(all))"
    }
}
