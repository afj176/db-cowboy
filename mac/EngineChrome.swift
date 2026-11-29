import AppKit
import SwiftUI

// Shared chrome for the engine pages in the main window (designs/mongo.html, designs/redis.html).

/// Breadcrumb "Survey Office / Engine / …", then the object title and its type badge.
struct EnginePageHeader<Accessory: View>: View {
    private let engine: String
    private let path: [String]
    private let title: String
    private let badge: String?
    private let closeShortcut: Bool
    private let close: () -> Void
    private let accessory: Accessory
    @Environment(\.surveyChrome) private var chrome

    init(engine: String, path: [String] = [], title: String, badge: String? = nil, closeShortcut: Bool = true,
         close: @escaping () -> Void, @ViewBuilder accessory: () -> Accessory) {
        self.engine = engine
        self.path = path
        self.title = title
        self.badge = badge
        self.closeShortcut = closeShortcut
        self.close = close
        self.accessory = accessory()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            HStack(spacing: 10) {
                Button("Survey Office", action: close)
                    .buttonStyle(.plain)
                    .foregroundStyle(chrome.breadcrumb)
                    .keyboardShortcut(closeShortcut ? .cancelAction : nil)
                    .help("Return to Survey Office")
                ForEach(Array(([engine] + path).enumerated()), id: \.offset) { item in
                    Text("/").foregroundStyle(chrome.breadcrumb).accessibilityHidden(true)
                    Text(item.element).foregroundStyle(chrome.breadcrumb).lineLimit(1)
                }
                Spacer(minLength: 12)
                accessory
            }
            .font(.system(size: 13))
            HStack(spacing: 13) {
                Text(title)
                    .font(.system(size: 32, weight: .bold))
                    .tracking(-1.2)
                    .foregroundColor(chrome.title)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .textSelection(.enabled)
                    .accessibilityAddTraits(.isHeader)
                if let badge { EngineTypeBadge(text: badge) }
                Spacer(minLength: 0)
            }
        }
        .padding(.horizontal, 26)
        .padding(.top, 20)
        .padding(.bottom, 4)
    }
}

/// The bordered type tag next to an object title, e.g. "Collection" or "Hash".
struct EngineTypeBadge: View {
    let text: String
    @Environment(\.surveyChrome) private var chrome

    var body: some View {
        Text(text)
            .font(.system(size: 12, weight: .semibold))
            .foregroundStyle(chrome.ink)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .overlay(RoundedRectangle(cornerRadius: 4).strokeBorder(chrome.badgeBorder, lineWidth: 1))
    }
}

struct EngineTab<Value: Hashable>: Identifiable {
    let value: Value
    let title: String
    var id: Value { value }

    init(_ title: String, _ value: Value) {
        self.title = title
        self.value = value
    }
}

/// Text tabs with a rust underline on the active tab and a rule beneath, in place of a segmented picker.
struct EngineTabStrip<Value: Hashable>: View {
    private let label: String
    @Binding private var selection: Value
    private let tabs: [EngineTab<Value>]
    @Environment(\.surveyChrome) private var chrome

    init(_ label: String, selection: Binding<Value>, tabs: [EngineTab<Value>]) {
        self.label = label
        _selection = selection
        self.tabs = tabs
    }

    var body: some View {
        HStack(alignment: .bottom, spacing: 25) {
            ForEach(tabs) { tab in
                let active = tab.value == selection
                Button {
                    selection = tab.value
                } label: {
                    VStack(spacing: 7) {
                        Text(tab.title)
                            .font(.system(size: 15, weight: active ? .bold : .regular))
                            .foregroundColor(active ? chrome.tabActive : chrome.ink)
                        Rectangle().fill(active ? chrome.tabUnderline : Color.clear).frame(height: 3)
                    }
                    .padding(.horizontal, 2)
                    .fixedSize()
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
            }
            Spacer(minLength: 0)
        }
        .padding(.top, 6)
        .background(alignment: .bottom) {
            Rectangle().fill(chrome.tabRule).frame(height: 1)
        }
        .accessibilityElement(children: .contain)
        .accessibilityLabel(label)
    }
}

/// Small uppercase caption for sidebar and inspector sections, e.g. "COLLECTION EXPLORER".
struct EngineSectionCaption: View {
    private let text: String
    @Environment(\.surveyChrome) private var chrome

    init(_ text: String) {
        self.text = text
    }

    var body: some View {
        Text(text.uppercased())
            .font(.system(size: 11, weight: .bold))
            .tracking(1.25)
            .foregroundColor(chrome.caption)
            .lineLimit(1)
            .accessibilityLabel(text)
            .accessibilityAddTraits(.isHeader)
    }
}

/// The locked "Write actions" block: a heading, a note, and the disabled write buttons.
struct EngineWriteActions: View {
    let actions: [String]
    @Environment(\.surveyChrome) private var chrome

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Label("Write actions", systemImage: "lock")
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(chrome.ink)
            Text("Disabled for this read-only session.")
                .font(.system(size: 12))
                .foregroundStyle(chrome.muted)
            ForEach(actions, id: \.self) { title in
                Button(title) {}
                    .controlSize(.small)
                    .disabled(true)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.top, 18)
    }
}

struct EngineFact {
    let label: String
    let value: String

    init(_ label: String, _ value: String) {
        self.label = label
        self.value = value
    }
}

/// The right-hand inspector column: caption, title, ruled facts, extra content and the write-actions block.
struct EngineInspector<Content: View>: View {
    private let caption: String
    private let title: String?
    private let facts: [EngineFact]
    private let writeActions: [String]
    private let content: Content
    @Environment(\.surveyChrome) private var chrome

