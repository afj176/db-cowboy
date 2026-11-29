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
        case .surveyPaper: return SurveyPalette(paper: 0xfaf9f3, header: 0x073e32, selection: 0x3d7057, accent: 0xc83515)
        case .blueprint: return SurveyPalette(paper: 0xeaf3fc, header: 0x092a52, selection: 0x2869bd, accent: 0x0747c5)
        case .canyonClay: return SurveyPalette(paper: 0xfcefe8, header: 0x421936, selection: 0xa65250, accent: 0xa63817)
        case .pineNight: return SurveyPalette(paper: 0x102521, header: 0x0a322a, selection: 0x76bb9a, accent: 0xf0ad49)
        case .midnightTransit: return SurveyPalette(paper: 0x121e32, header: 0x0a1428, selection: 0x7698df, accent: 0x9aafff)
        }
    }
}

struct SurveyPalette {
    private let paper: UInt32
    private let header: UInt32
    private let selection: UInt32
    private let accent: UInt32

    init(paper: UInt32, header: UInt32, selection: UInt32, accent: UInt32) {
        self.paper = paper
        self.header = header
        self.selection = selection
        self.accent = accent
    }

    var background: Color { Self.color(paper) }
    var headerBackground: Color { Self.color(header) }
    var selectionColor: Color { Self.color(selection) }
    var accentColor: Color { Self.color(accent) }

    private static func color(_ value: UInt32) -> Color {
        Color(red: Double((value >> 16) & 255) / 255,
              green: Double((value >> 8) & 255) / 255,
              blue: Double(value & 255) / 255)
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
    }
}
