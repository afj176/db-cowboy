import Foundation

/// The shape of a key (README, Redis key shape): a sorted set's score distribution as a histogram, a geo set's
/// coordinates from GEOPOS as a scatter on plain axes (no map tiles; nothing leaves the app), a HyperLogLog's
/// cardinality from PFCOUNT, and a bitmap's set bits from BITCOUNT and its first bytes. Only read commands are used.
enum RedisTypes {
    /// Members read for a histogram; a bigger set is sampled with ZRANDMEMBER.
    static let scoreSample = 2000
    static let geoLimit = 500
    /// Bytes of a bitmap read to list its set bits (8,192 bits).
    static let bitmapBytes = 1024

    struct Shape: Sendable {
        var key = ""
        var type = ""
        /// zset, geo, hyperloglog, bitmap, or other.
        var kind = ""
        var count: Int64 = -1
        var scores: [(member: String, score: Double)] = []
        var sampled = false
        var places: [RedisFigures.Place] = []
        var encoding = ""
        var bytes: Int64 = -1
        var firstSet: Int64 = -1
        var firstClear: Int64 = -1
        var setBits: [Int64] = []
        var bitsRead: Int64 = 0
        var note = ""
    }

    /// A sorted set looks like a geo set when every score is a whole number of 33 to 52 bits: GEOADD stores a 52-bit
    /// geohash as each member's score, and ordinary scores are rarely that large and whole.
    static func looksGeo(_ scores: [Double]) -> Bool {
        !scores.isEmpty && scores.allSatisfy { $0 == $0.rounded(.down) && $0 >= 4294967296.0 && $0 < 4503599627370496.0 }
    }

    /// A HyperLogLog is a string that starts with the bytes HYLL; byte 4 says dense (0) or sparse (1).
    static func hyperloglog(_ head: Data) -> (hll: Bool, encoding: String) {
        let bytes = [UInt8](head)
        guard bytes.count >= 5, Array(bytes[0..<4]) == [72, 89, 76, 76] else { return (false, "") }
        return (true, bytes[4] == 0 ? "dense" : bytes[4] == 1 ? "sparse" : "")
    }

    /// The offsets of the set bits in these bytes, most significant bit first as SETBIT counts them.
    static func positions(_ data: Data, limit: Int = Int.max) -> [Int64] {
        var set: [Int64] = []
        for (i, byte) in data.enumerated() {
            for bit in 0..<8 where set.count < limit && byte & (0x80 >> UInt8(bit)) != 0 { set.append(Int64(i) * 8 + Int64(bit)) }
            if set.count >= limit { break }
        }
        return set
    }

    private static func number(_ v: Double) -> String {
        abs(v) >= 1000 || v == v.rounded(.down) ? RedisFigures.format(v, decimals: 2) : RedisFigures.format(v, decimals: 4, grouped: false)
    }

