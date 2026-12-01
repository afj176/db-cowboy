import Foundation

/// Reviewed typed edits on Redis (README, Redis), as windows/tests/DbCowboy.RedisChecks/EditChecks.cs checks them:
/// the pure rules always; against the fixture's edits:* keys in database 3 and the one-node cluster when
/// DBCOWBOY_TEST_EDITS=1. The writer (cowboy_writer, which may write only edits:*) is derived from the reader's address.
private struct RedisEditCheckFailure: LocalizedError {
    let errorDescription: String?
    init(_ detail: String) { errorDescription = "Redis edits: " + detail }
}

extension RedisWorkspace {
    private static func editRequire(_ condition: Bool, _ detail: @autoclosure () -> String) throws {
        if !condition { throw RedisEditCheckFailure(detail()) }
    }

    private static func b(_ text: String) -> Data { Data(text.utf8) }

    private static func draft(_ kind: RedisEditKind, _ key: String, part: String = "", value: String = "", index: Int64 = 0) -> RedisChange {
        var change = RedisChange(kind, b(key))
        change.part = b(part)
        change.value = b(value)
        change.index = index
        return change
    }

    /// The writer's address: the reader's, with the writer's name and password.
    static func editWriter(_ reader: String) throws -> String {
        guard var components = URLComponents(string: reader) else { throw RedisEditCheckFailure("The reader's address can't be read.") }
        components.user = "cowboy_writer"
        components.password = "cowboy-redis-writer"
        guard let text = components.string else { throw RedisEditCheckFailure("The writer's address can't be written.") }
        return text
    }

