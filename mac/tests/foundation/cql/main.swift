import Foundation
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var truncated = false; var nullColumns: [Set<Int>] = []; var rowKeys: [[String]] = []
  func isNull(row: Int, column: Int) -> Bool { row < nullColumns.count && nullColumns[row].contains(column) } }
@main struct Harness { static func main() async {
  do { try CqlWorkspace.check(); print("mac CQL checks passed") } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
