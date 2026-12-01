import CWriter
import Foundation
struct DatabaseError: LocalizedError { let message: String; var errorDescription: String? { message } }
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var truncated = false; var nullColumns: [Set<Int>] = []
  func isNull(row: Int, column: Int) -> Bool { false } }
@main struct Harness { static func main() async {
  do {
    try MongoWorkspace.check()
    print("mac MongoDB checks passed")
    // Change stream events on Atlas local: the harness writes through its own client; the app's stream only reads.
    if let replica = ProcessInfo.processInfo.environment["DBCOWBOY_MONGO_SEARCH_URI"], !replica.isEmpty {
      let session = try MongoWorkspace(address: replica, database: "cowboy_extras")
      let watcher = MongoChangeWatcher()
      let first = try watcher.read(session, collection: "dispatch", wanted: true)
      guard first.watching, !first.unavailable else { throw DatabaseError(message: "The watcher did not start: \(first.report.caption)") }
      var writer = replica
      if let scheme = writer.range(of: "//"), let at = writer.range(of: "@") { writer.removeSubrange(scheme.upperBound..<at.upperBound) }
      let id = "check-\(Int(Date().timeIntervalSince1970 * 1000))"
      guard harness_write(writer, "cowboy_extras", "dispatch", 0, "{\"_id\": \"\(id)\", \"qty\": 1, \"note\": \"x\"}", nil),
            harness_write(writer, "cowboy_extras", "dispatch", 1, "{\"_id\": \"\(id)\"}", #"{"$set": {"qty": 2, "status": "packed"}, "$unset": {"note": ""}}"#),
            harness_write(writer, "cowboy_extras", "dispatch", 2, "{\"_id\": \"\(id)\"}", nil) else { throw DatabaseError(message: "The harness could not write.") }
      var rows: [[String]] = []
      for _ in 0..<15 {
        let read = try watcher.read(session, collection: "dispatch", wanted: true)
        rows = read.report.sections[0].table.rows.filter { $0[2] == id }
        if rows.count >= 3 { break }
      }
      guard rows.map({ $0[1] }) == ["delete", "update", "insert"], rows[1][3] == "qty, status; removed note", rows[2][3] == "qty, note",
            rows.allSatisfy({ !$0[0].isEmpty }) else { throw DatabaseError(message: "The change stream was wrong: \(rows)") }
      let stopped = try watcher.read(session, collection: "dispatch", wanted: false)
      guard !stopped.watching, stopped.report.facts.contains(where: { $0.name == "Status" && $0.value == "Stopped" }) else { throw DatabaseError(message: "Stop did not stop.") }
      print("mac MongoDB change stream checks passed")
    }
    // Reviewed document edits (DBCOWBOY_TEST_EDITS=1): on the standalone server (one by one, the reader refused) and on
    // Atlas local (one transaction).
    let environment = ProcessInfo.processInfo.environment
    if environment["DBCOWBOY_TEST_EDITS"] == "1", let uri = environment["DBCOWBOY_TEST_MONGO_URI"] {
      print(try await MongoEditChecks.run(uri, refusal: true))
      if let atlas = environment["DBCOWBOY_MONGO_SEARCH_URI"], !atlas.isEmpty { print(try await MongoEditChecks.run(atlas, refusal: false)) }
    }
  } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
