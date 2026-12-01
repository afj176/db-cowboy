import AppKit
import SwiftUI

// The shared "Trail Map" workspace shell (the Trail Map design): sidebar, tab strip, object header, view switch,
// inspector, status bar and the Read-only pill. PostgreSQL and the six other engines all render inside it.

/// Caps label: 11pt bold, 1pt tracking, ink-3. E.g. "PUBLIC · TABLES".
struct TrailCaps: View {
    private let text: String
    @Environment(\.trail) private var theme

    init(_ text: String) { self.text = text }

    var body: some View {
        Text(text.uppercased())
            .font(.trail(11, .bold))
            .tracking(1)
            .foregroundStyle(theme.ink3)
            .lineLimit(1)
            .accessibilityLabel(text)
            .accessibilityAddTraits(.isHeader)
    }
}

/// The soft type pill next to an object title, e.g. "Table" or "Hash".
struct TrailTypePill: View {
    let text: String
    @Environment(\.trail) private var theme

    var body: some View {
        Text(text)
            .font(.trail(12, .semibold))
            .foregroundStyle(theme.typeText)
            .padding(.horizontal, 9)
            .padding(.vertical, 3)
            .background(Capsule().fill(theme.typeFill))
    }
}

/// "PRODUCTION" badge for production connections.
struct TrailProductionBadge: View {
    @Environment(\.trail) private var theme

    var body: some View {
        Text("PRODUCTION")
            .font(.trail(10.5, .bold))
            .tracking(0.4)
            .foregroundStyle(theme.productionText)
            .padding(.horizontal, 7)
            .padding(.vertical, 3)
            .background(RoundedRectangle(cornerRadius: 5).fill(theme.productionFill))
            .accessibilityLabel("Production connection")
    }
}

/// The short warning card shown in the inspector of a production connection.
struct TrailProductionNote: View {
    var text = "This is a production connection. Editing stays off unless you turn it on for this session."
    @Environment(\.trail) private var theme

    var body: some View {
        Text(text)
            .font(.trail(12.5))
            .lineSpacing(3)
            .foregroundStyle(theme.warningText)
            .fixedSize(horizontal: false, vertical: true)
            .padding(12)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(RoundedRectangle(cornerRadius: 10).fill(theme.warningFill))
            .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(theme.warningBorder, lineWidth: 1))
    }
}

/// Rounded engine glyph with two white letters, e.g. "OU" on PostgreSQL blue.
struct TrailGlyph: View {
    let name: String
    let engine: EngineKind?
    var size: CGFloat = 34

    var body: some View {
        Text(TrailTheme.glyph(name))
            .font(.trail(size * 0.36, .bold))
            .foregroundStyle(Color.white)
            .frame(width: size, height: size)
            .background(RoundedRectangle(cornerRadius: size * 0.27).fill(TrailTheme.badge(engine)))
            .accessibilityHidden(true)
    }
}

/// Plain text field on the field tint with a thin border; `mono` for patterns, filters and URIs.
struct TrailFieldStyle: ViewModifier {
    var mono = false
    @Environment(\.trail) private var theme

    func body(content: Content) -> some View {
        content
            .textFieldStyle(.plain)
            .font(mono ? .trailMono(12.5) : .trail(13, .medium))
            .padding(.horizontal, 10)
            .frame(height: 34)
            .background(RoundedRectangle(cornerRadius: 8).fill(theme.field))
            .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(theme.fieldBorder, lineWidth: 1))
    }
}

extension View {
    func trailField(mono: Bool = false) -> some View { modifier(TrailFieldStyle(mono: mono)) }

    /// Toolbar menus drawn like the secondary buttons.
    func trailMenu() -> some View { modifier(TrailMenuStyle()) }
}

struct TrailMenuStyle: ViewModifier {
    @Environment(\.trail) private var theme
    @Environment(\.isEnabled) private var enabled

    func body(content: Content) -> some View {
        content
            .menuStyle(.borderlessButton)
            .font(.trail(13, .semibold))
            .fixedSize()
            .padding(.horizontal, 10)
            .frame(height: 32)
            .background(RoundedRectangle(cornerRadius: 8).fill(theme.surface))
            .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(theme.strong, lineWidth: 1))
            .opacity(enabled ? 1 : 0.45)
    }
}

