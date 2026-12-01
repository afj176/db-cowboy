import Foundation

/// Redis Cluster (README, Redis cluster): CLUSTER INFO, the shards with their slot ranges and nodes from CLUSTER
/// SHARDS (CLUSTER NODES before Redis 7), each node's role and health, and which slot a key hashes to (CLUSTER
/// KEYSLOT) and which node owns it. Key browsing on a cluster lists the keys of the node connected to only.
enum RedisCluster {
    static let slots = 16384
    static let denied = "Reading the cluster needs the CLUSTER INFO, CLUSTER SHARDS (or CLUSTER NODES) and CLUSTER KEYSLOT permissions (+cluster|info, +cluster|shards, +cluster|nodes, +cluster|keyslot) for this account."

    struct Node: Sendable, Equatable {
        var id: String, endpoint: String, role: String, health: String, offset: Int64
    }

    struct Shard: Sendable, Equatable {
        var ranges: [Range]
        var nodes: [Node]
        var primary: Node? { nodes.first { $0.role == "master" || $0.role == "primary" } ?? nodes.first }
        var slotCount: Int { ranges.reduce(0) { $0 + $1.end - $1.start + 1 } }
    }

    struct Range: Sendable, Equatable {
        var start: Int, end: Int
    }

    struct Reading: Sendable {
        var server = ""
        var enabled = false
        var info: [String: String] = [:]
        var shards: [Shard] = []
        var source = ""
        var myself = ""
        var note = ""
        var lookupKey = ""
        var slot = -1
        var keysInSlot: Int64 = -1
    }

    /// The hash slot of a key: CRC16 (XMODEM) of the key, or of its hash tag (the text inside the first {…} when that
    /// isn't empty), modulo 16,384.
    static func keySlot(_ data: Data) -> Int {
        var key = [UInt8](data)
        if let open = key.firstIndex(of: 123), let close = key[(open + 1)...].firstIndex(of: 125), close > open + 1 {
            key = Array(key[(open + 1)..<close])
        }
        var crc: UInt16 = 0
        for byte in key {
            crc ^= UInt16(byte) << 8
            for _ in 0..<8 { crc = crc & 0x8000 != 0 ? (crc << 1) ^ 0x1021 : crc << 1 }
        }
        return Int(crc) % slots
    }

    static func keySlot(_ key: String) -> Int { keySlot(Data(key.utf8)) }

    /// The hash tag a key's slot comes from, or empty.
    static func hashTag(_ key: String) -> String {
        guard let open = key.firstIndex(of: "{"), let close = key[key.index(after: open)...].firstIndex(of: "}"),
              close > key.index(after: open) else { return "" }
        return String(key[key.index(after: open)..<close])
    }

    /// CLUSTER SHARDS (Redis 7+): each shard's slot ranges and its nodes.
    static func parseShards(_ reply: RedisNode) -> [Shard] {
        reply.all.map { shard in
            let bounds = shard.get("slots").all.map { Int($0.number) }
            var ranges: [Range] = []
            var i = 0
            while i + 1 < bounds.count { ranges.append(Range(start: bounds[i], end: bounds[i + 1])); i += 2 }
            let nodes = shard.get("nodes").all.map { n -> Node in
                let endpoint = n.get("endpoint").value
                let host = endpoint.isEmpty ? n.get("ip").value : endpoint
                let port = n.get("port").isNil ? n.get("tls-port").value : n.get("port").value
                return Node(id: n.get("id").value, endpoint: (host.contains(":") ? "[\(host)]" : host) + ":" + port, role: n.get("role").value,
                            health: n.get("health").value, offset: n.get("replication-offset").number)
            }
            return Shard(ranges: ranges, nodes: nodes)
        }
    }

    /// CLUSTER NODES: one line per node (ID, address, flags, primary, pings, epoch, link, slots), grouped into shards
    /// by primary. Returns the shards and the ID of the node that answered.
    static func parseNodes(_ text: String) -> (shards: [Shard], myself: String) {
        var myself = ""
        var primaries: [(id: String, node: Node, ranges: [Range])] = []
        var replicas: [(of: String, node: Node)] = []
        for line in text.split(separator: "\n") {
            let p = line.trimmingCharacters(in: .whitespacesAndNewlines).split(separator: " ", omittingEmptySubsequences: false).map(String.init)
            guard p.count >= 8 else { continue }
            let flags = p[2].split(separator: ",").map(String.init)
            if flags.contains("myself") { myself = p[0] }
            let address = String(p[1].split(separator: "@", omittingEmptySubsequences: false)[0])
            let health = flags.contains("fail") ? "failed" : flags.contains("fail?") ? "suspected failing" : p[7] == "connected" ? "online" : p[7]
            if flags.contains("master") {
                var ranges: [Range] = []
                for slot in p.dropFirst(8) where !slot.hasPrefix("[") {
                    let bounds = slot.split(separator: "-").map(String.init)
                    if let a = Int(bounds[0]) { ranges.append(Range(start: a, end: bounds.count > 1 ? Int(bounds[1]) ?? a : a)) }
                }
                primaries.append((p[0], Node(id: p[0], endpoint: address, role: "master", health: health, offset: 0), ranges))
            } else {
                replicas.append((p[3], Node(id: p[0], endpoint: address, role: "replica", health: health, offset: 0)))
            }
        }
        let shards = primaries.map { m in Shard(ranges: m.ranges, nodes: [m.node] + replicas.filter { $0.of == m.id }.map(\.node)) }
        return (shards, myself)
    }

