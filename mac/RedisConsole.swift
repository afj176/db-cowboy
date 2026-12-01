import Foundation

/// The Redis command console (README, Redis console): a command line with completion from COMMAND LIST and syntax
/// help from COMMAND DOCS, run only when COMMAND INFO says the command reads. Anything the server flags as writing,
/// administrative or dangerous is refused before it is sent, as are commands that change or hold the connection.
/// Search commands (FT.*) always run on database 0, where Search indexes live.
enum RedisConsole {
    static let replyRows = 2000

    /// Commands that change or hold the connection; the console runs each command on its own.
    private static let connectionCommands: Set<String> = [
        "SELECT", "AUTH", "HELLO", "RESET", "QUIT", "MULTI", "EXEC", "DISCARD", "WATCH", "UNWATCH", "CLIENT", "READONLY", "READWRITE", "ASKING", "MONITOR", "SYNC", "PSYNC"
    ]

    struct Info: Sendable, Equatable {
        var name: String
        var flags: [String]
        var categories: [String]
        var firstKey: Int, lastKey: Int, step: Int
    }

    struct Run: Sendable {
        var line = ""
        var arguments: [String] = []
        var command: Info?
        var refused = ""
        var database = 0
        var reply = RedisNode.nilReply
        var milliseconds = 0.0
        var help = ""
    }

    /// The words of a command line as redis-cli reads them: separated by spaces, with "double quotes" (and \n, \t,
    /// \", \\ and \xHH escapes inside them) or 'single quotes' keeping spaces in a word.
    static func tokenize(_ line: String) throws -> [String] {
        let chars = Array(line)
        var words: [String] = []
        var i = 0
        while true {
            while i < chars.count && chars[i].isWhitespace { i += 1 }
            if i >= chars.count { return words }
            var word = ""
            while i < chars.count && !chars[i].isWhitespace {
                let c = chars[i]
                if c == "\"" || c == "'" {
                    let quote = c
                    i += 1
                    var closed = false
                    while i < chars.count {
                        if chars[i] == quote { closed = true; i += 1; break }
                        if quote == "\"" && chars[i] == "\\" && i + 1 < chars.count {
                            let e = chars[i + 1]
                            if e == "x" && i + 3 < chars.count, let hex = UInt32(String(chars[(i + 2)...(i + 3)]), radix: 16), let scalar = Unicode.Scalar(hex) {
                                word.append(Character(scalar)); i += 4; continue
                            }
                            switch e {
                            case "n": word.append("\n")
                            case "r": word.append("\r")
                            case "t": word.append("\t")
                            case "b": word.append("\u{08}")
                            case "a": word.append("\u{07}")
                            default: word.append(e)
                            }
                            i += 2
                            continue
                        }
                        if quote == "'" && chars[i] == "\\" && i + 1 < chars.count && chars[i + 1] == "'" { word.append("'"); i += 2; continue }
                        word.append(chars[i]); i += 1
                    }
                    if !closed { throw RedisFailure("A quoted word isn't closed.") }
                    continue
                }
                word.append(c)
                i += 1
            }
            words.append(word)
        }
    }

    /// COMMAND INFO's reply for one command: flags, ACL categories (Redis 6+) and where its keys are.
    static func parseInfo(_ reply: RedisNode) -> Info? {
        let parts = reply.all
        guard parts.count >= 6 else { return nil }
        return Info(name: parts[0].value, flags: parts[2].all.map { $0.value.lowercased() },
                    categories: parts.count > 6 ? parts[6].all.map { $0.value.lowercased() } : [],
                    firstKey: Int(parts[3].number), lastKey: Int(parts[4].number), step: Int(parts[5].number))
    }

    /// The name COMMAND INFO and DOCS know a command by: "xinfo|groups" for a container's subcommand.
    static func lookupName(_ arguments: [String], _ known: Set<String>) -> String {
        guard let first = arguments.first else { return "" }
        let name = first.lowercased()
        if arguments.count > 1 && known.contains(name + "|" + arguments[1].lowercased()) { return name + "|" + arguments[1].lowercased() }
        return name
    }

