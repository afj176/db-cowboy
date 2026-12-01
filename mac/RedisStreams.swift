import Foundation

/// Streams and their consumer groups (README, Redis streams): XINFO STREAM (FULL when the server allows it), XINFO
/// GROUPS with each group's lag, pending count, last delivered ID and entries read, XINFO CONSUMERS with each
/// consumer's idle time and pending count, and the XPENDING summary. Consumers holding entries while idle are flagged
/// as stuck. Lag and entries read need Redis 7 or later. All of it only reads.
enum RedisStreams {
    /// A consumer with pending entries that hasn't read for this long is stuck.
    static let stuckAfterMilliseconds: Int64 = 5 * 60_000
    /// A consumer with nothing pending that hasn't read for this long is idle.
    static let idleAfterMilliseconds: Int64 = 60 * 60_000
    static let streamLimit = 200

    struct Group: Sendable, Equatable {
        var name: String, consumers: Int64, pending: Int64, lastDelivered: String
        var entriesRead: Int64?, lag: Int64?
    }
    struct Consumer: Sendable, Equatable {
        var group: String, name: String, pending: Int64, idleMilliseconds: Int64, inactiveMilliseconds: Int64
    }
    struct PendingEntry: Sendable, Equatable {
        var group: String, id: String, consumer: String, deliveredAt: Int64, deliveries: Int64
    }
    struct Summary: Sendable {
        var group: String, count: Int64, lowest: String, highest: String
        var consumers: [(consumer: String, count: Int64)]
    }

    struct Reading: Sendable {
        var server = ""
        var major = 0
        var streams: [(key: String, length: Int64)] = []
        var sampled = 0
        var key = ""
        var info: [String: String] = [:]
        var groups: [Group] = []
        var consumers: [Consumer] = []
        var summaries: [Summary] = []
        var pending: [PendingEntry] = []
        var fullNote = ""
        var note = ""
    }

    static func targetName(_ key: String) -> String { "Stream · " + key }

    private static func duration(_ milliseconds: Int64) -> String {
        milliseconds < 1000 ? "\(RedisFigures.grouped(milliseconds)) ms" : ServerFacts.uptime(Double(milliseconds) / 1000)
    }

    /// "Stuck", "Idle" or "Active", with the reason.
    static func state(_ pending: Int64, _ idleMilliseconds: Int64) -> (state: String, reason: String) {
        if pending > 0 && idleMilliseconds >= stuckAfterMilliseconds {
            return ("Stuck", "holds \(RedisFigures.grouped(pending)) pending and hasn't read for \(duration(idleMilliseconds))")
        }
        if pending == 0 && idleMilliseconds >= idleAfterMilliseconds { return ("Idle", "hasn't read for \(duration(idleMilliseconds))") }
        return ("Active", "")
    }

    /// XINFO STREAM's fields as text: numbers and IDs as they are, an entry as its ID.
    static func readInfo(_ reading: inout Reading, _ info: RedisNode) {
        let items = info.all
        var i = 0
        while i + 1 < items.count {
            let value = items[i + 1]
            if let entry = value.items {
                reading.info[items[i].value] = !entry.isEmpty && entry[0].items == nil ? entry[0].value : ""
            } else {
                reading.info[items[i].value] = value.value
            }
            i += 2
        }
    }

    static func parseGroup(_ group: RedisNode) -> Group {
        Group(name: group.get("name").value, consumers: group.get("consumers").number, pending: group.get("pending").number,
              lastDelivered: group.get("last-delivered-id").value, entriesRead: group.get("entries-read").maybeNumber, lag: group.get("lag").maybeNumber)
    }

    static func parseConsumer(_ group: String, _ consumer: RedisNode) -> Consumer {
        Consumer(group: group, name: consumer.get("name").value, pending: consumer.get("pending").number, idleMilliseconds: consumer.get("idle").number,
                 inactiveMilliseconds: consumer.get("inactive").maybeNumber ?? -1)
    }

