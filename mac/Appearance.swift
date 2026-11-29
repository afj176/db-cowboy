import AppKit
import CoreText
import SwiftUI

struct RowdyArt: View {
    let pose: String
    let size: CGFloat

    var body: some View {
        if let url = Bundle.main.url(forResource: pose, withExtension: "png", subdirectory: "Rowdy"),
           let image = NSImage(contentsOf: url) {
            Image(nsImage: image).resizable().scaledToFit().frame(width: size, height: size).accessibilityHidden(true)
        }
    }
}

/// The app icon (mac/Resources/rowdy-review.png), shown at the top of the connection rail.
struct RowdyIcon: View {
    let size: CGFloat

    var body: some View {
        if let url = Bundle.main.url(forResource: "Rowdy", withExtension: "png"), let image = NSImage(contentsOf: url) {
            Image(nsImage: image).resizable().scaledToFit().frame(width: size, height: size)
                .clipShape(RoundedRectangle(cornerRadius: 10))
        } else {
            RoundedRectangle(cornerRadius: 10).fill(Color.white.opacity(0.12)).frame(width: size, height: size)
        }
    }
}

/// System, Light and Dark. Older choices (Blueprint, Canyon Clay, Midnight Transit) migrate to System.
enum WorkspaceAppearance: String, CaseIterable {
    case system = "System"
    case light = "Light"
    case dark = "Dark"

    static let preferenceKey = "workspaceAppearance"

    var title: String { rawValue }

    var colorScheme: ColorScheme? {
        switch self {
        case .system: return nil
        case .light: return .light
        case .dark: return .dark
        }
    }

    /// Rewrites a stored choice this version no longer offers to System. Returns true when it changed the value.
    @discardableResult
    static func migrate(_ defaults: UserDefaults) -> Bool {
        guard let stored = defaults.string(forKey: preferenceKey), WorkspaceAppearance(rawValue: stored) == nil else {
            return false
        }
        defaults.set(WorkspaceAppearance.system.rawValue, forKey: preferenceKey)
        return true
    }
}

/// Manrope variable weights used by the UI.
enum TrailWeight: Double {
    case regular = 400
    case medium = 500
    case semibold = 600
    case bold = 700
    case heavy = 800

    var system: Font.Weight {
        switch self {
        case .regular: return .regular
        case .medium: return .medium
        case .semibold: return .semibold
        case .bold: return .bold
        case .heavy: return .heavy
        }
    }
}

/// Bundled Manrope (Contents/Resources/Manrope.ttf), registered for this process at launch.
/// Falls back to the system UI font when the file is missing or registration fails.
enum TrailFonts {
    private(set) static var manropeName: String?
    private static var cache: [String: Font] = [:]

    static func register() {
        guard manropeName == nil, let url = Bundle.main.url(forResource: "Manrope", withExtension: "ttf") else { return }
        var error: Unmanaged<CFError>?
        let registered = CTFontManagerRegisterFontsForURL(url as CFURL, .process, &error)
        let descriptors = CTFontManagerCreateFontDescriptorsFromURL(url as CFURL) as? [CTFontDescriptor] ?? []
        guard let first = descriptors.first,
              let name = CTFontDescriptorCopyAttribute(first, kCTFontNameAttribute) as? String else { return }
        // Registration fails harmlessly when the font is already active for this process.
        if registered || NSFont(name: name, size: 12) != nil { manropeName = name }
    }

    static func ui(_ size: CGFloat, _ weight: TrailWeight) -> Font {
        guard let name = manropeName else { return .system(size: size, weight: weight.system) }
        let key = "\(size)-\(weight.rawValue)"
        if let font = cache[key] { return font }
        let wght = NSNumber(value: 0x7767_6874 as UInt32)
        let descriptor = NSFontDescriptor(fontAttributes: [
            .name: name,
            .variation: [wght: NSNumber(value: weight.rawValue)]
        ])
        let font: Font
        if let resolved = NSFont(descriptor: descriptor, size: size) {
            font = Font(resolved as CTFont)
        } else {
            font = .system(size: size, weight: weight.system)
        }
        cache[key] = font
        return font
    }
}

