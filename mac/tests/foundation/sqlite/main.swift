import Foundation
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var truncated = false; var nullColumns: [Set<Int>] = []; var rowKeys: [[String]] = []
  func isNull(row: Int, column: Int) -> Bool { row < nullColumns.count && nullColumns[row].contains(column) } }
@main struct Harness { static func main() async {
  do {
    try SqliteWorkspace.check()
    let tiles = Figures.squarify([("a",6.0),("b",6),("c",4),("d",3),("e",2),("f",2),("g",1)].map { Figures.Tile(label: $0.0, value: $0.1, role: "teal") }, total: 24, x: 0, y: 0, w: 600, h: 400)
    guard tiles.count == 7, abs(tiles.reduce(0) { $0 + $1.w * $1.h } - 240000) < 1, tiles.allSatisfy({ abs($0.w * $0.h - $0.tile.value / 24 * 240000) < 1 }) else { throw SqliteWorkspace.Failure("treemap") }
    let g = Figures.graph([.init(id: "a", label: "a", group: 0, center: true), .init(id: "b", label: "b", group: 1), .init(id: "c", label: "c", group: 1)], [.init(from: "a", to: "b", label: "e"), .init(from: "b", to: "c", label: "e")], width: 600, height: 400)
    print(g.marks.filter { $0.kind == "Dot" }.map { "\($0.key) \(Int($0.x)),\(Int($0.y))" })
    print("mac SQLite checks passed")
  } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
