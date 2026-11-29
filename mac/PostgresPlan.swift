import Foundation

struct PostgresPlan: Sendable {
    struct Operator: Identifiable, Sendable {
        let id: Int
        let name: String
        let relation: String?
        let rows: String?
        let cost: Double?
        let details: String
        let children: [Operator]?

        var title: String { relation.map { "\(name) · \($0)" } ?? name }
    }

    let id = UUID()
    let raw: String
    let roots: [Operator]

    init(raw: String) {
        self.raw = raw
        guard !raw.isEmpty, raw.utf8.count <= 8 * 1024 * 1024,
              let document = try? JSONSerialization.jsonObject(with: Data(raw.utf8)) as? [[String: Any]] else {
            roots = []
            return
        }
        var nextID = 0
        func parse(_ value: Any?, depth: Int) -> Operator? {
            guard depth < 128, nextID < 5000, var item = value as? [String: Any],
                  let name = item["Node Type"] as? String, !name.isEmpty else { return nil }
            let id = nextID
            nextID += 1
            var children: [Operator] = []
            if let nested = item.removeValue(forKey: "Plans") {
                guard let array = nested as? [Any] else { return nil }
                for value in array {
                    guard let child = parse(value, depth: depth + 1) else { return nil }
                    children.append(child)
                }
            }
            guard let detailData = try? JSONSerialization.data(withJSONObject: item, options: [.prettyPrinted, .sortedKeys]) else {
                return nil
            }
            return Operator(id: id, name: name, relation: item["Relation Name"] as? String,
                            rows: (item["Plan Rows"] as? NSNumber)?.stringValue,
                            cost: (item["Total Cost"] as? NSNumber)?.doubleValue,
                            details: String(decoding: detailData, as: UTF8.self),
                            children: children.isEmpty ? nil : children)
        }
        var parsed: [Operator] = []
        for entry in document {
            guard let root = parse(entry["Plan"], depth: 0) else {
                roots = []
                return
            }
            parsed.append(root)
        }
        roots = parsed
    }
}
