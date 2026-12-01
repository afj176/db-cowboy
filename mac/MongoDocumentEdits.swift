import CMongo
import Foundation

/// Reviewed document edits for MongoDB (README, MongoDB). Documents are edited as relaxed Extended JSON; a field the
/// user left as it was keeps its exact BSON type. An edit is replaceOne and a delete deleteOne, each filtered on the
/// whole original document ({_id, $expr: {$eq: ["$$ROOT", {$literal: original}]}}), so any change made since staging
/// matches nothing and is a conflict. A replica set or sharded cluster applies the batch in one transaction; a
/// standalone server applies it one change at a time and stops at the first conflict. The BSON work is in
/// CMongo/documents.h.
extension MongoWorkspace: DocumentEditor {
    var engineName: String { "MongoDB" }

    /// host:port (or the hosts of a replica set)/database, without the credentials.
    var editTarget: String {
        var rest = address
        if let scheme = rest.range(of: "://") { rest = String(rest[scheme.upperBound...]) }
        let end = rest.firstIndex(where: { $0 == "/" || $0 == "?" }) ?? rest.endIndex
        var hosts = String(rest[..<end])
        if let at = hosts.lastIndex(of: "@") { hosts = String(hosts[hosts.index(after: at)...]) }
        return "\(hosts)/\(database)"
    }

    /// A string libbson allocated, freed here.
    private static func take(_ buffer: UnsafeMutablePointer<CChar>?) -> String? {
        guard let buffer else { return nil }
        defer { bson_free(buffer) }
        return String(cString: buffer)
    }

    /// "code:message" from documents.h, split.
    private static func split(_ detail: String?) -> (code: Int, message: String) {
        let text = detail ?? ""
        let parts = text.split(separator: ":", maxSplits: 1)
        return (Int(parts.first ?? "") ?? 0, parts.count == 2 ? String(parts[1]) : text)
    }

    static func relaxed(_ json: String) -> String? {
        var error: UnsafeMutablePointer<CChar>?
        let text = take(cowboy_doc_convert(json, true, &error))
        bson_free(error)
        return text
    }

    /// A document's key as staged changes carry it: {"_id": …} as canonical Extended JSON.
    static func documentKey(_ json: String) -> String? { take(cowboy_doc_key(json)) }

    /// How the review names a document: its _id, an ObjectId as its hex, a string as itself, else relaxed Extended JSON.
    static func label(_ key: String) -> String {
        guard let shown = relaxed(key), let id = try? DocumentEdits.JSON.parse(shown).member("_id") else { return "" }
        let text: String
        if let oid = id.member("$oid")?.stringValue, id.members?.count == 1 { text = oid }
        else if let string = id.stringValue { text = string }
        else { text = id.compact }
        return text.count > 60 ? String(text.prefix(59)) + "…" : text
    }

    func inspectDocumentEdits(_ name: String) async throws -> DocumentEdits.Collection {
        if name.hasPrefix("system.") { return .init(name: name, readOnlyReason: "\(name) is a system collection, so it is read-only here.") }
        guard !name.contains("\0") else { throw Failure("Select a valid collection.") }
        let type: String? = try withClient { client in
            let filter = DocumentEdits.JSON.object([.init(name: "name", value: .string(name))]).compact
            guard let cursor = cowboy_mongo_catalog(client, database, "{\"filter\": \(filter), \"maxTimeMS\": 10000}") else {
                throw Failure("MongoDB could not open the catalog cursor.")
            }
            defer { mongoc_cursor_destroy(cursor) }
            var document: UnsafeRawPointer?
            var found: String?
            while cowboy_mongo_next(cursor, &document), let document {
                let entry = Self.take(cowboy_bson_relaxed_json(document)).flatMap { try? DocumentEdits.JSON.parse($0) }
                found = entry?.member("type")?.stringValue ?? "collection"
            }
            let code = cowboy_mongo_error_code(cursor)
            guard code == 0 else { throw Failure("MongoDB declined the catalog request (code \(code)).") }
            return found
        }
        guard let type else { return .init(name: name, readOnlyReason: "\(name) is no longer in this database. Refresh the collections.") }
        switch type {
        case "view": return .init(name: name, readOnlyReason: "\(name) is a view. Views are read-only here; edit the collection it reads from.")
        case "timeseries": return .init(name: name, readOnlyReason: "\(name) is a time series collection, so it is read-only here.")
        case "collection": return .init(name: name, readOnlyReason: "")
        default: return .init(name: name, readOnlyReason: "\(name) is a \(type), not a collection, so it is read-only here.")
        }
    }

