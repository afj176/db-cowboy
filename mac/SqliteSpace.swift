import Foundation

/// Where the space in a SQLite file goes (README, SQLite space): every table and index by the pages it uses, read
/// from the dbstat virtual table, or, in SQLite builds without dbstat, counted from the file's b-tree pages directly;
/// plus the free pages a VACUUM would give back.
enum SqliteSpace {
    struct Item: Sendable, Equatable {
        var name: String
        var kind: String
        var table: String
        var pages: Int64
        var bytes: Int64
        var unused: Int64
        var payload: Int64
    }

    struct Measure: Sendable {
        var pageSize: Int64 = 0
        var pageCount: Int64 = 0
        var freePages: Int64 = 0
        var autoVacuum = ""
        var journal = ""
        var fileBytes: Int64 = 0
        var measured = true
        var items: [Item] = []
        var reason = ""
    }

    static let dbstatQuery = "SELECT name, count(*), sum(pgsize), sum(unused), sum(payload) FROM dbstat('main') GROUP BY name"

    static func autoVacuumName(_ mode: Int64) -> String { mode == 1 ? "Full" : mode == 2 ? "Incremental" : "None" }

    /// The share of an object's page bytes that is in use.
    static func fill(_ item: Item) -> Double {
        item.bytes > 0 ? min(1, max(0, 1 - Double(item.unused) / Double(item.bytes))) : 0
    }

    static func share(_ value: Double) -> String { String(format: value > 0 && value < 0.1 ? "%.1f%%" : "%.0f%%", value * 100) }

    static func report(_ space: Measure) -> InsightReport {
        let used = space.pageCount - space.freePages
        let freeShare = space.pageCount > 0 ? Double(space.freePages) / Double(space.pageCount) : 0
        let objects = space.items.filter { $0.kind != "internal" }
        let largest = objects.max { $0.bytes < $1.bytes }
        let facts = ServerFacts.kept([
            ("File size", Figures.bytes(Double(space.fileBytes))),
            ("Page size", Figures.bytes(Double(space.pageSize))),
            ("Pages in use", "\(used) of \(space.pageCount)"),
            ("Free pages", "\(space.freePages) (\(share(freeShare)))"),
            ("Auto-vacuum", space.autoVacuum),
            ("Journal mode", space.journal.uppercased()),
            ("Largest", largest.map { "\($0.name) · \(Figures.bytes(Double($0.bytes)))" } ?? ""),
            ("Tables and indexes", space.measured ? "\(objects.count)" : "")
        ])
        var tiles: [Figures.Tile] = []
        if !space.measured { tiles.append(Figures.Tile(label: "Pages in use", value: Double(used * space.pageSize), role: Figures.series(0), tip: "Pages in use")) }
        for item in space.items {
            tiles.append(Figures.Tile(label: item.name, value: Double(item.bytes),
                                      role: item.kind == "table" ? Figures.series(0) : item.kind == "index" ? Figures.series(1) : "muted",
                                      key: item.table, tip: "\(item.name) (\(item.kind)) · \(Figures.bytes(Double(item.bytes)))"))
        }
        tiles.append(Figures.Tile(label: "Free pages", value: Double(space.freePages * space.pageSize), role: "accent",
                                  tip: "Free pages · \(Figures.bytes(Double(space.freePages * space.pageSize)))"))
        var caption = space.measured
            ? "Each tile is a table (green) or index (blue), sized by the pages it uses; free pages are copper. Click a table's tile to open it."
            : space.reason.isEmpty ? "This SQLite build has no dbstat table, so only the file totals are shown." : space.reason
        if freeShare >= 0.1 {
            caption += " \(share(freeShare)) of the file (\(Figures.bytes(Double(space.freePages * space.pageSize)))) is free pages. VACUUM would give that space back; DB Cowboy opens files read-only, so run it from a tool that writes."
        }
        if let sparse = space.items.filter({ $0.pages >= 64 && fill($0) < 0.5 }).max(by: { $0.bytes < $1.bytes }) {
            caption += " \(sparse.name) fills only \(share(fill(sparse))) of its pages, which usually follows many deletes or random-order inserts."
        }
        var table = Figures.table(["Name", "Kind", "Table", "Size", "Pages", "Share of file", "Fill"])
        for item in space.items.enumerated().sorted(by: { $0.element.bytes != $1.element.bytes ? $0.element.bytes > $1.element.bytes : $0.offset < $1.offset }).map(\.element) {
            table.rows.append([item.name, item.kind, item.table, Figures.bytes(Double(item.bytes)), "\(item.pages)",
                               share(space.pageCount > 0 ? Double(item.pages) / Double(space.pageCount) : 0), share(fill(item))])
            table.nullColumns.append([])
        }
        let note = space.measured ? "Fill is the share of each object's page bytes that holds data."
            : space.reason.isEmpty ? "Per-object sizes need the dbstat virtual table, which this SQLite build leaves out." : space.reason
        return InsightReport(facts: facts, figure: Figures.treemap(tiles, width: 860, height: 260), caption: caption,
                             sections: [InsightSection(title: "Tables and indexes", note: note, table: table)])
    }

