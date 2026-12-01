import Foundation

// The PostgreSQL half of the app's --check (DBCowboy.swift), minus ProfilePasswords.checkFixture, which needs the
// macOS keychain. Database.check() reads DBCOWBOY_TEST_URL and the SSH variables, like the app.
@main struct Harness { static func main() async {
  do {
    try Database.check()
    try WorkspaceStore.check()
    try ResultChartModel.check()
    try ResultChartSVG.check()
    try SQLLanguage.check()
    try PlanSteps.check()
    try ServerFacts.check()
    try EngineCompletion.check()
    guard CellJSONPreview.check() else {
      throw DatabaseError(message: "JSON cell previews changed a token or accepted invalid JSON.")
    }
    try CommandSearch.check()
    try ExtensionGuide.check()
    try VectorLens.check()
    print("mac PostgreSQL checks passed")
  } catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
