using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>The appearance button at the foot of the connection rail: System, Light or Dark.</summary>
internal sealed class ThemeSwitch : UserControl
{
    internal static readonly (SurveyAppearance Appearance, string Title)[] Options =
    [
        (SurveyAppearance.System, "System"),
        (SurveyAppearance.Light, "Light"),
        (SurveyAppearance.Dark, "Dark")
    ];

    readonly Button picker = new() { Width = 40, Height = 40, Padding = new Thickness(0), CornerRadius = new CornerRadius(10), BorderThickness = new Thickness(0) };
    readonly List<(SurveyAppearance Appearance, RadioMenuFlyoutItem Item)> items = [];
    SurveyAppearance selection;

    internal event Action<SurveyAppearance>? Changed;

    internal ThemeSwitch(SurveyAppearance initial)
    {
        var menu = new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.RightEdgeAlignedBottom };
        foreach (var (appearance, title) in Options)
        {
            var item = new RadioMenuFlyoutItem { Text = title, GroupName = "appearance" };
            item.Click += (_, _) => Choose(appearance);
            menu.Items.Add(item);
            items.Add((appearance, item));
        }
        picker.Content = new FontIcon { Glyph = "", FontSize = 17 };
        picker.Flyout = menu;
        void Colors()
        {
            string[] keys = ["ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed", "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed"];
            if (BrandUi.HighContrast) { foreach (var key in keys) picker.Resources.Remove(key); picker.ClearValue(Control.BackgroundProperty); picker.ClearValue(Control.ForegroundProperty); return; }
            var ink = Windows.UI.Color.FromArgb(255, 0xD8, 0xE6, 0xDF);
            BrandUi.SetBrush(picker.Resources, "ButtonBackground", Windows.UI.Color.FromArgb(20, 255, 255, 255));
            BrandUi.SetBrush(picker.Resources, "ButtonBackgroundPointerOver", Windows.UI.Color.FromArgb(38, 255, 255, 255));
            BrandUi.SetBrush(picker.Resources, "ButtonBackgroundPressed", Windows.UI.Color.FromArgb(28, 255, 255, 255));
            foreach (var key in keys.Where(k => k.StartsWith("ButtonForeground"))) BrandUi.SetBrush(picker.Resources, key, ink);
            picker.Background = (Brush)picker.Resources["ButtonBackground"];
            picker.Foreground = new SolidColorBrush(ink);
        }
        picker.Loaded += (_, _) => Colors();
        Colors();
        Content = picker;
        Display(initial);
    }

    internal void Choose(SurveyAppearance appearance)
    {
        bool changed = selection != appearance;
        Display(appearance);
        if (changed) Changed?.Invoke(appearance);
    }

    internal void Display(SurveyAppearance appearance)
    {
        selection = appearance;
        string title = Options.First(option => option.Appearance == appearance).Title;
        foreach (var (choice, item) in items) item.IsChecked = choice == appearance;
        AutomationProperties.SetName(picker, $"Appearance, {title}");
        ToolTipService.SetToolTip(picker, $"Appearance · {title}");
    }
}
