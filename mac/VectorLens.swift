import Foundation

struct VectorColorGroups {
    struct Field {
        var value: String?
        var truncated = false

        var displayText: String { value.map { truncated ? $0 + "…" : $0 } ?? "SQL NULL" }
    }

    struct Grouping {
        let values: [String?]
        let rowGroups: [Int]
        func description(_ index: Int) -> String { values[index] ?? "Missing" }
    }

    let fields: [String: Grouping]
    let metadata: [[String: Field]]

    init(rows: [[String]] = []) {
        var oversized = Set<String>()
        let records: [[String: Field]] = rows.map { row in
            guard row.count > 5,
                  let object = (try? JSONSerialization.jsonObject(with: Data(row[5].utf8))) as? [String: Any] else { return [:] }
            var fields: [String: Field] = [:]
            for (key, value) in object {
                if let text = value as? String {
                    fields[key] = Field(value: text)
                    if text.unicodeScalars.count > 160 { oversized.insert(key) }
                } else if let preview = (value as? [String])?.first {
                    fields[key] = Field(value: preview, truncated: true)
                    oversized.insert(key)
                } else if value is NSNull {
                    fields[key] = Field(value: nil)
                }
            }
            return fields
        }
        var groupings: [String: Grouping] = [:]
        for key in Set(records.flatMap { $0.keys }).subtracting(oversized) {
            let byRow = records.map { $0[key]?.value }
            let distinct = Set(byRow)
            guard distinct.count > 1 && distinct.count <= 20 else { continue }
            var values = distinct.compactMap { $0 }.sorted().map(Optional.some)
            if distinct.contains(nil) { values.append(nil) }
            let indices = Dictionary(uniqueKeysWithValues: values.enumerated().map { ($1, $0) })
            groupings[key] = Grouping(values: values, rowGroups: byRow.map { indices[$0]! })
        }
        fields = groupings
        metadata = records
    }
}

struct VectorLens: Sendable {
    struct Dimension: Identifiable {
        let id: Int
        let rows: [Int]
    }

    static func dimensions(in rows: [[String]]) -> [Dimension] {
        var bySize: [Int: [Int]] = [:]
        for (index, row) in rows.enumerated() {
            guard row.count > 1, let vector = components(row[1]) else { continue }
            bySize[vector.count, default: []].append(index)
        }
        return bySize.map { Dimension(id: $0.key, rows: $0.value) }.sorted {
            $0.rows.count == $1.rows.count ? $0.id < $1.id : $0.rows.count > $1.rows.count
        }
    }

    struct Band: Equatable {
        let start: Int
        let end: Int
        let mean: Double
    }

    static func fingerprint(_ vector: [Double]) -> [Band] {
        let count = min(64, vector.count)
        return (0..<count).map { index in
            let start = index * vector.count / count
            let end = (index + 1) * vector.count / count
            let mean = vector[start..<end].reduce(0.0, +) / Double(end - start)
            return Band(start: start, end: end, mean: mean)
        }
    }

    struct Point: Sendable {
        let row: Int
        let x: Double
        let y: Double
    }

    let neighborhood: [(row: Int, cosine: Double)]
    let matrix: [[Double]]
    let points: [Point]
    let variance: Double

    static func components(_ input: String) -> [Double]? {
        guard let values = try? JSONDecoder().decode([Double].self, from: Data(input.utf8)),
              !values.isEmpty, values.allSatisfy(\.isFinite) else { return nil }
        return values
    }

