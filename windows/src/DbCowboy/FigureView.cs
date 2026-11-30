using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.UI;

namespace DbCowboy;

/// <summary>
/// Draws a <see cref="Figure"/> on a canvas in the current theme. Marks with a key can be clicked (or reached by
/// keyboard through their accessible names); <see cref="Picked"/> reports the key.
/// </summary>
public sealed class FigureView : Grid
{
    readonly Canvas canvas = new();
    Figure? figure;
    string figureName = "Figure";

    public FigureView()
    {
        Children.Add(new ScrollViewer
        {
            Content = canvas, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollMode = ScrollMode.Auto, VerticalScrollMode = ScrollMode.Auto
        });
        ActualThemeChanged += (_, _) => Draw();
        Loaded += (_, _) => Draw();
    }

    public event Action<string>? Picked;
    public Figure? Current => figure;

    public void Show(Figure? value, string name)
    {
        figure = value;
        figureName = name;
        AutomationProperties.SetName(this, name);
        Visibility = value is null ? Visibility.Collapsed : Visibility.Visible;
        Draw();
    }

    /// <summary>The theme colour for a figure role.</summary>
    public static Color RoleColor(string role, bool dark)
    {
        var t = Trail.Of(dark);
        if (role.StartsWith("series:", StringComparison.Ordinal) && int.TryParse(role[7..], out var index))
        {
            var dark8 = ChartLayout.Cowboy[index % ChartLayout.Cowboy.Length];
            var light = new ChartScene(1, 1, [new("Rect", 0, 0, 0, 0, dark8)]).LightSurface().Marks[0].Color;
            return Parse(dark ? dark8 : light);
        }
        return role switch
        {
            "ink" => t.Ink, "muted" => t.Ink3, "line" => t.Line, "strong" => t.Strong, "track" => t.Track,
            "accent" => t.Accent, "teal" => t.Ok, "soft" => t.OkBorder, "warn" => dark ? Parse("#E9C971") : Parse("#82631B"),
            "ring" => t.Ring, "on" => dark ? Parse("#0F1915") : Colors.White, _ => t.Ink2
        };
    }

    static Color Parse(string hex) => Color.FromArgb(255, Convert.ToByte(hex[1..3], 16), Convert.ToByte(hex[3..5], 16), Convert.ToByte(hex[5..7], 16));

    void Draw()
    {
        canvas.Children.Clear();
        if (figure is null || !IsLoaded) return;
        bool dark = ActualTheme == ElementTheme.Dark;
        canvas.Width = figure.Width;
        canvas.Height = figure.Height;
        foreach (var m in figure.Marks)
        {
            var brush = new SolidColorBrush(RoleColor(m.Role, dark));
            FrameworkElement element;
            switch (m.Kind)
            {
                case "Text":
                case "Label":
                    var text = new TextBlock
                    {
                        Text = m.Text, Foreground = brush, FontSize = m.Size, MaxLines = 1, TextTrimming = TextTrimming.CharacterEllipsis,
                        FontWeight = m.Bold ? Microsoft.UI.Text.FontWeights.SemiBold : Microsoft.UI.Text.FontWeights.Normal
                    };
                    if (m.W > 0) { text.Width = m.W; if (m.Kind == "Label") text.TextAlignment = TextAlignment.Center; }
                    element = text;
                    break;
                case "Line":
                    element = new Line { X1 = 0, Y1 = 0, X2 = m.W, Y2 = m.H, Stroke = brush, StrokeThickness = 1.4 };
                    break;
                case "Dot":
                    element = new Ellipse { Width = m.W, Height = m.H, Fill = brush };
                    break;
                default:
                    element = new Rectangle { Width = m.W, Height = m.H, Fill = brush, RadiusX = 2, RadiusY = 2 };
                    break;
            }
            Canvas.SetLeft(element, m.X);
            Canvas.SetTop(element, m.Y);
            if (m.Tip.Length > 0) ToolTipService.SetToolTip(element, m.Tip);
            if (m.Key.Length > 0)
            {
                var key = m.Key;
                element.Tapped += (_, _) => Picked?.Invoke(key);
                if (m.Kind is "Rect" or "Dot") AutomationProperties.SetName(element, m.Tip.Length > 0 ? m.Tip : key);
            }
            canvas.Children.Add(element);
        }
    }
}