    private static func describe(_ ranges: [Range]) -> String {
        ranges.sorted { $0.start < $1.start }.map { $0.start == $0.end ? String($0.start) : "\($0.start)-\($0.end)" }.joined(separator: ", ")
    }

    static func owner(_ shards: [Shard], _ slot: Int) -> Shard? {
        shards.first { $0.ranges.contains { slot >= $0.start && slot <= $0.end } }
    }

    static func report(_ reading: Reading) -> InsightReport {
        func info(_ name: String) -> String { reading.info[name] ?? "" }
        let owning = reading.slot >= 0 ? owner(reading.shards, reading.slot) : nil
        let nodes = reading.shards.flatMap(\.nodes)
        var lookup = ""
        if !reading.lookupKey.isEmpty {
            lookup = "slot \(RedisFigures.grouped(reading.slot))"
            if let p = owning?.primary { lookup += " · owned by \(p.endpoint)" } else if reading.enabled { lookup += " · no node owns it" }
            if reading.keysInSlot >= 0 { lookup += " · \(RedisFigures.grouped(reading.keysInSlot)) keys in that slot on this node" }
        }
        if !reading.enabled {
            let standalone = ServerFacts.kept([("Server", reading.server), ("Cluster mode", "Off (cluster_enabled is 0)"),
                ("Key " + reading.lookupKey, reading.lookupKey.isEmpty ? "" : "would hash to slot \(RedisFigures.grouped(reading.slot)) in a cluster")])
            return InsightReport(facts: standalone, figure: nil, caption: !reading.note.isEmpty ? reading.note
                : "This server runs standalone: one keyspace with numbered databases, no hash slots or shards. Connect to a Redis Cluster node to see its shards.", sections: [])
        }
        var this = ""
        if let me = nodes.first(where: { $0.id == reading.myself }) { this = "\(me.endpoint) (\(me.role))" } else { this = String(reading.myself.prefix(8)) }
        let assigned = info("cluster_slots_assigned")
        let ok = info("cluster_slots_ok")
        let facts = ServerFacts.kept([
            ("Server", reading.server),
            ("Cluster state", info("cluster_state")),
            ("Slots assigned", assigned.isEmpty ? "" : "\(RedisFigures.format(Double(assigned) ?? 0, decimals: 0)) of \(RedisFigures.grouped(slots))"),
            ("Slots", ok.isEmpty ? "" : "\(RedisFigures.format(Double(ok) ?? 0, decimals: 0)) ok · \(info("cluster_slots_pfail")) possibly failing · \(info("cluster_slots_fail")) failing"),
            ("Shards", reading.shards.isEmpty ? "" : RedisFigures.grouped(reading.shards.count)),
            ("Nodes", info("cluster_known_nodes")),
            ("This node", this),
            ("Key " + reading.lookupKey, lookup)
        ])
        var ranges: [RedisFigures.SlotRange] = []
        for (i, shard) in reading.shards.enumerated() {
            let label = shard.primary?.endpoint ?? "Shard \(i + 1)"
            for r in shard.ranges { ranges.append(RedisFigures.SlotRange(start: r.start, end: r.end, role: Figures.series(i), label: label, key: label)) }
        }
        if reading.slot >= 0 {
            ranges.append(RedisFigures.SlotRange(start: reading.slot, end: reading.slot, role: "accent", label: "\(reading.lookupKey) (slot \(RedisFigures.grouped(reading.slot)))"))
        }
        let caption = (reading.note.isEmpty ? "" : reading.note + " ") +
            "The 16,384 hash slots, coloured by the shard that owns them (\(reading.source)). Key browsing lists the keys of the node connected to; connect to another node to browse its slots."
        var shards = Figures.table(["Shard", "Slots", "Slot ranges", "Primary", "Replicas", "Health"])
        for (i, s) in reading.shards.enumerated() {
            var healths: [String] = []
            for n in s.nodes where !healths.contains(n.health) { healths.append(n.health) }
            RedisFigures.add(&shards, [String(i + 1), RedisFigures.grouped(s.slotCount), describe(s.ranges), s.primary?.endpoint ?? "",
                                       s.nodes.filter { $0 != s.primary }.map(\.endpoint).joined(separator: ", "), healths.joined(separator: ", ")])
        }
        var table = Figures.table(["Node", "Endpoint", "Role", "Health", "Replication offset", "This node"])
        for n in nodes {
            RedisFigures.add(&table, [String(n.id.prefix(12)), n.endpoint, n.role, n.health, RedisFigures.grouped(n.offset), n.id == reading.myself ? "Yes" : ""])
        }
        var slotRows = Figures.table(["Key", "Hash tag", "Slot", "Owner"])
        if !reading.lookupKey.isEmpty {
            RedisFigures.add(&slotRows, [reading.lookupKey, hashTag(reading.lookupKey), String(reading.slot), owning?.primary?.endpoint ?? ""])
        }
        return InsightReport(facts: facts, figure: ranges.isEmpty ? nil : RedisFigures.slotMap(ranges, width: 860), caption: caption, sections: [
            InsightSection(title: "Shards", note: reading.shards.isEmpty ? "No shard owns any slot yet." : "From \(reading.source).", table: shards),
            InsightSection(title: "Nodes", note: "Every node the answering node knows, with its role and health.", table: table),
            InsightSection(title: "Key slot", note: "Enter a key to find its hash slot with CLUSTER KEYSLOT and the node that owns it. Keys sharing a {hash tag} share a slot.", table: slotRows)
        ])
    }
}
