import Foundation
struct DatabaseError: LocalizedError { let message: String; var errorDescription: String? { message } }
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var nullColumns: [Set<Int>] = []; func isNull(row: Int, column: Int) -> Bool { false } }
@main struct Harness { static func main() async { do { try ServerFacts.check(); try await ArangoWorkspace.check(); print("mac server and ArangoDB checks passed")
  // Reviewed document edits (DBCOWBOY_TEST_EDITS=1) on cowboy_edits, through the writer and the read-only reader.
  let environment = ProcessInfo.processInfo.environment
  if environment["DBCOWBOY_TEST_EDITS"] == "1", let uri = environment["DBCOWBOY_TEST_ARANGO_URI"] { print(try await ArangoEditChecks.run(uri)) } } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
