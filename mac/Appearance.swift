import AppKit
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

enum WorkspaceAppearance: String, CaseIterable {
    case system = "System"
    case surveyPaper = "Light"
    case blueprint = "Blueprint"
    case canyonClay = "Canyon Clay"
    case pineNight = "Dark"
    case midnightTransit = "Midnight Transit"

    static let preferenceKey = "workspaceAppearance"

    // Keep the original AppStorage values for the two default palettes.
    var title: String {
        switch self {
        case .surveyPaper: "Survey Paper"
        case .pineNight: "Pine Night"
        default: rawValue
        }
    }

    var colorScheme: ColorScheme? {
        switch self {
        case .system: nil
        case .surveyPaper, .blueprint, .canyonClay: .light
        case .pineNight, .midnightTransit: .dark
        }
    }

    func palette(for systemScheme: ColorScheme) -> SurveyPalette {
        switch self {
        case .system:
            return (systemScheme == .dark ? Self.pineNight : Self.surveyPaper).palette(for: systemScheme)
        case .surveyPaper:
            return SurveyPalette(paper: 0xfaf9f3, header: 0x073e32, selection: 0x3d7057, accent: 0xc83515,
                                 chrome: SurveyChrome.surveyPaper)
        case .blueprint: return SurveyPalette(paper: 0xeaf3fc, header: 0x092a52, selection: 0x2869bd, accent: 0x0747c5)
        case .canyonClay: return SurveyPalette(paper: 0xfcefe8, header: 0x421936, selection: 0xa65250, accent: 0xa63817)
        case .pineNight:
            return SurveyPalette(paper: 0x102521, header: 0x0a322a, selection: 0x76bb9a, accent: 0xf0ad49, dark: true)
        case .midnightTransit:
            return SurveyPalette(paper: 0x121e32, header: 0x0a1428, selection: 0x7698df, accent: 0x9aafff, dark: true)
        }
    }
}

struct SurveyPalette {
    private let paper: UInt32
    private let header: UInt32
    private let selection: UInt32
    private let accent: UInt32
    /// Engine page tokens (designs/mongo.html, designs/redis.html) resolved for this palette.
    let chrome: SurveyChrome

    /// Survey Paper passes the approved tokens; the other palettes derive theirs from their four colours.
    init(paper: UInt32, header: UInt32, selection: UInt32, accent: UInt32, dark: Bool = false, chrome: SurveyChrome? = nil) {
        self.paper = paper
        self.header = header
        self.selection = selection
        self.accent = accent
        self.chrome = chrome ?? SurveyChrome(paper: paper, header: header, selection: selection, accent: accent, dark: dark)
    }

    var background: Color { Self.color(paper) }
    var headerBackground: Color { Self.color(header) }
    var selectionColor: Color { Self.color(selection) }
    var accentColor: Color { Self.color(accent) }

    static func color(_ value: UInt32) -> Color {
        Color(red: Double((value >> 16) & 255) / 255,
              green: Double((value >> 8) & 255) / 255,
              blue: Double(value & 255) / 255)
    }

    /// Blends two 0xRRGGBB colours: `amount` 0 keeps `base`, 1 gives `other`.
    static func mix(_ base: UInt32, _ other: UInt32, _ amount: Double) -> UInt32 {
        var result: UInt32 = 0
        for shift: UInt32 in [16, 8, 0] {
            let first = Double((base >> shift) & 255)
            let second = Double((other >> shift) & 255)
            let blended: Double = (first + (second - first) * amount).rounded()
            result |= UInt32(min(max(blended, 0), 255)) << shift
        }
        return result
    }
}

/// Colours for the engine page chrome: sidebar, breadcrumb, tabs, grid, inspector and status bar.
struct SurveyChrome {
    let ink: Color
    let headerBar: Color
    let sidebar: Color
    let sidebarBorder: Color
    let caption: Color
    let field: Color
    let fieldBorder: Color
    let sidebarSelection: Color
    let breadcrumb: Color
    let title: Color
    let badgeBorder: Color
    let tabActive: Color
    let tabUnderline: Color
    let tabRule: Color
    let control: Color
    let controlBorder: Color
    let gridHeader: Color
    let rowSelection: Color
    let rowBar: Color
    let inspectorBorder: Color
    let factRule: Color
    let muted: Color
    let statusBar: Color
    let statusBorder: Color
    let statusDot: Color

    /// Takes the 25 tokens in declaration order.
    private init(colors: [Color]) {
        precondition(colors.count == 25, "SurveyChrome takes 25 colours.")
        ink = colors[0]
        headerBar = colors[1]
        sidebar = colors[2]
        sidebarBorder = colors[3]
        caption = colors[4]
        field = colors[5]
        fieldBorder = colors[6]
        sidebarSelection = colors[7]
        breadcrumb = colors[8]
        title = colors[9]
        badgeBorder = colors[10]
        tabActive = colors[11]
        tabUnderline = colors[12]
        tabRule = colors[13]
        control = colors[14]
        controlBorder = colors[15]
        gridHeader = colors[16]
        rowSelection = colors[17]
        rowBar = colors[18]
        inspectorBorder = colors[19]
        factRule = colors[20]
        muted = colors[21]
        statusBar = colors[22]
        statusBorder = colors[23]
        statusDot = colors[24]
    }