    init(rows: [[String]], anchor: Int) {
        let seed = Self.components(rows[anchor][1]) ?? []
        let space = rows[anchor][2]
        let comparable = rows.indices.compactMap { index -> (Int, [Double])? in
            guard rows[index][2] == space, let vector = Self.components(rows[index][1]),
                  vector.count == seed.count else { return nil }
            return (index, vector)
        }
        func dot(_ a: [Double], _ b: [Double]) -> Double {
            var sum = 0.0
            for j in a.indices { sum += a[j] * b[j] }
            return sum
        }
        let length = sqrt(dot(seed, seed))
        let unit = comparable.compactMap { row, values -> (Int, [Double])? in
            let norm = sqrt(dot(values, values))
            return norm > 0 ? (row, values.map { $0 / norm }) : nil
        }
        let reference = length > 0 ? seed.map { $0 / length } : []
        let ranked = (length > 0 ? unit : []).map { row, vector in
            (row: row, cosine: max(-1, min(1, dot(reference, vector))), vector: vector)
        }.sorted { a, b in
            if a.row == anchor || b.row == anchor { return a.row == anchor && b.row != anchor }
            return a.cosine == b.cosine ? a.row < b.row : a.cosine > b.cosine
        }.prefix(16)
        neighborhood = ranked.map { ($0.row, $0.cosine) }
        matrix = ranked.map { a in ranked.map { b in max(-1, min(1, dot(a.vector, b.vector))) } }

        var mean = Array(repeating: 0.0, count: seed.count)
        for (_, vector) in comparable {
            for j in mean.indices { mean[j] += vector[j] / Double(comparable.count) }
        }
        let centered = comparable.map { (_, vector) in mean.indices.map { vector[$0] - mean[$0] } }
        let total = centered.reduce(0) { $0 + dot($1, $1) }
        func component(orthogonalTo prior: [Double], phase: Double) -> [Double] {
            var axis = mean.indices.map { sin(Double($0 + 1) * phase) }
            for _ in 0..<40 {
                var next = Array(repeating: 0.0, count: mean.count)
                for vector in centered {
                    let projection = dot(vector, axis)
                    for j in next.indices { next[j] += projection * vector[j] }
                }
                let overlap = prior.isEmpty ? 0 : dot(next, prior)
                for j in prior.indices { next[j] -= overlap * prior[j] }
                let norm = sqrt(dot(next, next))
                if norm <= total * 1e-12 || norm == 0 { return next.map { _ in 0 } }
                axis = next.map { $0 / norm }
            }
            return axis
        }
        let first = component(orthogonalTo: [], phase: 1.71)
        let second = component(orthogonalTo: first, phase: 2.43)
        points = zip(comparable, centered).map { source, vector in
            Point(row: source.0, x: dot(vector, first), y: dot(vector, second))
        }
        variance = total > 0 ? min(1, points.reduce(0) { $0 + $1.x * $1.x + $1.y * $1.y } / total) : 0
    }

    static func check() throws {
        let dimensions = dimensions(in: [["a", "[1,2,3]"], ["b", "[1,2]"], ["c", "[0,0,0]"],
                                         ["d", "[1]"], ["e", "invalid"]])
        guard dimensions.map(\.id) == [3, 1, 2], dimensions.map(\.rows) == [[0, 2], [3], [1]] else {
            throw DatabaseError(message: "Vector dimension groups lost source indices or changed their default order.")
        }
        let bands = fingerprint(Array(repeating: 1.0, count: 64) + [-3])
        guard fingerprint([]).isEmpty, bands.count == 64, bands.first?.mean == 1,
              bands.last == Band(start: 63, end: 65, mean: -1), fingerprint([0]).first?.mean == 0 else {
            throw DatabaseError(message: "Vector fingerprint band boundaries or signed means changed.")
        }
        let previews = VectorColorGroups(rows: [
            ["", "", "", "", "", #"{"row:note":["Long text"],"row:state":null}"#],
            ["", "", "", "", "", #"{"row:note":"Short text","row:state":"NULL"}"#]
        ])
        guard previews.metadata[0]["row:note"]?.displayText == "Long text…",
              previews.metadata[0]["row:state"]?.displayText == "SQL NULL",
              previews.metadata[1]["row:state"]?.displayText == "NULL", previews.fields["row:note"] == nil else {
            throw DatabaseError(message: "Vector metadata did not preserve previews and nulls independently of coloring.")
        }
        let lens = VectorLens(rows: [["Anchor", "[1,0]", "a"], ["Near", "[0.8,0.6]", "a"],
                                     ["Far", "[-1,0]", "a"], ["Zero", "[0,0]", "a"],
                                     ["Different space", "[1,0]", "b"], ["Different dimension", "[1]", "a"]], anchor: 0)
        guard lens.neighborhood.map(\.row) == [0, 1, 2], lens.points.map(\.row) == [0, 1, 2, 3],
              abs(lens.matrix[0][1] - 0.8) < 1e-8, lens.matrix[0][2] == -1, lens.variance > 0.999 else {
            throw DatabaseError(message: "Vector Lens comparison or projection fixture failed.")
        }
    }
}
