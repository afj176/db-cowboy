import SwiftUI

/// The views of reviewed typed edits on Redis keys (README, Redis): the bar above a key's entries with the "Enable
/// edits" toggle, the typed actions and the batch summary; the edit sheet; and the review sheet that lists each change
/// with the exact commands it runs. The data lives in RedisEdits.swift; RedisView stages and applies.

/// The bar above a key's entries.
struct RedisEditsBar: View {
    @Binding var enabled: Bool
    /// A key is selected, so edits can be turned on.
    let canEnable: Bool
    /// The selected key's actions; empty while edits are off.
    let actions: [RedisEdits.Action]
    let entrySelected: Bool
    let summary: String
    let pending: Int
    let busy: Bool
    let newKey: () -> Void
    let act: (RedisEdits.Action) -> Void
    let discard: () -> Void
    let review: () -> Void
    @State private var confirmingDiscard = false
    @Environment(\.trail) private var theme

    private var reviewTitle: String { enabled ? "Review and apply" : "Review changes" }

    private func hint(_ action: RedisEdits.Action) -> String {
        action.needsEntry && !entrySelected ? "Select an entry first." : RedisEdits.kindName(action.kind) + " · staged for review"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                Toggle("Enable edits", isOn: $enabled).toggleStyle(.switch).disabled(busy || !canEnable)
                    .help("Stage typed edits to this key, then review the exact commands before they are written in one transaction.")
                if enabled {
                    ScrollView(.horizontal, showsIndicators: false) {
                        HStack(spacing: 6) {
                            Button("New key…", action: newKey).disabled(busy)
                            ForEach(actions) { action in
                                Button(action.title) { act(action) }
                                    .disabled(busy || (action.needsEntry && !entrySelected))
                                    .help(hint(action))
                            }
                        }
                    }
                }
                Spacer(minLength: 0)
            }
            if pending > 0 {
                HStack(spacing: 10) {
                    Image(systemName: "tray.full").foregroundStyle(theme.ink2).accessibilityHidden(true)
                    Text(summary).font(.trail(13).monospacedDigit()).foregroundStyle(theme.ink)
                    Spacer()
                    Button("Discard") { confirmingDiscard = true }.disabled(busy)
                    Button(reviewTitle, action: review).buttonStyle(.trailPrimary).disabled(busy)
                }
            }
        }
        .buttonStyle(.trail)
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(RoundedRectangle(cornerRadius: 12).fill(pending == 0 ? theme.track : theme.warningFill))
        .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(pending == 0 ? theme.line : theme.warningBorder, lineWidth: 1))
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard", role: .destructive, action: discard)
        } message: {
            Text("Discard \(pending) local changes? No database writes have been made.")
        }
    }
}

/// What the edit sheet starts from: the action, its key (empty for a new key), and the part and value it starts with.
struct RedisEditRequest: Identifiable {
    let id = UUID()
    let kind: RedisEditKind
    let key: Data
    var part = ""
    var value = ""
    var index: Int64 = 0
    var note = ""
}

/// Asks for what one typed edit needs, then stages it.
struct RedisEditSheet: View {
    let request: RedisEditRequest
    /// Stages the change (RedisView checks it against the key and adds it to the batch).
    let stage: (RedisChange) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var keyName = ""
    @State private var type = "string"
    @State private var part: String
    @State private var value: String
    @State private var score: String
    @State private var fields = ""
    @State private var ttl = ""
    @State private var error = ""

    init(request: RedisEditRequest, stage: @escaping (RedisChange) -> Void) {
        self.request = request
        self.stage = stage
        _part = State(initialValue: request.part)
        _value = State(initialValue: request.kind == .zsetAdd ? "" : request.value)
        _score = State(initialValue: request.kind == .zsetAdd ? request.value : "")
    }

    private var kind: RedisEditKind { request.kind }
    private var creating: Bool { kind == .create }

    private var title: String {
        if creating { return RedisEdits.kindName(.create, type: type) + " · " + (keyName.isEmpty ? "new key" : keyName) }
        return RedisEdits.kindName(kind) + " · " + RedisWorkspace.display(request.key)
    }

    /// The label of the field, member, JSON path or new name, or nil when the edit has none.
    private var partLabel: String? {
        switch kind {
        case .hashSet: return "Field"
        case .setAdd, .zsetAdd: return "Member"
        case .jsonSet: return "JSON path"
        case .rename: return "New name"
        case .create:
            if type == "hash" { return "Field" }
            if type == "set" || type == "zset" { return "Member" }
            return nil
        default: return nil
        }
    }

    /// The label of the value, or nil when the edit has none.
    private var valueLabel: String? {
        switch kind {
        case .stringSet, .hashSet, .listPushLeft, .listPushRight, .listSet: return "Value"
        case .jsonSet: return "JSON value"
        case .create:
            if type == "string" || type == "hash" || type == "list" { return "Value" }
            if type == "ReJSON-RL" { return "JSON value" }
            return nil
        default: return nil
        }
    }