    struct Counted: Sendable, Equatable { var pages: Int64 = 0, unused: Int64 = 0, payload: Int64 = 0 }

    struct WalkFailure: LocalizedError { let errorDescription: String? }

    /// Counts the pages of each b-tree by reading the file in the documented SQLite format: b-tree pages from each
    /// root, plus the overflow pages their cells spill into, with the same unused-byte rule dbstat uses. The caller
    /// holds a read transaction so no writer commits meanwhile. Damaged or unexpected pages stop the walk.
    static func walkPages(_ file: FileHandle, pageSize: Int64, reserved: Int64, roots: [Int64], pageCount: Int64) throws -> [Int64: Counted] {
        let usable = pageSize - reserved
        var seen = Set<Int64>()
        var result: [Int64: Counted] = [:]
        var page = [UInt8]()
        func load(_ number: Int64) throws {
            guard number >= 1, number <= pageCount else { throw WalkFailure(errorDescription: "Page \(number) is outside the file.") }
            guard seen.insert(number).inserted else { throw WalkFailure(errorDescription: "Page \(number) is used twice.") }
            try file.seek(toOffset: UInt64((number - 1) * pageSize))
            guard let data = try file.read(upToCount: Int(pageSize)), data.count == Int(pageSize) else {
                throw WalkFailure(errorDescription: "Could not read the SQLite file.")
            }
            page = [UInt8](data)
        }
        func u16(_ at: Int64) -> Int64 { Int64(page[Int(at)]) << 8 | Int64(page[Int(at) + 1]) }
        func u32(_ at: Int64) -> Int64 { u16(at) << 16 | u16(at + 2) }
        func varint(_ at: inout Int64) -> Int64 {
            var value: Int64 = 0
            for _ in 0..<8 {
                let octet = page[Int(at)]; at += 1
                value = value << 7 | Int64(octet & 0x7f)
                if octet < 0x80 { return value }
            }
            let last = page[Int(at)]; at += 1
            return value << 8 | Int64(last)
        }
        for root in roots where result[root] == nil {
            var counted = Counted()
            var pending = [root]
            while let number = pending.popLast() {
                try Task.checkCancellation()
                try load(number)
                counted.pages += 1
                let header: Int64 = number == 1 ? 100 : 0
                let kind = page[Int(header)]
                guard [2, 5, 10, 13].contains(kind) else { throw WalkFailure(errorDescription: "Page \(number) is not a b-tree page.") }
                let interior = kind == 2 || kind == 5, table = kind == 5 || kind == 13
                let cells = u16(header + 3)
                let content = u16(header + 5) == 0 ? 65536 : u16(header + 5)
                let pointers = header + (interior ? 12 : 8)
                counted.unused += content - pointers - 2 * cells + Int64(page[Int(header) + 7]) + reserved
                var free = u16(header + 1), guardCount: Int64 = 0
                while free != 0 && guardCount < pageSize {
                    counted.unused += u16(free + 2)
                    free = u16(free)
                    guardCount += 1
                }
                var overflows: [(Int64, Int64)] = []
                for i in 0..<cells {
                    var at = u16(pointers + 2 * i)
                    if interior { pending.append(u32(at)); at += 4 }
                    if kind == 5 { continue }  // table interior cells hold only a key
                    let size = varint(&at)
                    if table { _ = varint(&at) }
                    counted.payload += size
                    let most = table ? usable - 35 : (usable - 12) * 64 / 255 - 23, least = (usable - 12) * 32 / 255 - 23
                    if size <= most { continue }
                    let spill = least + (size - least) % (usable - 4), local = spill <= most ? spill : least
                    overflows.append((u32(at + local), size - local))
                }
                if interior { pending.append(u32(header + 8)) }
                for (first, remaining) in overflows {
                    var next = first, left = remaining
                    while next != 0 && left > 0 {
                        try Task.checkCancellation()
                        try load(next)
                        counted.pages += 1
                        let here = min(left, usable - 4)
                        left -= here
                        counted.unused += usable - 4 - here + reserved
                        next = u32(0)
                    }
                }
            }
            result[root] = counted
        }
        return result
    }
}
