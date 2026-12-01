import CWriter
import Foundation

/// Reviewed document edits on cowboy_edits (.github/fixtures/mongo-edits.js), run when DBCOWBOY_TEST_EDITS=1, as the
/// Windows checks do (DbCowboy.MongoChecks/EditChecks.cs). The writer's address is the reader's with cowboy_writer /
/// cowboy-mongo-writer and database cowboy_edits. On a replica set (Atlas local) a batch is one transaction; on a
/// standalone server it applies one by one and stops at a conflict.
enum MongoEditChecks {
    typealias JSON = DocumentEdits.JSON

    static func require(_ condition: Bool, _ detail: @autoclosure () -> String) throws {
        if !condition { throw DatabaseError(message: "Document edits: " + detail()) }
    }

    static func derive(_ uri: String, user: String, password: String, database: String) -> String {
        var parts = URLComponents(string: uri)!
        parts.user = user
        parts.password = password
        parts.path = "/" + database
        return parts.string!
    }

    static let saddle = #"{"_id":{"$oid":"650000000000000000000001"},"name":"Saddle","price":{"$numberDecimal":"19.99"},"count":{"$numberInt":"3"},"serial":{"$numberLong":"9007199254740993"},"weight":{"$numberDouble":"2.5"},"shipped":{"$date":{"$numberLong":"1709288130125"}},"tags":["leather","brown"],"dims":{"w":{"$numberDouble":"40"},"h":{"$numberDouble":"30"},"unit":"cm"},"tag":{"$binary":{"base64":"AP8Q","subType":"00"}},"active":true,"note":null}"#
    static let lasso = #"{"_id":{"$oid":"650000000000000000000002"},"name":"Lasso","price":{"$numberDecimal":"5.00"},"count":{"$numberInt":"1"},"serial":{"$numberLong":"12"},"weight":{"$numberDouble":"0.1"},"shipped":{"$date":{"$numberLong":"1709366400000"}},"tags":[],"dims":{"length":{"$numberDouble":"12"}},"active":false}"#

    static func command(_ writer: String, _ json: String) throws {
        guard harness_command(writer, "cowboy_edits", json) else { throw DatabaseError(message: "Document edits: the writer's command failed: \(json)") }
    }

