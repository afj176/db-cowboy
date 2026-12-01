import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

/// Reviewed document edits on cowboy_edits (.github/fixtures/arango-edits.js), run when DBCOWBOY_TEST_EDITS=1, as the
/// Windows checks do (DbCowboy.ArangoChecks/EditChecks.cs). The writer's address is the reader's with cowboy_writer /
/// cowboy-arango-writer and database cowboy_edits. A batch is one stream transaction, so a conflict writes nothing.
/// These checks talk to the server directly; the packaged --check-arango (and check-arango-http.py's scripted driver)
/// doesn't run them.
enum ArangoEditChecks {
    typealias JSON = DocumentEdits.JSON

    static func require(_ condition: Bool, _ detail: @autoclosure () -> String) throws {
        if !condition { throw DatabaseError(message: "Document edits: " + detail()) }
    }

    static func derive(_ uri: String, user: String?, password: String?, database: String) -> String {
        var parts = URLComponents(string: uri)!
        if let user { parts.user = user; parts.password = password }
        parts.path = "/" + database
        return parts.string!
    }

    /// AQL through the writer, for the reset and for someone else's concurrent change; returns the result rows.
    static func aql(_ writer: String, _ query: String) async throws -> [JSON] {
        let parts = URLComponents(string: writer)!
        var address = parts
        address.user = nil
        address.password = nil
        address.path = "/_db/cowboy_edits/_api/cursor"
        var request = URLRequest(url: address.url!)
        request.httpMethod = "POST"
        request.setValue("Basic " + Data("\(parts.user ?? ""):\(parts.password ?? "")".utf8).base64EncodedString(), forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.httpBody = Data(JSON.object([.init(name: "query", value: .string(query))]).compact.utf8)
        let (data, response) = try await URLSession.shared.data(for: request)
        let text = String(decoding: data, as: UTF8.self)
        guard let http = response as? HTTPURLResponse, (200...299).contains(http.statusCode),
              case .array(let rows)? = try JSON.parse(text).member("result") else {
            throw DatabaseError(message: "Document edits: the writer's AQL failed: \(text)")
        }
        return rows
    }

    static func reset(_ writer: String) async throws {
        for collection in ["parcels", "depots", "routes"] { _ = try await aql(writer, "FOR d IN \(collection) REMOVE d IN \(collection)") }
        _ = try await aql(writer, """
            FOR d IN [{"_key":"saddle","label":"Saddle","weight":2.5,"tags":["leather","brown"],"dims":{"w":40,"h":30},"active":true,"note":null},
                      {"_key":"lasso","label":"Lasso","weight":0.1,"tags":[],"dims":{"length":12}},{"_key":"spurs","label":"Spurs"}] INSERT d INTO parcels
            """)
        _ = try await aql(writer, #"FOR d IN [{"_key":"north","city":"Durango"},{"_key":"south","city":"Boise"}] INSERT d INTO depots"#)
        _ = try await aql(writer, """
            FOR d IN [{"_key":"saddle-north","_from":"parcels/saddle","_to":"depots/north","miles":12},
                      {"_key":"lasso-south","_from":"parcels/lasso","_to":"depots/south","miles":40}] INSERT d INTO routes
            """)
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

    static func edited(_ session: ArangoWorkspace, _ collection: DocumentEdits.Collection, _ key: String,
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

    static func run(_ readerUri: String) async throws -> String {
        let writerUri = derive(readerUri, user: "cowboy_writer", password: "cowboy-arango-writer", database: "cowboy_edits")
        try await reset(writerUri)
        let session = try ArangoWorkspace(address: writerUri)
        let names = try await session.collections().map(\.name)
        try require(names == ["depots", "parcels", "routes"], "cowboy_edits is not the fixture's database: \(names)")
        let atomic = try await session.nonAtomicReason() == nil
        try require(atomic, "ArangoDB batches must be atomic.")

        let parcels = try await session.inspectDocumentEdits("parcels")
        let routes = try await session.inspectDocumentEdits("routes")
        let system = try await session.inspectDocumentEdits("_graphs")
        try require(parcels.editable && !parcels.edge && routes.editable && routes.edge, "parcels or routes was read wrongly.")
        try require(!system.editable && system.readOnlyReason.contains("system collection"), "A system collection was not refused.")

        // An edit: the diff (without _rev), the request with its If-Match.
        let saddle = try await session.snapshotDocument(parcels, kind: .edit, key: "saddle")
        var tags = try JSON.parse(saddle.originalShown!).member("tags")
        if case .array(let items)? = tags { tags = .array(items + [.string("worn")]) }
        let edit = try await edited(session, parcels, "saddle", [
            (["label"], .string("Saddle II")), (["dims", "w"], .number("41")), (["note"], nil), (["color"], .string("brown")), (["tags"], tags)
        ])
        let diff = edit.diff().map(\.text)
        try require(diff == ["~ label: \"Saddle\" → \"Saddle II\"", "+ tags[2]: \"worn\"", "~ dims.w: 40 → 41", "− note: null", "+ color: \"brown\""],
                    "The field diff was wrong: \(diff.joined(separator: " / "))")
        let plan = session.plan(edit)[0]
        try require(plan.hasPrefix("PUT /_db/cowboy_edits/_api/document/parcels/saddle\nIf-Match: \"\(edit.revision!)\"\n") && !plan.contains("\"_rev\"") &&
                    plan.contains("\"label\":\"Saddle II\""), "The request was not shown exactly: \(plan)")

        // Refusals before staging, edges' _from and _to among them.
        try refused("Changing the _key", "_key can't change") {
            _ = try session.checkDocument(parcels, original: edit, text: edit.originalShown!.replacingOccurrences(of: "\"saddle\"", with: "\"saddle2\""))
        }
        try refused("Inserting with an _id", "Leave out _id and _rev") { _ = try session.checkDocument(parcels, original: nil, text: #"{"_id":"parcels/x"}"#) }
        try refused("An invalid _key", "_key must be") { _ = try session.checkDocument(parcels, original: nil, text: #"{"_key":"no spaces"}"#) }
        try refused("_from on a document", "only edges have _from and _to") { _ = try session.checkDocument(parcels, original: nil, text: #"{"_from":"parcels/saddle"}"#) }
        try refused("An edge without _from", "An edge needs _from") { _ = try session.checkDocument(routes, original: nil, text: #"{"_to":"depots/north"}"#) }
        try refused("A _from without a collection", "must be a document _id") {
            _ = try session.checkDocument(routes, original: nil, text: #"{"_from":"saddle","_to":"depots/north"}"#)
        }
        try refused("A _from into a missing collection", "isn't a collection of cowboy_edits") {
            _ = try session.checkDocument(routes, original: nil, text: #"{"_from":"barns/one","_to":"depots/north"}"#)
        }
        try refused("An unchanged document", "No changed values") { _ = try session.checkDocument(parcels, original: edit, text: edit.originalShown!) }

        // A batch: an edit, inserts of a document and an edge, an edge's new _to and a delete, in one transaction.
        let boots = try session.checkDocument(parcels, original: nil, text: #"{"_key":"boots","label":"Boots","weight":1.2}"#)
        let anonymous = try session.checkDocument(parcels, original: nil, text: #"{"label":"Unnamed"}"#)
        let edge = try session.checkDocument(routes, original: nil, text: #"{"_key":"boots-north","_from":"parcels/boots","_to":"depots/north","miles":3}"#)
        let moved = try await edited(session, routes, "lasso-south", [(["_to"], .string("depots/north"))])
        let spurs = try await session.snapshotDocument(parcels, kind: .delete, key: "spurs")
        try require(session.plan(boots)[0].hasPrefix("POST /_db/cowboy_edits/_api/document/parcels\n") &&
                    session.plan(spurs)[0].hasPrefix("DELETE /_db/cowboy_edits/_api/document/parcels/spurs\nIf-Match: \"\(spurs.revision!)\""),
                    "The insert or delete request was not shown.")
        try require(moved.diff().map(\.text) == ["~ _to: \"depots/south\" → \"depots/north\""], "The edge diff was wrong.")
        try await session.applyDocumentChanges([edit, boots, anonymous, edge, moved, spurs])
        let check = try await aql(writerUri, "RETURN [DOCUMENT('parcels/saddle').label, HAS(DOCUMENT('parcels/saddle'), 'note'), DOCUMENT('parcels/saddle').dims.w, DOCUMENT('parcels/boots').weight, DOCUMENT('routes/lasso-south')._to, DOCUMENT('parcels/spurs'), LENGTH(FOR p IN parcels FILTER p.label == 'Unnamed' RETURN 1), DOCUMENT('routes/boots-north')._from]")
        try require(check.first == .array([.string("Saddle II"), .bool(false), .number("41"), .number("1.2"), .string("depots/north"), .null, .number("1"), .string("parcels/boots")]),
                    "The batch was written wrongly: \(check.first?.compact ?? "")")

        // A conflict: someone else changes a staged document; the stream transaction aborts and writes nothing.
        try await reset(writerUri)
        let first = try session.checkDocument(parcels, original: nil, text: #"{"_key":"first","label":"First"}"#)
        let lasso = try await edited(session, parcels, "lasso", [(["label"], .string("Riata"))])
        _ = try await aql(writerUri, "UPDATE 'lasso' WITH {label: 'Rope'} IN parcels")
        let conflict = try await fails("A batch with a conflict") { try await session.applyDocumentChanges([first, lasso]) }
        let message = conflict.errorDescription ?? ""
        try require(conflict.written == 0 && message.hasPrefix("Change 2 (Edit · parcels · lasso) conflicted: the document's _rev changed") &&
                    message.hasSuffix("The transaction was aborted; nothing was written."), "The conflict was unclear: \(message)")
        try require(try await aql(writerUri, "RETURN DOCUMENT('parcels/first')").first == .null, "The aborted transaction wrote its first change.")
        let deleted = try await session.snapshotDocument(parcels, kind: .delete, key: "spurs")
        _ = try await aql(writerUri, "REMOVE 'spurs' IN parcels")
        let gone = try await fails("A delete of a deleted document") { try await session.applyDocumentChanges([deleted]) }
        try require(gone.errorDescription?.contains("conflicted: the document was deleted since it was staged") == true, "The deleted document was unclear: \(gone.errorDescription ?? "")")
        let again = try session.checkDocument(parcels, original: nil, text: #"{"_key":"saddle"}"#)
        let taken = try await fails("A duplicate _key") { try await session.applyDocumentChanges([again]) }
        try require(taken.errorDescription?.contains("a document with this _key is already in parcels") == true, "The duplicate _key was unclear: \(taken.errorDescription ?? "")")

        // The read-only reader is refused.
        try await reset(writerUri)
        let reader = try ArangoWorkspace(address: derive(readerUri, user: nil, password: nil, database: "cowboy_edits"))
        let readerParcels = try await reader.inspectDocumentEdits("parcels")
        let readerEdit = try await edited(reader, readerParcels, "spurs", [(["label"], .string("Nope"))])
        let refusedApply = try await fails("The reader's edit") { try await reader.applyDocumentChanges([readerEdit]) }
        try require(refusedApply.errorDescription?.hasPrefix("This account can't write to cowboy_edits.") == true && refusedApply.written == 0,
                    "The reader's refusal was unclear: \(refusedApply.errorDescription ?? "")")
        let label = try await aql(writerUri, "RETURN DOCUMENT('parcels/spurs').label").first
        try require(label == .string("Spurs"), "The reader wrote.")
        try await reset(writerUri)
        return "mac ArangoDB document edits (one stream transaction, reader refused) passed"
    }
}