extension Font {
    /// Manrope UI text, e.g. `.trail(13, .semibold)`.
    static func trail(_ size: CGFloat, _ weight: TrailWeight = .regular) -> Font { TrailFonts.ui(size, weight) }

    /// Data, code, keys and types: the platform monospace (SF Mono).
    static func trailMono(_ size: CGFloat, _ weight: Font.Weight = .regular) -> Font {
        .system(size: size, weight: weight, design: .monospaced)
    }
}

/// The "Trail Map" tokens (the Trail Map design). Increase Contrast uses system colours.
struct TrailTheme {
    let paper: Color
    let surface: Color
    let sunk: Color
    let inspector: Color
    let track: Color
    let segment: Color
    let line: Color
    let rowLine: Color
    let strong: Color
    let field: Color
    let fieldBorder: Color
    let hover: Color
    let ink: Color
    let ink2: Color
    let ink3: Color
    let rail: Color
    let accent: Color
    let accentHover: Color
    let onAccent: Color
    let ok: Color
    let okSoft: Color
    let okBorder: Color
    let okText: Color
    let selectedRow: Color
    let gridHeader: Color
    let typeFill: Color
    let typeText: Color
    let productionText: Color
    let productionFill: Color
    let warningFill: Color
    let warningBorder: Color
    let warningText: Color
    let isDark: Bool
    let system: Bool

    private init(_ values: [Color], dark: Bool, system: Bool = false) {
        precondition(values.count == 32, "TrailTheme takes 32 colours.")
        paper = values[0]; surface = values[1]; sunk = values[2]; inspector = values[3]
        track = values[4]; segment = values[5]; line = values[6]; rowLine = values[7]
        strong = values[8]; field = values[9]; fieldBorder = values[10]; hover = values[11]
        ink = values[12]; ink2 = values[13]; ink3 = values[14]; rail = values[15]
        accent = values[16]; accentHover = values[17]; onAccent = values[18]; ok = values[19]
        okSoft = values[20]; okBorder = values[21]; okText = values[22]; selectedRow = values[23]
        gridHeader = values[24]; typeFill = values[25]; typeText = values[26]; productionText = values[27]
        productionFill = values[28]; warningFill = values[29]; warningBorder = values[30]; warningText = values[31]
        isDark = dark
        self.system = system

    }

    private init(hex: [UInt32], dark: Bool) {
        self.init(hex.map(TrailTheme.color), dark: dark)
    }

    static func color(_ value: UInt32) -> Color {
        Color(red: Double((value >> 16) & 255) / 255, green: Double((value >> 8) & 255) / 255, blue: Double(value & 255) / 255)
    }

    /// Light (the default).
    static let light = TrailTheme(hex: [
        0xF7F5EF, 0xFFFFFF, 0xF1EEE6, 0xFBFAF6,
        0xEFEDE5, 0xFFFFFF, 0xE2DED3, 0xEAE7DE,
        0xCFCAB9, 0xFBFAF6, 0xD6D1C3, 0xE9E6DC,
        0x17221D, 0x4B5A52, 0x5B6A62, 0x0E3B30,
        0xC2461B, 0xA63A15, 0xFFFFFF, 0x1F7A6A,
        0xEEF5F1, 0xBFD9CF, 0x17604F, 0xF3F7F4,
        0xF6F4EE, 0xE6ECF2, 0x2F4A63, 0x9A3412,
        0xFBE7DC, 0xFDF1EA, 0xF0CDB8, 0x8A3A12
    ], dark: false)

    /// Dark ("Pine Night").
    static let dark = TrailTheme(hex: [
        0x111C18, 0x16241F, 0x0F1915, 0x0F1915,
        0x18271F, 0x24382F, 0x1C2B25, 0x22342D,
        0x2E433A, 0x16241F, 0x2E433A, 0x1B2C25,
        0xE8EFEA, 0xA9B8B0, 0x93A59C, 0x0A1512,
        0xF0A27A, 0xE58C5E, 0x2A1206, 0x4FC3A1,
        0x142E25, 0x2D5446, 0x8FDCC0, 0x1F3A31,
        0x1B2C25, 0x1E3240, 0xA9C4DC, 0x2A1206,
        0xF0A27A, 0x2A1A12, 0x5A3220, 0xF3CDB8
    ], dark: true)