    func snapshotDocument(_ collection: DocumentEdits.Collection, kind: DocumentEdits.Kind, key: String) async throws -> DocumentEdits.Change {
        guard collection.editable else { throw Failure(collection.readOnlyReason) }
        let label = Self.label(key)
        let found: String? = try withClient { client in
            var error: UnsafeMutablePointer<CChar>?
            let text = Self.take(cowboy_doc_find(client, database, collection.name, key, &error))
            if let detail = Self.take(error) { throw Failure("MongoDB could not read the document: \(Self.split(detail).message)") }
            return text
        }
        guard let document = found, let shown = Self.relaxed(document) else {
            throw Failure("The document \(label) is no longer in \(collection.name). Read the collection again.")
        }
        return DocumentEdits.Change(kind: kind, collection: collection, key: key, label: label, original: document, originalShown: shown)
    }

    func newDocument(_ collection: DocumentEdits.Collection) -> String { "{\n  \n}" }

    func checkDocument(_ collection: DocumentEdits.Collection, original: DocumentEdits.Change?, text: String) throws -> DocumentEdits.Change {
        guard collection.editable else { throw Failure(collection.readOnlyReason) }
        let parsed: DocumentEdits.JSON
        do { parsed = try DocumentEdits.JSON.parse(text) }
        catch { throw Failure("Enter the document as relaxed Extended JSON: \(error.localizedDescription)") }
        guard var members = parsed.members else { throw Failure("A document must be one JSON object, in braces.") }
        if let operatorName = members.first(where: { $0.name.hasPrefix("$") })?.name {
            throw Failure("A top-level field can't start with $ (\(operatorName)). Write the whole document, not update operators.")
        }
        var error: UnsafeMutablePointer<CChar>?
        guard let canonical = Self.take(cowboy_doc_convert(text, false, &error)) else {
            let detail = Self.take(error) ?? ""
            throw Failure("Enter the document as relaxed Extended JSON: \(detail)")
        }
        if cowboy_doc_has_code(canonical) { throw Failure("This workspace blocks server-side JavaScript, so a document can't hold code.") }
        guard let original else {
            let label = Self.documentKey(canonical).map(Self.label) ?? ""
            return DocumentEdits.Change(kind: .insert, collection: collection, key: nil, label: label, original: nil, originalShown: nil,
                                        edited: canonical, editedShown: Self.relaxed(canonical) ?? text)
        }
        guard let before = original.original, let beforeShown = original.originalShown,
              let originalId = try? DocumentEdits.JSON.parse(beforeShown).member("_id") else {
            throw Failure("The staged document could not be read again.")
        }
        if let id = members.first(where: { $0.name == "_id" })?.value {
            guard id.compact == originalId.compact else {
                throw Failure("The _id can't change. Insert a copy with the new _id and delete this document instead.")
            }
        } else {
            members.insert(.init(name: "_id", value: originalId), at: 0)
        }
        var unchanged = false
        var failure: UnsafeMutablePointer<CChar>?
        guard let kept = Self.take(cowboy_doc_preserve(before, DocumentEdits.JSON.object(members).compact, &unchanged, &failure)) else {
            let detail = Self.take(failure) ?? ""
            throw Failure("Enter the document as relaxed Extended JSON: \(detail)")
        }
        if unchanged { throw Failure("No changed values to stage.") }
        var change = original
        change.kind = .edit
        change.edited = kept
        change.editedShown = Self.relaxed(kept)
        return change
    }

    private static func filter(_ change: DocumentEdits.Change) -> String {
        change.original.flatMap { take(cowboy_doc_filter($0)) } ?? "{}"
    }

    func plan(_ change: DocumentEdits.Change) -> [String] {
        let collection = "db.getCollection(\(DocumentEdits.JSON.quote(change.collection.name)))"
        let edited = change.edited ?? "{}"
        switch change.kind {
        case .insert:
            let generated = Self.documentKey(edited) == nil ? "\nThe driver adds a new ObjectId as _id." : ""
            return ["\(collection).insertOne(\n  \(edited)\n)" + generated]
        case .edit:
            return ["\(collection).replaceOne(\n  \(Self.filter(change)),\n  \(edited)\n)\nExpect 1 matched; 0 matched is a conflict."]
        case .delete:
            return ["\(collection).deleteOne(\n  \(Self.filter(change))\n)\nExpect 1 deleted; 0 deleted is a conflict."]
        }
    }

