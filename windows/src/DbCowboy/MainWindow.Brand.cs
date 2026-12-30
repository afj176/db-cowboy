using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.UI.ViewManagement;

namespace DbCowboy;

public sealed partial class MainWindow
{
    static readonly UISettings brandSystemColors = new();
    SurveyAppearance appearance;
    static readonly string[] IdentityNames = Profile.Identities;
    static readonly string[] IdentityFiles = ["", "01-rowdy.png", "02-dash.png", "03-dot.png"];
    static readonly Dictionary<(string Name, int Pixels), BitmapImage> assets = [];
    /// <summary>
    /// Artwork decoded for the size it is shown at (twice over, so it stays sharp when display scaling changes) and
    /// shared by every place that shows it. The files are up to 1254px square, about 6 MB each at full size.
    /// </summary>
    internal static BitmapImage Asset(string name, double size)
    {
        int pixels = (int)Math.Ceiling(size * 2);
        if (assets.TryGetValue((name, pixels), out var shared)) return shared;
        // The decode size only applies when it is set before the source.
        var image = new BitmapImage { DecodePixelType = DecodePixelType.Logical, DecodePixelWidth = pixels };
        image.UriSource = new Uri(System.IO.Path.Combine(AppContext.BaseDirectory, "Assets", name));
        return assets[(name, pixels)] = image;
    }

    void ApplyAppearance(SurveyAppearance chosen)
    {
        appearance = chosen;
        // The theme changes first, so surfaces that repaint on the palette change read the new theme.
        root.RequestedTheme = SurveyPalette.RequestedTheme(chosen);
        BrandUi.ApplyAppearance(chosen);
        if (titleBar is not null) RefreshWindowAppearance();
    }

    void RefreshWindowAppearance()
    {
        ApplyAccentTheme();
        ApplyWindowMaterial(root.ActualTheme == ElementTheme.Dark);
        UpdateTrayDot(RouteOperation(currentRoute) is not null);
        RefreshShell();
    }

    static void BrandAccent(Button button)
    {
        void Update()
        {
            string[] keys = ["AccentButtonBackground", "AccentButtonBackgroundPointerOver", "AccentButtonBackgroundPressed", "AccentButtonForeground", "AccentButtonForegroundPointerOver", "AccentButtonForegroundPressed"];
            if (new AccessibilitySettings().HighContrast)
            {
                foreach (var key in keys) button.Resources.Remove(key);
                button.ClearValue(Control.BackgroundProperty); button.ClearValue(Control.ForegroundProperty); return;
            }
            bool dark = button.ActualTheme == ElementTheme.Dark;
            var t = Trail.Of(dark);
            foreach (var key in keys)
                button.Resources[key] = key.Contains("Foreground") ? new Microsoft.UI.Xaml.Media.SolidColorBrush(t.OnAccent)
                    : new Microsoft.UI.Xaml.Media.SolidColorBrush(key.EndsWith("PointerOver") || key.EndsWith("Pressed") ? t.AccentHover : t.Accent);
            button.Background = BrandUi.AccentBrush(dark); button.Foreground = BrandUi.AccentTextBrush(dark);
            button.BorderThickness = new Thickness(0);
        }
        // Contrast changes do not necessarily change ActualTheme in an unpackaged app.
        // Only retain the system event subscription while this button is mounted.
        void ColorsChanged(UISettings _, object args) => button.DispatcherQueue.TryEnqueue(Update);
        button.Loaded += (_, _) => { Update(); brandSystemColors.ColorValuesChanged -= ColorsChanged; brandSystemColors.ColorValuesChanged += ColorsChanged; };
        button.Unloaded += (_, _) => brandSystemColors.ColorValuesChanged -= ColorsChanged;
        button.ActualThemeChanged += (_, _) => Update();
    }

    /// <summary>Follows system theme and contrast changes, and sets the window icon.</summary>
    void WatchSystemAppearance()
    {
        var accessibility = new AccessibilitySettings();
        root.ActualThemeChanged += (_, _) => RefreshWindowAppearance();
        root.Loaded += (_, _) => RefreshWindowAppearance();
        brandSystemColors.ColorValuesChanged += (_, _) => DispatcherQueue.TryEnqueue(RefreshWindowAppearance);
        // This WinRT event is unavailable on some unpackaged desktop hosts.
        // XAML theme changes still refresh the high-contrast state.
        try { accessibility.HighContrastChanged += (_, _) => DispatcherQueue.TryEnqueue(RefreshWindowAppearance); }
        catch (System.Runtime.InteropServices.COMException) { }
        try { AppWindow.SetIcon(System.IO.Path.Combine(AppContext.BaseDirectory, "Assets", "DbCowboy.ico")); } catch { /* App still starts if shell icon assignment is unavailable. */ }
    }
}
