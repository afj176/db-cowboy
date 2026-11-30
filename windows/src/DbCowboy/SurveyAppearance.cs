using Microsoft.UI.Xaml;
using Windows.UI;

namespace DbCowboy;

/// <summary>The appearance choices: follow Windows, or always light ("Light") or dark ("Pine Night").</summary>
internal enum SurveyAppearance { System, Light, Dark }

/// <summary>The handful of palette roles older code reads; every value comes from <see cref="Trail"/>.</summary>
internal readonly record struct SurveyPalette(int Paper, int Ink, int Header, int Field, int Line, int Muted, int Accent, int OnAccent, bool Dark)
{
    public static Color Color(int rgb) => Windows.UI.Color.FromArgb(255, (byte)(rgb >> 16), (byte)(rgb >> 8), (byte)rgb);

    public static SurveyPalette For(SurveyAppearance appearance) => appearance == SurveyAppearance.Dark
        ? new(0x111C18, 0xE8EFEA, 0x0A1512, 0x16241F, 0x1C2B25, 0x93A59C, 0xF0A27A, 0x2A1206, true)
        : new(0xF7F5EF, 0x17221D, 0x0E3B30, 0xFFFFFF, 0xE2DED3, 0x5B6A62, 0xC2461B, 0xFFFFFF, false);

    public static ElementTheme RequestedTheme(SurveyAppearance appearance) => appearance switch
    {
        SurveyAppearance.Light => ElementTheme.Light,
        SurveyAppearance.Dark => ElementTheme.Dark,
        _ => ElementTheme.Default
    };

    /// <summary>
    /// Reads a saved preference. The retired palettes (Blueprint, Canyon Clay, Midnight Transit) and anything
    /// unknown follow the system; the two kept palettes keep their light or dark mode.
    /// </summary>
    public static SurveyAppearance ParsePreference(string? value) => value switch
    {
        "Light" or "SurveyPaper" => SurveyAppearance.Light,
        "Dark" or "PineNight" => SurveyAppearance.Dark,
        _ => SurveyAppearance.System
    };
}

/// <summary>The "Trail Map" design tokens for one theme.</summary>
internal sealed record TrailTokens(
    Color Paper, Color Surface, Color Sunk, Color Inspector, Color Track, Color TrackSelected,
    Color Line, Color RowLine, Color Strong, Color Ink, Color Ink2, Color Ink3,
    Color Rail, Color Accent, Color AccentHover, Color OnAccent,
    Color Ok, Color OkSoft, Color OkBorder, Color OkText,
    Color Selected, Color GridHeader, Color Hover, Color ProductionText, Color ProductionBack,
    Color WarnCardBack, Color WarnCardBorder, Color WarnCardText, Color Ring, Color Field);

internal static class Trail
{
    static Color C(int rgb) => SurveyPalette.Color(rgb);

    public static readonly TrailTokens Light = new(
        Paper: C(0xF7F5EF), Surface: C(0xFFFFFF), Sunk: C(0xF1EEE6), Inspector: C(0xFBFAF6), Track: C(0xEFEDE5), TrackSelected: C(0xFFFFFF),
        Line: C(0xE2DED3), RowLine: C(0xEAE7DE), Strong: C(0xCFCAB9), Ink: C(0x17221D), Ink2: C(0x4B5A52), Ink3: C(0x5B6A62),
        Rail: C(0x0E3B30), Accent: C(0xC2461B), AccentHover: C(0xA63A15), OnAccent: C(0xFFFFFF),
        Ok: C(0x1F7A6A), OkSoft: C(0xEEF5F1), OkBorder: C(0xBFD9CF), OkText: C(0x17604F),
        Selected: C(0xF3F7F4), GridHeader: C(0xF6F4EE), Hover: C(0xE9E6DC), ProductionText: C(0x9A3412), ProductionBack: C(0xFBE7DC),
        WarnCardBack: C(0xFDF1EA), WarnCardBorder: C(0xF1C9B3), WarnCardText: C(0x7A2E10), Ring: C(0xF2B48F), Field: C(0xFBFAF6));

    public static readonly TrailTokens Dark = new(
        Paper: C(0x111C18), Surface: C(0x16241F), Sunk: C(0x0F1915), Inspector: C(0x0F1915), Track: C(0x18271F), TrackSelected: C(0x24382F),
        Line: C(0x1C2B25), RowLine: C(0x22342D), Strong: C(0x2E433A), Ink: C(0xE8EFEA), Ink2: C(0xA9B8B0), Ink3: C(0x93A59C),
        Rail: C(0x0A1512), Accent: C(0xF0A27A), AccentHover: C(0xF4B593), OnAccent: C(0x2A1206),
        Ok: C(0x4FC3A1), OkSoft: C(0x142E25), OkBorder: C(0x2D5446), OkText: C(0x8FDCC0),
        Selected: C(0x1F3A31), GridHeader: C(0x1B2C25), Hover: C(0x1A2A24), ProductionText: C(0x2A1206), ProductionBack: C(0xF0A27A),
        WarnCardBack: C(0x2A1A12), WarnCardBorder: C(0x5A3220), WarnCardText: C(0xF3CDB8), Ring: C(0xF2B48F), Field: C(0x16241F));

    public static TrailTokens Of(bool dark) => dark ? Dark : Light;

    /// <summary>Rail badge and connection glyph colour per engine.</summary>
    public static Color Engine(string engine) => engine switch
    {
        "postgres" => C(0x3B5B7A), "mongodb" => C(0x3E7B4F), "redis" => C(0xB23A2E), "sqlite" => C(0x2D6E8E),
        "mysql" => C(0xA06A1F), "arango" => C(0x5E7D1F), "cql" => C(0x5A4E8C), _ => C(0x4B5A52)
    };

    /// <summary>Two letters for a connection: the initials of the first two words, else the first two letters.</summary>
    public static string Glyph(string name)
    {
        var words = name.Split((char[])[' ', '-', '_', '.', '/', ':', '@', '·'], StringSplitOptions.RemoveEmptyEntries)
            .Where(word => char.IsLetterOrDigit(word[0])).ToArray();
        if (words.Length >= 2) return (words[0][..1] + words[1][..1]).ToUpperInvariant();
        var letters = new string(name.Where(char.IsLetterOrDigit).Take(2).ToArray());
        return (letters.Length > 0 ? letters : "DB").ToUpperInvariant();
    }

    public static readonly Microsoft.UI.Xaml.Media.FontFamily Mono = new("Cascadia Mono, Consolas");
}