    /// Why the console won't send this command, or empty when it reads.
    static func refusal(_ shown: String, _ info: Info?) -> String {
        var name = shown.uppercased()
        let top = String(name.split(separator: "|", omittingEmptySubsequences: false).first ?? "")
        if connectionCommands.contains(top) {
            return "\(name.replacingOccurrences(of: "|", with: " ")) changes or holds the connection, and the console runs each command on its own. Change the database in the connection URI."
        }
        guard let info else { return "Redis doesn't know \(name.replacingOccurrences(of: "|", with: " ")), or this account may not look it up (COMMAND INFO)." }
        func has(_ flag: String) -> Bool { info.flags.contains(flag) }
        func within(_ category: String) -> Bool { info.categories.contains(category) }
        name = name.replacingOccurrences(of: "|", with: " ")
        if has("write") || within("@write") { return "\(name) writes data, and DB Cowboy only reads." }
        if has("admin") || within("@admin") || within("@dangerous") {
            let flagged = has("admin") || within("@admin") ? "admin" : "dangerous"
            return "\(name) is an administrative command (the server flags it \(flagged)), and DB Cowboy only reads. The Slow log and Cluster views read what they can of it."
        }
        if has("may_replicate") { return "\(name) may write or replicate (the server flags it may_replicate), and DB Cowboy only reads." }
        if has("pubsub") || within("@pubsub") { return "\(name) is a Pub/Sub command; the Pub/Sub view lists channels and listens on a connection of its own." }
        if has("blocking") || within("@blocking") { return "\(name) can block the connection; read streams and lists in the key inspector or the Streams view." }
        // A command that touches keys must be flagged readonly; EVAL and FCALL aren't, since their scripts may write.
        if !has("readonly") && (info.firstKey > 0 || has("movablekeys")) {
            return "\(name) touches keys but the server doesn't flag it readonly, so DB Cowboy doesn't send it." +
                (within("@scripting") ? " Scripts can run as reads with EVAL_RO or FCALL_RO." : "")
        }
        return ""
    }

    /// Search commands run on database 0: indexes cover it, and FT.SEARCH from another database damages the index.
    static func searchCommand(_ name: String) -> Bool { name.uppercased().hasPrefix("FT.") }

    private static func before(_ a: String, _ b: String) -> Bool { a.utf8.lexicographicallyPrecedes(b.utf8) }

    /// Completions for the line so far: command names for the first word, a container's subcommands for the second.
    /// known holds COMMAND LIST's names in lower case ("get", "xinfo|groups").
    static func complete(_ line: String, _ known: Set<String>, limit: Int = 12) -> [String] {
        let trimmed = String(line.drop(while: \.isWhitespace))
        let words = trimmed.split(separator: " ", omittingEmptySubsequences: false).map(String.init)
        if words.count == 1 {
            let prefix = words[0].lowercased()
            return known.filter { !$0.contains("|") && $0.hasPrefix(prefix) }.sorted(by: before).prefix(limit).map { $0.uppercased() }
        }
        if words.count == 2 {
            let container = words[0].lowercased() + "|"
            let prefix = words[1].lowercased()
            return known.filter { $0.hasPrefix(container + prefix) && !$0.hasSuffix("|help") }.sorted(by: before).prefix(limit)
                .map { words[0].uppercased() + " " + String($0.dropFirst(container.count)).uppercased() }
        }
        return []
    }

    /// One COMMAND DOCS argument as redis-cli shows it: [optional], a | b for one of, "x [x ...]" when repeated.
    private static func argument(_ argument: RedisNode) -> String {
        let type = argument.get("type").value
        let token = argument.get("token").value
        let flags = argument.get("flags").all.map(\.value)
        var inner: String
        switch type {
        case "pure-token": inner = token
        case "oneof": inner = argument.get("arguments").all.map { Self.argument($0) }.joined(separator: " | ")
        case "block": inner = argument.get("arguments").all.map { Self.argument($0) }.joined(separator: " ")
        default:
            let shown = argument.get("display_text").value
            inner = shown.isEmpty ? argument.get("name").value : shown
        }
        if type != "pure-token" && !token.isEmpty { inner = token + " " + inner }
        if type == "oneof" && !flags.contains("optional") { inner = "<" + inner + ">" }
        if flags.contains("multiple_token") {
            inner = "\(inner) [\(inner) ...]"
        } else if flags.contains("multiple") {
            inner = token.isEmpty ? "\(inner) [\(inner) ...]" : "\(inner) [\(String(inner.dropFirst(token.count + 1))) ...]"
        }
        return flags.contains("optional") ? "[" + inner + "]" : inner
    }

