using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace DbCowboy;

/// <summary>
/// Brand surfaces for controls that live outside <see cref="MainWindow"/> (the result grid, query tabs, the SQL editor).
/// Windows high contrast always wins over the Survey Office palettes.
/// </summary>
static class BrandUi
{
    static SurveyAppearance appearance;
    static event Action? PaletteChanged;
    static readonly SolidColorBrush[] Paper = [new(), new()];
    static readonly SolidColorBrush[] Accent = [new(), new()];
    static readonly SolidColorBrush[] OnAccent = [new(), new()];

    static BrandUi() => UpdateSharedBrushes();

    internal static SurveyPalette Palette(bool dark)
    {
        var fallback = dark ? SurveyAppearance.PineNight : SurveyAppearance.SurveyPaper;
        var selected = SurveyPalette.For(appearance);
        return appearance != SurveyAppearance.System && selected.Dark == dark ? selected : SurveyPalette.For(fallback);
    }

    internal static void ApplyAppearance(SurveyAppearance chosen)
    {
        if (appearance == chosen) return;
        appearance = chosen;
        UpdateSharedBrushes();
        PaletteChanged?.Invoke();
    }

    static void UpdateSharedBrushes()
    {
        for (int index = 0; index < Paper.Length; index++)
        {
            var palette = Palette(index == 1);
            Paper[index].Color = SurveyPalette.Color(palette.Paper);
            Accent[index].Color = SurveyPalette.Color(palette.Accent);
            OnAccent[index].Color = SurveyPalette.Color(palette.OnAccent);
        }
    }

    public static Color Fade(Color color, byte alpha) => Color.FromArgb(alpha, color.R, color.G, color.B);
    public static bool HighContrast => new AccessibilitySettings().HighContrast;

    /// <summary>Refreshes mounted controls on system theme changes and app palette changes.</summary>
    public static T Themed<T>(T element, Action<T, bool> apply) where T : FrameworkElement
    {
        void Update() => apply(element, element.ActualTheme == ElementTheme.Dark);
        element.Loaded += (_, _) =>
        {
            PaletteChanged -= Update;
            PaletteChanged += Update;
            Update();
        };
        element.Unloaded += (_, _) => PaletteChanged -= Update;
        element.ActualThemeChanged += (_, _) => Update();
        Update();
        return element;
    }

    public static SolidColorBrush LineBrush(bool dark) => new(Fade(SurveyPalette.Color(Palette(dark).Line), dark ? (byte)90 : (byte)115));
    public static SolidColorBrush MutedBrush(bool dark) => new(SurveyPalette.Color(Palette(dark).Muted));
    public static SolidColorBrush AccentBrush(bool dark) => Accent[dark ? 1 : 0];
    public static SolidColorBrush AccentTextBrush(bool dark) => OnAccent[dark ? 1 : 0];
    public static SolidColorBrush PaperBrush(bool dark) => Paper[dark ? 1 : 0];
    public static SolidColorBrush FieldBrush(bool dark) => new(SurveyPalette.Color(Palette(dark).Field));

    /// <summary>A brand surface: white on paper in light, raised on night in dark.</summary>
    public static Border Card(FrameworkElement? child, double padding = 20, double radius = 12)
    {
        var card = new Border { Child = child, Padding = new Thickness(padding), CornerRadius = new CornerRadius(radius), BorderThickness = new Thickness(1) };
        return Themed(card, (c, dark) =>
        {
            if (HighContrast)
            {
                c.ClearValue(Border.BackgroundProperty);
                c.BorderBrush = new SolidColorBrush(new UISettings().UIElementColor(UIElementType.WindowText));
                return;
            }
            c.Background = FieldBrush(dark);
            c.BorderBrush = LineBrush(dark);
        });
    }

    /// <summary>Secondary text in the brand's muted ink.</summary>
    public static TextBlock MutedText(string text, double size = 12)
    {
        var label = new TextBlock { Text = text, FontSize = size, TextWrapping = TextWrapping.Wrap };
        return Themed(label, (l, dark) =>
        {
            if (HighContrast) l.ClearValue(TextBlock.ForegroundProperty);
            else l.Foreground = MutedBrush(dark);
        });
    }

    /// <summary>A header band for tables: a faint tint of the brand line colour.</summary>
    public static SolidColorBrush HeaderBrush(bool dark) => new(Fade(SurveyPalette.Color(Palette(dark).Line), dark ? (byte)50 : (byte)66));
}
