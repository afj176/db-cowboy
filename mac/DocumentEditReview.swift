import SwiftUI

/// The views of reviewed document edits for MongoDB and ArangoDB (README): the "Enable document edits" toggle with the
/// staging buttons and the pending line, the document editor (a JSON document or its fields), and the review sheet with
/// each change's field diff and exact operation. The same flow and wording as the Windows edition
/// (MainWindow.DocumentEdits.cs); the engine reads and writes through DocumentEditor, the model is DocumentEdits.

/// The bar above a collection's documents. It runs its reads and the apply through the workspace's own operation, so
/// the workspace stays busy while they run, and reports through the workspace's status line.
struct DocumentEditsBar: View {
    @Binding var edits: DocumentEdits.Session
    @Binding var operation: Task<Void, Never>?
    @Binding var status: String
    /// The connected engine.
    let editor: DocumentEditor
    /// The collection whose documents are browsed, or nil (another view mode, a graph, nothing open).
    let collection: String?
    /// The selected document's key, as DocumentEditor.snapshotDocument takes it, or nil.
    let selectedKey: String?
    let production: Bool
    /// Reads the collection's current page again.
    let reload: () -> Void
    @State private var request: DocumentEditorRequest?
    @State private var reviewing: ReviewRequest?
    @State private var confirmingDiscard = false
    @State private var notice: Notice?
    @Environment(\.trail) private var theme

    private struct ReviewRequest: Identifiable {
        let id = UUID()
        let oneByOne: String?
    }

    private struct Notice: Identifiable {
        let id = UUID()
        let title: String
        let message: String
    }

    private var busy: Bool { operation != nil }
    /// The inspected collection, when it is the one open now.
    private var current: DocumentEdits.Collection? {
        guard let inspected = edits.collection, inspected.name == collection else { return nil }
        return inspected
    }
    private var ready: Bool { edits.enabled && !busy && current?.editable == true }