    static func report(_ shape: Shape) -> InsightReport {
        let kind: String
        switch shape.kind {
        case "zset": kind = "Sorted set"
        case "geo": kind = "Geo set (a sorted set of geohashes)"
        case "hyperloglog": kind = "HyperLogLog (a string)"
        case "bitmap": kind = "Bitmap (a string read bit by bit)"
        default: kind = RedisModules.typeName(shape.type)
        }
        let scores = shape.scores.map(\.score).sorted()
        var median = ""
        if !scores.isEmpty {
            let mid = scores.count / 2
            median = number(scores.count % 2 == 1 ? scores[mid] : (scores[mid - 1] + scores[mid]) / 2)
        }
        let countName = shape.kind == "hyperloglog" ? "Estimated distinct items" : shape.kind == "bitmap" ? "Bits set" : "Members"
        let read = (shape.kind == "zset" || shape.kind == "geo") && !scores.isEmpty
            ? (shape.sampled ? "\(RedisFigures.grouped(scores.count)) random members" : "All \(RedisFigures.grouped(scores.count)) members") : ""
        let range = shape.kind == "zset" && !scores.isEmpty ? "\(number(scores[0])) to \(number(scores[scores.count - 1])) · median \(median)" : ""
        let facts = ServerFacts.kept([
            ("Key", shape.key),
            ("Type", kind),
            (countName, shape.count < 0 ? "" : RedisFigures.grouped(shape.count)),
            ("Read", read),
            ("Score range", range),
            ("Encoding", shape.encoding),
            ("Length", shape.bytes < 0 ? "" : "\(RedisFigures.grouped(shape.bytes)) bytes · \(RedisFigures.grouped(shape.bytes * 8)) bits"),
            ("First set bit", shape.kind == "bitmap" ? (shape.firstSet < 0 ? "None" : RedisFigures.grouped(shape.firstSet)) : ""),
            ("First clear bit", shape.kind == "bitmap" && shape.firstClear >= 0 ? RedisFigures.grouped(shape.firstClear) : "")
        ])
        var figure: Figure?
        var caption: String
        var sections: [InsightSection] = []
        switch shape.kind {
        case "zset":
            let bins = RedisFigures.bins(scores)
            figure = RedisFigures.histogram(bins, width: 860, height: 220, what: "members")
            caption = "How the scores spread: each bar counts the members whose score falls in its range, from the lowest score to the highest." +
                (shape.sampled ? " Drawn from \(RedisFigures.grouped(scores.count)) members chosen at random with ZRANDMEMBER." : "")
            var table = Figures.table(["From", "To", "Members"])
            for bin in bins { RedisFigures.add(&table, [number(bin.low), number(bin.high), RedisFigures.grouped(bin.count)]) }
            var members = Figures.table(["Member", "Score"])
            for item in shape.scores.sorted(by: { $0.score > $1.score }).prefix(200) { RedisFigures.add(&members, [item.member, number(item.score)]) }
            sections.append(InsightSection(title: "Score ranges", note: "The histogram's bins.", table: table))
            sections.append(InsightSection(title: "Highest scores", note: "The members with the highest scores read, up to 200.", table: members))
        case "geo":
            figure = shape.places.isEmpty ? nil : RedisFigures.scatter(shape.places, width: 860, height: 300)
            caption = "Each point is a member at its GEOPOS longitude and latitude, on plain axes with a degree the same length both ways. No map is drawn and nothing is fetched." +
                (shape.count > Int64(shape.places.count) ? " \(RedisFigures.grouped(shape.places.count)) of \(RedisFigures.grouped(shape.count)) members are shown." : "")
            var table = Figures.table(["Member", "Longitude", "Latitude"])
            for p in shape.places {
                RedisFigures.add(&table, [p.label, RedisFigures.format(p.longitude, decimals: 6, grouped: false), RedisFigures.format(p.latitude, decimals: 6, grouped: false)])
            }
            sections.append(InsightSection(title: "Positions", note: "From GEOPOS. Redis stores positions as 52-bit geohashes, so they come back within about half a metre of what was added.", table: table))
        case "hyperloglog":
            caption = "PFCOUNT estimates how many distinct items were added, with a standard error of 0.81%. A HyperLogLog keeps no items, so there is nothing to list." +
                (shape.encoding == "sparse" ? " The sparse encoding is used while the count is small; Redis switches to the 12 KB dense one as it grows." : "")
        case "bitmap":
            let last = shape.setBits.last ?? 0
            figure = shape.bitsRead == 0 ? nil : RedisFigures.bits(Set(shape.setBits), shown: min(shape.bitsRead, max(64, (last + 64) / 64 * 64)), width: 860)
            caption = "The first bits of the string, 64 to a row; filled cells are set. BITCOUNT counts the set bits in the whole string." +
                (shape.bytes > Int64(bitmapBytes) ? " Only the first \(RedisFigures.grouped(bitmapBytes)) bytes are read for the positions." : "")
            var table = Figures.table(["Bit offset"])
            for bit in shape.setBits.prefix(2000) { RedisFigures.add(&table, [RedisFigures.grouped(bit)]) }
            sections.append(InsightSection(title: "Set bits", note: "Offsets of the set bits in the first \(RedisFigures.grouped(min(shape.bytes, Int64(bitmapBytes)))) bytes, as SETBIT and GETBIT number them.", table: table))
        default:
            caption = !shape.note.isEmpty ? shape.note
                : "Shape covers sorted sets, geo sets, HyperLogLogs and bitmaps; \(shape.key) is a \(RedisModules.typeName(shape.type).lowercased())."
        }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: sections)
    }
}