    init(_ caption: String, title: String?, facts: [EngineFact], writeActions: [String],
         @ViewBuilder content: () -> Content) {
        self.caption = caption
        self.title = title
        self.facts = facts
        self.writeActions = writeActions
        self.content = content()
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                EngineSectionCaption(caption)
                if let title {
                    Text(title)
                        .font(.system(size: 19, weight: .semibold))
                        .foregroundColor(chrome.title)
                        .lineLimit(2)
                        .textSelection(.enabled)
                        .padding(.top, 10)
                        .padding(.bottom, 8)
                }
                ForEach(Array(facts.enumerated()), id: \.offset) { item in
                    VStack(alignment: .leading, spacing: 4) {
                        Text(item.element.label).font(.system(size: 12)).foregroundStyle(chrome.muted)
                        Text(item.element.value)
                            .fontWeight(.semibold)
                            .foregroundStyle(chrome.ink)
                            .lineLimit(3)
                            .textSelection(.enabled)
                    }
                    .padding(.vertical, 8)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .overlay(alignment: .bottom) {
                        Rectangle().fill(chrome.factRule).frame(height: 1)
                    }
                }
                content
                if !writeActions.isEmpty { EngineWriteActions(actions: writeActions) }
            }
            .padding(.leading, 20)
            .padding(.trailing, 14)
            .padding(.vertical, 20)
        }
        .frame(width: 245)
        .frame(maxHeight: .infinity, alignment: .top)
        .overlay(alignment: .leading) {
            Rectangle().fill(chrome.inspectorBorder).frame(width: 1)
        }
    }
}

extension EngineInspector where Content == EmptyView {
    init(_ caption: String, title: String?, facts: [EngineFact], writeActions: [String]) {
        self.init(caption, title: title, facts: facts, writeActions: writeActions) { EmptyView() }
    }
}

/// Sidebar panes: the Survey sidebar tint, 222pt by default.
struct EngineSidebarStyle: ViewModifier {
    @Environment(\.surveyChrome) private var chrome

    func body(content: Content) -> some View {
        content.background(chrome.sidebar)
    }
}

/// The note line beneath an engine page's data, e.g. operation status and its Cancel button.
struct EngineNoteStyle: ViewModifier {
    @Environment(\.surveyChrome) private var chrome

    func body(content: Content) -> some View {
        content
            .font(.system(size: 12))
            .foregroundStyle(chrome.muted)
            .padding(.horizontal, 26)
            .padding(.vertical, 8)
    }
}

/// The sidebar find field: a plain text field on the field tint with a thin border.
struct EngineFieldStyle: ViewModifier {
    @Environment(\.surveyChrome) private var chrome

    func body(content: Content) -> some View {
        content
            .textFieldStyle(.plain)
            .font(.system(size: 13))
            .padding(.horizontal, 9)
            .padding(.vertical, 8)
            .background(RoundedRectangle(cornerRadius: 4).fill(chrome.field))
            .overlay(RoundedRectangle(cornerRadius: 4).strokeBorder(chrome.fieldBorder, lineWidth: 1))
    }
}

extension View {
    func engineField() -> some View { modifier(EngineFieldStyle()) }
    func engineSidebar() -> some View { modifier(EngineSidebarStyle()) }
    func engineNote() -> some View { modifier(EngineNoteStyle()) }
}

/// Paper toolbar buttons with a thin border, e.g. "Filter documents" and "Refresh".
struct SurveyToolButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        SurveyToolButton(configuration: configuration)
    }
}

struct SurveyToolButton: View {
    let configuration: ButtonStyleConfiguration
    @Environment(\.isEnabled) private var enabled
    @Environment(\.surveyChrome) private var chrome

    var body: some View {
        configuration.label
            .font(.system(size: 13))
            .foregroundStyle(chrome.ink)
            .lineLimit(1)
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .background(RoundedRectangle(cornerRadius: 4).fill(chrome.control))
            .overlay(RoundedRectangle(cornerRadius: 4).strokeBorder(chrome.controlBorder, lineWidth: 1))
            .opacity(enabled ? (configuration.isPressed ? 0.7 : 1) : 0.45)
            .contentShape(Rectangle())
    }
}

extension ButtonStyle where Self == SurveyToolButtonStyle {
    static var surveyTool: SurveyToolButtonStyle { SurveyToolButtonStyle() }
}

/// The main window's bottom bar: a connection dot and endpoint, the given content, then the route identity.
struct SurveyStatusBar<Content: View>: View {
    private let connected: Bool
    private let connection: String
    private let identity: String
    private let content: Content
    @Environment(\.surveyChrome) private var chrome

    init(connected: Bool, connection: String, identity: String, @ViewBuilder content: () -> Content) {
        self.connected = connected
        self.connection = connection
        self.identity = identity
        self.content = content()
    }

    var body: some View {
        HStack(spacing: 10) {
            HStack(spacing: 7) {
                Circle()
                    .fill(connected ? chrome.statusDot : chrome.muted)
                    .frame(width: 7, height: 7)
                    .accessibilityHidden(true)
                Text(connection).lineLimit(1).truncationMode(.middle)
            }
            .layoutPriority(1)
            content
            Spacer(minLength: 8)
            Text(identity).lineLimit(1).truncationMode(.middle).layoutPriority(1)
        }
        .font(.system(size: 12))
        .foregroundStyle(chrome.ink)
        .padding(.horizontal, 18)
        .padding(.vertical, 6)
        .background(chrome.statusBar)
        .overlay(alignment: .top) {
            Rectangle().fill(chrome.statusBorder).frame(height: 1)
        }
    }
}