    private var note: String? {
        guard edits.enabled else { return nil }
        guard collection != nil else { return "Open a collection's documents to stage changes. Queries stay read-only." }
        guard let current else { return "Checking what can be edited…" }
        return current.editable ? nil : current.readOnlyReason
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                Toggle("Enable document edits", isOn: Binding(get: { edits.enabled }, set: setEnabled)).toggleStyle(.switch).disabled(busy)
                    .help("Stage inserts, edits and deletes. Review and apply the batch to write them.")
                Spacer()
                if edits.enabled {
                    Button("Insert document", action: beginInsert).disabled(!ready)
                        .help(current?.editable == false ? current!.readOnlyReason : "Stage a new document. Nothing is written until you review and apply.")
                    Button("Edit selected document") { beginSnapshot(.edit) }.disabled(!ready || selectedKey == nil)
                        .help(selectedKey == nil ? "Select a document to edit it" : "Stage changes to the selected document")
                    Button("Delete selected document") { beginSnapshot(.delete) }.disabled(!ready || selectedKey == nil)
                        .help(selectedKey == nil ? "Select a document to delete it" : "Stage deletion of the selected document")
                }
            }
            if let note {
                Text(note).font(.trail(12)).foregroundStyle(theme.ink3).fixedSize(horizontal: false, vertical: true)
            }
            if !edits.batch.isEmpty {
                HStack(spacing: 10) {
                    Image(systemName: "tray.full").foregroundStyle(theme.ink2).accessibilityHidden(true)
                    Text(edits.batch.summary).font(.trail(13).monospacedDigit()).foregroundStyle(theme.ink)
                    Spacer()
                    Button("Discard") { confirmingDiscard = true }.disabled(busy)
                    Button(edits.enabled ? "Review and apply" : "Review changes", action: beginReview).buttonStyle(.trailPrimary).disabled(busy)
                }
            }
        }
        .buttonStyle(.trail)
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(RoundedRectangle(cornerRadius: 12).fill(edits.batch.isEmpty ? theme.track : theme.warningFill))
        .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(edits.batch.isEmpty ? theme.line : theme.warningBorder, lineWidth: 1))
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard", role: .destructive) {
                edits.batch.clear()
                status = "Changes discarded"
            }
        } message: {
            Text("Discard \(DocumentEdits.grouped(edits.batch.count)) local changes? No database writes have been made.")
        }
        .alert(item: $notice) { notice in
            Alert(title: Text(notice.title), message: Text(notice.message), dismissButton: .default(Text("OK")))
        }
        .sheet(item: $request) { request in
            DocumentEditorSheet(request: request, editor: editor, stage: stage)
        }
        .sheet(item: $reviewing) { review in
            DocumentChangeReview(edits: $edits, editor: editor, production: production, oneByOne: review.oneByOne, apply: apply)
        }
    }

    /// Runs one engine call as the workspace's operation; a thrown message lands in the status line.
    private func work<T: Sendable>(_ message: String, _ call: @escaping @Sendable () async throws -> T, complete: @escaping (T) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            do {
                let answer = try await call()
                try Task.checkCancellation()
                complete(answer)
            } catch {
                status = Task.isCancelled ? "Canceled." : error.localizedDescription
            }
        }
    }

    private func setEnabled(_ on: Bool) {
        edits.enabled = on
        edits.collection = nil
        guard on, let name = collection else { return }
        let editor = editor
        work("Checking what can be edited…", { try await editor.inspectDocumentEdits(name) }) { read in
            guard edits.enabled, collection == name else { return }
            edits.collection = read
            status = read.editable ? "Document edits on for \(name) · nothing is written until you review and apply" : read.readOnlyReason
        }
    }

    private func beginInsert() {
        guard ready, let current else { return }
        request = DocumentEditorRequest(collection: current, original: nil, text: editor.newDocument(current))
    }

    private func beginSnapshot(_ kind: DocumentEdits.Kind) {
        guard ready, let current, let key = selectedKey else { return }
        let editor = editor
        work("Reading the document…", { try await editor.snapshotDocument(current, kind: kind, key: key) }) { snapshot in
            if kind == .delete {
                if let refused = edits.batch.add(snapshot) {
                    notice = Notice(title: "Change not staged", message: refused)
                    return
                }
                status = "Deletion of \(snapshot.label) staged · nothing has been written yet"
                return
            }
            if edits.batch.alreadyStaged(snapshot.identity) {
                notice = Notice(title: "Already staged", message: "This document already has a pending edit or deletion. Apply or discard that batch first.")
                return
            }
            request = DocumentEditorRequest(collection: current, original: snapshot, text: DocumentEdits.indented(snapshot.originalShown ?? "{}"))
        }
    }

    /// Stages a checked change; returns why it couldn't be staged, or nil.
    private func stage(_ change: DocumentEdits.Change) -> String? {
        if let refused = edits.batch.add(change) { return refused }
        status = "Changes staged locally · review and apply to commit"
        return nil
    }

    private func beginReview() {
        guard !edits.batch.isEmpty, !busy else { return }
        let editor = editor
        work("Checking how the batch will apply…", { try await editor.nonAtomicReason() }) { reason in
            reviewing = ReviewRequest(oneByOne: reason)
        }
    }

    /// Applies the batch. On failure the changes a one-by-one batch wrote are dropped and the rest stay staged; on
    /// success the batch is cleared and the page read again.
    private func apply() {
        guard edits.enabled, !edits.batch.isEmpty, operation == nil else { return }
        let batch = edits.batch.changes
        let editor = editor
        let noun = batch.count == 1 ? "change" : "changes"
        status = "Applying \(DocumentEdits.grouped(batch.count)) \(noun)…"
        operation = Task { @MainActor in
            var failure: String?
            var written = 0
            do { try await editor.applyDocumentChanges(batch) }
            catch let error as DocumentEdits.ApplyFailure {
                failure = error.errorDescription
                written = error.written
            } catch {
                failure = Task.isCancelled ? "Apply cancelled; nothing more was written." : error.localizedDescription
            }
            operation = nil
            guard let failure else {
                edits.batch.clear()
                reload()
                status = DocumentEdits.committed(batch.count)
                return
            }
            edits.batch.applied(Array(batch.prefix(written)))
            if written > 0 { reload() }
            let left = edits.batch.count
            let kept = left == 0 ? "" : " The \(written > 0 ? "unapplied" : "staged") changes are kept."
            status = failure + kept
            notice = Notice(title: "Changes not applied", message: failure + (left == 0 ? "" :
                "\n\nThe \(written > 0 ? "\(DocumentEdits.grouped(left)) unapplied" : "staged") changes are kept, so you can fix them and apply again, or discard them."))
        }
    }
}