/// Secondary ("tool") and primary (copper) buttons.
struct TrailButtonStyle: ButtonStyle {
    var primary = false

    func makeBody(configuration: Configuration) -> some View {
        TrailButton(configuration: configuration, primary: primary)
    }
}

struct TrailButton: View {
    let configuration: ButtonStyleConfiguration
    let primary: Bool
    @Environment(\.isEnabled) private var enabled
    @Environment(\.trail) private var theme

    var body: some View {
        configuration.label
            .font(.trail(13, primary ? .bold : .semibold))
            .foregroundStyle(primary ? theme.onAccent : theme.ink)
            .lineLimit(1)
            .padding(.horizontal, primary ? 16 : 12)
            .frame(height: primary ? 34 : 32)
            .background(RoundedRectangle(cornerRadius: primary ? 9 : 8)
                .fill(primary ? (configuration.isPressed ? theme.accentHover : theme.accent) : theme.surface))
            .overlay(RoundedRectangle(cornerRadius: primary ? 9 : 8)
                .strokeBorder(primary ? Color.clear : theme.strong, lineWidth: 1))
            .opacity(enabled ? (configuration.isPressed && !primary ? 0.75 : 1) : 0.45)
            .contentShape(Rectangle())
    }
}

extension ButtonStyle where Self == TrailButtonStyle {
    static var trail: TrailButtonStyle { TrailButtonStyle() }
    static var trailPrimary: TrailButtonStyle { TrailButtonStyle(primary: true) }
}

// MARK: Sidebar

/// The 256pt sidebar: connection header, then the given object list, then an optional footer.
struct TrailSidebar<Content: View, Footer: View>: View {
    private let title: String
    private let connected: Bool
    private let detail: String
    private let production: Bool
    private let content: Content
    private let footer: Footer
    @Environment(\.trail) private var theme

    init(title: String, connected: Bool, detail: String, production: Bool,
         @ViewBuilder content: () -> Content, @ViewBuilder footer: () -> Footer) {
        self.title = title
        self.connected = connected
        self.detail = detail
        self.production = production
        self.content = content()
        self.footer = footer()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 8) {
                    Text(title).font(.trail(16, .heavy)).foregroundStyle(theme.ink).lineLimit(1).truncationMode(.middle)
                    Circle().fill(connected ? theme.ok : theme.ink3.opacity(0.5)).frame(width: 8, height: 8)
                        .accessibilityLabel(connected ? "Connected" : "Not connected")
                }
                if !detail.isEmpty {
                    Text(detail).font(.trail(12.5)).foregroundStyle(theme.ink3).lineLimit(1).truncationMode(.middle)
                        .help(detail)
                }
                if production { TrailProductionBadge().padding(.top, 6) }
            }
            .padding(EdgeInsets(top: 16, leading: 16, bottom: 12, trailing: 16))
            .frame(maxWidth: .infinity, alignment: .leading)
            .overlay(alignment: .bottom) { Rectangle().fill(theme.line).frame(height: 1) }
            content.frame(maxHeight: .infinity, alignment: .top)
            footer
        }
        .frame(width: 256)
        .frame(maxHeight: .infinity)
        .background(theme.sunk)
        .overlay(alignment: .trailing) { Rectangle().fill(theme.line).frame(width: 1) }
    }
}

/// The "Find" label and field at the top of a sidebar list.
struct TrailFindField: View {
    let label: String
    let prompt: String
    @Binding var text: String
    var mono = false

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            TrailCaps(label).padding(.horizontal, 4)
            TextField(label, text: $text, prompt: Text(prompt)).trailField(mono: mono)
        }
        .padding(EdgeInsets(top: 12, leading: 12, bottom: 6, trailing: 12))
    }
}

/// A caps group header in the sidebar list, e.g. "public · Tables", with an optional count.
struct TrailGroupHeader: View {
    let title: String
    var count: Int?
    var first = false

    var body: some View {
        TrailCaps(count.map { "\(title) · \($0)" } ?? title)
            .padding(EdgeInsets(top: first ? 8 : 14, leading: 10, bottom: 6, trailing: 10))
    }
}