    /// The pure parts: conflicts between staged changes, the summary, the commands as the review shows them, SHA-256.
    static func checkEditsOffline() throws {
        var batch = RedisEditBatch()
        let added = [
            batch.add(draft(.hashSet, "h", part: "a"), cluster: false) == nil,
            batch.add(draft(.hashDelete, "h", part: "b"), cluster: false) == nil,
            batch.add(draft(.hashDelete, "h", part: "a"), cluster: false)?.contains("This field of h already has a pending change") == true,
            batch.add(draft(.expire, "h"), cluster: false) == nil,
            batch.add(draft(.persist, "h"), cluster: false)?.contains("pending TTL change") == true,
            batch.add(draft(.delete, "h"), cluster: false)?.contains("h already has a pending change") == true,
            batch.add(draft(.stringSet, "s"), cluster: false) == nil,
            batch.add(draft(.stringSet, "s"), cluster: false)?.hasPrefix("The value of s") == true,
            batch.add(draft(.rename, "r", part: "s"), cluster: false)?.contains("s already has a pending change") == true,
            batch.add(draft(.rename, "r", part: "r2"), cluster: false) == nil,
            batch.add(draft(.setAdd, "r2", part: "m"), cluster: false)?.contains("r2 already has a pending change") == true,
            batch.add(draft(.listSet, "l", index: 2), cluster: false) == nil,
            batch.add(draft(.listRemove, "l", index: 0), cluster: false) == nil,
            batch.add(draft(.listSet, "l", index: 1), cluster: false)?.contains("Positions in l shift") == true,
            batch.add(draft(.listPushLeft, "l"), cluster: false)?.contains("Positions in l shift") == true,
            batch.add(draft(.listPushRight, "l"), cluster: false) == nil,
            batch.add(draft(.jsonSet, "j", part: "$.route"), cluster: false) == nil,
            batch.add(draft(.jsonSet, "j", part: "$.route.to"), cluster: false)?.contains("overlaps") == true,
            batch.add(draft(.jsonSet, "j", part: "$.router"), cluster: false) == nil
        ]
        try editRequire(!added.contains(false), "Staging rules were wrong: \(added)")
        try editRequire(batch.summary == "10 pending changes · 6 keys · nothing has been written yet", "The summary was wrong: \(batch.summary)")
        var cluster = RedisEditBatch()
        var fresh = RedisEditBatch()
        let slots = [
            cluster.add(draft(.setAdd, "edits:{t}:a", part: "m"), cluster: true) == nil,
            cluster.add(draft(.setAdd, "edits:{t}:b", part: "m"), cluster: true) == nil,
            cluster.add(draft(.setAdd, "edits:other", part: "m"), cluster: true) == RedisEdits.slotRule,
            fresh.add(draft(.rename, "edits:a", part: "edits:b"), cluster: true) == RedisEdits.slotRule
        ]
        try editRequire(!slots.contains(false), "The cluster slot rule was wrong.")
        var full = RedisEditBatch()
        for _ in 0..<RedisEditBatch.limit { _ = full.add(draft(.listPushRight, "l"), cluster: false) }
        try editRequire(full.add(draft(.listPushRight, "l"), cluster: false)?.contains("at most 1,000") == true, "A batch took more than 1,000 changes.")
        var removal = draft(.listRemove, "edits:list", index: 0)
        removal.marker = b("dbcowboy:removing:x")
        var binary = draft(.stringSet, "k")
        binary.value = Data([0xFF, 0x00, 34])
        var stream = draft(.streamAdd, "s")
        stream.fields = [RedisField(field: b("a"), value: b("1\n2"))]
        let removalShown = try RedisEdits.commands(removal).map(RedisEdits.show)
        try editRequire(removalShown == [#"LSET "edits:list" "0" "dbcowboy:removing:x""#, #"LREM "edits:list" "1" "dbcowboy:removing:x""#],
                        "List removal commands were wrong: \(removalShown)")
        let binaryShown = try RedisEdits.show(RedisEdits.commands(binary)[0])
        let streamShown = try RedisEdits.show(RedisEdits.commands(stream)[0])
        try editRequire(binaryShown == #"SET "k" "\xFF\x00\"" "KEEPTTL""#, "Binary quoting was wrong: \(binaryShown)")
        try editRequire(streamShown == #"XADD "s" "*" "a" "1\n2""#, "Stream quoting was wrong: \(streamShown)")
        let fields = RedisEdits.parseFields("a=1\nb = two\n\n")
        let badFields = RedisEdits.parseFields("novalue")
        let ttl = RedisEdits.parseTtl("1.5")
        let parsing = [
            RedisEdits.quote(b(String(repeating: "x", count: 2000))).hasSuffix("… (2,000 bytes)"),
            RedisEdits.checkScore("2.5") == nil, RedisEdits.checkScore("-inf") == nil,
            RedisEdits.checkScore("nan") != nil, RedisEdits.checkScore("x") != nil,
            RedisEdits.checkJson(#"{"a":1}"#) == nil, RedisEdits.checkJson("{a:1}") != nil,
            RedisEdits.jsonParent("$.route.to") == "$.route", RedisEdits.jsonParent("$[0]") == nil, RedisEdits.jsonParent("$.a b") == nil,
            fields.problem == nil, fields.fields.count == 2, fields.fields.last?.value == b(" two"),
            badFields.fields.isEmpty, badFields.problem != nil,
            ttl.problem == nil, ttl.milliseconds == 1500, RedisEdits.parseTtl("0").problem != nil,
            RedisEdits.sha256(Data()) == "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855",
            RedisEdits.sha256(b("abc")) == "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
            RedisEdits.sha256(b(String(repeating: "a", count: 1000))) == "41EDECE42D63E8D9BF515A9BA6932E1C20CBC9F5A5D134645ADB5DB1B9737EA3",
            RedisEdits.actions(for: "hash").map(\.title) == ["Set field…", "Delete field", "Set TTL…", "Remove TTL", "Rename…", "Delete key"]
        ]
        try editRequire(!parsing.contains(false), "Commands, quoting, input parsing or SHA-256 were wrong: \(parsing)")
    }

    private static func editsReset(_ writer: RedisWorkspace, json: Bool) async throws {
        try await writer.withConnection { wire in
            var cursor = "0"
            var found: [Data] = []
            repeat {
                let page = try await wire.pipeline([["SCAN", cursor, "MATCH", "edits:*", "COUNT", "1000"].map { Data($0.utf8) }])[0]
                let (next, keys) = try scanParts(page)
                cursor = next
                found += try keys.map { try $0.bytes() }
            } while cursor != "0"
            var commands: [[Data]] = found.map { [Data("DEL".utf8), $0] }
            let seed: [[String]] = [
                ["SET", "edits:string", "first draft"],
                ["HSET", "edits:hash", "state", "received", "destination", "Boise"],
                ["RPUSH", "edits:list", "Portland", "Boise", "Ogden"],
                ["SADD", "edits:set", "cold", "dry"],
                ["ZADD", "edits:zset", "1", "normal", "2", "rush"],
                ["XADD", "edits:stream", "1-1", "state", "received"],
                ["SET", "edits:expiring", "soon", "EX", "86400"]]
            commands += seed.map { $0.map { Data($0.utf8) } }
            if json { commands.append(["JSON.SET", "edits:json", "$", #"{"name":"Durango","route":{"from":"Boise"},"stops":[1,2]}"#].map { Data($0.utf8) }) }
            let replies = try await wire.pipeline(commands)
            for reply in replies { if case .failure(let detail) = reply { throw RedisEditCheckFailure("The edits:* keys couldn't be reset: \(detail)") } }
        }
    }

    private static func editsRaw(_ writer: RedisWorkspace, _ command: [String]) async throws -> RedisReply {
        try await writer.withConnection { wire in try await wire.pipeline([command.map { Data($0.utf8) }])[0] }
    }

    private static func rawText(_ reply: RedisReply) -> String { text(reply, raw: true) }

    static func checkEdits(reader: String, cluster: String?, makeTransport: @escaping TransportFactory) async throws {
        let writerAddress = try editWriter(reader)
        let session = try RedisWorkspace(address: writerAddress, makeTransport: makeTransport)
        try editRequire(session.settings.user == "cowboy_writer" && session.settings.database == 3, "The writer's address was derived wrongly: \(writerAddress)")
        let browsing = try RedisWorkspace(address: reader, makeTransport: makeTransport)
        let json = try await browsing.modules().modules.contains { $0.name == "ReJSON" }
        try await editsReset(session, json: json)
        func stage(_ change: RedisChange) async throws -> RedisChange { try await session.stageEdit(change) }
        func refused(_ change: RedisChange, _ expected: String) async throws {
            do {
                _ = try await stage(change)
            } catch let error as RedisFailure {
                try editRequire(error.errorDescription?.contains(expected) == true, "Staging \(change.kind) was refused with: \(error.errorDescription ?? "")")
                return
            }
            throw RedisEditCheckFailure("Staging \(change.kind) was accepted.")
        }

        // Batch 1: an edit of every kind that keeps the key.
        var batch = RedisEditBatch()
        func add(_ change: RedisChange) async throws {
            let staged = try await stage(change)
            try editRequire(batch.add(staged, cluster: false) == nil, "\(change.kind) wasn't staged.")
        }
        let prefills = [
            try await session.editText(.stringSet, key: b("edits:string"), part: Data(), index: 0) == "first draft",
            try await session.editText(.hashSet, key: b("edits:hash"), part: b("state"), index: 0) == "received",
            try await session.editText(.listSet, key: b("edits:list"), part: Data(), index: 1) == "Boise",
            try await session.editText(.zsetAdd, key: b("edits:zset"), part: b("rush"), index: 0) == "2"
        ]
        try editRequire(!prefills.contains(false), "The values the edit dialogs start from were wrong: \(prefills)")
        try await add(draft(.stringSet, "edits:string", value: "second draft"))
        var expire = draft(.expire, "edits:string")
        expire.milliseconds = 600_000
        try await add(expire)
        try await add(draft(.hashSet, "edits:hash", part: "state", value: "shipped"))
        try await add(draft(.hashSet, "edits:hash", part: "carrier", value: "Union Pacific"))
        try await add(draft(.hashDelete, "edits:hash", part: "destination"))
        try await add(draft(.listSet, "edits:list", value: "Twin Falls", index: 1))
        try await add(draft(.listPushRight, "edits:list", value: "Reno"))
        try await add(draft(.listPushLeft, "edits:list", value: "Seattle"))
        try await add(draft(.setAdd, "edits:set", part: "frozen"))
        try await add(draft(.setRemove, "edits:set", part: "dry"))
        var rush = draft(.zsetAdd, "edits:zset", part: "rush")
        rush.score = "5"
        try await add(rush)
        var express = draft(.zsetAdd, "edits:zset", part: "express")
        express.score = "-inf"
        try await add(express)
        try await add(draft(.zsetRemove, "edits:zset", part: "normal"))
        var entry = draft(.streamAdd, "edits:stream")
        entry.fields = [RedisField(field: b("state"), value: b("shipped")), RedisField(field: b("by"), value: b("rail"))]
        try await add(entry)
        try await add(draft(.streamDelete, "edits:stream", part: "1-1"))
        try await add(draft(.persist, "edits:expiring"))
        if json {
            let name = try await session.editText(.jsonSet, key: b("edits:json"), part: b("$.name"), index: 0)
            try editRequire(name == "\"Durango\"", "The JSON value to edit was read wrongly: \(name ?? "nil")")
            try await add(draft(.jsonSet, "edits:json", part: "$.name", value: "\"Ouray\""))
            try await add(draft(.jsonSet, "edits:json", part: "$.route.to", value: #"{"city":"Reno"}"#))
            try await refused(draft(.jsonSet, "edits:json", part: "$.nowhere.deeper", value: "1"), "isn't an object")
            try await refused(draft(.jsonSet, "edits:json", part: "$.name", value: "{bad"), "isn't valid JSON")
        }
        let changes = batch.changes
        let first = changes[0]
        let firstCommands = try RedisEdits.commands(changes[2]).map(RedisEdits.show)
        let described = [
            first.before == "\"first draft\"", RedisEdits.describe(first) == "Value: \"first draft\" → \"second draft\"",
            changes[2].before == "\"received\"", changes[3].before == "(new field)",
            changes[5].before == "\"Boise\"", changes[10].before == "2", changes[11].before == "(new member)",
            changes[14].before.contains("state = received"), changes[15].before.hasPrefix("expires in"),
            firstCommands == [#"HSET "edits:hash" "state" "shipped""#],
            first.original.type == "string", first.original.digest.count == 64, first.caption(1) == "1. Set value · edits:string"
        ]
        try editRequire(!described.contains(false), "Staged changes were described wrongly: \(described) \(changes.map(\.before))")
        // What can't be staged: a missing field or member, a list position past the end, a wrong type, a rename onto a key.
        try await refused(draft(.hashDelete, "edits:hash", part: "nothing"), "has no field")
        try await refused(draft(.setAdd, "edits:set", part: "cold"), "already a member")
        try await refused(draft(.listSet, "edits:list", value: "x", index: 3), "has no element 4")
        try await refused(draft(.hashSet, "edits:string", part: "x", value: "y"), "not a hash")
        var lots = draft(.zsetAdd, "edits:zset", part: "x")
        lots.score = "lots"
        try await refused(lots, "isn't a score")
        try await refused(draft(.rename, "edits:set", part: "edits:hash"), "already exists")
        var existing = draft(.create, "edits:hash", value: "x")
        existing.type = "string"
        try await refused(existing, "already exists")
        try await refused(draft(.persist, "edits:hash"), "no expiration")
        try await refused(draft(.stringSet, "edits:missing", value: "x"), "doesn't exist")

        // The reader may stage but not apply: its apply is refused and writes nothing.
        let attempt = try await browsing.stageEdit(draft(.stringSet, "edits:string", value: "reader"))
        do {
            try await browsing.applyEdits([attempt])
            throw RedisEditCheckFailure("The reader applied a change.")
        } catch let error as RedisFailure {
            let message = error.errorDescription ?? ""
            try editRequire(message.hasPrefix("This account can't write edits:string") && message.contains("Nothing was written"), "The reader's refusal was: \(message)")
        }
        try await session.applyEdits(batch.changes)
        func entries(_ key: String) async throws -> [String] {
            try await session.inspect(b(key), filter: "*", cursor: "0").entries.map { "\($0.name)=\($0.value)" }
        }
        let stringRead = try await session.inspect(b("edits:string"), filter: "*", cursor: "0")
        let expiring = try await session.inspect(b("edits:expiring"), filter: "*", cursor: "0")
        try editRequire(stringRead.entries.first?.value == "second draft" && stringRead.ttl > 590_000 && stringRead.ttl <= 600_000 && expiring.ttl == -1,
                        "The string or TTL edits weren't written.")
        let hash = try await entries("edits:hash").sorted()
        let list = try await entries("edits:list")
        let set = try await entries("edits:set").map { String($0[$0.index(after: $0.firstIndex(of: "=")!)...]) }.sorted()
        let zset = try await entries("edits:zset")
        try editRequire(hash == ["carrier=Union Pacific", "state=shipped"] && list == ["1=Seattle", "2=Portland", "3=Twin Falls", "4=Ogden", "5=Reno"] &&
                        set == ["cold", "frozen"] && zset == ["express=-inf", "rush=5"],
                        "Hash, list, set or sorted set edits weren't written: \(hash) \(list) \(set) \(zset)")
        let stream = try await session.inspect(b("edits:stream"), filter: "*", cursor: "0")
        try editRequire(stream.count == 1 && stream.entries.first?.value == "state = shipped · by = rail", "The stream edits weren't written.")
        if json {
            let document = try await entries("edits:json")
            try editRequire(document.contains(#"$.name="Ouray""#) && document.contains(#"$.route.to.city="Reno""#) && document.contains(#"$.route.from="Boise""#),
                            "The JSON edits weren't written: \(document)")
        }

        // A conflict: someone else changes a staged key before apply. Nothing is written, and the other write stays.
        let conflicting = [try await stage(draft(.hashSet, "edits:hash", part: "state", value: "lost")),
                           try await stage(draft(.stringSet, "edits:string", value: "ours"))]
        if case .failure(let detail) = try await editsRaw(session, ["SET", "edits:string", "theirs", "KEEPTTL"]) {
            throw RedisEditCheckFailure("The concurrent write failed: \(detail)")
        }
        do {
            try await session.applyEdits(conflicting)
            throw RedisEditCheckFailure("A conflicting batch was applied.")
        } catch let error as RedisFailure {
            let message = error.errorDescription ?? ""
            try editRequire(message.hasPrefix("edits:string changed after the change was staged") && message.contains("Nothing was written"), "The conflict said: \(message)")
        }
        let theirs = rawText(try await editsRaw(session, ["GET", "edits:string"]))
        let state = rawText(try await editsRaw(session, ["HGET", "edits:hash", "state"]))
        try editRequire(theirs == "theirs" && state == "shipped", "A conflicting batch wrote something.")
        // A key that is deleted and recreated as another type is a conflict too.
        let retyped = try await stage(draft(.setAdd, "edits:set", part: "late"))
        _ = try await editsRaw(session, ["DEL", "edits:set"])
        _ = try await editsRaw(session, ["RPUSH", "edits:set", "now a list"])
        do {
            try await session.applyEdits([retyped])
            throw RedisEditCheckFailure("A change to a retyped key was applied.")
        } catch let error as RedisFailure {
            try editRequire(error.errorDescription?.contains("it was a set when staged and is a list now") == true, "The retyped conflict said: \(error.errorDescription ?? "")")
        }

        // Batch 2: remove a list element by position, rename, delete, and create a key of each type.
        var second = RedisEditBatch()
        func add2(_ change: RedisChange) async throws {
            let staged = try await stage(change)
            try editRequire(second.add(staged, cluster: false) == nil, "\(change.kind) wasn't staged in the second batch.")
        }
        func create(_ key: String, _ type: String, part: String = "", value: String = "", score: String = "") -> RedisChange {
            var change = draft(.create, key, part: part, value: value)
            change.type = type
            change.score = score
            return change
        }
        try await add2(draft(.listRemove, "edits:list", index: 2))
        try await add2(draft(.rename, "edits:hash", part: "edits:renamed"))
        try await add2(draft(.delete, "edits:zset"))
        try await add2(create("edits:new:string", "string", value: "hello"))
        try await add2(create("edits:new:hash", "hash", part: "a", value: "1"))
        try await add2(create("edits:new:list", "list", value: "first"))
        try await add2(create("edits:new:set", "set", part: "one"))
        try await add2(create("edits:new:zset", "zset", part: "one", score: "1.5"))
        var newStream = create("edits:new:stream", "stream")
        newStream.fields = [RedisField(field: b("state"), value: b("new"))]
        try await add2(newStream)
        if json { try await add2(create("edits:new:json", "ReJSON-RL", value: #"{"fresh":true}"#)) }
        let renameShown = try RedisEdits.commands(second.changes[1]).map(RedisEdits.show)
        try editRequire(second.changes[0].before == "\"Twin Falls\"" && second.changes[1].destination == .missing &&
                        renameShown == [#"RENAME "edits:hash" "edits:renamed""#], "The second batch was staged wrongly.")
        try await session.applyEdits(second.changes)
        let afterList = try await entries("edits:list")
        let renamed = try await entries("edits:renamed").sorted()
        var jsonType = "ReJSON-RL"
        if json { jsonType = try await session.inspect(b("edits:new:json"), filter: "*", cursor: "0").type }
        let gone = [try await session.inspect(b("edits:hash"), filter: "*", cursor: "0").type == "none",
                    try await session.inspect(b("edits:zset"), filter: "*", cursor: "0").type == "none"]
        let created = [
            try await entries("edits:new:string") == ["Value=hello"], try await entries("edits:new:hash") == ["a=1"],
            try await entries("edits:new:list") == ["1=first"], try await entries("edits:new:zset") == ["one=1.5"],
            try await session.inspect(b("edits:new:set"), filter: "*", cursor: "0").type == "set",
            try await session.inspect(b("edits:new:stream"), filter: "*", cursor: "0").count == 1,
            jsonType == "ReJSON-RL"
        ]
        try editRequire(afterList == ["1=Seattle", "2=Portland", "3=Ogden", "4=Reno"] && renamed == ["carrier=Union Pacific", "state=shipped"] &&
                        !gone.contains(false) && !created.contains(false), "The second batch wasn't written: \(afterList) \(renamed) \(gone) \(created)")
        // Outside edits:* the writer can't write (a change the reader staged there is refused).
        let outside = try await browsing.stageEdit(draft(.stringSet, "shipment:summary", value: "changed"))
        do {
            try await session.applyEdits([outside])
            throw RedisEditCheckFailure("The writer wrote outside edits:*.")
        } catch let error as RedisFailure where error.errorDescription?.hasPrefix("This account can't write shipment:summary") == true {}
        try await editsReset(session, json: json)

        if let cluster { try await checkEditsCluster(cluster, makeTransport: makeTransport) }
    }

    /// A one-node cluster: a batch in one slot applies; a key in another slot can't join it.
    private static func checkEditsCluster(_ reader: String, makeTransport: @escaping TransportFactory) async throws {
        let node = try RedisWorkspace(address: try editWriter(reader), makeTransport: makeTransport)
        let keys = ["edits:{crate}:a", "edits:{crate}:b", "edits:other"]
        // One DEL per key: a DEL of keys in different slots is refused (CROSSSLOT).
        for key in keys { _ = try await editsRaw(node, ["DEL", key]) }
        do {
            let clustered = try await node.clusterMode()
            try editRequire(clustered, "The cluster writer didn't connect to a cluster node.")
            _ = try await editsRaw(node, ["SADD", "edits:{crate}:a", "one"])
            _ = try await editsRaw(node, ["SET", "edits:other", "x"])
            var batch = RedisEditBatch()
            var create = draft(.create, "edits:{crate}:b", value: "b")
            create.type = "string"
            let other = try await node.stageEdit(draft(.stringSet, "edits:other", value: "y"))
            let added = [
                batch.add(try await node.stageEdit(draft(.setAdd, "edits:{crate}:a", part: "two")), cluster: true) == nil,
                batch.add(try await node.stageEdit(create), cluster: true) == nil,
                batch.add(other, cluster: true) == RedisEdits.slotRule
            ]
            try editRequire(!added.contains(false), "The cluster batch didn't keep to one slot: \(added)")
            do {
                try await node.applyEdits(batch.changes + [other])
                throw RedisEditCheckFailure("A batch across slots was applied.")
            } catch let error as RedisFailure where error.errorDescription?.contains("one hash slot") == true && error.errorDescription?.contains("Nothing was written") == true {}
            try await node.applyEdits(batch.changes)
            let count = try await editsRaw(node, ["SCARD", "edits:{crate}:a"])
            let made = rawText(try await editsRaw(node, ["GET", "edits:{crate}:b"]))
            let kept = rawText(try await editsRaw(node, ["GET", "edits:other"]))
            var two = false
            if case .number(2) = count { two = true }
            try editRequire(two && made == "b" && kept == "x", "The cluster batch wasn't written as staged.")
            do {
                _ = try await node.stageEdit(draft(.rename, "edits:{crate}:a", part: "edits:elsewhere"))
                throw RedisEditCheckFailure("A cross-slot rename was staged.")
            } catch let error as RedisFailure where error.errorDescription?.contains("same hash slot") == true {}
        } catch {
            for key in keys { _ = try? await editsRaw(node, ["DEL", key]) }
            throw error
        }
        for key in keys { _ = try await editsRaw(node, ["DEL", key]) }
    }
}