    private init(values: [UInt32]) {
        self.init(colors: values.map { SurveyPalette.color($0) })
    }

    /// The approved Survey Paper (light) tokens.
    static let surveyPaper = SurveyChrome(values: [
        0x1b342b, 0x073e32, 0xf1f3ea, 0xb4c1b5, 0x50675b, 0xfcfcf6, 0xabbab0, 0xd7e6d5, 0x52685c, 0x163d2f,
        0xaebdad, 0x963910, 0xc84d20, 0x9ead9e, 0xfffef9, 0xa2b3a6, 0xebeee2, 0xd7e7d7, 0x337556, 0xc2cdc2,
        0xdce1d7, 0x53695a, 0xe4eadf, 0xb1bfb1, 0x27764b
    ])

    /// Derives the tokens from a palette's paper, header, selection and accent colours.
    init(paper: UInt32, header: UInt32, selection: UInt32, accent: UInt32, dark: Bool) {
        let white: UInt32 = 0xffffff
        let black: UInt32 = 0x000000
        // Light palettes take text and rules from the header colour; dark palettes from a near-white tint.
        let ink: UInt32 = dark ? SurveyPalette.mix(white, selection, 0.12) : SurveyPalette.mix(header, black, 0.1)
        let strong: UInt32 = dark ? ink : header
        let lift: UInt32 = dark ? SurveyPalette.mix(paper, white, 0.05) : SurveyPalette.mix(paper, white, 0.45)
        let raised: UInt32 = dark ? SurveyPalette.mix(paper, white, 0.07) : SurveyPalette.mix(paper, white, 0.7)
        let title: UInt32 = dark ? ink : SurveyPalette.mix(header, paper, 0.05)
        let activeTab: UInt32 = dark ? accent : SurveyPalette.mix(accent, black, 0.25)
        let selected: UInt32 = SurveyPalette.mix(paper, selection, dark ? 0.28 : 0.2)
        let dot: UInt32 = dark ? 0x5fbf86 : 0x27764b
        let rule: (Double) -> UInt32 = { SurveyPalette.mix(paper, strong, $0) }
        let text: (Double) -> UInt32 = { SurveyPalette.mix(strong, paper, $0) }
        var values: [UInt32] = [ink, header, rule(0.05), rule(0.28), text(0.35)]
        values += [lift, rule(0.3), selected, text(0.38), title]
        values += [rule(0.3), activeTab, accent, rule(0.38), raised]
        values += [rule(0.35), rule(0.07), selected, selection, rule(0.22)]
        values += [rule(0.12), text(0.32), rule(0.1), rule(0.28), dot]
        self.init(values: values)
    }

    /// Increase Contrast keeps to system colours.
    static let system = SurveyChrome(colors: [
        Color(nsColor: .labelColor), Color(nsColor: .controlBackgroundColor), Color(nsColor: .windowBackgroundColor),
        Color(nsColor: .separatorColor), Color(nsColor: .secondaryLabelColor), Color(nsColor: .textBackgroundColor),
        Color(nsColor: .separatorColor), Color(nsColor: .unemphasizedSelectedContentBackgroundColor),
        Color(nsColor: .secondaryLabelColor), Color(nsColor: .labelColor),
        Color(nsColor: .separatorColor), Color(nsColor: .labelColor), Color(nsColor: .controlAccentColor),
        Color(nsColor: .separatorColor), Color(nsColor: .controlBackgroundColor),
        Color(nsColor: .separatorColor), Color(nsColor: .controlBackgroundColor),
        Color(nsColor: .unemphasizedSelectedContentBackgroundColor), Color(nsColor: .controlAccentColor),
        Color(nsColor: .separatorColor),
        Color(nsColor: .separatorColor), Color(nsColor: .secondaryLabelColor), Color(nsColor: .windowBackgroundColor),
        Color(nsColor: .separatorColor), Color(nsColor: .systemGreen)
    ])
}

private struct SurveyChromeKey: EnvironmentKey {
    static let defaultValue = SurveyChrome.surveyPaper
}

extension EnvironmentValues {
    /// Set by `SurveyWorkspaceStyle`; system colours under Increase Contrast.
    var surveyChrome: SurveyChrome {
        get { self[SurveyChromeKey.self] }
        set { self[SurveyChromeKey.self] = newValue }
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

struct SurveyWorkspaceStyle: ViewModifier {
    let appearance: WorkspaceAppearance
    @Environment(\.colorScheme) private var scheme
    @Environment(\.colorSchemeContrast) private var contrast

    func body(content: Content) -> some View {
        let palette = appearance.palette(for: scheme)
        let highContrast = contrast == .increased
        content
            .background(highContrast ? Color(nsColor: .windowBackgroundColor) : palette.background)
            .tint(highContrast ? nil : palette.accentColor)
            .environment(\.surveyChrome, highContrast ? SurveyChrome.system : palette.chrome)
    }
}