/// One object in the sidebar list. The selected item is a white chip with a shadow, in bold.
struct TrailSidebarRow: View {
    let title: String
    var detail: String?
    var mono = false
    var systemImage: String?
    let selected: Bool
    let action: () -> Void
    @Environment(\.trail) private var theme
    @State private var hovering = false

    var body: some View {
        Button(action: action) {
            HStack(spacing: 8) {
                if let systemImage {
                    Image(systemName: systemImage).font(.system(size: 11)).foregroundStyle(theme.ink3).frame(width: 14)
                }
                Text(title)
                    .font(mono ? .trailMono(12.5, selected ? .semibold : .regular) : .trail(13.5, selected ? .bold : .medium))
                    .foregroundStyle(theme.ink)
                    .lineLimit(1)
                    .truncationMode(.middle)
                Spacer(minLength: 6)
                if let detail {
                    Text(detail).font(.trail(11.5, .medium)).foregroundStyle(theme.ink3).lineLimit(1)
                }
            }
            .padding(.horizontal, 10)
            .frame(height: 30)
            .background(
                RoundedRectangle(cornerRadius: 7)
                    .fill(selected ? theme.surface : (hovering ? theme.hover : Color.clear))
                    .shadow(color: Color.black.opacity(selected ? 0.06 : 0), radius: 1, y: 1)
            )
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { hovering = $0 }
        .help(title)
        .accessibilityAddTraits(selected ? AccessibilityTraits.isSelected : [])
    }
}

/// An empty or nothing-selected message, with Rowdy's 07-empty-search pose.
struct TrailEmptyState: View {
    let text: String
    var size: CGFloat = 96
    @Environment(\.trail) private var theme

    var body: some View {
        VStack(spacing: 12) {
            RowdyArt(pose: "07-empty-search", size: size)
            Text(text).font(.trail(13.5)).foregroundStyle(theme.ink3).multilineTextAlignment(.center)
        }
        .padding(24)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
}

// MARK: Tabs and header

/// The top-rounded shape of a tab.
struct TrailTopRounded: Shape {
    var radius: CGFloat = 9

    func path(in rect: CGRect) -> Path {
        let r = min(radius, rect.height / 2, rect.width / 2)
        var path = Path()
        path.move(to: CGPoint(x: rect.minX, y: rect.maxY))
        path.addLine(to: CGPoint(x: rect.minX, y: rect.minY + r))
        path.addArc(center: CGPoint(x: rect.minX + r, y: rect.minY + r), radius: r,
                    startAngle: .degrees(180), endAngle: .degrees(270), clockwise: false)
        path.addLine(to: CGPoint(x: rect.maxX - r, y: rect.minY))
        path.addArc(center: CGPoint(x: rect.maxX - r, y: rect.minY + r), radius: r,
                    startAngle: .degrees(270), endAngle: .degrees(0), clockwise: false)
        path.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
        path.closeSubpath()
        return path
    }
}

struct TrailTab: Identifiable {
    let id: String
    let title: String
    var systemImage: String?
    let active: Bool
    let select: () -> Void
    var close: (() -> Void)?
}

/// The search button at the right of the tab strip; ⌘K.
struct TrailCommandButton: View {
    var width: CGFloat = 300
    var prompt = "Search or run a command"
    @Environment(\.trail) private var theme
    @Environment(\.openCommands) private var openCommands

    var body: some View {
        Button { openCommands() } label: {
            HStack(spacing: 8) {
                Image(systemName: "magnifyingglass").font(.system(size: 12, weight: .medium)).accessibilityHidden(true)
                Text(prompt).font(.trail(12.5, .medium)).lineLimit(1)
                Spacer(minLength: 4)
                Text("⌘K").font(.trailMono(11, .medium))
                    .padding(.horizontal, 6).padding(.vertical, 2)
                    .overlay(RoundedRectangle(cornerRadius: 5).strokeBorder(theme.line, lineWidth: 1))
            }
            .foregroundStyle(theme.ink3)
            .padding(.horizontal, 10)
            .frame(width: width, height: 32)
            .background(RoundedRectangle(cornerRadius: 8).fill(theme.surface))
            .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(theme.line, lineWidth: 1))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .keyboardShortcut("k", modifiers: .command)
        .accessibilityLabel("Commands")
        .help("Search commands, tables, saved connections and favorite queries")
    }
}

/// Shows or hides the inspector column everywhere; the choice is remembered.
enum TrailInspectorVisibility {
    static let key = "trailInspectorVisible"
}

struct TrailInspectorToggle: View {
    @AppStorage(TrailInspectorVisibility.key) private var visible = true
    @Environment(\.trail) private var theme