    /// The XPENDING summary form: count, lowest and highest pending ID, and the count per consumer.
    static func parseSummary(_ group: String, _ reply: RedisNode) -> Summary {
        let parts = reply.all
        guard parts.count >= 4 else { return Summary(group: group, count: 0, lowest: "", highest: "", consumers: []) }
        let consumers = parts[3].all.map { c in (consumer: c.all.first?.value ?? "", count: c.all.count > 1 ? c.all[1].number : 0) }
        return Summary(group: group, count: parts[0].number, lowest: parts[1].value, highest: parts[2].value, consumers: consumers)
    }

    /// The pending entries of each group in XINFO STREAM FULL: ID, consumer, delivery time and count.
    static func readFull(_ reading: inout Reading, _ full: RedisNode) {
        for group in full.get("groups").all {
            let name = group.get("name").value
            for pending in group.get("pending").all {
                let p = pending.all
                if p.count >= 4 {
                    reading.pending.append(PendingEntry(group: name, id: p[0].value, consumer: p[1].value, deliveredAt: p[2].number, deliveries: p[3].number))
                }
            }
        }
    }

    private static func order(_ state: String) -> Int { state == "Stuck" ? 0 : state == "Idle" ? 1 : 2 }

    static func report(_ reading: Reading) -> InsightReport {
        func info(_ name: String) -> String { reading.info[name] ?? "" }
        let flagged = reading.consumers.map { (consumer: $0, state: state($0.pending, $0.idleMilliseconds)) }
        let stuck = flagged.filter { $0.state.state == "Stuck" }.count
        let lagKnown = reading.groups.contains { $0.lag != nil }
        let oldServer = reading.major > 0 && reading.major < 7
        var lagFact = ""
        if !reading.groups.isEmpty && !lagKnown { lagFact = oldServer ? "Needs Redis 7 or later" : "Not known for these groups" }
        let facts = ServerFacts.kept([
            ("Server", reading.server),
            ("Streams in the sample", "\(RedisFigures.grouped(reading.streams.count)) of \(RedisFigures.grouped(reading.sampled)) keys"),
            ("Stream", reading.key),
            ("Entries", info("length").isEmpty ? "" : RedisFigures.format(Double(info("length")) ?? 0, decimals: 0)),
            ("First and last entry", info("first-entry").isEmpty ? "" : "\(info("first-entry")) … \(info("last-entry"))"),
            ("Last generated ID", info("last-generated-id")),
            ("Entries ever added", info("entries-added").isEmpty ? "" : RedisFigures.format(Double(info("entries-added")) ?? 0, decimals: 0)),
            ("Consumer groups", reading.key.isEmpty ? "" : RedisFigures.grouped(reading.groups.count)),
            ("Consumers", reading.key.isEmpty ? "" : RedisFigures.grouped(reading.consumers.count) + (stuck > 0 ? " · \(RedisFigures.grouped(stuck)) stuck" : "")),
            ("Lag", lagFact)
        ])
        var figure: Figure?
        var caption: String
        if reading.key.isEmpty {
            caption = !reading.note.isEmpty ? reading.note : reading.streams.isEmpty ? "No streams among the \(RedisFigures.grouped(reading.sampled)) keys sampled."
                : "Choose a stream to read its consumer groups."
        } else if reading.groups.isEmpty {
            caption = "\(reading.key) has no consumer groups."
        } else {
            let most = max(1, Double(reading.groups.map { $0.pending + ($0.lag ?? 0) }.max() ?? 1))
            let rows = reading.groups.map { g -> Figures.BarRow in
                let lagTip = g.lag.map { "\(g.name) · \(RedisFigures.grouped($0)) entries not yet delivered" } ?? "\(g.name) · lag not known"
                let right = (g.lag.map { "lag \(RedisFigures.grouped($0))" } ?? "lag ?") + " · \(RedisFigures.grouped(g.pending)) pending"
                return Figures.BarRow(label: g.name, segments: [
                    Figures.Segment(share: Double(g.pending) / most, role: "warn", tip: "\(g.name) · \(RedisFigures.grouped(g.pending)) delivered but not acknowledged"),
                    Figures.Segment(share: Double(g.lag ?? 0) / most, role: "accent", tip: lagTip)
                ], right: right, key: g.name)
            }
            figure = Figures.bars(rows, width: 860, labelWidth: 220, rightWidth: 150)
            caption = "Each bar is a consumer group: the pending entries (delivered, not yet acknowledged) and then its lag (entries added since the group last read)." +
                (lagKnown ? "" : oldServer ? " Lag needs Redis 7 or later." : "") +
                (stuck > 0 ? " \(RedisFigures.grouped(stuck)) consumer\(stuck == 1 ? " holds" : "s hold") pending entries without reading for over \(duration(stuckAfterMilliseconds))." : "")
        }
        var groups = Figures.table(["Group", "Consumers", "Pending", "Last delivered ID", "Entries read", "Lag", "Pending IDs"])
        for g in reading.groups {
            let summary = reading.summaries.first { $0.group == g.name }
            let ids = summary.map { $0.count > 0 ? "\($0.lowest) … \($0.highest)" : "" } ?? ""
            RedisFigures.add(&groups, [g.name, RedisFigures.grouped(g.consumers), RedisFigures.grouped(g.pending), g.lastDelivered,
                                       g.entriesRead.map { RedisFigures.grouped($0) } ?? "", g.lag.map { RedisFigures.grouped($0) } ?? (oldServer ? "Redis 7+" : ""), ids])
        }
        var consumers = Figures.table(["Group", "Consumer", "Pending", "Idle", "Inactive", "State"])
        let sorted = flagged.sorted { a, b in
            let x = order(a.state.state), y = order(b.state.state)
            return x != y ? x < y : a.consumer.group.utf8.lexicographicallyPrecedes(b.consumer.group.utf8)
        }
        for (c, s) in sorted {
            RedisFigures.add(&consumers, [c.group, c.name, RedisFigures.grouped(c.pending), duration(c.idleMilliseconds),
                                          c.inactiveMilliseconds < 0 ? "" : duration(c.inactiveMilliseconds), s.reason.isEmpty ? s.state : "\(s.state): \(s.reason)"])
        }
        var pending = Figures.table(["Group", "Entry ID", "Consumer", "Last delivered", "Deliveries"])
        for p in reading.pending {
            RedisFigures.add(&pending, [p.group, p.id, p.consumer, p.deliveredAt <= 0 ? "" : RedisFigures.clock(Double(p.deliveredAt) / 1000, "yyyy-MM-dd HH:mm:ss"),
                                        RedisFigures.grouped(p.deliveries)])
        }
        var streams = Figures.table(["Stream", "Entries"])
        for s in reading.streams { RedisFigures.add(&streams, [s.key, RedisFigures.grouped(s.length)]) }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Groups", note: reading.key.isEmpty ? "Choose a stream." : "From XINFO GROUPS and the XPENDING summary.", table: groups),
            InsightSection(title: "Consumers", note: "From XINFO CONSUMERS. A consumer is stuck when it holds pending entries and hasn't read for \(duration(stuckAfterMilliseconds)), idle when it holds none and hasn't read for \(duration(idleAfterMilliseconds)).", table: consumers),
            InsightSection(title: "Pending entries", note: !reading.fullNote.isEmpty ? reading.fullNote : "The oldest pending entries of each group (up to 10) from XINFO STREAM FULL, with how often each was delivered.", table: pending),
            InsightSection(title: "Streams", note: !reading.note.isEmpty ? reading.note : "Streams among the \(RedisFigures.grouped(reading.sampled)) keys sampled with SCAN TYPE stream.", table: streams)
        ])
    }
}
