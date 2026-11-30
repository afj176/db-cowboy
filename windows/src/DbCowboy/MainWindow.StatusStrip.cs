using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;

namespace DbCowboy;

/// <summary>
/// The status bar under every page (live state, the latest operation, engine and TLS, read-only state, Cancel)
/// and the session log it opens. The log is kept in memory for this run of the app only.
/// </summary>
public sealed partial class MainWindow
{
    sealed record SessionEvent(DateTimeOffset At, string Message);

    string currentRoute = "Home";
    readonly List<SessionEvent> sessionEvents = [];
    readonly ListView sessionEventList = new() { SelectionMode = ListViewSelectionMode.Single };
    readonly TextBlock stripStatus = Text("Ready", 12);
    readonly TextBlock stripState = Text("Not connected", 12), stripEngine = Text("", 12), stripMode = Text("", 12), stripElapsed = Text("", 12);
    readonly Ellipse trayDot = new() { Width = 7, Height = 7, VerticalAlignment = VerticalAlignment.Center };
    readonly DispatcherTimer stripClock = new() { Interval = TimeSpan.FromSeconds(1) };
    DateTimeOffset? operationStarted;
    Action? refreshSessionEvents;
    Action? openSessionLog;
    Button? stripCancel;

    /// <summary>The system highlight colour in high contrast, the copper accent otherwise.</summary>
    static SolidColorBrush SystemAccent() => new(new Windows.UI.ViewManagement.AccessibilitySettings().HighContrast
        ? new Windows.UI.ViewManagement.UISettings().UIElementColor(Windows.UI.ViewManagement.UIElementType.Highlight)
        : Trail.Light.Accent);

    /// <summary>Adds a line to the session log and shows it in the status bar. Repeats of the latest line are skipped.</summary>
    void LogEvent(string message)
    {
        if (string.IsNullOrWhiteSpace(message) || sessionEvents.LastOrDefault()?.Message == message) return;
        sessionEvents.Add(new(DateTimeOffset.Now, message.Length > 1200 ? message[..1200] : message));
        if (sessionEvents.Count > 200) sessionEvents.RemoveAt(0);
        refreshSessionEvents?.Invoke();
        stripStatus.Text = message.Split('\n')[0];
    }

