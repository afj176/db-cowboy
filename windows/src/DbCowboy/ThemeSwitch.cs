using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

internal sealed class ThemeSwitch : UserControl
{
    internal static readonly (SurveyAppearance Appearance, string Title)[] Options =
    [
        (SurveyAppearance.System, "System"),
        (SurveyAppearance.SurveyPaper, "Survey Paper"),
        (SurveyAppearance.Blueprint, "Blueprint"),
        (SurveyAppearance.CanyonClay, "Canyon Clay"),
        (SurveyAppearance.PineNight, "Pine Night"),
        (SurveyAppearance.MidnightTransit, "Midnight Transit")
    ];

    readonly Button picker = new() { HorizontalAlignment = HorizontalAlignment.Stretch, MinWidth = 32, Height = 36, Padding = new Thickness(8, 4, 8, 4) };
    readonly TextBlock label = new() { TextTrimming = TextTrimming.CharacterEllipsis };
    readonly FontIcon arrow = new() { Glyph = "\uE70D", FontSize = 11 };
    readonly List<(SurveyAppearance Appearance, ToggleMenuFlyoutItem Item)> items = [];
    SurveyAppearance selection;

    internal event Action<SurveyAppearance>? Changed;

    internal ThemeSwitch(SurveyAppearance initial)
    {
        var menu = new MenuFlyout();
        foreach (var (appearance, title) in Options)
        {
            var item = new ToggleMenuFlyoutItem { Text = title };
            item.Click += (_, _) => Choose(appearance);
            menu.Items.Add(item);
            items.Add((appearance, item));
        }

        var content = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        content.Children.Add(new FontIcon { Glyph = "\uE771", FontSize = 16 });
        content.Children.Add(label);
        content.Children.Add(arrow);
        picker.Content = content;
        picker.Flyout = menu;
        Content = picker;
        SizeChanged += (_, _) =>
        {
            bool compact = ActualWidth < 140;
            label.Visibility = arrow.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
        };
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
        label.Text = title;
        AutomationProperties.SetName(picker, $"Appearance, {title}");
        ToolTipService.SetToolTip(picker, $"Appearance · {title}");
    }
}