    var body: some View {
        Button { visible.toggle() } label: {
            Image(systemName: "sidebar.right").font(.system(size: 14))
                .foregroundStyle(visible ? theme.ink : theme.ink3)
                .frame(width: 32, height: 32)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .keyboardShortcut("i", modifiers: [.command, .option])
        .accessibilityLabel(visible ? "Hide inspector" : "Show inspector")
        .help(visible ? "Hide inspector" : "Show inspector")
    }
}

/// The 52pt tab strip: open objects and queries, "+" for a new SQL tab, then command search.
struct TrailTabStrip: View {
    let tabs: [TrailTab]
    var newTab: (() -> Void)?
    @Environment(\.trail) private var theme

    var body: some View {
        HStack(alignment: .bottom, spacing: 2) {
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(alignment: .bottom, spacing: 2) {
                    ForEach(tabs) { tab in TrailTabButton(tab: tab) }
                    if let newTab {
                        Button(action: newTab) {
                            Image(systemName: "plus").font(.system(size: 12, weight: .semibold))
                                .foregroundStyle(theme.ink2)
                                .frame(width: 32, height: 36)
                                .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .keyboardShortcut("t", modifiers: .command)
                        .accessibilityLabel("New SQL tab")
                        .help("New SQL tab")
                    }
                }
                .frame(height: 52, alignment: .bottom)
            }
            Spacer(minLength: 12)
            HStack(spacing: 6) {
                TrailCommandButton()
                TrailInspectorToggle()
            }
            .frame(height: 52)
        }
        .padding(.horizontal, 16)
        .frame(height: 52)
        .background(theme.paper)
        .overlay(alignment: .bottom) { Rectangle().fill(theme.line).frame(height: 1) }
    }
}

struct TrailTabButton: View {
    let tab: TrailTab
    @Environment(\.trail) private var theme
    @State private var hovering = false

    var body: some View {
        HStack(spacing: 8) {
            Button(action: tab.select) {
                HStack(spacing: 6) {
                    if let image = tab.systemImage {
                        Image(systemName: image).font(.system(size: 11)).accessibilityHidden(true)
                    }
                    Text(tab.title).font(.trail(13, .semibold)).lineLimit(1).truncationMode(.middle)
                }
                .foregroundStyle(tab.active ? theme.ink : theme.ink2)
                .frame(maxWidth: 220)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityAddTraits(tab.active ? AccessibilityTraits.isSelected : [])
            if let close = tab.close {
                Button(action: close) {
                    Image(systemName: "xmark").font(.system(size: 9, weight: .bold)).foregroundStyle(theme.ink3)
                        .frame(width: 16, height: 16).contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Close \(tab.title)")
                .help("Close \(tab.title)")
            }
        }
        .padding(.horizontal, 14)
        .frame(height: 36)
        .background(TrailTopRounded().fill(tab.active ? theme.surface : (hovering ? theme.track : Color.clear)))
        .overlay(alignment: .top) {
            if tab.active { Rectangle().fill(theme.accent).frame(height: 2) }
        }
        .overlay(TrailTopRounded().stroke(tab.active ? theme.line : Color.clear, lineWidth: 1))
        .clipShape(TrailTopRounded())
        .onHover { hovering = $0 }
    }
}

/// Breadcrumb, big title, type pill and short meta; an accessory (the Read-only pill) on the right.
struct TrailObjectHeader<Accessory: View>: View {
    private let path: String
    private let title: String
    private let mono: Bool
    private let type: String?
    private let meta: String?
    private let accessory: Accessory
    @Environment(\.trail) private var theme

    init(path: String, title: String, mono: Bool = false, type: String? = nil, meta: String? = nil,
         @ViewBuilder accessory: () -> Accessory) {
        self.path = path
        self.title = title
        self.mono = mono
        self.type = type
        self.meta = meta
        self.accessory = accessory()
    }

    var body: some View {
        HStack(alignment: .center, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                if !path.isEmpty {
                    Text(path).font(.trail(12.5)).foregroundStyle(theme.ink3).lineLimit(1).truncationMode(.middle)
                }
                HStack(alignment: .center, spacing: 10) {
                    Text(title)
                        .font(mono ? .trailMono(24, .medium) : .trail(26, .heavy))
                        .tracking(mono ? -0.5 : -0.7)
                        .foregroundStyle(theme.ink)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .textSelection(.enabled)
                        .accessibilityAddTraits(.isHeader)
                    if let type { TrailTypePill(text: type) }
                    if let meta, !meta.isEmpty {
                        Text(meta).font(.trail(13)).foregroundStyle(theme.ink3).lineLimit(1)
                    }
                }
            }
            Spacer(minLength: 12)
            accessory
        }
        .padding(.horizontal, 24)
        .padding(.top, 20)
    }
}

struct TrailSegment<Value: Hashable>: Identifiable {
    let value: Value
    let title: String
    var id: Value { value }

