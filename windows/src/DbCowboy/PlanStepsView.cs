using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// Draws a query plan as steps in the order the engine runs them, indented under the step that contains them. Full
/// scans are marked with a hint. Every non-PostgreSQL engine's plan uses this view.
/// </summary>
public sealed class PlanStepsView : Grid
{
    readonly StackPanel rows = new() { Spacing = 0 };

    public PlanStepsView()
    {
        Children.Add(new ScrollViewer { Content = rows, Padding = new Thickness(16, 12, 16, 12), VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
        AutomationProperties.SetName(this, "Query plan");
    }

    public IReadOnlyList<PlanStep> Steps { get; private set; } = [];

    public void Show(IReadOnlyList<PlanStep> steps, IEnumerable<string> summary, string rowsLabel = "rows")
    {
        Steps = steps;
        rows.Children.Clear();
        rows.Children.Add(Caps("Plan · steps in the order the engine runs them"));
        foreach (var step in steps)
        {
            var row = new Grid { ColumnSpacing = 12, Padding = new Thickness(12 + step.Depth * 20, 8, 12, 8) };
            row.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new() { Width = new GridLength(110) });
            row.ColumnDefinitions.Add(new() { Width = new GridLength(110) });
            var name = new TextBlock { Text = step.Label, FontSize = 13.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap };
            if (step.FullScan) BrandUi.Themed(name, (t, dark) => { if (BrandUi.HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(Trail.Of(dark).Accent); });
            var label = new StackPanel { Spacing = 2 };
            label.Children.Add(name);
            foreach (var line in new[] { step.Detail, step.Note, step.FullScan ? "Reads every row. An index on the filtered columns would avoid this." : "" })
                if (line.Length > 0) label.Children.Add(Muted(line));
            var count = Muted(step.Rows is { } value ? $"{value:N0} {rowsLabel}" : "");
            var cost = Muted(step.Cost is { } spent ? $"cost {spent:N1}" : "");
            count.HorizontalAlignment = cost.HorizontalAlignment = HorizontalAlignment.Right;
            Grid.SetColumn(count, 1); Grid.SetColumn(cost, 2);
            row.Children.Add(label); row.Children.Add(count); row.Children.Add(cost);
            AutomationProperties.SetName(row, string.Join(", ", new[] { step.Label, step.Detail }.Where(part => part.Length > 0)));
            rows.Children.Add(BrandUi.Themed(new Border { Child = row, BorderThickness = new Thickness(0, 0, 0, 1) },
                (border, dark) => border.BorderBrush = BrandUi.LineBrush(dark)));
        }
        var lines = summary.Where(line => line.Length > 0).ToArray();
        if (lines.Length == 0) return;
        var facts = new StackPanel { Spacing = 4, Margin = new Thickness(0, 14, 0, 0) };
        facts.Children.Add(Caps("Summary"));
        foreach (var line in lines) facts.Children.Add(Muted(line, 12.5));
        rows.Children.Add(facts);
    }

    static TextBlock Muted(string text, double size = 12)
    {
        var block = BrandUi.MutedText(text, size);
        block.TextWrapping = TextWrapping.Wrap;
        return block;
    }

    static TextBlock Caps(string text) => new()
    {
        Text = text.ToUpperInvariant(), FontSize = 11, CharacterSpacing = 80, Opacity = .75,
        FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 6)
    };
}
