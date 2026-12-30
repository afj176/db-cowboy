using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.System;

namespace DbCowboy;

/// <summary>Native RichEdit SQL surface with lexical coloring, completion and caret diagnostics.</summary>
public sealed class SqlEditor : Grid
{
    const double LineHeight = 22;
    readonly RichEditBox box = new() { AcceptsReturn = true, IsSpellCheckEnabled = false, IsTextPredictionEnabled = false, TextWrapping = TextWrapping.NoWrap, FontFamily = new FontFamily("Cascadia Mono, Consolas"), FontSize = 13.5, Padding = new Thickness(16, 6, 16, 6) };
    readonly TextBlock caret = new() { FontSize = 11, Opacity = .65, Margin = new Thickness(12, 4, 12, 4) };
    // Line numbers in a gutter that scrolls with the text.
    readonly TextBlock gutter = new() { FontFamily = new FontFamily("Cascadia Mono, Consolas"), FontSize = 13.5, LineHeight = LineHeight, LineStackingStrategy = LineStackingStrategy.BlockLineHeight, TextAlignment = TextAlignment.Right, IsHitTestVisible = false };
    readonly TranslateTransform gutterShift = new();
    int gutterLines;
    readonly DispatcherTimer highlight = new() { Interval = TimeSpan.FromMilliseconds(180) };
    readonly ListView suggestions = new() { MaxHeight = 260, MinWidth = 320, SelectionMode = ListViewSelectionMode.Single, IsItemClickEnabled = true };
    readonly Flyout completion = new();
    (string Source, SqlSpan Prefix)? pendingCompletion;
    bool coloring; string lastText = "";
    List<SqlToken> lastTokens = [];
    public event Action? Changed;
    public List<Completion> Catalog { get; set; } = [];
    /// <summary>The language this editor colors and completes. PostgreSQL unless a workspace sets another.</summary>
    internal EditorLanguage Language
    {
        get => language;
        set { language = value; AutomationProperties.SetName(box, $"{value.Name} editor"); lastText = ""; Schedule(); UpdateCaret(); }
    }
    EditorLanguage language = EditorLanguage.PostgreSql;
    public RichEditBox Input => box;
    public int Caret => box.Document.Selection.StartPosition;
    public string Text
    {
        get { box.Document.GetText(TextGetOptions.None, out string value); return value.EndsWith('\r') ? value[..^1] : value; }
        set { box.Document.SetText(TextSetOptions.None, value.Replace("\r\n", "\r").Replace('\n', '\r')); lastText = ""; Schedule(); }
    }
    public string SelectedText { get { box.Document.Selection.GetText(TextGetOptions.None, out string text); return text; } }
    internal SqlSpan SelectedSpan => new(box.Document.Selection.StartPosition, box.Document.Selection.EndPosition);
    public SqlEditor()
    {
        RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) }); RowDefinitions.Add(new() { Height = GridLength.Auto });
        ColumnDefinitions.Add(new() { Width = new GridLength(44) }); ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        var gutterClip = new Grid { Padding = new Thickness(0, 12, 0, 0) };
        gutter.RenderTransform = gutterShift;
        gutterClip.Children.Add(gutter);
        gutterClip.SizeChanged += (_, _) => gutterClip.Clip = new RectangleGeometry { Rect = new(0, 0, gutterClip.ActualWidth, gutterClip.ActualHeight) };
        AutomationProperties.SetAccessibilityView(gutterClip, Microsoft.UI.Xaml.Automation.Peers.AccessibilityView.Raw);
        Children.Add(gutterClip);
        SetColumn(box, 1); Children.Add(box); SetRow(caret, 1); SetColumnSpan(caret, 2); Children.Add(caret);
        BrandUi.Themed(gutter, (g, dark) => { if (BrandUi.HighContrast) g.ClearValue(TextBlock.ForegroundProperty); else g.Foreground = new SolidColorBrush(dark ? Windows.UI.Color.FromArgb(255, 0x5E, 0x72, 0x68) : Windows.UI.Color.FromArgb(255, 0xA3, 0xAC, 0xA6)); });
        box.Loaded += (_, _) =>
        {
            var format = box.Document.GetDefaultParagraphFormat();
            // RichEdit measures line spacing in points; the gutter uses pixels.
            format.SetLineSpacing(LineSpacingRule.Exactly, (float)(LineHeight * 0.75));
            box.Document.SetDefaultParagraphFormat(format);
            if (FindScroller(box) is { } scroller) scroller.ViewChanging += (_, e) => gutterShift.Y = -e.NextView.VerticalOffset;
            UpdateGutter();
        };
        AutomationProperties.SetName(box, "SQL editor");
        ScrollViewer.SetHorizontalScrollBarVisibility(box, ScrollBarVisibility.Auto);
        ScrollViewer.SetVerticalScrollBarVisibility(box, ScrollBarVisibility.Auto);
        box.TextChanged += (_, _) => { UpdateGutter(); if (!coloring) { Schedule(); Changed?.Invoke(); } };
        box.SelectionChanged += (_, _) => UpdateCaret();
        ActualThemeChanged += (_, _) => { lastText = ""; Schedule(); };
        // Pasting can replace text with an equal but uncolored copy, which comparing texts would miss.
        box.Paste += (_, _) => lastText = "";
        highlight.Tick += (_, _) => { highlight.Stop(); Colorize(); UpdateCaret(); };
        completion.Content = suggestions;
        suggestions.ItemClick += (_, e) => Apply((Completion)e.ClickedItem);
        var completeKey = new KeyboardAccelerator { Key = VirtualKey.Space, Modifiers = VirtualKeyModifiers.Control };
        completeKey.Invoked += (_, e) => { e.Handled = true; Complete(); }; box.KeyboardAccelerators.Add(completeKey);
        var formatKey = new KeyboardAccelerator { Key = VirtualKey.F, Modifiers = VirtualKeyModifiers.Control | VirtualKeyModifiers.Shift };
        formatKey.Invoked += (_, e) => { e.Handled = true; Format(); }; box.KeyboardAccelerators.Add(formatKey);
        box.KeyDown += (_, e) => { if (e.Key == VirtualKey.Tab && !Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(VirtualKey.Shift).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down)) { box.Document.Selection.SetText(TextSetOptions.None, "    "); e.Handled = true; } };
        suggestions.KeyDown += (_, e) => { if (e.Key is VirtualKey.Enter or VirtualKey.Tab && suggestions.SelectedItem is Completion item) { Apply(item); e.Handled = true; } };
        ToolTipService.SetToolTip(box, "Ctrl+Enter runs the current statement or selection · Ctrl+Space completes · Ctrl+Shift+F formats");
    }
    /// <summary>
    /// Drops the text box border and fill so a surrounding card can frame the editor.
    /// High contrast keeps the system chrome.
    /// </summary>
    public void Frameless()
    {
        if (BrandUi.HighContrast) return;
        var clear = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
        foreach (var key in new[] { "TextControlBackground", "TextControlBackgroundPointerOver", "TextControlBackgroundFocused", "TextControlBorderBrush", "TextControlBorderBrushPointerOver", "TextControlBorderBrushFocused" })
            box.Resources[key] = clear;
        box.BorderThickness = new Thickness(0);
        box.Padding = new Thickness(14, 12, 16, 8);
        caret.Margin = new Thickness(16, 4, 16, 8);
    }

    void UpdateGutter()
    {
        box.Document.GetText(TextGetOptions.None, out string value);
        int lines = Math.Max(1, value.TrimEnd('\r').Count(c => c == '\r') + 1);
        if (lines == gutterLines) return;
        gutterLines = lines;
        gutter.Text = string.Join("\n", Enumerable.Range(1, Math.Min(lines, 100_000)));
        gutter.Margin = new Thickness(0, 0, 12, 0);
    }

    static ScrollViewer? FindScroller(DependencyObject parent)
    {
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(parent); i++)
        {
            var child = VisualTreeHelper.GetChild(parent, i);
            if (child is ScrollViewer scroller) return scroller;
            if (FindScroller(child) is { } found) return found;
        }
        return null;
    }
    void Schedule() { highlight.Stop(); highlight.Start(); }
    void UpdateCaret()
    {
        var text = Text; int at = Math.Clamp(Caret, 0, text.Length); var before = text[..at]; int line = 1 + before.Count(c => c == '\r'); int column = at - before.LastIndexOf('\r');
        caret.Text = $"Ln {line}, Col {column}     {language.Name}     UTF-8     Ctrl+Space to complete";
    }
    /// <summary>
    /// Colors the tokens an edit changed; everything else keeps its color, and the box redraws once at the end.
    /// One range is moved from token to token: RichEdit updates every live range on each change, so a new range per
    /// token makes a long script take seconds.
    /// </summary>
    void Colorize()
    {
        string sql = Text; if (sql == lastText) return;
        if (sql.Length > 250_000) { lastText = ""; return; }
        var tokens = language.Tokens(sql);
        var (first, end, from, to) = lastText.Length == 0 ? (0, tokens.Count, 0, sql.Length) : SqlTokenChanges.Between(lastText, lastTokens, sql, tokens);
        lastText = sql; lastTokens = tokens;
        bool light = ActualTheme == ElementTheme.Light;
        var document = box.Document;
        var range = document.GetRange(from, to);
        coloring = true; document.BatchDisplayUpdates();
        try
        {
            range.CharacterFormat.ForegroundColor = light ? Windows.UI.Color.FromArgb(255, 0x17, 0x22, 0x1D) : Windows.UI.Color.FromArgb(255, 0xE8, 0xEF, 0xEA);
            for (int i = first; i < end; i++)
            {
                var token = tokens[i];
                var rgb = token.Kind switch { SqlTokenKind.Keyword => light ? (0x9A, 0x34, 0x12) : (0xF0, 0xA2, 0x7A), SqlTokenKind.String => light ? (0x17, 0x60, 0x4F) : (0x8F, 0xDC, 0xC0), SqlTokenKind.Comment => light ? (0x7C, 0x87, 0x7F) : (0x7E, 0x93, 0x88), SqlTokenKind.Number => light ? (0x7A, 0x4B, 0x9C) : (0xC9, 0xA6, 0xE8), SqlTokenKind.Identifier => light ? (0x2F, 0x4A, 0x63) : (0x9C, 0xC2, 0xE4), _ => (-1, -1, -1) };
                if (rgb.Item1 < 0) continue;
                range.SetRange(token.Start, token.Start + token.Length);
                range.CharacterFormat.ForegroundColor = Windows.UI.Color.FromArgb(255, (byte)rgb.Item1, (byte)rgb.Item2, (byte)rgb.Item3);
            }
        }
        finally { document.ApplyDisplayUpdates(); coloring = false; }
    }
    public void Format() { if (language.Format is not { } format) return; string selected = SelectedText; if (selected.Length > 0) box.Document.Selection.SetText(TextSetOptions.None, format(selected)); else Text = format(Text); }
    public void Complete()
    {
        var sql = Text;
        var result = language.CompleteAt(sql, Caret, Catalog);
        if (result is null || result.Value.Items.Count == 0)
        {
            pendingCompletion = null;
            completion.Hide();
            return;
        }

        pendingCompletion = (sql, result.Value.Prefix);
        suggestions.ItemsSource = result.Value.Items;
        suggestions.SelectedIndex = 0;
        completion.ShowAt(box, new Microsoft.UI.Xaml.Controls.Primitives.FlyoutShowOptions { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedLeft });
    }
    void Apply(Completion item)
    {
        var pending = pendingCompletion;
        pendingCompletion = null;
        completion.Hide();
        if (pending is not { } request || Text != request.Source) return;

        var range = box.Document.GetRange(request.Prefix.Start, request.Prefix.End);
        range.SetText(TextSetOptions.None, item.Insert);
        int end = request.Prefix.Start + item.Insert.Length;
        box.Document.Selection.SetRange(end, end);
        box.Focus(FocusState.Programmatic);
    }
    internal void MarkError(SqlSpan span)
    {
        box.Document.Selection.SetRange(span.Start, span.End);
        box.Focus(FocusState.Programmatic);
    }
}