    init(_ title: String, _ value: Value) {
        self.title = title
        self.value = value
    }
}

/// Segmented view switch: track #EFEDE5, the selected segment white with a subtle shadow.
struct TrailSegmented<Value: Hashable>: View {
    private let label: String
    @Binding private var selection: Value
    private let segments: [TrailSegment<Value>]
    @Environment(\.trail) private var theme

    init(_ label: String, selection: Binding<Value>, segments: [TrailSegment<Value>]) {
        self.label = label
        _selection = selection
        self.segments = segments
    }

    var body: some View {
        HStack(spacing: 2) {
            ForEach(segments) { segment in
                let active = segment.value == selection
                Button { selection = segment.value } label: {
                    Text(segment.title)
                        .font(.trail(13, .semibold))
                        .foregroundStyle(active ? theme.ink : theme.ink2)
                        .lineLimit(1)
                        .padding(.horizontal, 12)
                        .frame(height: 28)
                        .background(
                            RoundedRectangle(cornerRadius: 8)
                                .fill(active ? theme.segment : Color.clear)
                                .shadow(color: Color.black.opacity(active ? 0.08 : 0), radius: 1, y: 1)
                        )
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
            }
        }
        .padding(3)
        .background(RoundedRectangle(cornerRadius: 10).fill(theme.track))
        .fixedSize()
        .accessibilityElement(children: .contain)
        .accessibilityLabel(label)
    }
}

/// The row under the object header: a leading control (usually the view switch), then right-aligned tools.
struct TrailViewBar<Leading: View, Tools: View>: View {
    private let leading: Leading
    private let tools: Tools
    @Environment(\.trail) private var theme

    init(@ViewBuilder leading: () -> Leading, @ViewBuilder tools: () -> Tools) {
        self.leading = leading()
        self.tools = tools()
    }

    var body: some View {
        HStack(spacing: 8) {
            leading
            Spacer(minLength: 8)
            tools
        }
        .buttonStyle(.trail)
        .padding(.horizontal, 24)
        .padding(.top, 16)
        .padding(.bottom, 12)
        .overlay(alignment: .bottom) { Rectangle().fill(theme.line).frame(height: 1).padding(.horizontal, 24) }
    }
}

// MARK: Read-only

/// "Read-only · Turn on editing": the one access control, in the object header. Opens a popover.
struct TrailReadOnlyPill<Panel: View>: View {
    private let editing: Bool
    private let editable: Bool
    private let panel: Panel
    @State private var open = false
    @Environment(\.trail) private var theme

    init(editing: Bool, editable: Bool, @ViewBuilder panel: () -> Panel) {
        self.editing = editing
        self.editable = editable
        self.panel = panel()
    }

