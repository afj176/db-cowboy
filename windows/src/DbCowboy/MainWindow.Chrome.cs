using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// Window chrome: a minimal title bar (the app name, a drag area and the system caption buttons), the command
/// search that lives at the right of the tab strip, page transitions and window placement.
/// </summary>
public sealed partial class MainWindow
{
    Grid? titleBar;
    readonly AutoSuggestBox titleSearch = new() { PlaceholderText = "Search or run a command", QueryIcon = new SymbolIcon(Symbol.Find), UpdateTextOnSelect = false };
    string[] titleSearchEntries = [];

    /// <summary>
    /// Extends the window into the caption area. The rail's pine continues into the title bar; the rest is the paper
    /// with the app name. The caption buttons stay the system's own.
    /// </summary>
    FrameworkElement BuildTitleBar()
    {
        ExtendsContentIntoTitleBar = true;
        AppWindow.TitleBar.PreferredHeightOption = TitleBarHeightOption.Standard;
        var name = new TextBlock { Text = "DB Cowboy", FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(14, 0, 0, 0) };
        var railCap = new Border { Width = 64 };
        titleBar = new Grid { Height = 32 };
        titleBar.ColumnDefinitions.Add(new() { Width = new GridLength(64) });
        titleBar.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        titleBar.Children.Add(railCap);
        Grid.SetColumn(name, 1); titleBar.Children.Add(name);
        Themed(titleBar, (bar, dark) =>
        {
            if (HighContrast) { bar.ClearValue(Panel.BackgroundProperty); railCap.ClearValue(Border.BackgroundProperty); name.ClearValue(TextBlock.ForegroundProperty); return; }
            var t = Trail.Of(dark);
            bar.Background = new SolidColorBrush(t.Paper);
            railCap.Background = new SolidColorBrush(t.Rail);
            name.Foreground = new SolidColorBrush(t.Ink2);
        });
        SetTitleBar(titleBar);

        AutomationProperties.SetName(titleSearch, "Search or run a command");
        ToolTipService.SetToolTip(titleSearch, "Search commands, connections, tables and favorite queries (Ctrl+K)");
        // Open the full list when the text field itself takes focus; focus moving onto a suggestion must not reopen it.
        titleSearch.GotFocus += (_, e) =>
        {
            if (e.OriginalSource is not TextBox || titleSearchClosing) return;
            titleSearchEntries = PaletteCommands().Keys.ToArray();
            FilterTitleSearch();
            DispatcherQueue.TryEnqueue(() => titleSearch.IsSuggestionListOpen = true);
        };
        titleSearch.TextChanged += (_, e) => { if (e.Reason == AutoSuggestionBoxTextChangeReason.UserInput) FilterTitleSearch(); };

        titleSearch.QuerySubmitted += (_, e) =>
        {
            var commands = PaletteCommands();
            var key = CommandSearch.Resolve(e.ChosenSuggestion as string, e.QueryText, commands);
            if (key is null && EngineForConnectionString(e.QueryText) is { } engine && !dialogOpen)
            {
                // A pasted connection string opens New connection on its engine with the fields filled in.
                var pasted = e.QueryText.Trim();
                CloseTitleSearch();
                var opening = ShowConnectionDialog(engine, pasted);
                return;
            }
            if (key is null || !commands.TryGetValue(key, out var run))
            {
                titleSearchEntries = commands.Keys.ToArray();
                FilterTitleSearch();
                return;
            }
            CloseTitleSearch();
            run();
        };
        return titleBar;
    }

    bool titleSearchClosing;

    /// <summary>
    /// Clears and closes the command search and hands focus back to the page, so the list cannot linger and a
    /// command that opens a dialog does not fight the popup.
    /// </summary>
    void CloseTitleSearch()
    {
        titleSearchClosing = true;
        titleSearch.Text = ""; titleSearch.ItemsSource = null; titleSearch.IsSuggestionListOpen = false;
        if (pages.TryGetValue(currentRoute, out var page)) page.Focus(FocusState.Programmatic);
        DispatcherQueue.TryEnqueue(() => { titleSearch.IsSuggestionListOpen = false; titleSearchClosing = false; });
    }

    void FilterTitleSearch()
    {
        titleSearch.ItemsSource = CommandSearch.Matches(titleSearch.Text, titleSearchEntries);
    }

    /// <summary>Ctrl+K lands in the command search.</summary>
    void FocusTitleSearch()
    {
        titleSearch.Focus(FocusState.Keyboard);
    }

    /// <summary>Paints the caption buttons to match the title bar. High contrast uses system colours.</summary>
    void ApplyWindowMaterial(bool dark)
    {
        var chrome = AppWindow.TitleBar;
        if (HighContrast)
        {
            root.Background = new SolidColorBrush(brandSystemColors.GetColorValue(Windows.UI.ViewManagement.UIColorType.Background));
            chrome.ButtonBackgroundColor = chrome.ButtonInactiveBackgroundColor = null;
            chrome.ButtonForegroundColor = chrome.ButtonInactiveForegroundColor = chrome.ButtonHoverBackgroundColor = chrome.ButtonHoverForegroundColor = null;
            return;
        }
        var t = Trail.Of(dark);
        root.Background = new SolidColorBrush(t.Paper);
        chrome.ButtonBackgroundColor = chrome.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
        chrome.ButtonForegroundColor = t.Ink;
        chrome.ButtonInactiveForegroundColor = t.Ink3;
        chrome.ButtonHoverBackgroundColor = t.Track;
        chrome.ButtonHoverForegroundColor = t.Ink;
        chrome.ButtonPressedBackgroundColor = t.Line;
        chrome.ButtonPressedForegroundColor = t.Ink;
    }

    // ── Window placement ────────────────────────────────────────────────────────────────────────────

    /// <summary>Reopens the window where it was, at its size, maximized if it was; centred on first run.</summary>
    void RestorePlacement()
    {
        var saved = workspace.Window;
        try
        {
            if (saved is { Width: > 400, Height: > 300 })
            {
                var rect = new Windows.Graphics.RectInt32(saved.X, saved.Y, saved.Width, saved.Height);
                // Only restore onto a display that still exists; otherwise fall back to the primary one.
                var area = DisplayArea.GetFromRect(rect, DisplayAreaFallback.None);
                if (area != null) { AppWindow.MoveAndResize(rect); if (saved.Maximized && AppWindow.Presenter is OverlappedPresenter p) p.Maximize(); return; }
            }
            var work = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
            int width = Math.Min(1640, work.Width - 80), height = Math.Min(1060, work.Height - 60);
            AppWindow.MoveAndResize(new(work.X + (work.Width - width) / 2, work.Y + (work.Height - height) / 2, width, height));
        }
        catch { /* placement is a convenience */ }
    }

    void TrackPlacement()
    {
        AppWindow.Changed += (sender, args) =>
        {
            if (!(args.DidPositionChange || args.DidSizeChange || args.DidPresenterChange)) return;
            bool maximized = sender.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Maximized };
            bool minimized = sender.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized };
            if (minimized) return;
            // While maximized keep the restored bounds, so un-maximizing next time lands in the old place.
            var previous = workspace.Window;
            workspace.Window = maximized && previous != null
                ? previous with { Maximized = true }
                : new WindowPlacement(sender.Position.X, sender.Position.Y, sender.Size.Width, sender.Size.Height, maximized);
        };
    }
}