    /// Syntax help from a COMMAND DOCS reply (name, then its documentation): the usage line, the summary, and the
    /// version it arrived in.
    static func syntax(_ docs: RedisNode) -> String {
        let items = docs.all
        guard items.count >= 2 else { return "" }
        let name = items[0].value.replacingOccurrences(of: "|", with: " ").uppercased()
        let doc = items[1]
        let usage = ([name] + doc.get("arguments").all.map { argument($0) }).joined(separator: " ")
        let summary = doc.get("summary").value
        let since = doc.get("since").value
        return usage + (summary.isEmpty ? "" : " — " + summary) + (since.isEmpty ? "" : " (since \(since))")
    }

    struct Row: Sendable, Equatable {
        var path: String, kind: String, value: String
    }

    /// The reply as rows: one per value, nested arrays numbered 1.2.3, at most `replyRows`.
    static func rows(_ reply: RedisNode) -> [Row] {
        var rows: [Row] = []
        func walk(_ node: RedisNode, _ path: String) {
            if rows.count >= replyRows { return }
            if node.error { rows.append(Row(path: path, kind: "error", value: node.text ?? "")); return }
            if node.isNil { rows.append(Row(path: path, kind: "nil", value: "(nil)")); return }
            if let items = node.items {
                if items.isEmpty { rows.append(Row(path: path, kind: "array", value: "(empty)")) }
                for (i, item) in items.enumerated() { walk(item, path.isEmpty ? String(i + 1) : "\(path).\(i + 1)") }
                return
            }
            let text = node.text ?? ""
            rows.append(Row(path: path, kind: Int64(text) != nil ? "integer" : "text", value: text))
        }
        walk(reply, "")
        return rows
    }

    private static func count(_ node: RedisNode) -> Int { node.items.map { 1 + $0.reduce(0) { $0 + count($1) } } ?? 1 }

    static func report(_ run: Run) -> InsightReport {
        var name = run.arguments.first?.uppercased() ?? ""
        if run.command?.name.contains("|") == true && run.arguments.count > 1 { name += " " + run.arguments[1].uppercased() }
        let refused = !run.refused.isEmpty
        let shown = refused ? [] : rows(run.reply)
        var replyKind = ""
        if !refused {
            if run.reply.error { replyKind = "Error" } else if run.reply.isNil { replyKind = "Nil" }
            else if let items = run.reply.items { replyKind = "Array of \(RedisFigures.grouped(items.count))" } else { replyKind = "Value" }
        }
        let ranOn = refused ? "Not sent" : "db \(run.database)" + (searchCommand(name) && run.database == 0 ? " (Search indexes live in database 0)" : "")
        let facts = ServerFacts.kept([
            ("Command", name),
            ("Server flags", run.command?.flags.joined(separator: ", ") ?? ""),
            ("ACL categories", run.command?.categories.joined(separator: " ") ?? ""),
            ("Ran on", ranOn),
            ("Took", refused ? "" : String(format: "%.1f ms", run.milliseconds)),
            ("Reply", replyKind)
        ])
        let caption = refused ? "Refused: " + run.refused : run.help
        var table = Figures.table(["#", "Type", "Value"])
        for row in shown { RedisFigures.add(&table, [row.path, row.kind, row.value.count > 2000 ? String(row.value.prefix(2000)) + "…" : row.value]) }
        let note = count(run.reply) > replyRows ? "The first \(RedisFigures.grouped(replyRows)) values of the reply." : run.reply.error ? "Redis returned an error." : ""
        return InsightReport(facts: facts, figure: nil, caption: caption, sections: refused ? [] : [InsightSection(title: "Reply", note: note, table: table)])
    }
}