    var body: some View {
        Button { open.toggle() } label: {
            HStack(spacing: 8) {
                Image(systemName: editing ? "lock.open" : "lock").font(.system(size: 12, weight: .semibold))
                Text(editing ? "Editing on" : "Read-only").font(.trail(13, .semibold))
                if editable {
                    Text(editing ? "· Changes are reviewed" : "· Turn on editing").font(.trail(13, .medium)).opacity(0.8)
                }
            }
            .foregroundStyle(editing ? theme.warningText : theme.okText)
            .padding(.horizontal, 12)
            .frame(height: 34)
            .background(Capsule().fill(editing ? theme.warningFill : theme.okSoft))
            .overlay(Capsule().strokeBorder(editing ? theme.warningBorder : theme.okBorder, lineWidth: 1))
            .contentShape(Capsule())
        }
        .buttonStyle(.plain)
        .fixedSize()
        .accessibilityLabel(editing ? "Editing on" : "Read-only")
        .accessibilityHint("Shows the access settings for this session")
        .popover(isPresented: $open, arrowEdge: .bottom) {
            panel.padding(18).frame(width: 340, alignment: .leading)
        }
    }
}

/// The Read-only pill of an engine edition that only reads.
struct EngineReadOnlyPill: View {
    let engine: EngineKind
    /// nil for an engine without row edits; else whether "Enable row edits" is on for the open table.
    var rowEdits: Bool? = nil
    /// nil for an engine without typed key edits; else whether "Enable edits" is on for the selected Redis key.
    var keyEdits: Bool? = nil
    /// What the pill says while row edits are on, for an engine that doesn't apply in one transaction (Cassandra, ScyllaDB).
    var editingNote: String? = nil
    @ObservedObject private var library = EngineConnectionLibrary.shared

    private var editingText: String {
        editingNote ?? "Inserts, edits and deletes for this table are staged locally and written only after you review and apply them, in one transaction. The query editor stays read-only."
    }
    @Environment(\.trail) private var theme

    private var rowText: String {
        rowEdits == true ? editingText
            : rowEdits == false ? "This \(engine.title) connection is read-only. Turn on Enable row edits above a table's rows to stage changes for review; the query editor stays read-only."
            : "This edition opens \(engine.title) connections read-only. You can browse, filter and inspect; nothing here changes data on the server."
    }

    private var keyText: String {
        keyEdits == true ? "Typed edits to this key are staged locally and written only after you review the exact commands and apply them, in one MULTI … EXEC transaction. The console stays read-only."
            : "This \(engine.title) connection is read-only. Turn on Enable edits above a key's entries to stage typed edits for review; the console stays read-only."
    }

    private var heading: String { keyEdits == true ? "Edits on" : rowEdits == true ? "Row edits on" : "Read-only" }

    var body: some View {
        TrailReadOnlyPill(editing: rowEdits == true || keyEdits == true, editable: rowEdits != nil || keyEdits != nil) {
            VStack(alignment: .leading, spacing: 10) {
                Text(heading).font(.trail(15, .bold)).foregroundStyle(theme.ink)
                Text(keyEdits == nil ? rowText : keyText)
                    .font(.trail(13)).foregroundStyle(theme.ink2).fixedSize(horizontal: false, vertical: true)
                if library.isProduction(engine) { TrailProductionNote(text: "This is a production connection.") }
            }
        }
    }
}

// MARK: Inspector

struct EngineFact {
    let label: String
    let value: String

    init(_ label: String, _ value: String) {
        self.label = label
        self.value = value
    }
}

/// The collapsible right-hand inspector: caps label, title, ruled facts, then extra content.
struct TrailInspector<Content: View>: View {
    private let caption: String
    private let title: String?
    private let mono: Bool
    private let subtitle: String?
    private let facts: [EngineFact]
    private let production: Bool
    private let content: Content
    @AppStorage(TrailInspectorVisibility.key) private var visible = true
    @Environment(\.trail) private var theme

    init(_ caption: String, title: String?, mono: Bool = false, subtitle: String? = nil, facts: [EngineFact],
         production: Bool = false, @ViewBuilder content: () -> Content) {
        self.caption = caption
        self.title = title
        self.mono = mono
        self.subtitle = subtitle
        self.facts = facts
        self.production = production
        self.content = content()
    }