    /// The fixture's documents again, through the writer.
    static func reset(_ writer: String) throws {
        for collection in ["items", "notes"] { try command(writer, #"{"delete":"\#(collection)","deletes":[{"q":{},"limit":0}]}"#) }
        try command(writer, #"{"insert":"items","documents":[\#(saddle),\#(lasso),{"_id":"spurs","name":"Spurs","count":{"$numberInt":"2"}},{"_id":{"$numberInt":"7"},"name":"Hat","sizes":[{"$numberInt":"6"},{"$numberInt":"7"}]}]}"#)
        try command(writer, #"{"insert":"notes","documents":[{"_id":"welcome","body":"Howdy","at":{"$date":"2024-01-01T00:00:00Z"}}]}"#)
    }

    /// The document with members set (a nil value removes the member); a path like ["dims", "w"] reaches inside.
    static func setting(_ document: JSON, _ path: [String], _ value: JSON?) -> JSON {
        guard var members = document.members, let name = path.first else { return document }
        let index = members.firstIndex { $0.name == name }
        if path.count > 1, let index {
            members[index].value = setting(members[index].value, Array(path.dropFirst()), value)
        } else if let value {
            if let index { members[index].value = value } else { members.append(.init(name: name, value: value)) }
        } else if let index {
            members.remove(at: index)
        }
        return .object(members)
    }

    static func edited(_ session: MongoWorkspace, _ collection: DocumentEdits.Collection, _ key: String,
                     _ changes: [([String], JSON?)]) async throws -> DocumentEdits.Change {
        let snapshot = try await session.snapshotDocument(collection, kind: .edit, key: key)
        var document = try JSON.parse(snapshot.originalShown!)
        for (path, value) in changes { document = setting(document, path, value) }
        return try session.checkDocument(collection, original: snapshot, text: document.compact)
    }

    static func refused(_ what: String, _ expected: String, _ action: () throws -> Void) throws {
        do { try action() }
        catch {
            try require(error.localizedDescription.contains(expected), "\(what) was refused with the wrong message: \(error.localizedDescription)")
            return
        }
        throw DatabaseError(message: "Document edits: \(what) was not refused.")
    }

    static func fails(_ what: String, _ apply: () async throws -> Void) async throws -> DocumentEdits.ApplyFailure {
        do { try await apply() }
        catch let failure as DocumentEdits.ApplyFailure { return failure }
        throw DatabaseError(message: "Document edits: \(what) was applied.")
    }

    /// The writer's view of one document, as canonical Extended JSON.
    static func stored(_ session: MongoWorkspace, _ collection: String, _ filter: String) throws -> [JSON] {
        try session.read(collection: collection, query: filter, mode: .find).documents.map { try JSON.parse($0.json) }
    }

    static func key(_ id: String) -> String { MongoWorkspace.documentKey(#"{"_id":\#(id)}"#)! }

    static func run(_ readerUri: String, refusal: Bool) async throws -> String {
        let writerUri = derive(readerUri, user: "cowboy_writer", password: "cowboy-mongo-writer", database: "cowboy_edits")
        try reset(writerUri)
        let session = try MongoWorkspace(address: writerUri, database: "cowboy_edits")
        let catalog = try session.collections().map(\.name)
        try require(Array(catalog.prefix(3)) == ["item_names", "items", "notes"], "cowboy_edits is not the fixture's database: \(catalog)")
        let atomic = try await session.nonAtomicReason() == nil

        // What can be edited, and why not.
        let items = try await session.inspectDocumentEdits("items")
        let notes = try await session.inspectDocumentEdits("notes")
        let view = try await session.inspectDocumentEdits("item_names")
        let system = try await session.inspectDocumentEdits("system.views")
        try require(items.editable && notes.editable, "items or notes was not editable.")
        try require(!view.editable && view.readOnlyReason.contains("is a view"), "The view was not refused: \(view.readOnlyReason)")
        try require(!system.editable && system.readOnlyReason.contains("system collection"), "A system collection was not refused.")

        // An edit: the field diff, BSON types kept for untouched fields, and the exact operation.
        let saddleKey = key(#"{"$oid":"650000000000000000000001"}"#)
        let edit = try await edited(session, items, saddleKey, [
            (["name"], .string("Saddle II")), (["count"], .number("4")), (["note"], nil), (["color"], .string("brown")),
            (["dims", "w"], .number("41.0")), (["serial"], .number("5"))
        ])
        let diff = edit.diff().map(\.text)
        try require(diff == ["~ name: \"Saddle\" → \"Saddle II\"", "~ count: 3 → 4", "~ serial: 9007199254740993 → 5", "~ dims.w: 40.0 → 41.0",
                             "− note: null", "+ color: \"brown\""], "The field diff was wrong: \(diff.joined(separator: " / "))")
        let replacement = try JSON.parse(edit.edited!)
        try require(replacement.member("count")?.member("$numberInt") != nil && replacement.member("serial")?.member("$numberLong") == .string("5") &&
                    replacement.member("price")?.member("$numberDecimal") != nil && replacement.member("weight")?.member("$numberDouble") != nil &&
                    replacement.member("shipped")?.member("$date") != nil && replacement.member("tag")?.member("$binary") != nil &&
                    replacement.member("dims")?.member("w")?.member("$numberDouble") == .string("41.0") &&
                    replacement.member("_id")?.member("$oid") != nil && replacement.members?.first?.name == "_id",
                    "The replacement lost a BSON type: \(edit.edited!)")
        let plan = session.plan(edit)[0]
        try require(plan.contains("db.getCollection(\"items\").replaceOne(") && plan.contains("\"$expr\"") && plan.contains("\"$$ROOT\"") &&
                    plan.contains("\"$literal\"") && plan.contains("\"Saddle II\""), "The replaceOne was not shown exactly: \(plan)")

        // Refusals before staging.
        try refused("Changing the _id", "_id can't change") {
            _ = try session.checkDocument(items, original: edit, text: edit.originalShown!.replacingOccurrences(of: "650000000000000000000001", with: "650000000000000000000009"))
        }
        try refused("An update operator", "can't start with $") { _ = try session.checkDocument(items, original: nil, text: #"{"$set":{"a":1}}"#) }
        try refused("Broken JSON", "relaxed Extended JSON") { _ = try session.checkDocument(items, original: nil, text: #"{"a":"#) }
        try refused("An array", "one JSON object") { _ = try session.checkDocument(items, original: nil, text: "[1]") }
        try refused("An unchanged document", "No changed values") { _ = try session.checkDocument(items, original: edit, text: edit.originalShown!) }
        try refused("Inserting into a view", "is a view") { _ = try session.checkDocument(view, original: nil, text: "{}") }

        // Doubles read as their shortest form (libbson alone would write 0.10000000000000000555), whole ones with ".0".
        let lassoShown = try await session.snapshotDocument(items, kind: .edit, key: key(#"{"$oid":"650000000000000000000002"}"#)).originalShown!
        let lassoDocument = try JSON.parse(lassoShown)
        try require(lassoDocument.member("weight") == .number("0.1") && lassoDocument.member("dims")?.member("length") == .number("12.0"),
                    "Lasso's doubles were shown wrongly: \(lassoShown)")

        // A batch of an edit, two inserts and a delete.
        let generated = try session.checkDocument(items, original: nil, text: #"{"name":"Boots","price":{"$numberDecimal":"42.50"},"when":{"$date":"2025-05-01T00:00:00Z"}}"#)
        let named = try session.checkDocument(items, original: nil, text: #"{"_id":"poncho","name":"Poncho","sizes":[1,2]}"#)
        let spurs = try await session.snapshotDocument(items, kind: .delete, key: key(#""spurs""#))
        let insertDiff = generated.diff().map(\.text)
        try require(insertDiff.count == 3 && insertDiff[0] == "+ name: \"Boots\"" && insertDiff[1] == "+ price: {\"$numberDecimal\":\"42.50\"}" &&
                    insertDiff[2].hasPrefix("+ when: {\"$date\":\"2025-05-01T00:00:00"), "The insert diff was wrong: \(insertDiff)")
        try require(spurs.diff().count == 3 && spurs.diff().allSatisfy { $0.kind == .removed }, "The delete diff was wrong.")
        try require(session.plan(generated)[0].contains("The driver adds a new ObjectId as _id.") && session.plan(spurs)[0].contains(".deleteOne("),
                    "The insert or delete operation was not shown.")
        var batch = DocumentEdits.Batch()
        for change in [edit, generated, named, spurs] { try require(batch.add(change) == nil, "A change was not staged.") }
        let saddleDelete = try await session.snapshotDocument(items, kind: .delete, key: saddleKey)
        let twice = batch.add(saddleDelete)
        try require(twice?.contains("already has a pending") == true, "A document was staged twice.")
        try require(batch.summary == "4 pending changes · 2 inserts · 1 edit · 1 delete · nothing has been written yet", "The summary was wrong: \(batch.summary)")
        try await session.applyDocumentChanges(batch.changes)
        guard let written = try stored(session, "items", #"{"_id":{"$oid":"650000000000000000000001"}}"#).first else {
            throw DatabaseError(message: "Document edits: the edited document is gone.")
        }
        try require(written.member("name") == .string("Saddle II") && written.member("count")?.member("$numberInt") == .string("4") &&
                    written.member("serial")?.member("$numberLong") == .string("5") && written.member("note") == nil &&
                    written.member("color") == .string("brown") && written.member("price")?.member("$numberDecimal") != nil &&
                    written.member("tag")?.member("$binary") != nil, "The edit was written wrongly: \(written.compact)")
        let boots = try stored(session, "items", #"{"name":"Boots"}"#)
        let poncho = try stored(session, "items", #"{"_id":"poncho"}"#).count
        let leftSpurs = try stored(session, "items", #"{"_id":"spurs"}"#).count
        try require(boots.count == 1 && boots[0].member("_id")?.member("$oid") != nil && poncho == 1 && leftSpurs == 0,
                    "The inserts or the delete were not written.")

        // A conflict: someone else changes a staged document. Atomic: nothing is written; standalone: the changes
        // before it are written, it and the rest are not.
        try reset(writerUri)
        let first = try session.checkDocument(items, original: nil, text: #"{"_id":"first","name":"First"}"#)
        let hat = try await edited(session, items, key(#"{"$numberInt":"7"}"#), [(["name"], .string("Stetson"))])
        let welcome = try await session.snapshotDocument(notes, kind: .delete, key: key(#""welcome""#))
        try command(writerUri, #"{"update":"items","updates":[{"q":{"_id":7},"u":{"$set":{"name":"Bowler"}}}]}"#)
        let conflict = try await fails("A batch with a conflict") { try await session.applyDocumentChanges([first, hat, welcome]) }
        let firstCount = try stored(session, "items", #"{"_id":"first"}"#).count
        let welcomeCount = try stored(session, "notes", #"{"_id":"welcome"}"#).count
        let message = conflict.errorDescription ?? ""
        if atomic {
            try require(conflict.written == 0 && message.hasPrefix("Change 2 (Edit · items · 7) conflicted") && message.contains("rolled back; nothing was written") &&
                        firstCount == 0 && welcomeCount == 1, "The transaction did not roll back: \(message)")
        } else {
            try require(conflict.written == 1 && message.hasPrefix("Change 2 (Edit · items · 7) conflicted") &&
                        message.hasSuffix("Change 1 was written; changes 2–3 were not.") && firstCount == 1 && welcomeCount == 1,
                        "The standalone batch did not stop at the conflict: \(message)")
        }

        // A delete conflicts when the document gained a field; an insert when its _id is taken.
        try reset(writerUri)
        let note = try await session.snapshotDocument(notes, kind: .delete, key: key(#""welcome""#))
        try command(writerUri, #"{"update":"notes","updates":[{"q":{"_id":"welcome"},"u":{"$set":{"seen":true}}}]}"#)
        let gone = try await fails("A delete of a changed document") { try await session.applyDocumentChanges([note]) }
        try require(gone.errorDescription?.contains("changed or was already deleted") == true, "The delete conflict was unclear: \(gone.errorDescription ?? "")")
        let again = try session.checkDocument(items, original: nil, text: #"{"_id":"spurs","name":"Again"}"#)
        let taken = try await fails("A duplicate _id") { try await session.applyDocumentChanges([again]) }
        try require(taken.errorDescription?.contains("a document with this _id is already in items") == true, "The duplicate _id was unclear: \(taken.errorDescription ?? "")")

        // The read-only reader is refused (Atlas local runs without access control, so only the standalone server checks it).
        if refusal {
            try reset(writerUri)
            let reader = try MongoWorkspace(address: readerUri, database: "cowboy_edits")
            let readerItems = try await reader.inspectDocumentEdits("items")
            let readerEdit = try await edited(reader, readerItems, key(#"{"$numberInt":"7"}"#), [(["name"], .string("Nope"))])
            let refused = try await fails("The reader's edit") { try await reader.applyDocumentChanges([readerEdit]) }
            try require(refused.errorDescription?.hasPrefix("This account can't write to cowboy_edits.items.") == true && refused.written == 0,
                        "The reader's refusal was unclear: \(refused.errorDescription ?? "")")
            let hatName = try stored(session, "items", #"{"_id":7}"#).first?.member("name")
            try require(hatName == .string("Hat"), "The reader wrote.")
        }
        try reset(writerUri)
        return "mac MongoDB document edits (\(atomic ? "one transaction" : "standalone, one by one")\(refusal ? ", reader refused" : "")) passed"
    }
}