    FrameworkElement BuildStatusStrip()
    {
        // ---- The drawer: this session's log, newest first ----
        var search = BrandControl(new TextBox { PlaceholderText = "Search this session's log…", MinWidth = 240 });
        AutomationProperties.SetName(search, "Search the session log");
        BrandControl(sessionEventList);
        AutomationProperties.SetName(sessionEventList, "Session log");
        // Rows are built in code: the time, then the message on up to two lines.
        sessionEventList.ItemTemplate = (DataTemplate)Microsoft.UI.Xaml.Markup.XamlReader.Load("<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'><Grid/></DataTemplate>");
        sessionEventList.ContainerContentChanging += (_, e) =>
        {
            if (e.ItemContainer.ContentTemplateRoot is not Grid cell || e.Item is not SessionEvent entry) return;
            cell.Children.Clear(); cell.ColumnDefinitions.Clear();
            if (e.InRecycleQueue) return;
            cell.ColumnSpacing = 16; cell.Margin = new Thickness(0, 6, 0, 6);
            cell.ColumnDefinitions.Add(new() { Width = new GridLength(96) });
            cell.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            var time = Muted(entry.At.LocalDateTime.ToString("T"), 12);
            var message = Text(entry.Message, 13);
            message.FontSize = 13; message.MaxLines = 2; message.TextTrimming = TextTrimming.CharacterEllipsis;
            cell.Children.Add(time);
            Grid.SetColumn(message, 1); cell.Children.Add(message);
            ToolTipService.SetToolTip(cell, entry.Message);
            AutomationProperties.SetName(e.ItemContainer, entry.At.LocalDateTime.ToString("T") + " " + entry.Message);
        };
        var copy = ToolButton(Symbol.Copy, "Copy selected", (_, _) =>
        {
            if (sessionEventList.SelectedItem is not SessionEvent entry) return;
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText($"{entry.At.LocalDateTime:G}  {entry.Message}");
            SafeClipboard.Set(data);
        }, "Copy the selected log line");
        var drawerEmpty = Muted("Nothing has happened in this session yet.", 13);
        drawerEmpty.HorizontalAlignment = HorizontalAlignment.Center; drawerEmpty.VerticalAlignment = VerticalAlignment.Center;
        refreshSessionEvents = () =>
        {
            var shown = sessionEvents.Where(e => string.IsNullOrWhiteSpace(search.Text) || e.Message.Contains(search.Text, StringComparison.OrdinalIgnoreCase)).Reverse().ToArray();
            sessionEventList.ItemsSource = shown;
            drawerEmpty.Text = sessionEvents.Count == 0 ? "Nothing has happened in this session yet." : "No log line matches this search.";
            drawerEmpty.Visibility = shown.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
            copy.IsEnabled = sessionEventList.SelectedItem is SessionEvent;
        };
        search.TextChanged += (_, _) => refreshSessionEvents();
        sessionEventList.SelectionChanged += (_, _) => copy.IsEnabled = sessionEventList.SelectedItem is SessionEvent;

        var drawerTitle = new StackPanel { Spacing = 1 };
        drawerTitle.Children.Add(Display("This session", 16));
        drawerTitle.Children.Add(Muted("What the app has done since it started. Kept in memory only.", 12));
        var drawerBar = CommandRow([drawerTitle], [search, copy]);
        var drawerLayout = new Grid { RowSpacing = 8 };
        drawerLayout.RowDefinitions.Add(new() { Height = GridLength.Auto });
        drawerLayout.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        drawerLayout.Children.Add(drawerBar);
        Grid.SetRow(sessionEventList, 1); drawerLayout.Children.Add(sessionEventList);
        Grid.SetRow(drawerEmpty, 1); drawerLayout.Children.Add(drawerEmpty);
        var drawer = Surface(drawerLayout, 14);
        drawer.Visibility = Visibility.Collapsed; drawer.Margin = new Thickness(16, 0, 16, 10); drawer.Height = 250;
        openSessionLog = () => { drawer.Visibility = Visibility.Visible; search.Focus(FocusState.Programmatic); };
        root.SizeChanged += (_, _) => drawer.Height = Math.Clamp(root.ActualHeight * .27, 170, 290);

        // ---- The bar: dot and state, latest operation · elapsed, Cancel · engine and TLS, read-only, log ----
        TextButton(out var log, "Session log", () => drawer.Visibility = drawer.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible);
        ToolTipService.SetToolTip(log, "Show or hide what the app has done this session");
        TextButton(out stripCancel, "Cancel", () => RouteOperation(currentRoute)?.Cancel());
        stripCancel.Visibility = Visibility.Collapsed;
        ToolTipService.SetToolTip(stripCancel, "Cancel the running operation (Esc)");
        foreach (var label in new[] { stripStatus, stripState, stripEngine, stripMode, stripElapsed })
        {
            label.FontSize = 12; label.MaxLines = 1; label.TextWrapping = TextWrapping.NoWrap; label.TextTrimming = TextTrimming.CharacterEllipsis; label.VerticalAlignment = VerticalAlignment.Center;
            Themed(label, (l, dark) => { if (HighContrast) l.ClearValue(TextBlock.ForegroundProperty); else l.Foreground = new SolidColorBrush(Trail.Of(dark).Ink2); });
        }
        AutomationProperties.SetLiveSetting(stripStatus, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
        AutomationProperties.SetAccessibilityView(trayDot, Microsoft.UI.Xaml.Automation.Peers.AccessibilityView.Raw);
        var state = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        state.Children.Add(trayDot); state.Children.Add(stripState);
        var bar = new Grid { ColumnSpacing = 16, Padding = new Thickness(16, 0, 8, 0), Height = 30 };
        foreach (var width in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto, GridLength.Auto, GridLength.Auto, GridLength.Auto })
            bar.ColumnDefinitions.Add(new() { Width = width });
        bar.Children.Add(state);
        UIElement[] cells = [stripStatus, stripElapsed, stripCancel, stripEngine, stripMode, log];
        for (int i = 0; i < cells.Length; i++) { Grid.SetColumn((FrameworkElement)cells[i], i + 1); bar.Children.Add(cells[i]); }
        var chrome = Themed(new Border { Child = bar, BorderThickness = new Thickness(0, 1, 0, 0) }, (b, dark) =>
        {
            if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderBrush = SystemText(); return; }
            b.Background = new SolidColorBrush(Trail.Of(dark).Sunk); b.BorderBrush = BrandUi.LineBrush(dark);
        });