struct DocumentEditorRequest: Identifiable {
    let id = UUID()
    let collection: DocumentEdits.Collection
    /// The document as staged for an edit; nil for an insert.
    let original: DocumentEdits.Change?
    let text: String
}

/// The document editor: the whole document as JSON, or its top-level fields one by one. The engine checks the document
/// before it is staged; a document that doesn't check keeps the sheet open with the reason.
struct DocumentEditorSheet: View {
    private enum EditForm: String, Hashable { case json = "JSON document", fields = "Fields" }
    private struct FieldRow: Identifiable {
        let id = UUID()
        var name: String
        var value: String
        let existing: Bool
        var remove = false
    }

    let request: DocumentEditorRequest
    let editor: DocumentEditor
    let stage: (DocumentEdits.Change) -> String?
    @Environment(\.dismiss) private var dismiss
    @State private var text: String
    @State private var form = EditForm.json
    @State private var rows: [FieldRow] = []
    @State private var error = ""

    init(request: DocumentEditorRequest, editor: DocumentEditor, stage: @escaping (DocumentEdits.Change) -> String?) {
        self.request = request
        self.editor = editor
        self.stage = stage
        _text = State(initialValue: request.text)
    }

    private var format: String {
        if editor.engineName == "MongoDB" {
            return "Write the document as relaxed Extended JSON: ObjectIds as {\"$oid\": …}, dates as {\"$date\": …}, decimals as {\"$numberDecimal\": …}. Fields you leave as they were keep their BSON types."
        }
        return request.collection.edge ? "Write the edge as JSON. _from and _to are document _ids, collection/key." : "Write the document as JSON."
    }

    private var title: String {
        guard let original = request.original else { return "Insert into " + request.collection.name }
        return "Edit document / \(request.collection.name) / \(original.label)"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(title).font(.title2.bold())
            Text("This stages the change locally. Nothing is written until you review and apply. \(format)")
                .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            if request.original != nil {
                Text("\(editor.engineName == "MongoDB" ? "_id" : "_key and _id") can't change; to move a document, insert a copy and delete it.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            Picker("Edit as", selection: Binding(get: { form }, set: switchForm)) {
                Text(EditForm.json.rawValue).tag(EditForm.json)
                Text(EditForm.fields.rawValue).tag(EditForm.fields)
            }
            .pickerStyle(.segmented).labelsHidden().frame(width: 260)
            if form == .json {
                TextEditor(text: $text)
                    .font(.system(.body, design: .monospaced))
                    .frame(minHeight: 320, idealHeight: 420)
                    .overlay(RoundedRectangle(cornerRadius: 6).strokeBorder(Color.secondary.opacity(0.3)))
                    .accessibilityLabel("Document JSON")
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 8) {
                        ForEach($rows) { $row in
                            HStack(alignment: .top, spacing: 8) {
                                TextField("field", text: $row.name).font(.system(.body, design: .monospaced))
                                    .textFieldStyle(.roundedBorder).frame(width: 170).disabled(row.existing)
                                    .accessibilityLabel("Field name")
                                TextField("JSON value, like \"text\" or 12", text: $row.value, axis: .vertical)
                                    .font(.system(.body, design: .monospaced)).textFieldStyle(.roundedBorder).lineLimit(1...6)
                                    .accessibilityLabel("\(row.name.isEmpty ? "New field" : row.name) · JSON value")
                                Toggle("Remove", isOn: $row.remove).accessibilityLabel("Remove \(row.name.isEmpty ? "new field" : row.name)")
                            }
                        }
                        Button("Add field") { rows.append(FieldRow(name: "", value: "", existing: false)) }
                    }.padding(.trailing, 10)
                }.frame(minHeight: 320, idealHeight: 420)
            }
            if !error.isEmpty { Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
            HStack {
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Spacer()
                Button(request.original == nil ? "Stage insert" : "Stage changes", action: submit).keyboardShortcut(.defaultAction)
            }
        }
        .padding(18)
        .frame(minWidth: 640, minHeight: 520)
    }

    private func composed() throws -> String {
        try DocumentEdits.compose(rows.filter { !$0.remove && !($0.name.isEmpty && $0.value.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty) }
            .map { (name: $0.name, value: $0.value) })
    }

    private func switchForm(_ next: EditForm) {
        guard next != form else { return }
        do {
            if next == .fields {
                rows = try DocumentEdits.fields(text).map { FieldRow(name: $0.name, value: $0.value, existing: true) }
            } else {
                text = try composed()
            }
            form = next
            error = ""
        } catch {
            self.error = next == .fields ? "Fix the JSON before editing field by field: \(error.localizedDescription)" : error.localizedDescription
        }
    }

    private func submit() {
        do {
            let written = form == .fields ? try composed() : text
            let change = try editor.checkDocument(request.collection, original: request.original, text: written)
            if let refused = stage(change) {
                error = refused
                return
            }
            dismiss()
        } catch {
            self.error = error.localizedDescription
        }
    }
}

