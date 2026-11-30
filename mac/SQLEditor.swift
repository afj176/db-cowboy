import AppKit
import SwiftUI

struct SQLEditor: NSViewRepresentable {
    @Binding var text: String
    @Binding var selection: NSRange
    var editable: Bool
    var focusRequest = 0
    var language: QueryLanguage = .sql
    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.colorSchemeContrast) private var contrast

    private var syntaxAppearance: SyntaxAppearance {
        if contrast == .increased { return .highContrast }
        return colorScheme == .dark ? .dark : .light
    }

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSTextView.scrollableTextView()
        guard let editor = scroll.documentView as? NSTextView else { return scroll }
        editor.delegate = context.coordinator
        editor.isRichText = false
        editor.isAutomaticQuoteSubstitutionEnabled = false
        editor.isAutomaticDashSubstitutionEnabled = false
        editor.isAutomaticTextReplacementEnabled = false
        editor.isAutomaticSpellingCorrectionEnabled = false
        editor.isContinuousSpellCheckingEnabled = false
        editor.allowsUndo = true
        editor.font = .monospacedSystemFont(ofSize: NSFont.systemFontSize, weight: .regular)
        editor.textContainerInset = NSSize(width: 6, height: 6)
        editor.setAccessibilityLabel(language == .aql ? "AQL query" : "SQL statement")
        context.coordinator.schedule(editor, appearance: syntaxAppearance)
        return scroll
    }

    func updateNSView(_ view: NSScrollView, context: Context) {
        guard let editor = view.documentView as? NSTextView else { return }
        let coordinator = context.coordinator
        coordinator.parent = self
        coordinator.updating = true
        defer { coordinator.updating = false }
        editor.isEditable = editable
        if editor.string != text { editor.string = text }
        let count = (text as NSString).length
        let start = min(selection.location, count)
        let range = NSRange(location: start, length: min(selection.length, count - start))
        if editor.selectedRange() != range { editor.setSelectedRange(range) }
        coordinator.schedule(editor, appearance: syntaxAppearance)
        if coordinator.focusRequest != focusRequest {
            coordinator.focusRequest = focusRequest
            DispatchQueue.main.async { [weak editor] in
                guard let editor, editor.isEditable else { return }
                editor.scrollRangeToVisible(editor.selectedRange())
                editor.window?.makeFirstResponder(editor)
            }
        }
    }

    fileprivate enum SyntaxAppearance: Equatable, Sendable {
        case light, dark, highContrast

        var colors: [NSColor] {
            let rgb: [UInt32] = self == .dark
                ? [0xc9a3ff, 0x94d1a6, 0xa2b9ca, 0xedbc79, 0x7cc8e7]
                : [0x6a3c9f, 0x246f45, 0x536675, 0x99581b, 0x1e6090]
            return rgb.map { value in
                NSColor(srgbRed: CGFloat((value >> 16) & 255) / 255,
                        green: CGFloat((value >> 8) & 255) / 255,
                        blue: CGFloat(value & 255) / 255, alpha: 1)
            }
        }
    }

    final class Coordinator: NSObject, NSTextViewDelegate {
        var parent: SQLEditor
        var updating = false
        var focusRequest = 0
        private var pendingHighlight: DispatchWorkItem?
        private var highlightRevision = 0
        private var highlightedText: String?
        private var highlightedAppearance: SyntaxAppearance?

        init(_ parent: SQLEditor) { self.parent = parent }

        fileprivate func schedule(_ editor: NSTextView, appearance: SyntaxAppearance) {
            guard !editor.hasMarkedText() else { return }
            let text = editor.string
            guard text != highlightedText || appearance != highlightedAppearance else { return }
            highlightedText = text
            highlightedAppearance = appearance
            pendingHighlight?.cancel()
            highlightRevision += 1
            let revision = highlightRevision
            let language = parent.language
            let worker = DispatchWorkItem { [weak self, weak editor] in
                let spans = appearance == .highContrast ? [] : language.highlights(text)
                DispatchQueue.main.async { [weak self, weak editor] in
                    guard let self, self.highlightRevision == revision, let editor,
                          editor.string == text, !editor.hasMarkedText(), let layout = editor.layoutManager else { return }
                    let range = NSRange(location: 0, length: (text as NSString).length)
                    guard range.length > 0 else { return }
                    layout.removeTemporaryAttribute(.foregroundColor, forCharacterRange: range)
                    let colors = appearance.colors
                    for span in spans {
                        layout.addTemporaryAttribute(.foregroundColor, value: colors[span.syntax.rawValue],
                                                     forCharacterRange: span.range)
                    }
                }
            }
            pendingHighlight = worker
            DispatchQueue.global(qos: .userInitiated).asyncAfter(deadline: .now() + .milliseconds(65), execute: worker)
        }

        func textDidChange(_ notification: Notification) {
            guard !updating, let editor = notification.object as? NSTextView else { return }
            parent.text = editor.string
            parent.selection = editor.selectedRange()
            schedule(editor, appearance: parent.syntaxAppearance)
        }

        func textViewDidChangeSelection(_ notification: Notification) {
            guard !updating, let editor = notification.object as? NSTextView else { return }
            parent.selection = editor.selectedRange()
        }

        func textView(_ textView: NSTextView, doCommandBy commandSelector: Selector) -> Bool {
            guard commandSelector == #selector(NSStandardKeyBindingResponding.insertTab(_:)), textView.isEditable,
                  !textView.hasMarkedText() else { return false }
            textView.insertText("    ", replacementRange: textView.selectedRange())
            return true
        }
    }
}