    /// nil on a replica set member or mongos, which can run a transaction.
    private static func nonAtomic(_ client: OpaquePointer) throws -> String? {
        guard let hello = admin(client, #"{"hello": 1}"#).reply else {
            throw Failure("MongoDB did not answer. Check the endpoint, TLS, and credentials.")
        }
        return hello["setName"] != nil || (hello["msg"] as? String) == "isdbgrid" ? nil
            : "This is a standalone MongoDB server, which can't apply a batch atomically."
    }

    func nonAtomicReason() async throws -> String? {
        try withClient { try Self.nonAtomic($0) }
    }

    private struct Conflict: Error { let message: String }
    private struct Refused: Error { let code: Int; let message: String; let transient: Bool }

    private func write(_ client: OpaquePointer, _ session: OpaquePointer?, _ change: DocumentEdits.Change, _ index: Int) throws {
        let kind: Int32 = change.kind == .insert ? 0 : change.kind == .edit ? 1 : 2
        var count: Int64 = 0
        var error: UnsafeMutablePointer<CChar>?
        var transient = false
        let ok = cowboy_doc_write(client, session, database, change.collection.name, kind,
                                  change.kind == .insert ? nil : change.original, change.kind == .delete ? nil : change.edited,
                                  &count, &error, &transient)
        let name = DocumentEdits.name(change, index)
        guard ok else {
            let (code, message) = Self.split(Self.take(error))
            if code == 11000 && change.kind == .insert {
                throw Conflict(message: "\(name) conflicted: a document with this _id is already in \(change.collection.name).")
            }
            throw Refused(code: code, message: message, transient: transient)
        }
        bson_free(error)
        guard count == 1 else {
            throw Conflict(message: change.kind == .delete ? "\(name) conflicted: the document changed or was already deleted since it was staged."
                           : "\(name) conflicted: the document changed or was deleted since it was staged.")
        }
    }

    /// The message for a failed write, with "This account can't write …" for permissions.
    private func failure(_ error: Error, _ change: DocumentEdits.Change, _ index: Int) -> String {
        let name = DocumentEdits.name(change, index)
        if let conflict = error as? Conflict { return conflict.message }
        if let refused = error as? Refused {
            if refused.code == 13 { return "This account can't write to \(database).\(change.collection.name). \(name) was refused." }
            if refused.transient || refused.code == 112 { return "\(name) conflicted with another write in progress." }
            return "\(name) failed: \(refused.message)"
        }
        return "\(name) failed: \(error.localizedDescription)"
    }

    func applyDocumentChanges(_ changes: [DocumentEdits.Change]) async throws {
        guard !changes.isEmpty else { return }
        try withClient { client in
            if try Self.nonAtomic(client) == nil {
                var error: UnsafeMutablePointer<CChar>?
                guard let session = cowboy_doc_begin(client, &error) else {
                    let detail = Self.split(Self.take(error)).message
                    throw DocumentEdits.ApplyFailure("MongoDB didn't start the batch's transaction: \(detail) Nothing was written.")
                }
                defer { cowboy_doc_end(session) }
                for (index, change) in changes.enumerated() {
                    do {
                        try Task.checkCancellation()
                        try write(client, session, change, index)
                    } catch is CancellationError {
                        throw DocumentEdits.ApplyFailure("Apply cancelled; the transaction was rolled back and nothing was written.")
                    } catch {
                        throw DocumentEdits.ApplyFailure("\(failure(error, change, index)) The transaction was rolled back; nothing was written.")
                    }
                }
                var commitError: UnsafeMutablePointer<CChar>?
                var transient = false
                guard cowboy_doc_commit(session, &commitError, &transient) else {
                    let detail = Self.split(Self.take(commitError)).message
                    throw DocumentEdits.ApplyFailure((transient ? "The commit conflicted with another write." : "The commit failed: \(detail)") +
                                                     " The transaction was rolled back; nothing was written.")
                }
                return
            }
            for (index, change) in changes.enumerated() {
                do {
                    try Task.checkCancellation()
                    try write(client, nil, change, index)
                } catch is CancellationError {
                    throw DocumentEdits.ApplyFailure("Apply cancelled before change \(index + 1) (\(change.title)) was written. " +
                                                     DocumentEdits.written(index, of: changes.count), written: index)
                } catch {
                    throw DocumentEdits.ApplyFailure("\(failure(error, change, index)) \(DocumentEdits.written(index, of: changes.count))", written: index)
                }
            }
        }
    }
}
