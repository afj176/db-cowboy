import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

/// Reviewed document edits for ArangoDB (README, ArangoDB). Every change goes through the document API with the staged
/// _rev as a precondition: PUT /_api/document/{collection}/{key} with If-Match (replace), POST to insert, DELETE with
/// If-Match. A batch runs in one stream transaction (x-arango-trx-id on each request), so a 412 or any other error
/// aborts it and nothing is written. System collections stay read-only; an edge's _from and _to stay editable, checked
/// as collection/key handles of this database's collections.
extension ArangoWorkspace: DocumentEditor {
    typealias JSON = DocumentEdits.JSON

    var engineName: String { "ArangoDB" }
    var editTarget: String { identity }

    /// The database name, as the URI named it.
    private var databaseName: String { String(identity[identity.index(after: identity.lastIndex(of: "/") ?? identity.startIndex)...]) }

    private static func escape(_ part: String) -> String {
        var allowed = CharacterSet.alphanumerics
        allowed.insert(charactersIn: "-._~")
        return part.addingPercentEncoding(withAllowedCharacters: allowed) ?? part
    }

    private static func documentPath(_ collection: String, _ key: String? = nil) -> String {
        "_api/document/\(escape(collection))" + (key.map { "/" + escape($0) } ?? "")
    }

    /// A document API request: the status and the JSON body (in order), without throwing for an error status.
    private func documentRequest(_ method: String, _ path: String, body: String? = nil, revision: String? = nil,
                                 transaction: String? = nil) async throws -> (status: Int, body: JSON?) {
        guard let address = URL(string: path, relativeTo: root)?.absoluteURL else { throw Failure("The ArangoDB request is invalid.") }
        var request = URLRequest(url: address)
        request.httpMethod = method
        request.setValue(credentials, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        if let revision { request.setValue("\"\(revision)\"", forHTTPHeaderField: "If-Match") }
        if let transaction { request.setValue(transaction, forHTTPHeaderField: "x-arango-trx-id") }
        if let body {
            request.httpBody = Data(body.utf8)
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        }
        let data: Data, response: URLResponse
        do { (data, response) = try await Self.session.data(for: request) }
        catch {
            try Task.checkCancellation()
            throw Failure("Could not contact ArangoDB. Check the endpoint and TLS settings.")
        }
        guard let http = response as? HTTPURLResponse else { throw Failure("ArangoDB returned an unexpected response.") }
        guard data.count <= Self.responseLimit else { throw Failure("The ArangoDB response exceeded the preview limit.") }
        let parsed = data.isEmpty ? nil : try? JSON.parse(String(decoding: data, as: UTF8.self))
        return (http.statusCode, parsed)
    }

    private static func success(_ status: Int) -> Bool { (200...299).contains(status) }

    private static func message(_ body: JSON?) -> String? {
        guard let text = body?.member("errorMessage")?.stringValue, !text.isEmpty else { return nil }
        return text
    }

    private static func errorNumber(_ body: JSON?) -> Int {
        if case .number(let text)? = body?.member("errorNum") { return Int(text) ?? 0 }
        return 0
    }

    private static func display(_ status: Int) -> String {
        switch status {
        case 401, 403: return "ArangoDB denied access. Check the account and database permissions."
        case 404: return "The ArangoDB database or collection could not be found."
        default: return "ArangoDB declined the request (HTTP \(status))."
        }
    }

    func inspectDocumentEdits(_ name: String) async throws -> DocumentEdits.Collection {
        if name.hasPrefix("_") { return .init(name: name, readOnlyReason: "\(name) is a system collection, so it is read-only here.") }
        let known = try await collections().map(\.name)
        let (status, body) = try await documentRequest("GET", "_api/collection/\(Self.escape(name))")
        if status == 404 { return .init(name: name, readOnlyReason: "\(name) is no longer in this database. Refresh the collections.") }
        guard Self.success(status) else { throw Failure(Self.message(body) ?? Self.display(status)) }
        if body?.member("isSystem") == .bool(true) { return .init(name: name, readOnlyReason: "\(name) is a system collection, so it is read-only here.") }
        return .init(name: name, readOnlyReason: "", edge: body?.member("type") == .number("3"), collections: known)
    }

    /// A document as the editor shows it: the stored document without _rev (the precondition carries it).
    private static func shown(_ document: [JSON.Member]) -> String { JSON.object(document.filter { $0.name != "_rev" }).compact }

    func snapshotDocument(_ collection: DocumentEdits.Collection, kind: DocumentEdits.Kind, key: String) async throws -> DocumentEdits.Change {
        guard collection.editable else { throw Failure(collection.readOnlyReason) }
        let (status, body) = try await documentRequest("GET", Self.documentPath(collection.name, key))
        if status == 404 { throw Failure("The document \(collection.name)/\(key) is gone. Read the collection again.") }
        guard Self.success(status), let members = body?.members else { throw Failure(Self.message(body) ?? Self.display(status)) }
        guard let revision = body?.member("_rev")?.stringValue else { throw Failure("ArangoDB returned a document without a _rev.") }
        return DocumentEdits.Change(kind: kind, collection: collection, key: key, label: key, original: JSON.object(members).compact,
                                    originalShown: Self.shown(members), revision: revision)
    }

    func newDocument(_ collection: DocumentEdits.Collection) -> String {
        collection.edge ? "{\n  \"_from\": \"collection/key\",\n  \"_to\": \"collection/key\"\n}" : "{\n  \n}"
    }

    /// Whether a _key is one ArangoDB accepts: 1 to 254 bytes of letters, digits and _-:.@()+,=;$!*'%~.
    static func validKey(_ key: String) -> Bool {
        let allowed = Set("_-:.@()+,=;$!*'%~".utf8)
        return !key.isEmpty && key.utf8.count <= 254 &&
            key.utf8.allSatisfy { (48...57).contains($0) || (65...90).contains($0) || (97...122).contains($0) || allowed.contains($0) }
    }

    private func checkEdgeEnd(_ document: JSON, _ member: String, _ collection: DocumentEdits.Collection) throws {
        guard let handle = document.member(member)?.stringValue else {
            throw Failure("An edge needs \(member) as a string: the _id of a document, like \"parcels/saddle\".")
        }
        let parts = handle.split(separator: "/", omittingEmptySubsequences: false).map(String.init)
        guard parts.count == 2, !parts[0].isEmpty, Self.validKey(parts[1]) else {
            throw Failure("\(member) must be a document _id, collection/key, like \"parcels/saddle\". \"\(handle)\" isn't one.")
        }
        if !collection.collections.isEmpty && !collection.collections.contains(parts[0]) {
            throw Failure("\(member) points into \(parts[0]), which isn't a collection of \(databaseName).")
        }
    }

    func checkDocument(_ collection: DocumentEdits.Collection, original: DocumentEdits.Change?, text: String) throws -> DocumentEdits.Change {
        guard collection.editable else { throw Failure(collection.readOnlyReason) }
        let edited: JSON
        do { edited = try JSON.parse(text) }
        catch { throw Failure("Enter the document as JSON: \(error.localizedDescription)") }
        guard var members = edited.members else { throw Failure("A document must be one JSON object, in braces.") }
        func has(_ name: String) -> Bool { members.contains { $0.name == name } }
        if collection.edge {
            try checkEdgeEnd(edited, "_from", collection)
            try checkEdgeEnd(edited, "_to", collection)
        } else if has("_from") || has("_to") {
            throw Failure("\(collection.name) is a document collection; only edges have _from and _to.")
        }
        guard let original else {
            if has("_id") || has("_rev") {
                throw Failure("Leave out _id and _rev: ArangoDB sets them. Give a _key to choose the key, or leave it out for a generated one.")
            }
            var label = ""
            if let given = edited.member("_key") {
                guard let key = given.stringValue, Self.validKey(key) else {
                    throw Failure("_key must be a string of letters, digits and _-:.@()+,=;$!*'%~, at most 254 bytes.")
                }
                label = key
            }
            let body = edited.compact
            return DocumentEdits.Change(kind: .insert, collection: collection, key: nil, label: label, original: nil, originalShown: nil,
                                        edited: body, editedShown: body)
        }
        guard let before = original.original.flatMap({ try? JSON.parse($0) }), let key = before.member("_key"), let id = before.member("_id") else {
            throw Failure("The staged document could not be read again.")
        }
        for (name, value) in [("_key", key), ("_id", id)] where has(name) {
            guard edited.member(name) == value else {
                throw Failure("\(name) can't change. Insert a copy with the new key and delete this document instead.")
            }
        }
        members.removeAll { ["_rev", "_id", "_key"].contains($0.name) }
        let shown = JSON.object([.init(name: "_key", value: key), .init(name: "_id", value: id)] + members).compact
        if shown == original.originalShown { throw Failure("No changed values to stage.") }
        var change = original
        change.kind = .edit
        change.edited = JSON.object([.init(name: "_key", value: key)] + members).compact
        change.editedShown = shown
        return change
    }

    /// The request path as the review shows it: /_db/{database}/_api/….
    private func url(_ path: String) -> String {
        guard let full = URL(string: path, relativeTo: root)?.absoluteString, let start = full.range(of: "/_db/") else { return path }
        return String(full[start.lowerBound...])
    }

    func plan(_ change: DocumentEdits.Change) -> [String] {
        let header = "x-arango-trx-id: (this batch's stream transaction)"
        let edited = change.edited ?? "{}"
        switch change.kind {
        case .insert:
            return ["POST \(url(Self.documentPath(change.collection.name)))\n\(header)\n\n\(edited)"]
        case .edit:
            return ["PUT \(url(Self.documentPath(change.collection.name, change.key)))\nIf-Match: \"\(change.revision ?? "")\"\n\(header)\n\n\(edited)\n\nA different _rev now (HTTP 412) is a conflict."]
        case .delete:
            return ["DELETE \(url(Self.documentPath(change.collection.name, change.key)))\nIf-Match: \"\(change.revision ?? "")\"\n\(header)\n\nA different _rev now (HTTP 412) is a conflict."]
        }
    }

    func nonAtomicReason() async throws -> String? { nil }

    private func refusal(_ status: Int, _ body: JSON?, _ change: DocumentEdits.Change, _ index: Int) -> String {
        let name = DocumentEdits.name(change, index)
        let number = Self.errorNumber(body)
        switch status {
        case 412: return "\(name) conflicted: the document's _rev changed since it was staged (HTTP 412)."
        case 404 where number == 1202: return "\(name) conflicted: the document was deleted since it was staged."
        case 409 where number == 1210: return "\(name) conflicted: a document with this _key is already in \(change.collection.name)."
        case 409: return "\(name) conflicted with another write in progress: \(Self.message(body) ?? "write-write conflict")."
        case 401, 403: return "This account can't write to \(databaseName). \(name) was refused."
        default: return "\(name) failed: \(Self.message(body) ?? Self.display(status))"
        }
    }

    func applyDocumentChanges(_ changes: [DocumentEdits.Change]) async throws {
        guard !changes.isEmpty else { return }
        var names: [String] = []
        for change in changes where !names.contains(change.collection.name) { names.append(change.collection.name) }
        let begin = JSON.object([.init(name: "collections", value: .object([.init(name: "write", value: .array(names.map { .string($0) }))]))]).compact
        let (status, begun) = try await documentRequest("POST", "_api/transaction/begin", body: begin)
        guard Self.success(status), let transaction = begun?.member("result")?.member("id")?.stringValue else {
            throw DocumentEdits.ApplyFailure(status == 401 || status == 403
                ? "This account can't write to \(databaseName). ArangoDB refused to start the batch's transaction; nothing was written."
                : "ArangoDB didn't start the batch's transaction: \(Self.message(begun) ?? Self.display(status)) Nothing was written.")
        }
        let abortPath = "_api/transaction/\(Self.escape(transaction))"
        func abort() async { _ = try? await documentRequest("DELETE", abortPath) }
        for (index, change) in changes.enumerated() {
            let method = change.kind == .insert ? "POST" : change.kind == .edit ? "PUT" : "DELETE"
            let path = Self.documentPath(change.collection.name, change.kind == .insert ? nil : change.key)
            let answer: (status: Int, body: JSON?)
            do {
                try Task.checkCancellation()
                answer = try await documentRequest(method, path, body: change.kind == .delete ? nil : change.edited,
                                                   revision: change.kind == .insert ? nil : change.revision, transaction: transaction)
            } catch {
                await abort()
                let what = error is CancellationError ? "Apply cancelled" : "\(DocumentEdits.name(change, index)) failed: \(error.localizedDescription)"
                throw DocumentEdits.ApplyFailure(what + "; the transaction was aborted and nothing was written.")
            }
            guard Self.success(answer.status) else {
                await abort()
                throw DocumentEdits.ApplyFailure("\(refusal(answer.status, answer.body, change, index)) The transaction was aborted; nothing was written.")
            }
        }
        let (committed, reply) = try await documentRequest("PUT", abortPath)
        guard Self.success(committed) else {
            await abort()
            throw DocumentEdits.ApplyFailure("ArangoDB didn't commit the batch: \(Self.message(reply) ?? Self.display(committed)) Nothing was written.")
        }
    }
}