        stripClock.Tick += (_, _) =>
        {
            bool active = RouteOperation(currentRoute) is not null;
            stripCancel.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
            UpdateTrayDot(active);
            if (active)
            {
                operationStarted ??= DateTimeOffset.Now;
                stripElapsed.Text = "Running · " + (DateTimeOffset.Now - operationStarted.Value).ToString(@"mm\:ss");
            }
            else
            {
                if (operationStarted != null) stripElapsed.Text = "";
                operationStarted = null;
            }
        };
        root.Loaded += (_, _) => stripClock.Start();
        Closed += (_, _) => stripClock.Stop();
        // Every status message the pages write becomes a log line.
        status.RegisterPropertyChangedCallback(TextBlock.TextProperty, (_, _) => LogEvent(status.Text));
        refreshSessionEvents();
        var stack = new StackPanel();
        stack.Children.Add(drawer); stack.Children.Add(chrome);
        return stack;
    }

    /// <summary>A small text button for the status bar.</summary>
    static void TextButton(out Button button, string text, Action click)
    {
        button = new Button { Content = text, FontSize = 12, Padding = new Thickness(8, 2, 8, 3), MinHeight = 22, BorderThickness = new Thickness(0), VerticalAlignment = VerticalAlignment.Center };
        var target = button;
        target.Click += (_, _) => click();
        Themed(target, (b, dark) =>
        {
            if (HighContrast) { b.Resources.Remove("ButtonBackground"); b.ClearValue(Control.BackgroundProperty); return; }
            var t = Trail.Of(dark);
            BrandUi.SetBrush(b.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
            BrandUi.SetBrush(b.Resources, "ButtonBackgroundPointerOver", t.Hover);
            b.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
            b.Foreground = new SolidColorBrush(t.Ink2);
        });
    }

    /// <summary>Copper while something runs, teal while connected and idle, grey when there is no session.</summary>
    void UpdateTrayDot(bool active)
    {
        bool dark = root.ActualTheme == ElementTheme.Dark;
        bool connected = EngineOf(currentRoute) is { } engine ? EngineConnected(engine) : db != null;
        if (HighContrast) { trayDot.Fill = SystemAccent(); return; }
        var t = Trail.Of(dark);
        trayDot.Fill = new SolidColorBrush(active ? t.Accent : connected ? t.Ok : t.Strong);
    }

    /// <summary>The status bar's fixed facts for the current route.</summary>
    void RenderStatusBar()
    {
        bool active = RouteOperation(currentRoute) is not null;
        if (EngineOf(currentRoute) is { } engine)
        {
            bool live = EngineConnected(engine);
            stripState.Text = live ? "Connected" : "Not connected";
            stripEngine.Text = live ? EngineProduct(engine) + " · " + (EngineIdentity(engine) ?? "") : EngineName(engine);
            stripMode.Text = "Read-only";
        }
        else if (currentRoute is "Home" or "Connections")
        {
            int live = (db is null ? 0 : 1) + EngineConnections.Engines.Count(EngineConnected);
            stripState.Text = live == 0 ? "Not connected" : live == 1 ? "1 connection open" : $"{live} connections open";
            stripEngine.Text = "";
            stripMode.Text = "";
        }
        else
        {
            stripState.Text = connectingProfile != null ? "Connecting…" : db != null ? "Connected" : "Not connected";
            stripEngine.Text = db is { } live
                ? $"PostgreSQL{(pgVersion.Length > 0 ? " " + pgVersion : "")} · TLS {(live.Profile.Ssl == "Disable" ? "off" : live.Profile.Ssl)}" + (live.Profile.Ssh ? " · over SSH" : "")
                : "PostgreSQL";
            stripMode.Text = db is null ? "" : PostgresEditing ? "Editing on" : "Read-only";
        }
        stripEngine.Visibility = stripEngine.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        stripMode.Visibility = stripMode.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        UpdateTrayDot(active);
    }

    /// <summary>Keeps the window-level accent and text brushes on the brand colours; high contrast clears them.</summary>
    void ApplyAccentTheme()
    {
        string[] keys = ["AccentFillColorDefaultBrush", "AccentFillColorSecondaryBrush", "AccentFillColorTertiaryBrush", "ToggleButtonBackgroundChecked", "ToggleButtonBackgroundCheckedPointerOver", "ToggleButtonBackgroundCheckedPressed", "TextFillColorPrimaryBrush"];
        if (HighContrast) { foreach (var key in keys) root.Resources.Remove(key); return; }
        bool dark = root.ActualTheme == ElementTheme.Dark;
        var t = Trail.Of(dark);
        foreach (var key in keys)
        {
            var color = key == "TextFillColorPrimaryBrush" ? t.Ink : t.Accent;
            // Mounted controls hold the brush, so its colour is changed in place.
            if (root.Resources.TryGetValue(key, out var prior) && prior is SolidColorBrush brush) brush.Color = color;
            else BrandUi.SetBrush(root.Resources, key, color);
        }
    }
}