    var body: some View {
        if visible {
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    TrailCaps(caption)
                    if let title {
                        Text(title)
                            .font(mono ? .trailMono(17, .medium) : .trail(20, .heavy))
                            .tracking(mono ? 0 : -0.4)
                            .foregroundStyle(theme.ink)
                            .lineLimit(3)
                            .textSelection(.enabled)
                            .padding(.top, 6)
                            .padding(.bottom, subtitle == nil ? 8 : 2)
                    }
                    if let subtitle {
                        Text(subtitle).font(.trail(12.5)).foregroundStyle(theme.ink3).padding(.bottom, 8)
                    }
                    ForEach(Array(facts.enumerated()), id: \.offset) { item in
                        VStack(alignment: .leading, spacing: 3) {
                            Text(item.element.label).font(.trail(12)).foregroundStyle(theme.ink3)
                            Text(item.element.value)
                                .font(.trail(13.5, .semibold))
                                .foregroundStyle(theme.ink)
                                .lineLimit(4)
                                .textSelection(.enabled)
                        }
                        .padding(.vertical, 10)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .overlay(alignment: .bottom) {
                            if item.offset < facts.count - 1 { Rectangle().fill(theme.rowLine).frame(height: 1) }
                        }
                    }
                    content.padding(.top, 10)
                    if production { TrailProductionNote().padding(.top, 14) }
                }
                .buttonStyle(.trail)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(20)
            }
            .frame(width: 290)
            .frame(maxHeight: .infinity, alignment: .top)
            .background(theme.inspector)
            .overlay(alignment: .leading) { Rectangle().fill(theme.line).frame(width: 1) }
        }
    }
}

extension TrailInspector where Content == EmptyView {
    init(_ caption: String, title: String?, mono: Bool = false, subtitle: String? = nil, facts: [EngineFact],
         production: Bool = false) {
        self.init(caption, title: title, mono: mono, subtitle: subtitle, facts: facts, production: production) { EmptyView() }
    }
}

/// An engine inspector: adds the production card when the open connection is marked production.
struct EngineInspector<Content: View>: View {
    private let engine: EngineKind
    private let caption: String
    private let title: String?
    private let mono: Bool
    private let facts: [EngineFact]
    private let content: Content
    @ObservedObject private var library = EngineConnectionLibrary.shared

    init(engine: EngineKind, _ caption: String, title: String?, mono: Bool = false, facts: [EngineFact],
         @ViewBuilder content: () -> Content) {
        self.engine = engine
        self.caption = caption
        self.title = title
        self.mono = mono
        self.facts = facts
        self.content = content()
    }

    var body: some View {
        TrailInspector(caption, title: title, mono: mono, facts: facts, production: library.isProduction(engine)) { content }
    }
}

extension EngineInspector where Content == EmptyView {
    init(engine: EngineKind, _ caption: String, title: String?, mono: Bool = false, facts: [EngineFact]) {
        self.init(engine: engine, caption, title: title, mono: mono, facts: facts) { EmptyView() }
    }
}

// MARK: Engine shell

/// The sidebar of an engine workspace: the saved connection's name (or `fallback`), status, detail and badge.
struct EngineSidebar<Content: View>: View {
    private let engine: EngineKind
    private let connected: Bool
    private let fallback: String
    private let detail: String
    private let busy: Bool
    private let disconnect: () -> Void
    private let switchForm: AnyView?
    private let report: (String) -> Void
    private let open: (String) -> Void
    private let draft: String
    private let content: Content
    @ObservedObject private var library = EngineConnectionLibrary.shared
    @Binding private var switching: Bool

    /// `switchForm` is the "Use another address" form; `open` fills the address and connects (saved connections).
    init(engine: EngineKind, connected: Bool, fallback: String, detail: String, busy: Bool, draft: String,
         switching: Binding<Bool>, switchForm: AnyView?, report: @escaping (String) -> Void,
         open: @escaping (String) -> Void, disconnect: @escaping () -> Void, @ViewBuilder content: () -> Content) {
        self.engine = engine
        self.connected = connected
        self.fallback = fallback
        self.detail = detail
        self.busy = busy
        self.draft = draft
        _switching = switching
        self.switchForm = switchForm
        self.report = report
        self.open = open
        self.disconnect = disconnect
        self.content = content()
    }