/// Lists the batch for review: each change's field diff, its original document and the exact operation it runs; a
/// change can be removed, and the batch applied.
struct DocumentChangeReview: View {
    @Binding var edits: DocumentEdits.Session
    let editor: DocumentEditor
    let production: Bool
    /// Why the batch can't apply atomically (a standalone MongoDB server); nil when it is one transaction.
    let oneByOne: String?
    let apply: () -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var selected: UUID?

    private var changes: [DocumentEdits.Change] { edits.batch.changes }
    private var canApply: Bool { !changes.isEmpty && edits.enabled }

    private var guidance: String {
        if changes.isEmpty { return "" }
        if !canApply { return "You can inspect or remove staged changes. Close this review and enable document edits to apply them." }
        if oneByOne == nil { return "\(editor.engineName) applies the remaining changes in one transaction. A conflict rolls back the batch." }
        return "A document that changed since it was staged is a conflict and stops the batch there."
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Review staged changes").font(.title2.bold())
            HStack(spacing: 10) {
                Text("\(editor.engineName) · \(editor.editTarget)").font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                if production {
                    Label("Production connection", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                }
            }
            if let oneByOne {
                Label("Not atomic", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                Text("\(oneByOne) The changes are applied one by one, in order; the first conflict or error stops the batch, and the changes before it stay written.")
                    .fixedSize(horizontal: false, vertical: true)
            }
            if !guidance.isEmpty { Text(guidance).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            Text(changes.isEmpty ? "No staged changes remain" : "\(DocumentEdits.grouped(changes.count)) staged \(changes.count == 1 ? "change" : "changes")")
                .font(.callout.monospacedDigit())
            HStack(alignment: .top, spacing: 12) {
                List(selection: $selected) {
                    ForEach(Array(changes.enumerated()), id: \.element.id) { index, change in
                        Text(change.caption(index + 1)).tag(change.id)
                    }
                }
                .frame(width: 260)
                .accessibilityLabel("Staged changes")
                detail.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            }
            .frame(minHeight: 340)
            HStack {
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
                Spacer()
                if canApply {
                    Button(DocumentEdits.applyTitle(changes.count)) {
                        dismiss()
                        apply()
                    }
                    .keyboardShortcut(.defaultAction)
                }
            }
        }
        .padding(18)
        .frame(minWidth: 820, minHeight: 580)
        .onAppear { selected = changes.first?.id }
    }

    @ViewBuilder private var detail: some View {
        if let change = changes.first(where: { $0.id == selected }) {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Text(change.title).font(.headline)
                    Text("Changes").font(.subheadline.bold())
                    Text(change.reviewDiff(editor.engineName)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                        .accessibilityLabel("Field changes: added, removed and changed paths")
                    if let shown = change.originalShown {
                        DisclosureGroup(change.kind == .delete ? "Document to delete" : "Original document") {
                            Text(DocumentEdits.indented(shown)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                    Text("Operation").font(.subheadline.bold())
                    Text(editor.plan(change).joined(separator: "\n\n")).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                        .accessibilityLabel("Operation that will run, with its values")
                    Button("Remove selected change") {
                        let index = changes.firstIndex { $0.id == change.id } ?? 0
                        edits.batch.remove(change.id)
                        selected = changes.isEmpty ? nil : changes[min(index, changes.count - 1)].id
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.trailing, 10)
            }
        } else {
            Text(changes.isEmpty ? "No pending changes" : "Select a change to see its diff and operation.").foregroundStyle(.secondary)
        }
    }
}
