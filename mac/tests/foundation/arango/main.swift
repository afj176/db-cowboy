import Foundation
struct DatabaseError: LocalizedError { let message: String; var errorDescription: String? { message } }
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var nullColumns: [Set<Int>] = []; func isNull(row: Int, column: Int) -> Bool { false } }
@main struct Harness { static func main() async { do { try ServerFacts.check(); try await ArangoWorkspace.check(); print("mac server and ArangoDB checks passed") } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