    /// Increase Contrast keeps to system colours.
    static let systemColors = TrailTheme([
        Color(nsColor: .windowBackgroundColor), Color(nsColor: .textBackgroundColor),
        Color(nsColor: .controlBackgroundColor), Color(nsColor: .controlBackgroundColor),
        Color(nsColor: .controlBackgroundColor), Color(nsColor: .selectedControlColor),
        Color(nsColor: .separatorColor), Color(nsColor: .separatorColor),
        Color(nsColor: .separatorColor), Color(nsColor: .textBackgroundColor),
        Color(nsColor: .separatorColor), Color(nsColor: .unemphasizedSelectedContentBackgroundColor),
        Color(nsColor: .labelColor), Color(nsColor: .labelColor), Color(nsColor: .secondaryLabelColor),
        Color(nsColor: .windowBackgroundColor),
        Color(nsColor: .controlAccentColor), Color(nsColor: .controlAccentColor), Color(nsColor: .alternateSelectedControlTextColor),
        Color(nsColor: .systemGreen),
        Color(nsColor: .controlBackgroundColor), Color(nsColor: .separatorColor), Color(nsColor: .labelColor),
        Color(nsColor: .selectedContentBackgroundColor).opacity(0.3),
        Color(nsColor: .controlBackgroundColor), Color(nsColor: .controlBackgroundColor), Color(nsColor: .labelColor),
        Color(nsColor: .labelColor), Color(nsColor: .systemOrange).opacity(0.25),
        Color(nsColor: .controlBackgroundColor), Color(nsColor: .systemOrange), Color(nsColor: .labelColor)
    ], dark: false, system: true)

    static func resolve(_ scheme: ColorScheme, contrast: ColorSchemeContrast) -> TrailTheme {
        if contrast == .increased { return systemColors }
        return scheme == .dark ? dark : light
    }

    /// Rail and glyph badge colours. `nil` is PostgreSQL.
    static func badge(_ engine: EngineKind?) -> Color {
        guard let engine else { return color(0x3B5B7A) }
        switch engine {
        case .mongodb: return color(0x3E7B4F)
        case .redis: return color(0xB23A2E)
        case .sqlite: return color(0x2D6E8E)
        case .mysql: return color(0xA06A1F)
        case .arango: return color(0x5E7D1F)
        case .cql: return color(0x5A4E8C)
        }
    }

    /// Two uppercase letters from a connection name: initials of the first two words, else its first two letters.
    static func glyph(_ name: String) -> String {
        let words = name.split(whereSeparator: { !$0.isLetter && !$0.isNumber })
        if words.count >= 2, let first = words[0].first, let second = words[1].first {
            return String([first, second]).uppercased()
        }
        let letters = name.filter { $0.isLetter || $0.isNumber }
        return letters.isEmpty ? "DB" : String(letters.prefix(2)).uppercased()
    }
}

private struct TrailThemeKey: EnvironmentKey {
    static let defaultValue = TrailTheme.light
}

private struct OpenCommandsKey: EnvironmentKey {
    static let defaultValue: () -> Void = {}
}

extension EnvironmentValues {
    /// Set by `TrailWorkspaceStyle`; system colours under Increase Contrast.
    var trail: TrailTheme {
        get { self[TrailThemeKey.self] }
        set { self[TrailThemeKey.self] = newValue }
    }

    /// Opens the command search; the tab strip's search button calls it.
    var openCommands: () -> Void {
        get { self[OpenCommandsKey.self] }
        set { self[OpenCommandsKey.self] = newValue }
    }
}

struct AppearanceOptions: View {
    @Binding var selection: WorkspaceAppearance

    var body: some View {
        Picker("Appearance", selection: $selection) {
            ForEach(WorkspaceAppearance.allCases, id: \.self) { choice in
                Text(choice.title).tag(choice)
            }
        }
    }
}

/// Paper background, copper tint and the theme tokens for everything inside the workspace window.
struct TrailWorkspaceStyle: ViewModifier {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.colorSchemeContrast) private var contrast

    func body(content: Content) -> some View {
        let theme = TrailTheme.resolve(scheme, contrast: contrast)
        content
            .font(.trail(13.5))
            .background(theme.paper)
            .tint(theme.system ? nil : theme.accent)
            .environment(\.trail, theme)
    }
}
