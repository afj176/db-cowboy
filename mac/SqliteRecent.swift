import Foundation

/// A SQLite file opened recently: its path, its size when it was opened, and when.
struct SqliteRecentFile: Codable, Sendable, Equatable, Identifiable {
    var path: String
    var bytes: Int64
    var opened: Date
    var id: String { path }
}

/// Recent SQLite files (README, SQLite recent files), kept in sqlite-recent.json beside the saved connections in DB
/// Cowboy's local settings and nowhere else: the newest first, one entry per file, at most twelve. Saved connections
/// stay separate; a recent file that is also saved shows its saved name.
enum SqliteRecent {
    static let kept = 12

    /// The list with this file first; an earlier entry for the same path is replaced.
    static func add(_ list: [SqliteRecentFile], path: String, bytes: Int64, opened: Date) -> [SqliteRecentFile] {
        let rest = list.filter { $0.path != path }
        return Array(([SqliteRecentFile(path: path, bytes: bytes, opened: opened)] + rest).sorted { $0.opened > $1.opened }.prefix(kept))
    }

    /// "orders.db · 1.2 KB · today 14:05", with the saved name in front of the file name when it has one.
    static func label(_ file: SqliteRecentFile, now: Date, savedName: String? = nil) -> String {
        let name = (file.path as NSString).lastPathComponent
        let calendar = Calendar.current
        let time = DateFormatter()
        time.locale = Locale(identifier: "en_US_POSIX")
        time.dateFormat = "HH:mm"
        let when: String
        if calendar.isDate(file.opened, inSameDayAs: now) {
            when = "today " + time.string(from: file.opened)
        } else if let yesterday = calendar.date(byAdding: .day, value: -1, to: now), calendar.isDate(file.opened, inSameDayAs: yesterday) {
            when = "yesterday " + time.string(from: file.opened)
        } else {
            let day = DateFormatter()
            day.locale = Locale(identifier: "en_US_POSIX")
            day.dateFormat = calendar.component(.year, from: file.opened) == calendar.component(.year, from: now) ? "MMM d" : "MMM d, yyyy"
            when = day.string(from: file.opened)
        }
        let shown = savedName.map { $0.isEmpty || $0 == name ? name : "\($0) (\(name))" } ?? name
        return "\(shown) · \(Figures.bytes(Double(file.bytes))) · \(when)"
    }

    /// The file to open from a drop: the first dropped path that is a regular file, or nil when none is.
    static func dropped(_ paths: [String]) -> String? {
        paths.first { path in
            var directory: ObjCBool = false
            return !path.isEmpty && FileManager.default.fileExists(atPath: path, isDirectory: &directory) && !directory.boolValue
        }
    }
}
