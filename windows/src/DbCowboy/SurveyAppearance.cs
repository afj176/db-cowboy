using Microsoft.UI.Xaml;
using Windows.UI;

namespace DbCowboy;

internal enum SurveyAppearance { System, SurveyPaper, Blueprint, CanyonClay, PineNight, MidnightTransit }

internal readonly record struct SurveyPalette(int Paper, int Ink, int Header, int Field, int Line, int Muted, int Accent, int OnAccent, bool Dark)
{
    public static Color Color(int rgb) => Windows.UI.Color.FromArgb(255, (byte)(rgb >> 16), (byte)(rgb >> 8), (byte)rgb);

    public static SurveyPalette For(SurveyAppearance appearance) => appearance switch
    {
        SurveyAppearance.Blueprint => new(0xEAF3FC, 0x102A4B, 0x092A52, 0xF4F9FF, 0xAEC7E3, 0x3E5D7F, 0x0747C5, 0xFFFFFF, false),
        SurveyAppearance.CanyonClay => new(0xFCEFE8, 0x361C30, 0x421936, 0xFFF7F2, 0xCFADAE, 0x6F485D, 0xA63817, 0xFFFFFF, false),
        SurveyAppearance.PineNight => new(0x102521, 0xE8F0E9, 0x0A322A, 0x1B342A, 0x629383, 0xBCD2C3, 0xF0AD49, 0x102521, true),
        SurveyAppearance.MidnightTransit => new(0x121E32, 0xEFF4FF, 0x0A1428, 0x1D2C47, 0x7890B2, 0xB6C8E4, 0x9AAFFF, 0x0A1428, true),
        _ => new(0xFAF9F3, 0x183B31, 0x073E32, 0xFFFDF7, 0x829789, 0x52685C, 0xC83515, 0xFFFFFF, false)
    };

    public static ElementTheme RequestedTheme(SurveyAppearance appearance) => appearance == SurveyAppearance.System
        ? ElementTheme.Default : For(appearance).Dark ? ElementTheme.Dark : ElementTheme.Light;

    public static SurveyAppearance ParsePreference(string? value) => value switch
    {
        "Light" => SurveyAppearance.SurveyPaper,
        "Dark" => SurveyAppearance.PineNight,
        "Blueprint" => SurveyAppearance.Blueprint,
        "CanyonClay" => SurveyAppearance.CanyonClay,
        "MidnightTransit" => SurveyAppearance.MidnightTransit,
        "SurveyPaper" => SurveyAppearance.SurveyPaper,
        "PineNight" => SurveyAppearance.PineNight,
        _ => SurveyAppearance.System
    };
}