    var body: some View {
        TrailSidebar(title: connected ? (library.activeName(engine) ?? fallback) : engine.title, connected: connected,
                     detail: connected ? detail : "Not connected",
                     production: connected && library.isProduction(engine)) {
            content
        } footer: {
            HStack(spacing: 8) {
                EngineConnectionMenu(engine: engine, draft: draft, connected: connected, busy: busy, report: report, open: open)
                Spacer(minLength: 4)
                if connected, let switchForm {
                    Button("Switch…") { switching = true }
                        .help("Open another address in this workspace")
                        .popover(isPresented: $switching, arrowEdge: .top) {
                            switchForm.padding(16).frame(width: 380)
                        }
                }
                if connected { Button("Disconnect", action: disconnect) }
            }
            .buttonStyle(.trail)
            .controlSize(.small)
            .disabled(busy)
            .padding(10)
            .overlay(alignment: .top) { Rectangle().fill(Color.secondary.opacity(0.15)).frame(height: 1) }
        }
    }
}

/// Not connected: the object header, the address form in a card, and a pointer to the rail.
struct EngineConnectPane<Fields: View>: View {
    private let engine: EngineKind
    private let form: Fields
    @Environment(\.trail) private var theme

    init(engine: EngineKind, @ViewBuilder form: () -> Fields) {
        self.engine = engine
        self.form = form()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: engine.title, title: "Not connected") { EngineReadOnlyPill(engine: engine) }
            ScrollView {
                VStack(alignment: .leading, spacing: 14) {
                    form
                        .textFieldStyle(.roundedBorder)
                        .buttonStyle(.trailPrimary)
                    Text("Saved connections are in the rail on the left. New connection saves an address there.")
                        .font(.trail(12.5)).foregroundStyle(theme.ink3)
                }
                .padding(22)
                .frame(maxWidth: 520, alignment: .leading)
                .background(RoundedRectangle(cornerRadius: 14).fill(theme.surface))
                .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(theme.line, lineWidth: 1))
                .padding(24)
            }
        }
    }
}

/// The main column of an engine workspace: tab strip above the given content.
struct EngineMain<Content: View>: View {
    private let tabs: [TrailTab]
    private let content: Content

    init(tabs: [TrailTab], @ViewBuilder content: () -> Content) {
        self.tabs = tabs
        self.content = content()
    }

    var body: some View {
        VStack(spacing: 0) {
            TrailTabStrip(tabs: tabs)
            content.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(minWidth: 480, maxWidth: .infinity, maxHeight: .infinity)
    }
}

/// A white, bordered panel for grids and lists inside the content area.
struct TrailPanel: ViewModifier {
    @Environment(\.trail) private var theme

    func body(content: Content) -> some View {
        content
            .background(theme.surface)
            .clipShape(RoundedRectangle(cornerRadius: 12))
            .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(theme.line, lineWidth: 1))
    }
}

extension View {
    func trailPanel() -> some View { modifier(TrailPanel()) }
}

// MARK: Status bar

/// The 30pt status bar: dot + Connected, the operation detail, then engine, TLS and access state on the right.
struct TrailStatusBar<Detail: View, Trailing: View>: View {
    private let connected: Bool
    private let detail: Detail
    private let trailing: Trailing
    @Environment(\.trail) private var theme

    init(connected: Bool, @ViewBuilder detail: () -> Detail, @ViewBuilder trailing: () -> Trailing) {
        self.connected = connected
        self.detail = detail()
        self.trailing = trailing()
    }

    var body: some View {
        HStack(spacing: 16) {
            HStack(spacing: 6) {
                Circle().fill(connected ? theme.ok : theme.ink3.opacity(0.6)).frame(width: 7, height: 7)
                    .accessibilityHidden(true)
                Text(connected ? "Connected" : "Not connected")
            }
            .fixedSize()
            detail
            Spacer(minLength: 8)
            trailing
        }
        .font(.trail(12))
        .foregroundStyle(theme.ink2)
        .lineLimit(1)
        .padding(.horizontal, 16)
        .frame(height: 30)
        .background(theme.sunk)
        .overlay(alignment: .top) { Rectangle().fill(theme.line).frame(height: 1) }
    }
}
