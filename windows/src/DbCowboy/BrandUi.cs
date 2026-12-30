using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace DbCowboy;

/// <summary>
/// Brand surfaces for controls that live outside <see cref="MainWindow"/> (the result grid, query tabs, the SQL editor).
/// Windows high contrast always wins over the Trail Map tokens.
/// </summary>
static class BrandUi
{
    static SurveyAppearance appearance;
    static event Action? PaletteChanged;
    static readonly SolidColorBrush[] Paper = [new(), new()];
    static readonly SolidColorBrush[] Accent = [new(), new()];
    static readonly SolidColorBrush[] OnAccent = [new(), new()];

    static BrandUi() => UpdateSharedBrushes();

    internal static SurveyPalette Palette(bool dark) => SurveyPalette.For(dark ? SurveyAppearance.Dark : SurveyAppearance.Light);
    internal static TrailTokens Tokens(bool dark) => Trail.Of(dark);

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
            var tokens = Trail.Of(index == 1);
            Paper[index].Color = tokens.Paper;
            Accent[index].Color = tokens.Accent;
            OnAccent[index].Color = tokens.OnAccent;
        }
    }

    /// <summary>
    /// Sets a resource brush by changing the colour of the brush already there. Visual states keep the brush object
    /// they applied, so replacing it would leave a control painted in the previous theme's colour.
    /// </summary>
    static readonly System.Runtime.CompilerServices.ConditionalWeakTable<SolidColorBrush, object?> OwnBrushes = new();
    public static void SetBrush(ResourceDictionary resources, string key, Color color)
    {
        // Only brushes this app placed in the element's own dictionary are changed in place; a lookup can also
        // return a shared theme brush, which is read-only.
        if (resources.TryGetValue(key, out var existing) && existing is SolidColorBrush brush && OwnBrushes.TryGetValue(brush, out _))
        {
            if (brush.Color != color) brush.Color = color;
            return;
        }
        var created = new SolidColorBrush(color);
        OwnBrushes.Add(created, null);
        resources[key] = created;
    }

    /// <summary>
    /// Repaints the realized rows of a list. Item presenters keep the selection brushes they were created with, so
    /// a theme change sets them on each presenter directly.
    /// </summary>
    public static void PaintListItems(Microsoft.UI.Xaml.Controls.ListViewBase list, Color selected, Color hover)
    {
        if (HighContrast) return;
        for (int i = 0; i < list.Items.Count; i++)
            if (list.ContainerFromIndex(i) is DependencyObject container && FindPresenter(container) is { } presenter)
            {
                presenter.SelectedBackground = new SolidColorBrush(selected);
                presenter.SelectedPointerOverBackground = new SolidColorBrush(selected);
                presenter.SelectedPressedBackground = new SolidColorBrush(selected);
                presenter.PointerOverBackground = new SolidColorBrush(hover);
            }
        static Microsoft.UI.Xaml.Controls.Primitives.ListViewItemPresenter? FindPresenter(DependencyObject parent)
        {
            if (parent is Microsoft.UI.Xaml.Controls.Primitives.ListViewItemPresenter found) return found;
            for (int i = 0; i < VisualTreeHelper.GetChildrenCount(parent); i++)
                if (FindPresenter(VisualTreeHelper.GetChild(parent, i)) is { } match) return match;
            return null;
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

    /// <summary>Runs a search once typing pauses, instead of on every key. Clearing the box applies at once.</summary>
    public static void WhenTypingSettles(TextBox box, Action apply)
    {
        var settle = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(120) };
        settle.Tick += (_, _) => { settle.Stop(); apply(); };
        box.TextChanged += (_, _) => { settle.Stop(); if (box.Text.Length == 0) apply(); else settle.Start(); };
    }

    public static SolidColorBrush LineBrush(bool dark) => new(Trail.Of(dark).Line);
    public static SolidColorBrush RowLineBrush(bool dark) => new(Trail.Of(dark).RowLine);
    public static SolidColorBrush StrongBrush(bool dark) => new(Trail.Of(dark).Strong);
    public static SolidColorBrush MutedBrush(bool dark) => new(Trail.Of(dark).Ink3);
    public static SolidColorBrush AccentBrush(bool dark) => Accent[dark ? 1 : 0];
    public static SolidColorBrush AccentTextBrush(bool dark) => OnAccent[dark ? 1 : 0];
    public static SolidColorBrush PaperBrush(bool dark) => Paper[dark ? 1 : 0];
    public static SolidColorBrush FieldBrush(bool dark) => new(Trail.Of(dark).Surface);

    /// <summary>A card: white on paper in light, the raised surface in dark, a hairline border.</summary>
    public static Border Card(FrameworkElement? child, double padding = 20, double radius = 14)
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

    /// <summary>Secondary text in the muted ink.</summary>
    public static TextBlock MutedText(string text, double size = 12)
    {
        var label = new TextBlock { Text = text, FontSize = size, TextWrapping = TextWrapping.Wrap };
        return Themed(label, (l, dark) =>
        {
            if (HighContrast) l.ClearValue(TextBlock.ForegroundProperty);
            else l.Foreground = MutedBrush(dark);
        });
    }

    /// <summary>The grid header band.</summary>
    public static SolidColorBrush HeaderBrush(bool dark) => new(Trail.Of(dark).GridHeader);
}
