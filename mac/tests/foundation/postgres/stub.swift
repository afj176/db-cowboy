import Foundation

// EngineCompletion's check reports through SqliteWorkspace.Failure; this harness leaves the SQLite workspace out.
enum SqliteWorkspace { struct Failure: LocalizedError { let errorDescription: String?; init(_ message: String) { errorDescription = message } } }