    private var asksScore: Bool { kind == .zsetAdd || (creating && type == "zset") }
    private var asksFields: Bool { kind == .streamAdd || (creating && type == "stream") }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(title).font(.title2.bold())
            Text("This stages the change locally. Nothing is written until you review and apply.").foregroundStyle(.secondary)
            if !request.note.isEmpty {
                Text(request.note).font(.caption).foregroundStyle(.secondary)
            }
            if creating {
                TextField("Key", text: $keyName).font(.system(.body, design: .monospaced)).textFieldStyle(.roundedBorder)
                Picker("Type", selection: $type) {
                    ForEach(RedisEdits.creatableTypes.indices, id: \.self) { index in
                        Text(RedisEdits.creatableTypes[index].name).tag(RedisEdits.creatableTypes[index].type)
                    }
                }
            }
            if kind == .listSet {
                Text("Element \(request.index + 1)").font(.caption).foregroundStyle(.secondary)
            }
            if let partLabel {
                TextField(partLabel, text: $part).font(.system(.body, design: .monospaced)).textFieldStyle(.roundedBorder)
                    .accessibilityLabel(partLabel)
            }
            if asksScore {
                TextField("Score", text: $score).font(.system(.body, design: .monospaced)).textFieldStyle(.roundedBorder)
            }
            if let valueLabel {
                Text(valueLabel).font(.headline)
                TextEditor(text: $value).font(.system(.body, design: .monospaced)).frame(minHeight: 90, maxHeight: 260)
                    .accessibilityLabel(valueLabel)
            }
            if asksFields {
                Text("Fields, one per line as name=value").font(.headline)
                TextEditor(text: $fields).font(.system(.body, design: .monospaced)).frame(minHeight: 90, maxHeight: 220)
                    .accessibilityLabel("Fields, one per line as name=value")
            }
            if kind == .expire {
                TextField("Time to live in seconds", text: $ttl).textFieldStyle(.roundedBorder)
            }
            if !error.isEmpty { Text(error).foregroundStyle(.red) }
            HStack {
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Spacer()
                Button("Stage change") { submit() }.keyboardShortcut(.defaultAction)
            }
        }
        .padding(18)
        .frame(minWidth: 540)
    }

    private func submit() {
        let key = creating ? Data(keyName.utf8) : request.key
        if key.isEmpty {
            error = "Enter a key name."
            return
        }
        var change = RedisChange(kind, key)
        change.part = Data(part.utf8)
        change.value = Data(value.utf8)
        change.score = score
        change.index = request.index
        change.type = creating ? type : ""
        if asksFields {
            let parsed = RedisEdits.parseFields(fields)
            if let problem = parsed.problem {
                error = problem
                return
            }
            change.fields = parsed.fields
        }
        if kind == .expire {
            let parsed = RedisEdits.parseTtl(ttl)
            if let problem = parsed.problem {
                error = problem
                return
            }
            change.milliseconds = parsed.milliseconds
        }
        stage(change)
        dismiss()
    }
}

/// Lists the batch for review: each change's before → after, the key's state when staged and the exact commands; a
/// change can be removed, and the batch applied in one MULTI … EXEC.
struct RedisEditReview: View {
    @Binding var batch: RedisEditBatch
    /// "Redis · host:port · DB n".
    let connection: String
    let production: Bool
    let enabled: Bool
    let cluster: Bool
    let apply: () -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var selected: UUID?
    @State private var confirmingDiscard = false

    private var count: Int { batch.changes.count }
    private var countText: String { count == 0 ? "No staged changes remain" : "\(count) staged \(count == 1 ? "change" : "changes")" }
    private var applyTitle: String { "Apply \(count) \(count == 1 ? "change" : "changes")" }

    private var guidance: String {
        if count == 0 { return "" }
        if !enabled { return "You can inspect or remove staged changes. Close this review and enable edits to apply them." }
        let text = "Redis applies the remaining changes in one MULTI … EXEC transaction. First WATCH and a fresh TYPE and DUMP of each key check that nothing changed since staging; a conflict writes nothing."
        return cluster ? text + " Every key in the batch is in one hash slot." : text
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Review staged changes").font(.title2.bold())
            HStack(spacing: 10) {
                Text(connection).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                if production {
                    Label("Production connection", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                }
            }
            Text(countText).font(.callout.monospacedDigit())
            Text(guidance).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            HStack(alignment: .top, spacing: 12) {
                List(selection: $selected) {
                    ForEach(Array(batch.changes.enumerated()), id: \.element.id) { index, change in
                        Text(change.caption(index + 1)).tag(change.id)
                    }
                }
                .frame(width: 260)
                .accessibilityLabel("Staged changes")
                detail.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            }
            .frame(minHeight: 300)
            HStack {
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Discard", role: .destructive) { confirmingDiscard = true }.disabled(batch.isEmpty)
                Spacer()
                Button(applyTitle) {
                    dismiss()
                    apply()
                }
                .keyboardShortcut(.defaultAction)
                .disabled(!enabled || batch.isEmpty)
            }
        }
        .padding(18)
        .frame(minWidth: 780, minHeight: 540)
        .onAppear { selected = batch.changes.first?.id }
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard", role: .destructive) {
                batch.clear()
                dismiss()
            }
        } message: {
            Text("Discard \(count) local changes? No database writes have been made.")
        }
    }

    private func commandText(_ change: RedisChange) -> String {
        guard let commands = try? RedisEdits.commands(change) else { return "This change can't be written." }
        return commands.map(RedisEdits.show).joined(separator: "\n")
    }

    private func stateText(_ change: RedisChange) -> String {
        var text = change.original.review
        if let destination = change.destination { text += "\nNew name when staged: " + destination.review }
        return text
    }

    @ViewBuilder private var detail: some View {
        if let change = batch.changes.first(where: { $0.id == selected }) {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Text(change.title).font(.headline)
                    Text("Before → after").font(.subheadline.bold())
                    Text(RedisEdits.describe(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                    Text("Key when staged").font(.subheadline.bold())
                    Text(stateText(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                    Text("Commands that will run, inside MULTI … EXEC").font(.subheadline.bold())
                    Text(commandText(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                    Button("Remove selected change") {
                        batch.remove(change.id)
                        selected = batch.changes.first?.id
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.trailing, 10)
            }
        } else {
            Text(batch.isEmpty ? "No pending changes" : "Select a change to see its commands.").foregroundStyle(.secondary)
        }
    }
}
