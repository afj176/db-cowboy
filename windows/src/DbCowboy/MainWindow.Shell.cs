using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.UI;

namespace DbCowboy;

/// <summary>
/// The one workspace every engine shares: the connection rail, the sidebar (connection header and object list),
/// the tab strip with the command search, the page with its object header, the collapsible inspector and the
/// status bar.
/// </summary>
public sealed partial class MainWindow
{
    readonly StackPanel railBadges = new() { Spacing = 12, HorizontalAlignment = HorizontalAlignment.Center };
    readonly ContentControl sidebarHost = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Stretch, IsTabStop = false };
    readonly StackPanel tabsPanel = new() { Orientation = Orientation.Horizontal, Spacing = 2, VerticalAlignment = VerticalAlignment.Bottom };
    readonly Grid pageHost = new();
    readonly ContentControl inspectorHost = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Stretch, IsTabStop = false };
    Border sidebarPane = null!, inspectorPane = null!, tabStrip = null!, railPane = null!;
    Button newTabButton = null!;
    Grid shellMain = null!;
    ThemeSwitch appearanceSwitch = null!;
    bool inspectorOpen = true;
    string pgVersion = "";

    /// <summary>Each engine page's object explorer, shown in the sidebar under the connection header.</summary>
    readonly Dictionary<string, FrameworkElement> engineExplorers = [];
    readonly Dictionary<string, Grid> engineSidebars = [];
    readonly Dictionary<string, SidebarHeaderView> engineHeaders = [];
    /// <summary>Each engine page's connection strip (saved picker, URI, Connect); shown while disconnected or on request.</summary>
    readonly Dictionary<string, FrameworkElement> engineConnectionStrips = [];
    readonly HashSet<string> engineStripRequested = [];
    /// <summary>Inspector content per route.</summary>
    readonly Dictionary<string, FrameworkElement> inspectors = [];
    readonly Dictionary<string, StackPanel> inspectorWrappers = [];
    /// <summary>Open objects per engine route, and how to read and open the current one.</summary>
    readonly Dictionary<string, List<string>> engineTabs = [];
    readonly Dictionary<string, (Func<string?> Current, Func<string, Task> Open)> engineObjects = [];
    readonly Dictionary<string, Action> engineDisconnect = [];
    /// <summary>The PostgreSQL tabs in the order they were opened: t:table, q:query, p:page.</summary>
    readonly List<string> pgTabOrder = [];
    readonly List<Relation> openTables = [];
    readonly List<string> openPages = [];
    readonly List<Action> readOnlyPills = [];
    Flyout? editingFlyout;

    static bool IsEngineRoute(string route) => route is MongoRoute or RedisRoute or SqliteRoute or MySqlRoute or ArangoRoute or CqlRoute;
    static string? EngineOf(string route) => route switch
    {
        MongoRoute => "mongodb", RedisRoute => "redis", SqliteRoute => "sqlite", MySqlRoute => "mysql", ArangoRoute => "arango", CqlRoute => "cql", _ => null
    };
    static bool IsPostgresRoute(string route) => !IsEngineRoute(route) && route is not ("Home" or "Connections");
    static string EngineName(string engine) => engine switch
    {
        "postgres" => "PostgreSQL", "mongodb" => "MongoDB", "redis" => "Redis", "sqlite" => "SQLite", "mysql" => "MySQL · MariaDB",
        "arango" => "ArangoDB", "cql" => "Cassandra · ScyllaDB", _ => engine
    };

    bool EngineConnected(string engine) => engine switch
    {
        "mongodb" => mongoSession is not null, "redis" => redisSession is not null, "sqlite" => sqliteSession is not null,
        "mysql" => mySqlSession is not null, "arango" => arangoSession is not null, "cql" => cqlSession is not null, _ => db is not null
    };

    string? EngineIdentity(string engine) => engine switch
    {
        "mongodb" => mongoSession?.DatabaseName, "redis" => redisSession?.Target.Identity,
        "sqlite" => sqliteSession is { } sqlite ? System.IO.Path.GetFileName(sqlite.FilePath) : null,
        "mysql" => mySqlSession?.Identity, "arango" => arangoSession?.Identity, "cql" => cqlSession?.Identity, _ => null
    };

    string EngineProduct(string engine) => engine switch
    {
        "mysql" => mySqlSession is not null ? mySqlEngine : "MySQL · MariaDB",
        "cql" => cqlSession?.Engine ?? "Cassandra · ScyllaDB",
        _ => EngineName(engine)
    };

    CancellationTokenSource? RouteOperation(string route) => route switch
    {
        MongoRoute => mongoOperation, RedisRoute => redisOperation, SqliteRoute => sqliteOperation,
        MySqlRoute => mySqlOperation, ArangoRoute => arangoOperation, CqlRoute => cqlOperation, _ => operation
    };

    /// <summary>Whether the connection behind the current route is marked as production.</summary>
    bool CurrentProduction() => EngineOf(currentRoute) is { } engine
        ? activeEngineConnections.TryGetValue(engine, out var saved) && saved.Production
        : IsPostgresRoute(currentRoute) && db?.Profile.Production == true;

    // ── Layout ──────────────────────────────────────────────────────────────────────────────────────

    /// <summary>Rail | sidebar | main (tab strip, page and inspector, notices, status bar).</summary>
    FrameworkElement BuildShell(FrameworkElement statusStrip)
    {
        var body = new Grid();
        body.ColumnDefinitions.Add(new() { Width = new GridLength(64) });
        body.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        body.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        body.Children.Add(BuildRail());

        sidebarPane = Themed(new Border { Width = 256, Child = sidebarHost, BorderThickness = new Thickness(0, 0, 1, 0) }, (pane, dark) =>
        {
            if (HighContrast) { pane.ClearValue(Border.BackgroundProperty); pane.BorderBrush = SystemText(); return; }
            pane.Background = new SolidColorBrush(Trail.Of(dark).Sunk); pane.BorderBrush = BrandUi.LineBrush(dark);
        });
        Grid.SetColumn(sidebarPane, 1); body.Children.Add(sidebarPane);

        shellMain = Themed(new Grid(), (grid, dark) => { if (HighContrast) grid.ClearValue(Panel.BackgroundProperty); else grid.Background = BrandUi.PaperBrush(dark); });
        foreach (var height in new[] { new GridLength(52), GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto, GridLength.Auto })
            shellMain.RowDefinitions.Add(new() { Height = height });
        shellMain.Children.Add(BuildTabStrip());
        progress.VerticalAlignment = VerticalAlignment.Top;
        Grid.SetRow(progress, 1); shellMain.Children.Add(progress);

        var content = new Grid();
        content.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        content.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        // Cards cast their hover shadow onto this empty layer behind the pages (a ThemeShadow receiver may not contain its caster).
        var shadowLayer = new Grid(); content.Children.Add(shadowLayer); Fluent.AddShadowReceiver(shadowLayer);
        content.Children.Add(pageHost);
        inspectorPane = Themed(new Border { Width = 300, BorderThickness = new Thickness(1, 0, 0, 0), Child = new ScrollViewer { Content = inspectorHost, Padding = new Thickness(20, 20, 20, 20), VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled } },
            (pane, dark) =>
            {
                if (HighContrast) { pane.ClearValue(Border.BackgroundProperty); pane.BorderBrush = SystemText(); return; }
                pane.Background = new SolidColorBrush(Trail.Of(dark).Inspector); pane.BorderBrush = BrandUi.LineBrush(dark);
            });
        AutomationProperties.SetName(inspectorPane, "Inspector");
        Grid.SetColumn(inspectorPane, 1); content.Children.Add(inspectorPane);
        Grid.SetRow(content, 2); shellMain.Children.Add(content);
        Grid.SetRow(storageNotice, 3); shellMain.Children.Add(storageNotice);
        Grid.SetRow(feedback, 4); shellMain.Children.Add(feedback);
        Grid.SetRow(statusStrip, 5); shellMain.Children.Add(statusStrip);
        Grid.SetColumn(shellMain, 2); body.Children.Add(shellMain);
        return body;
    }

    /// <summary>Repaints everything that follows the current route and the live sessions.</summary>
    void RefreshShell()
    {
        if (shellMain is null) return;
        RenderRail(); RenderSidebar(); RenderTabs(); RenderInspector(); RenderStatusBar();
        foreach (var update in readOnlyPills) update();
    }

    // ── Rail ────────────────────────────────────────────────────────────────────────────────────────

    FrameworkElement BuildRail()
    {
        var logoArt = new Border { Width = 38, Height = 38, CornerRadius = new CornerRadius(10), Background = new ImageBrush { ImageSource = Asset("Rowdy/rowdy-review.png", 38), Stretch = Stretch.UniformToFill } };
        var logo = RailButton(logoArt, "Home");
        logo.Click += (_, _) => Navigate("Home");
        logo.Margin = new Thickness(0, 0, 0, 10);

        appearanceSwitch = new ThemeSwitch(appearance);
        appearanceSwitch.Changed += chosen =>
        {
            var previous = (appearance, workspace.Preferences);
            ApplyAppearance(chosen);
            workspace.Preferences = workspace.Preferences with { Theme = chosen.ToString() };
            if (Store.IsUnreadable(WorkspaceState.File)) { status.Text = "Theme applied for this session · workspace.json could not be read at startup, so it is not saved"; return; }
            // Saved at once so a failed write can be undone here instead of surfacing later in autosave.
            if (SaveWorkspace()) return;
            workspace.Preferences = previous.Preferences;
            ApplyAppearance(previous.appearance);
            appearanceSwitch.Display(previous.appearance);
            status.Text += " · theme not changed";
        };

        var layout = new Grid { Padding = new Thickness(0, 14, 0, 14) };
        foreach (var height in new[] { GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto })
            layout.RowDefinitions.Add(new() { Height = height });
        logo.HorizontalAlignment = HorizontalAlignment.Center;
        layout.Children.Add(logo);
        var badges = new ScrollViewer { Content = railBadges, VerticalScrollBarVisibility = ScrollBarVisibility.Hidden, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, Padding = new Thickness(0, 4, 0, 4) };
        Grid.SetRow(badges, 1); layout.Children.Add(badges);
        appearanceSwitch.HorizontalAlignment = HorizontalAlignment.Center;
        Grid.SetRow(appearanceSwitch, 3); layout.Children.Add(appearanceSwitch);
        AutomationProperties.SetName(railBadges, "Connections");
        railPane = Themed(new Border { Child = layout }, (rail, dark) =>
        {
            if (HighContrast) { rail.ClearValue(Border.BackgroundProperty); rail.BorderThickness = new Thickness(0, 0, 1, 0); rail.BorderBrush = SystemText(); return; }
            rail.BorderThickness = new Thickness(0);
            rail.Background = new SolidColorBrush(Trail.Of(dark).Rail);
        });
        return railPane;
    }

    /// <summary>A borderless rail button whose content is drawn by the caller.</summary>
    static Button RailButton(UIElement content, string name)
    {
        var button = new Button { Content = content, Padding = new Thickness(0), BorderThickness = new Thickness(0), CornerRadius = new CornerRadius(13), HorizontalAlignment = HorizontalAlignment.Center };
        foreach (var key in new[] { "ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed" })
            BrandUi.SetBrush(button.Resources, key, key.EndsWith("Over") ? Color.FromArgb(30, 255, 255, 255) : Microsoft.UI.Colors.Transparent);
        foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" }) BrandUi.SetBrush(button.Resources, key, Microsoft.UI.Colors.White);
        button.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
        AutomationProperties.SetName(button, name);
        ToolTipService.SetToolTip(button, name);
        return button;
    }

    sealed record RailEntry(string Name, string Engine, string Endpoint, bool Active, bool Production, bool Favorite, DateTimeOffset? Last, Func<Task> Open);

    /// <summary>Every saved connection (PostgreSQL and the other engines) plus live sessions that were never saved.</summary>
    List<RailEntry> ConnectionEntries()
    {
        var engine = EngineOf(currentRoute);
        var list = new List<RailEntry>();
        foreach (var p in profiles)
            list.Add(new(p.Name, "postgres", $"{p.Host}:{p.Port} / {p.Database}", engine is null && currentRoute is not ("Home" or "Connections") && db?.Profile.Id == p.Id,
                p.Production, p.Favorite, p.LastConnected, () => OpenProfile(p)));
        foreach (var c in engineConnections)
            list.Add(new(c.Name, c.Engine, c.Address, engine == c.Engine && activeEngineConnections.TryGetValue(c.Engine, out var active) && active.Id == c.Id,
                c.Production, c.Favorite, c.LastConnected, () => OpenSavedEngine(c)));
        foreach (var name in EngineConnections.Engines)
            if (EngineConnected(name) && !activeEngineConnections.ContainsKey(name))
                list.Add(new(EngineIdentity(name) ?? EngineName(name), name, EngineIdentity(name) ?? "", engine == name, false, true, DateTimeOffset.Now,
                    () => { Navigate(EngineRoute(name)); return Task.CompletedTask; }));
        return list.OrderByDescending(e => e.Favorite).ThenByDescending(e => e.Last ?? DateTimeOffset.MinValue)
            .ThenBy(e => e.Name, StringComparer.OrdinalIgnoreCase).ToList();
    }

    async Task OpenProfile(Profile profile)
    {
        if (db?.Profile.Id == profile.Id && SavedSettingsAreActive(profile)) { Navigate(lastWorkspacePage); return; }
        await ConnectProfile(profile);
    }

    async Task OpenSavedEngine(EngineConnection saved)
    {
        Navigate(EngineRoute(saved.Engine));
        if (activeEngineConnections.TryGetValue(saved.Engine, out var active) && active.Id == saved.Id) return;
        if (openEngineConnection.TryGetValue(saved.Engine, out var open)) await open(saved);
    }

    void RenderRail()
    {
        railBadges.Children.Clear();
        foreach (var entry in ConnectionEntries().Take(10)) railBadges.Children.Add(RailBadge(entry));
        railBadges.Children.Add(NewConnectionBadge());
    }

    FrameworkElement RailBadge(RailEntry entry)
    {
        var glyph = new TextBlock { Text = Trail.Glyph(entry.Name), FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.Bold, Foreground = new SolidColorBrush(Microsoft.UI.Colors.White), HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var face = new Border { Width = 40, Height = 40, CornerRadius = new CornerRadius(11), Background = new SolidColorBrush(Trail.Engine(entry.Engine)), Child = glyph };
        // The active connection wears a 2px ring with a 2px gap.
        var ring = new Border { Padding = new Thickness(2), BorderThickness = new Thickness(2), CornerRadius = new CornerRadius(15), Child = face, BorderBrush = new SolidColorBrush(entry.Active ? Trail.Light.Ring : Microsoft.UI.Colors.Transparent) };
        if (HighContrast) { face.ClearValue(Border.BackgroundProperty); face.BorderThickness = new Thickness(1); face.BorderBrush = SystemText(); glyph.ClearValue(TextBlock.ForegroundProperty); if (entry.Active) ring.BorderBrush = SystemAccent(); }
        var button = RailButton(ring, $"{entry.Name} · {EngineName(entry.Engine)}" + (entry.Active ? ", active" : ""));
        ToolTipService.SetToolTip(button, $"{entry.Name} · {EngineName(entry.Engine)}" + (entry.Production ? " · production" : ""));
        button.CornerRadius = new CornerRadius(15);
        button.Click += async (_, _) => await entry.Open();
        return button;
    }

    FrameworkElement NewConnectionBadge()
    {
        var dash = new Rectangle { Width = 37, Height = 37, RadiusX = 10, RadiusY = 10, StrokeThickness = 1.5, StrokeDashArray = [3, 2.5], Stroke = new SolidColorBrush(Color.FromArgb(115, 255, 255, 255)) };
        var plus = new FontIcon { Glyph = "", FontSize = 14, Foreground = new SolidColorBrush(Microsoft.UI.Colors.White) };
        if (HighContrast) { dash.Stroke = SystemText(); plus.ClearValue(IconElement.ForegroundProperty); }
        var face = new Grid { Width = 44, Height = 44 };
        face.Children.Add(dash); face.Children.Add(plus);
        var button = RailButton(face, "New connection");
        button.Click += NewConnectionClick;
        return button;
    }

    // ── Sidebar ─────────────────────────────────────────────────────────────────────────────────────

    /// <summary>The connection header at the top of the sidebar: name, live dot, engine and endpoint, production badge, and a menu.</summary>
    sealed class SidebarHeaderView
    {
        public readonly TextBlock Name = new() { FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.ExtraBold, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
        public readonly Ellipse Dot = new() { Width = 8, Height = 8, VerticalAlignment = VerticalAlignment.Center };
        public readonly TextBlock Detail = new() { FontSize = 12.5, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
        public readonly Border Production = ProductionBadge();
        public readonly StackPanel Extra = new() { Spacing = 8 };
        public Border Root = null!;
        public bool Connected;
    }

    SidebarHeaderView SidebarHeader(MenuFlyout menu)
    {
        var view = new SidebarHeaderView();
        var more = new Button { Content = new FontIcon { Glyph = "", FontSize = 14 }, Width = 30, Height = 30, Padding = new Thickness(0), BorderThickness = new Thickness(0), Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent), Flyout = menu, VerticalAlignment = VerticalAlignment.Top };
        BrandUi.SetBrush(more.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
        AutomationProperties.SetName(more, "Connection commands"); ToolTipService.SetToolTip(more, "Connection commands");
        var nameRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        nameRow.Children.Add(view.Name); nameRow.Children.Add(view.Dot);
        view.Name.MaxWidth = 170;
        var text = new StackPanel { Spacing = 2 };
        text.Children.Add(nameRow); text.Children.Add(view.Detail);
        view.Production.Margin = new Thickness(0, 6, 0, 0);
        text.Children.Add(view.Production);
        var top = new Grid();
        top.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        top.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        top.Children.Add(text); Grid.SetColumn(more, 1); top.Children.Add(more);
        var stack = new StackPanel { Spacing = 10 };
        stack.Children.Add(top); stack.Children.Add(view.Extra);
        view.Root = Themed(new Border { Child = stack, Padding = new Thickness(16, 16, 12, 12), BorderThickness = new Thickness(0, 0, 0, 1) }, (b, dark) =>
        {
            if (HighContrast) { b.BorderBrush = SystemText(); view.Detail.ClearValue(TextBlock.ForegroundProperty); view.Dot.Fill = SystemText(); return; }
            var t = Trail.Of(dark);
            b.BorderBrush = BrandUi.LineBrush(dark);
            view.Detail.Foreground = new SolidColorBrush(t.Ink3);
            view.Name.Foreground = new SolidColorBrush(t.Ink);
            view.Dot.Fill = new SolidColorBrush(view.Connected ? t.Ok : t.Strong);
        });
        return view;
    }

    void UpdateHeader(SidebarHeaderView view, string name, bool connected, string detail, bool production)
    {
        view.Name.Text = name; view.Detail.Text = detail; view.Connected = connected;
        ToolTipService.SetToolTip(view.Detail, detail);
        AutomationProperties.SetName(view.Dot, connected ? "Connected" : "Not connected");
        view.Production.Visibility = production ? Visibility.Visible : Visibility.Collapsed;
        bool dark = view.Root.ActualTheme == ElementTheme.Dark;
        view.Dot.Fill = HighContrast ? SystemText() : new SolidColorBrush(connected ? Trail.Of(dark).Ok : Trail.Of(dark).Strong);
    }

    /// <summary>A caps group header in the sidebar list.</summary>
    static TextBlock SidebarGroup(string text, bool first = false)
    {
        var label = Eyebrow(text);
        label.Margin = new Thickness(10, first ? 8 : 14, 10, 6);
        return label;
    }

    /// <summary>One sidebar row: icon, name and a right-aligned count; the selected row is a white chip.</summary>
    Button SidebarItem(string text, string? count, bool selected, string glyph, Action open, string? name = null, bool mono = false)
    {
        var icon = new FontIcon { Glyph = glyph, FontSize = 13 };
        var label = new TextBlock { Text = text, FontSize = 13.5, FontWeight = selected ? Microsoft.UI.Text.FontWeights.Bold : Microsoft.UI.Text.FontWeights.Medium, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap, VerticalAlignment = VerticalAlignment.Center };
        if (mono) { label.FontFamily = Trail.Mono; label.FontSize = 12.5; }
        var tally = new TextBlock { Text = count ?? "", FontSize = 11.5, VerticalAlignment = VerticalAlignment.Center };
        var row = new Grid { ColumnSpacing = 8 };
        row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        row.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        row.Children.Add(icon); Grid.SetColumn(label, 1); row.Children.Add(label); Grid.SetColumn(tally, 2); row.Children.Add(tally);
        var button = new Button { Content = row, HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Height = 30, Padding = new Thickness(10, 0, 10, 0), CornerRadius = new CornerRadius(7), BorderThickness = new Thickness(0) };
        ToolTipService.SetToolTip(button, text);
        AutomationProperties.SetName(button, name ?? text);
        button.Click += (_, _) => open();
        Themed(button, (b, dark) =>
        {
            if (HighContrast) { foreach (var key in new[] { "ButtonBackground", "ButtonBackgroundPointerOver" }) b.Resources.Remove(key); b.ClearValue(Control.BackgroundProperty); if (selected) { b.BorderThickness = new Thickness(1); b.BorderBrush = SystemAccent(); } return; }
            var t = Trail.Of(dark);
            var back = new SolidColorBrush(selected ? t.Surface : Microsoft.UI.Colors.Transparent);
            b.Resources["ButtonBackground"] = back;
            BrandUi.SetBrush(b.Resources, "ButtonBackgroundPointerOver", selected ? t.Surface : t.Hover);
            BrandUi.SetBrush(b.Resources, "ButtonBackgroundPressed", t.Hover);
            foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" }) BrandUi.SetBrush(b.Resources, key, t.Ink);
            b.Background = back;
            b.Foreground = new SolidColorBrush(t.Ink);
            icon.Foreground = new SolidColorBrush(selected ? t.Accent : t.Ink3);
            tally.Foreground = new SolidColorBrush(t.Ink3);
            if (selected) { b.BorderThickness = new Thickness(0, 0, 0, 1); b.BorderBrush = new SolidColorBrush(Color.FromArgb(dark ? (byte)60 : (byte)24, 0, 0, 0)); }
        });
        return button;
    }

    /// <summary>A sidebar Find field.</summary>
    static FrameworkElement SidebarFind(string label, Control field)
    {
        var caption = Eyebrow(label);
        caption.Margin = new Thickness(4, 0, 4, 6);
        field.MinHeight = 34;
        AutomationProperties.SetName(field, AutomationProperties.GetName(field) is { Length: > 0 } existing ? existing : label);
        var stack = new StackPanel { Padding = new Thickness(12, 12, 12, 6) };
        stack.Children.Add(caption); stack.Children.Add(field);
        return stack;
    }

    void RenderSidebar()
    {
        bool show = currentRoute is not ("Home" or "Connections");
        sidebarPane.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        if (!show) return;
        if (EngineOf(currentRoute) is { } engine)
        {
            sidebarHost.Content = EngineSidebar(currentRoute);
            var header = engineHeaders[currentRoute];
            bool live = EngineConnected(engine);
            activeEngineConnections.TryGetValue(engine, out var saved);
            string name = saved?.Name ?? (live ? EngineIdentity(engine) ?? EngineProduct(engine) : EngineName(engine));
            UpdateHeader(header, name, live, live ? $"{EngineProduct(engine)} · {EngineIdentity(engine)}" : $"{EngineName(engine)} · not connected", saved?.Production == true);
            RefreshEngineStrip(currentRoute);
            return;
        }
        sidebarHost.Content = postgresSidebar;
        RenderPostgresSidebar();
    }

    Grid EngineSidebar(string route)
    {
        if (engineSidebars.TryGetValue(route, out var existing)) return existing;
        var menu = new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight };
        var settings = new ToggleMenuFlyoutItem { Text = "Connection settings" };
        settings.Click += (_, _) => { if (!engineStripRequested.Add(route)) engineStripRequested.Remove(route); RefreshEngineStrip(route); };
        var disconnect = new MenuFlyoutItem { Text = "Disconnect" };
        disconnect.Click += (_, _) => { if (engineDisconnect.TryGetValue(route, out var close)) close(); };
        var add = new MenuFlyoutItem { Text = "New connection…" };
        add.Click += async (_, _) => await ShowConnectionDialog(EngineOf(route));
        menu.Items.Add(settings); menu.Items.Add(disconnect); menu.Items.Add(new MenuFlyoutSeparator()); menu.Items.Add(add);
        menu.Opening += (_, _) => { settings.IsChecked = engineStripRequested.Contains(route); disconnect.IsEnabled = EngineConnected(EngineOf(route)!); };
        var header = SidebarHeader(menu);
        engineHeaders[route] = header;
        var grid = new Grid();
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        grid.Children.Add(header.Root);
        if (engineExplorers.TryGetValue(route, out var explorer)) { Grid.SetRow(explorer, 1); grid.Children.Add(explorer); }
        engineSidebars[route] = grid;
        return grid;
    }

    /// <summary>The engine page's connection strip shows while there is no session, or when asked for from the sidebar menu.</summary>
    void RefreshEngineStrip(string route)
    {
        if (!engineConnectionStrips.TryGetValue(route, out var strip) || EngineOf(route) is not { } engine) return;
        strip.Visibility = !EngineConnected(engine) || engineStripRequested.Contains(route) ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>The standard explorer layout for an engine: optional Find field and toolbar, then the object list.</summary>
    static Grid EngineExplorer(FrameworkElement? find, FrameworkElement? tools, params FrameworkElement[] lists)
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        if (find is not null) grid.Children.Add(find);
        if (tools is not null) { tools.Margin = new Thickness(12, 4, 12, 4); Grid.SetRow(tools, 1); grid.Children.Add(tools); }
        var stack = new StackPanel { Spacing = 2, Padding = new Thickness(8, 4, 8, 12) };
        foreach (var list in lists) stack.Children.Add(list);
        var scroll = new ScrollViewer { Content = stack, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        Grid.SetRow(scroll, 2); grid.Children.Add(scroll);
        return grid;
    }

    /// <summary>Gives a sidebar list the chip look: transparent rows, hover tint, the selected row raised in white.</summary>
    static T SidebarList<T>(T list) where T : Control
    {
        void Colors()
        {
            string[] keys = ["ListViewItemBackgroundSelected", "ListViewItemBackgroundSelectedPointerOver", "ListViewItemBackgroundSelectedPressed", "ListViewItemBackgroundPointerOver", "ListViewItemSelectionIndicatorBrush",
                "TreeViewItemBackgroundSelected", "TreeViewItemBackgroundSelectedPointerOver", "TreeViewItemBackgroundPointerOver", "TreeViewItemBackgroundPressed", "TreeViewItemBackgroundSelectedPressed"];
            if (HighContrast) { foreach (var key in keys) list.Resources.Remove(key); return; }
            var t = Trail.Of(list.ActualTheme == ElementTheme.Dark);
            foreach (var key in keys)
                BrandUi.SetBrush(list.Resources, key, key.Contains("Indicator") ? t.Accent : key.Contains("Selected") ? t.Surface : t.Hover);
        }
        list.Loaded += (_, _) => Colors(); Colors();
        list.ActualThemeChanged += (_, _) =>
        {
            Colors();
            var t = Trail.Of(list.ActualTheme == ElementTheme.Dark);
            if (list is ListViewBase view) BrandUi.PaintListItems(view, t.Surface, t.Hover);
        };
        list.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
        list.BorderThickness = new Thickness(0);
        list.FontSize = 13.5;
        if (list is ListView view)
        {
            view.ClearValue(FrameworkElement.HeightProperty);
            view.ItemContainerStyle = new Style(typeof(ListViewItem))
            {
                Setters = { new Setter(Control.MinHeightProperty, 30d), new Setter(Control.PaddingProperty, new Thickness(10, 0, 10, 0)), new Setter(FrameworkElement.MarginProperty, new Thickness(0, 1, 0, 1)), new Setter(Control.CornerRadiusProperty, new CornerRadius(7)) }
            };
        }
        else list.ClearValue(FrameworkElement.HeightProperty);
        return list;
    }

    // ── PostgreSQL sidebar ──────────────────────────────────────────────────────────────────────────

    Grid postgresSidebar = null!;
    SidebarHeaderView postgresHeader = null!;
    readonly StackPanel postgresObjects = new() { Spacing = 1, Padding = new Thickness(8, 4, 8, 12) };
    const int SidebarRelationLimit = 400;

    void BuildPostgresSidebar()
    {
        var menu = new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight };
        MenuFlyoutItem Item(string text, RoutedEventHandler click) { var item = new MenuFlyoutItem { Text = text }; item.Click += click; menu.Items.Add(item); return item; }
        var newQuery = Item("New SQL tab", (_, _) => { AddQuery(); Navigate("Query"); });
        var refresh = Item("Refresh schema", RefreshClick);
        var edit = Item("Edit connection…", async (_, _) => await EditConnection(db?.Profile is { } live ? profiles.FirstOrDefault(p => p.Id == live.Id) ?? live : connections.SelectedItem as Profile));
        menu.Items.Add(new MenuFlyoutSeparator());
        Item("Connection library", ConnectionsClick);
        Item("New connection…", NewConnectionClick);
        menu.Items.Add(new MenuFlyoutSeparator());
        var disconnect = Item("Disconnect", DisconnectClick);
        menu.Opening += (_, _) =>
        {
            bool idle = operation is null && !dialogOpen;
            refresh.IsEnabled = idle && db is not null; disconnect.IsEnabled = idle && db is not null;
            edit.IsEnabled = idle && (db is not null || connections.SelectedItem is Profile);
            newQuery.IsEnabled = queries.Count < MaxQueryTabs;
        };
        postgresHeader = SidebarHeader(menu);
        // While nothing is connected the header offers the saved connections and Connect.
        connections.HorizontalAlignment = HorizontalAlignment.Stretch;
        connect.HorizontalAlignment = HorizontalAlignment.Stretch;
        postgresHeader.Extra.Children.Add(connections);
        postgresHeader.Extra.Children.Add(connect);

        AutomationProperties.SetName(filter, "Find tables, views and pages");
        filter.PlaceholderText = "Tables, views, functions…";
        var grid = new Grid();
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        grid.Children.Add(postgresHeader.Root);
        var find = SidebarFind("Find", filter);
        Grid.SetRow(find, 1); grid.Children.Add(find);
        var scroll = new ScrollViewer { Content = postgresObjects, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        AutomationProperties.SetName(postgresObjects, "Database objects");
        Grid.SetRow(scroll, 2); grid.Children.Add(scroll);
        postgresSidebar = grid;
    }

    /// <summary>The PostgreSQL object list: saved queries on the SQL page, then tables and views per schema, then extensions.</summary>
    void RenderPostgresSidebar()
    {
        if (postgresSidebar is null || !ReferenceEquals(sidebarHost.Content, postgresSidebar)) return;
        var selected = connections.SelectedItem as Profile;
        string name = db?.Profile.Name ?? selected?.Name ?? "PostgreSQL";
        string detail = db is { } live
            ? $"PostgreSQL{(pgVersion.Length > 0 ? " " + pgVersion : "")} · {live.Profile.Host} / {live.Profile.Database}"
            : connectingProfile != null ? "Connecting…" : selected is null ? "No saved connection" : "Not connected";
        UpdateHeader(postgresHeader, name, db is not null, detail, db?.Profile.Production == true);
        postgresHeader.Extra.Visibility = db is null ? Visibility.Visible : Visibility.Collapsed;

        postgresObjects.Children.Clear();
        string find = filter.Text.Trim();
        bool Matches(string text) => find.Length == 0 || text.Contains(find, StringComparison.OrdinalIgnoreCase);

        var pages = new List<(string Label, string Route, string Glyph)> { ("Overview", "Overview", ""), ("SQL editor", "Query", ""), ("Activity and history", "Activity", "") };
        var workspaceItems = pages.Where(p => Matches(p.Label)).ToList();
        if (workspaceItems.Count > 0)
        {
            postgresObjects.Children.Add(SidebarGroup("Workspace", first: true));
            foreach (var (label, route, glyph) in workspaceItems)
                postgresObjects.Children.Add(SidebarItem(label, route == "Query" ? queries.Count.ToString() : null, currentRoute == route, glyph, () => Navigate(route)));
        }

        if (currentRoute == "Query")
        {
            var favorites = queries.Where(q => q.Favorite && Matches(q.Name)).ToList();
            postgresObjects.Children.Add(SidebarGroup("Saved queries"));
            foreach (var query in favorites)
                postgresObjects.Children.Add(SidebarItem(query.Name, null, ReferenceEquals(ActiveQuery, query), "", () => { queryTabs.SelectedItem = query.Item; Navigate("Query"); }));
            postgresObjects.Children.Add(SidebarItem("Query library…", null, false, "", () => SnippetsClick(this, new())));
            postgresObjects.Children.Add(SidebarItem("History", history.Count(e => e.MatchesScope(db?.Profile.Id)).ToString(), false, "", () =>
            {
                Navigate("Activity"); DispatcherQueue.TryEnqueue(() => historySearch.Focus(FocusState.Programmatic));
            }));
        }

        if (db is not null)
        {
            int shown = 0, total = 0;
            foreach (var schema in relations.GroupBy(r => r.Schema))
            {
                foreach (var (label, kinds, glyph) in new[] { ("Tables", new[] { "r", "p", "f" }, ""), ("Views", new[] { "v", "m" }, "") })
                {
                    var items = schema.Where(r => kinds.Contains(r.Kind) && Matches(r.Schema + "." + r.Name)).ToList();
                    if (items.Count == 0) continue;
                    total += items.Count;
                    postgresObjects.Children.Add(SidebarGroup($"{schema.Key} · {label}" + (label == "Views" ? $" · {items.Count}" : "")));
                    foreach (var relation in items)
                    {
                        if (shown++ >= SidebarRelationLimit) break;
                        bool isCurrent = currentRoute == "Table" && current is { } open && SameRelationIdentity(open, relation);
                        postgresObjects.Children.Add(SidebarItem(relation.Name, relation.Estimate >= 0 ? CompactCount(relation.Estimate) : null, isCurrent, glyph,
                            async () => await OpenRelation(relation), $"{relation.Schema}.{relation.Name}"));
                    }
                }
            }
            if (shown > SidebarRelationLimit)
            {
                var more = Muted($"Showing {SidebarRelationLimit:N0} of {total:N0}. Type in Find to narrow the list.", 12);
                more.Margin = new Thickness(10, 6, 10, 0);
                postgresObjects.Children.Add(more);
            }
            if (relations.Count == 0)
            {
                var none = Muted("No tables or views are visible to this role.", 12);
                none.Margin = new Thickness(10, 6, 10, 0);
                postgresObjects.Children.Add(none);
            }
        }

        postgresObjects.Children.Add(SidebarGroup("Extensions"));
        foreach (var (page, extensions) in AvailableExtensionPages())
        {
            var route = ExtensionRoute(page.Key);
            if (!Matches(page.Label) && !extensions.Any(e => Matches(e.Name))) continue;
            bool on = currentRoute == route || currentRoute == ExtensionViewPage && currentExtensionKey == page.Key;
            var extension = extensions.FirstOrDefault();
            postgresObjects.Children.Add(SidebarItem(extension?.Name ?? page.Label, extension?.InstalledVersion, on, ExtensionGlyph(page.Key), () => Navigate(route), page.Label));
        }
        postgresObjects.Children.Add(SidebarItem("All extensions", ExtensionListIsCurrent ? extensionStates.Count(e => e.Installed).ToString() : null, currentRoute == "Extensions", "", () => Navigate("Extensions")));
    }

    static string CompactCount(long value) => value switch
    {
        >= 1_000_000_000 => $"{value / 1_000_000_000d:0.#}B",
        >= 1_000_000 => $"{value / 1_000_000d:0.#}M",
        >= 10_000 => $"{value / 1_000d:0.#}k",
        _ => value.ToString("N0")
    };

    static string ExtensionGlyph(string key) => key switch
    {
        "vector" => "", "statements" => "", "postgis" => "", "cron" => "", "trgm" => "", _ => ""
    };

    // ── Tabs ────────────────────────────────────────────────────────────────────────────────────────

    FrameworkElement BuildTabStrip()
    {
        newTabButton = new Button { Content = new FontIcon { Glyph = "", FontSize = 12 }, Width = 32, Height = 32, Padding = new Thickness(0), BorderThickness = new Thickness(0), Margin = new Thickness(4, 0, 0, 2), VerticalAlignment = VerticalAlignment.Bottom };
        BrandUi.SetBrush(newTabButton.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
        newTabButton.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
        AutomationProperties.SetName(newTabButton, "New query tab"); ToolTipService.SetToolTip(newTabButton, "New SQL tab (Ctrl+T)");
        newTabButton.Click += (_, _) => { AddQuery(); Navigate("Query"); };

        var tabs = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Bottom };
        tabs.Children.Add(tabsPanel); tabs.Children.Add(newTabButton);
        var scroll = new ScrollViewer { Content = tabs, HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled, HorizontalScrollMode = ScrollMode.Enabled, VerticalAlignment = VerticalAlignment.Bottom };
        AutomationProperties.SetName(tabsPanel, "Open tabs");

        titleSearch.Width = 300; titleSearch.MinWidth = 0; titleSearch.MaxWidth = 300;
        titleSearch.VerticalAlignment = VerticalAlignment.Center; titleSearch.Margin = new Thickness(16, 0, 0, 0);
        var grid = new Grid { Padding = new Thickness(16, 0, 16, 0) };
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.Children.Add(scroll);
        Grid.SetColumn(titleSearch, 1); grid.Children.Add(titleSearch);
        tabStrip = Themed(new Border { Child = grid, BorderThickness = new Thickness(0, 0, 0, 1) }, (strip, dark) =>
            strip.BorderBrush = HighContrast ? SystemText() : BrandUi.LineBrush(dark));
        return tabStrip;
    }

    sealed record ShellTab(string Key, string Title, bool Active, Action Open, Action? Close, bool Mono = false);

    static string PageTitle(string route) => route switch
    {
        "Overview" => "Overview", "Activity" => "Activity", "Extensions" => "Extensions", VectorLabRoute => "Vector Lab",
        _ when route.StartsWith(ExtensionRoutePrefix) => PgExtensions.Pages.FirstOrDefault(p => ExtensionRoute(p.Key) == route)?.Label ?? route[ExtensionRoutePrefix.Length..],
        _ => route
    };

    List<ShellTab> CurrentTabs()
    {
        var list = new List<ShellTab>();
        if (currentRoute is "Home" or "Connections")
        {
            list.Add(new("home", currentRoute == "Home" ? "Home" : "Connection library", true, () => { }, null));
            return list;
        }
        if (EngineOf(currentRoute) is { } engine)
        {
            var names = engineTabs.TryGetValue(currentRoute, out var open) ? open : engineTabs[currentRoute] = [];
            var currentName = engineObjects.TryGetValue(currentRoute, out var objects) ? objects.Current() : null;
            if (currentName is not null && !names.Contains(currentName)) { names.Add(currentName); if (names.Count > 12) names.RemoveAt(0); }
            string route = currentRoute;
            foreach (var name in names.ToList())
                list.Add(new("e:" + name, name, name == currentName, async () => { if (engineObjects.TryGetValue(route, out var o)) await o.Open(name); },
                    () => { names.Remove(name); RenderTabs(); }, Mono: engine == "redis"));
            if (list.Count == 0) list.Add(new("e:", EngineName(engine), true, () => { }, null));
            return list;
        }

        // PostgreSQL: keep the opening order, dropping tabs whose object went away and appending new ones.
        var live = new List<string>();
        live.AddRange(queries.Select(q => "q:" + q.Id));
        live.AddRange(openTables.Select(r => "t:" + r.Qualified));
        live.AddRange(openPages.Select(p => "p:" + p));
        pgTabOrder.RemoveAll(key => !live.Contains(key));
        foreach (var key in live) if (!pgTabOrder.Contains(key)) pgTabOrder.Add(key);
        string onScreen = currentRoute == ExtensionViewPage && currentExtensionKey != null ? ExtensionRoute(currentExtensionKey) : currentRoute;
        foreach (var key in pgTabOrder)
        {
            if (key.StartsWith("q:") && queries.FirstOrDefault(q => "q:" + q.Id == key) is { } query)
                list.Add(new(key, (query.Favorite ? "★ " : "") + query.Name, currentRoute == "Query" && ReferenceEquals(ActiveQuery, query),
                    () => { queryTabs.SelectedItem = query.Item; Navigate("Query"); }, queries.Count > 1 ? async () => await CloseQuery(query.Item) : null));
            else if (key.StartsWith("t:") && openTables.FirstOrDefault(r => "t:" + r.Qualified == key) is { } relation)
                list.Add(new(key, relation.Name, currentRoute == "Table" && current is { } open && SameRelationIdentity(open, relation),
                    async () => { if (current is { } open && SameRelationIdentity(open, relation)) Navigate("Table"); else await OpenRelation(relation); },
                    () => CloseTableTab(relation)));
            else if (key.StartsWith("p:"))
            {
                var route = key[2..];
                list.Add(new(key, PageTitle(route), onScreen == route, () => Navigate(route), () => { openPages.Remove(route); if (onScreen == route) Navigate("Query"); else RenderTabs(); }));
            }
        }
        return list;
    }

    void CloseTableTab(Relation relation)
    {
        int index = openTables.IndexOf(relation);
        openTables.Remove(relation);
        bool wasActive = currentRoute == "Table" && current is { } open && SameRelationIdentity(open, relation);
        if (wasActive)
        {
            if (openTables.Count > 0) _ = OpenRelation(openTables[Math.Clamp(index - 1, 0, openTables.Count - 1)]);
            else Navigate("Query");
        }
        RenderTabs();
    }

    /// <summary>Remembers a table as an open tab once its rows are on screen.</summary>
    void NoteOpenTable(Relation relation)
    {
        if (openTables.Any(r => SameRelationIdentity(r, relation))) { int i = openTables.FindIndex(r => SameRelationIdentity(r, relation)); openTables[i] = relation; return; }
        openTables.Add(relation);
        if (openTables.Count > 12) openTables.RemoveAt(0);
    }

    void RenderTabs()
    {
        if (tabStrip is null) return;
        tabsPanel.Children.Clear();
        foreach (var tab in CurrentTabs()) tabsPanel.Children.Add(TabChip(tab));
        newTabButton.Visibility = IsPostgresRoute(currentRoute) && queries.Count < MaxQueryTabs ? Visibility.Visible : Visibility.Collapsed;
    }

    FrameworkElement TabChip(ShellTab tab)
    {
        var title = new TextBlock { Text = tab.Title, FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis, MaxWidth = 220 };
        if (tab.Mono) { title.FontFamily = Trail.Mono; title.FontWeight = Microsoft.UI.Text.FontWeights.Normal; }
        var open = new Button { Content = title, Padding = new Thickness(14, 0, tab.Close is null ? 14 : 4, 0), Height = 36, BorderThickness = new Thickness(0), CornerRadius = new CornerRadius(9, 9, 0, 0), VerticalAlignment = VerticalAlignment.Bottom };
        AutomationProperties.SetName(open, tab.Title + (tab.Active ? ", selected tab" : ", tab"));
        ToolTipService.SetToolTip(open, tab.Title);
        open.Click += (_, _) => tab.Open();
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        row.Children.Add(open);
        Button? close = null;
        if (tab.Close is { } closeTab && (tab.Active || true))
        {
            close = new Button { Content = new TextBlock { Text = "×", FontSize = 14 }, Width = 24, Height = 24, Padding = new Thickness(0), BorderThickness = new Thickness(0), CornerRadius = new CornerRadius(5), Margin = new Thickness(0, 0, 8, 6), VerticalAlignment = VerticalAlignment.Bottom };
            AutomationProperties.SetName(close, "Close " + tab.Title); ToolTipService.SetToolTip(close, "Close tab");
            close.Click += (_, _) => closeTab();
            close.Opacity = tab.Active ? 1 : .0;
            row.PointerEntered += (_, _) => close.Opacity = 1;
            row.PointerExited += (_, _) => close.Opacity = tab.Active ? 1 : 0;
            close.GotFocus += (_, _) => close.Opacity = 1;
            row.Children.Add(close);
        }
        var topEdge = new Border { Height = 2, VerticalAlignment = VerticalAlignment.Top, CornerRadius = new CornerRadius(9, 9, 0, 0), Visibility = tab.Active ? Visibility.Visible : Visibility.Collapsed, IsHitTestVisible = false };
        var face = new Grid();
        face.Children.Add(row); face.Children.Add(topEdge);
        var chip = new Border { Child = face, CornerRadius = new CornerRadius(9, 9, 0, 0), VerticalAlignment = VerticalAlignment.Bottom, Margin = new Thickness(0, 0, 0, -1), BorderThickness = new Thickness(tab.Active ? 1 : 0, 0, tab.Active ? 1 : 0, 0) };
        return Themed(chip, (c, dark) =>
        {
            var t = Trail.Of(dark);
            foreach (var button in new[] { open, close }.OfType<Button>())
            {
                if (HighContrast) { foreach (var key in new[] { "ButtonBackground", "ButtonBackgroundPointerOver", "ButtonForeground" }) button.Resources.Remove(key); button.ClearValue(Control.BackgroundProperty); continue; }
                BrandUi.SetBrush(button.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
                BrandUi.SetBrush(button.Resources, "ButtonBackgroundPointerOver", tab.Active ? Microsoft.UI.Colors.Transparent : t.Track);
                BrandUi.SetBrush(button.Resources, "ButtonBackgroundPressed", t.Track);
                foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" })
                    BrandUi.SetBrush(button.Resources, key, ReferenceEquals(button, close) ? t.Ink3 : tab.Active || key != "ButtonForeground" ? t.Ink : t.Ink2);
                button.Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent);
                button.Foreground = new SolidColorBrush(ReferenceEquals(button, close) ? t.Ink3 : tab.Active ? t.Ink : t.Ink2);
            }
            if (HighContrast) { c.ClearValue(Border.BackgroundProperty); c.BorderBrush = SystemText(); topEdge.Background = SystemAccent(); return; }
            c.Background = new SolidColorBrush(tab.Active ? t.Surface : Microsoft.UI.Colors.Transparent);
            c.BorderBrush = BrandUi.LineBrush(dark);
            topEdge.Background = new SolidColorBrush(t.Accent);
        });
    }

    // ── Object header and the Read-only pill ────────────────────────────────────────────────────────

    /// <summary>The header over an object: breadcrumb, big title, type pill, short facts, then actions and the Read-only pill.</summary>
    sealed class ObjectHeaderView
    {
        public readonly TextBlock Crumb = new() { FontSize = 12.5, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
        public readonly TextBlock Title = new() { FontSize = 26, FontWeight = Microsoft.UI.Text.FontWeights.ExtraBold, CharacterSpacing = -27, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap, VerticalAlignment = VerticalAlignment.Center };
        public readonly ContentControl Kind = new() { IsTabStop = false, VerticalAlignment = VerticalAlignment.Center };
        public readonly TextBlock Meta = new() { FontSize = 13, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
        public Grid Root = null!;
        public void Set(string crumb, string title, string? kind, string meta, bool mono = false, Tone tone = Tone.Neutral)
        {
            Crumb.Text = crumb; Crumb.Visibility = crumb.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            Title.Text = title;
            Title.FontFamily = mono ? Trail.Mono : Brand.Display;
            Title.FontWeight = mono ? Microsoft.UI.Text.FontWeights.Medium : Microsoft.UI.Text.FontWeights.ExtraBold;
            Title.FontSize = mono ? 23 : 26;
            Kind.Content = kind is { Length: > 0 } ? Pill(kind, tone) : null;
            Meta.Text = meta;
            AutomationProperties.SetName(Title, title);
        }
    }

    ObjectHeaderView ObjectHeader(string scope, params UIElement[] actions)
    {
        var view = new ObjectHeaderView();
        Themed(view.Crumb, (t, dark) => { if (HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink3); });
        Themed(view.Meta, (t, dark) => { if (HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink3); });
        Themed(view.Title, (t, dark) => { if (HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink); });
        view.Title.FontFamily = Brand.Display;
        AutomationProperties.SetHeadingLevel(view.Title, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level1);
        var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, Margin = new Thickness(0, 2, 0, 0) };
        line.Children.Add(view.Title); line.Children.Add(view.Kind); line.Children.Add(view.Meta);
        var text = new StackPanel();
        text.Children.Add(view.Crumb); text.Children.Add(line);
        var trailing = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        foreach (var action in actions) trailing.Children.Add(action);
        trailing.Children.Add(ReadOnlyPill(scope));
        trailing.Children.Add(InspectorToggle());
        var grid = new Grid { ColumnSpacing = 12 };
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.Children.Add(text);
        Grid.SetColumn(trailing, 1); grid.Children.Add(trailing);
        view.Root = grid;
        return view;
    }

    Button InspectorToggle()
    {
        var toggle = new Button { Content = new FontIcon { Glyph = "", FontSize = 14 }, Width = 34, Height = 34, Padding = new Thickness(0), CornerRadius = new CornerRadius(8) };
        void Label() { AutomationProperties.SetName(toggle, inspectorOpen ? "Hide inspector" : "Show inspector"); ToolTipService.SetToolTip(toggle, inspectorOpen ? "Hide inspector" : "Show inspector"); }
        toggle.Click += (_, _) => { inspectorOpen = !inspectorOpen; RenderInspector(); Label(); };
        toggle.Loaded += (_, _) => Label();
        Label();
        return toggle;
    }

    bool PostgresEditing => db is not null && (sqlReadOnly.IsChecked == false || enableRowEdits.IsChecked == true || currentRoute == "Extensions" && ExtensionChangesOn);

    /// <summary>
    /// "Read-only · Turn on editing". For PostgreSQL it opens the session's editing switches; the other engines
    /// are read-only in this edition, so their pill only states it.
    /// </summary>
    FrameworkElement ReadOnlyPill(string scope)
    {
        var icon = new FontIcon { Glyph = "", FontSize = 13 };
        var label = new TextBlock { FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
        var extra = new TextBlock { FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.Medium, VerticalAlignment = VerticalAlignment.Center };
        var content = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        content.Children.Add(icon); content.Children.Add(label); content.Children.Add(extra);
        var pill = new Button { Content = content, Height = 34, Padding = new Thickness(12, 0, 12, 0), CornerRadius = new CornerRadius(17), BorderThickness = new Thickness(1), VerticalAlignment = VerticalAlignment.Center };
        bool postgres = scope == "postgres";
        void Update()
        {
            bool editing = postgres && PostgresEditing;
            label.Text = editing ? "Editing on" : "Read-only";
            var parts = new List<string>();
            if (editing)
            {
                if (sqlReadOnly.IsChecked == false) parts.Add("SQL writes reviewed");
                if (enableRowEdits.IsChecked == true) parts.Add("row edits");
                if (currentRoute == "Extensions" && ExtensionChangesOn) parts.Add("extension changes");
            }
            extra.Text = editing ? "· " + string.Join(", ", parts) : postgres && db is not null ? "· Turn on editing" : "";
            extra.Visibility = extra.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            pill.IsEnabled = !postgres || db is not null;
            string name = postgres ? editing ? "Editing on. Change editing for this session" : "Read-only. Turn on editing for this session" : "Read-only. This connection opens read-only.";
            AutomationProperties.SetName(pill, name);
            ToolTipService.SetToolTip(pill, postgres ? "Editing switches for this session" : $"{EngineName(EngineOf(currentRoute) ?? scope)} opens read-only in DB Cowboy.");
            string[] keys = ["ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed", "ButtonBackgroundDisabled", "ButtonBorderBrush", "ButtonBorderBrushPointerOver", "ButtonBorderBrushPressed", "ButtonBorderBrushDisabled", "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed", "ButtonForegroundDisabled"];
            if (HighContrast) { foreach (var key in keys) pill.Resources.Remove(key); pill.ClearValue(Control.BackgroundProperty); pill.ClearValue(Control.ForegroundProperty); pill.ClearValue(Control.BorderBrushProperty); return; }
            bool dark = pill.ActualTheme == ElementTheme.Dark;
            var t = Trail.Of(dark);
            var (back, border, ink) = editing
                ? (PillColors(Tone.Accent, dark).Back, dark ? Color.FromArgb(255, 0x6A, 0x3A, 0x24) : Color.FromArgb(255, 0xE9, 0xB7, 0x9A), PillColors(Tone.Accent, dark).Text)
                : (t.OkSoft, t.OkBorder, t.OkText);
            foreach (var key in keys)
                BrandUi.SetBrush(pill.Resources, key, key.Contains("Border") ? border : key.Contains("Foreground") ? ink : key.EndsWith("Over") ? BrandUi.Fade(back, 200) : back);
            pill.Background = new SolidColorBrush(back); pill.BorderBrush = new SolidColorBrush(border); pill.Foreground = new SolidColorBrush(ink);
            extra.Foreground = new SolidColorBrush(BrandUi.Fade(ink, 200));
        }
        if (postgres) pill.Click += (_, _) => EditingFlyout().ShowAt(pill);
        else pill.Click += (_, _) => status.Text = "This connection opens read-only in DB Cowboy.";
        pill.Loaded += (_, _) => Update();
        pill.ActualThemeChanged += (_, _) => Update();
        readOnlyPills.Add(Update);
        Update();
        return pill;
    }

    /// <summary>The session's editing switches, opened from any PostgreSQL Read-only pill.</summary>
    Flyout EditingFlyout()
    {
        if (editingFlyout is not null) { extensionChangeToggle.Visibility = extensionChangeHint.Visibility = currentRoute == "Extensions" ? Visibility.Visible : Visibility.Collapsed; RefreshExtensionChangeControls(); return editingFlyout; }
        var title = Display("Editing for this session", 15);
        var note = Muted("New connections open read-only. Every change is reviewed before it runs.", 12);
        note.MaxWidth = 300;
        var panel = new StackPanel { Spacing = 8, MaxWidth = 320 };
        panel.Children.Add(title); panel.Children.Add(note);
        foreach (var box in new[] { sqlReadOnly, enableRowEdits, extensionChangeToggle }) BrandControl(box);
        panel.Children.Add(sqlReadOnly); panel.Children.Add(enableRowEdits); panel.Children.Add(extensionChangeToggle); panel.Children.Add(extensionChangeHint);
        editingFlyout = new Flyout { Content = panel, Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight };
        return EditingFlyout();
    }

    // ── Inspector ───────────────────────────────────────────────────────────────────────────────────

    void RenderInspector()
    {
        if (inspectorPane is null) return;
        bool production = CurrentProduction();
        if (!inspectors.TryGetValue(currentRoute, out var content) || !inspectorOpen)
        {
            inspectorPane.Visibility = Visibility.Collapsed; inspectorHost.Content = null; return;
        }
        if (!inspectorWrappers.TryGetValue(currentRoute, out var wrapper))
        {
            wrapper = new StackPanel { Spacing = 0 };
            wrapper.Children.Add(content);
            var card = Themed(new Border { Padding = new Thickness(12), CornerRadius = new CornerRadius(10), BorderThickness = new Thickness(1), Margin = new Thickness(0, 14, 0, 0) }, (b, dark) =>
            {
                if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderBrush = SystemText(); return; }
                var t = Trail.Of(dark); b.Background = new SolidColorBrush(t.WarnCardBack); b.BorderBrush = new SolidColorBrush(t.WarnCardBorder);
                if (b.Child is TextBlock text) text.Foreground = new SolidColorBrush(t.WarnCardText);
            });
            card.Child = new TextBlock { Text = IsEngineRoute(currentRoute) ? "This is a production connection. It opens read-only in DB Cowboy." : "This is a production connection. Editing stays off unless you turn it on for this session.", FontSize = 12.5, LineHeight = 19, TextWrapping = TextWrapping.Wrap };
            card.Tag = "production";
            wrapper.Children.Add(card);
            inspectorWrappers[currentRoute] = wrapper;
        }
        foreach (var child in wrapper.Children.OfType<Border>().Where(b => Equals(b.Tag, "production"))) child.Visibility = production ? Visibility.Visible : Visibility.Collapsed;
        inspectorHost.Content = wrapper;
        inspectorPane.Visibility = Visibility.Visible;
    }

    /// <summary>One inspector fact: a small label over its value, separated by a row line.</summary>
    static Border Fact(string label, string value, bool mono = false, bool last = false)
    {
        var caption = Muted(label, 12);
        caption.TextWrapping = TextWrapping.Wrap;
        var text = Text(value, 14);
        text.FontSize = mono ? 13 : 14; text.FontWeight = mono ? Microsoft.UI.Text.FontWeights.Medium : Microsoft.UI.Text.FontWeights.SemiBold;
        if (mono) text.FontFamily = Trail.Mono;
        text.IsTextSelectionEnabled = true; text.MaxLines = 6; text.TextTrimming = TextTrimming.CharacterEllipsis;
        var stack = new StackPanel { Spacing = 3 };
        stack.Children.Add(caption); stack.Children.Add(text);
        AutomationProperties.SetName(stack, label + ": " + value);
        return Themed(new Border { Child = stack, Padding = new Thickness(0, 10, 0, 10), BorderThickness = new Thickness(0, 0, 0, last ? 0 : 1) },
            (b, dark) => b.BorderBrush = HighContrast ? SystemText() : BrandUi.RowLineBrush(dark));
    }

    /// <summary>The inspector's caps label and title.</summary>
    static StackPanel InspectorHeading(string caps, string title, string? detail = null, bool mono = false)
    {
        var heading = Display(title, 20);
        heading.TextWrapping = TextWrapping.Wrap; heading.MaxLines = 3;
        if (mono) { heading.FontFamily = Trail.Mono; heading.FontWeight = Microsoft.UI.Text.FontWeights.Medium; heading.FontSize = 17; heading.CharacterSpacing = 0; }
        heading.Margin = new Thickness(0, 6, 0, 4);
        var stack = new StackPanel();
        stack.Children.Add(Eyebrow(caps)); stack.Children.Add(heading);
        if (detail is { Length: > 0 }) { var line = Muted(detail, 12.5); line.Margin = new Thickness(0, 0, 0, 8); stack.Children.Add(line); }
        return stack;
    }

    // ── Segmented buttons ───────────────────────────────────────────────────────────────────────────

    /// <summary>
    /// Draws a group of buttons as a segmented control (sunken track, selected segment raised). The buttons keep
    /// their own click handlers; the clicked one becomes the selected segment.
    /// </summary>
    static Border SegmentedButtons(int selectedIndex, params Button[] buttons)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
        int selected = selectedIndex;
        void Paint()
        {
            for (int i = 0; i < buttons.Length; i++)
            {
                var b = buttons[i];
                string[] keys = ["ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed", "ButtonBorderBrush", "ButtonBorderBrushPointerOver", "ButtonBorderBrushPressed", "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed", "ButtonBackgroundDisabled", "ButtonBorderBrushDisabled"];
                if (HighContrast) { foreach (var key in keys) b.Resources.Remove(key); b.ClearValue(Control.BackgroundProperty); b.BorderThickness = new Thickness(i == selected ? 2 : 0); continue; }
                var t = Trail.Of(b.ActualTheme == ElementTheme.Dark);
                bool on = i == selected;
                foreach (var key in keys)
                    BrandUi.SetBrush(b.Resources, key, key.Contains("Border") ? Microsoft.UI.Colors.Transparent : key.Contains("Foreground") ? (on || key.EndsWith("Over") ? t.Ink : t.Ink2)
                        : on ? t.TrackSelected : key.EndsWith("Over") ? BrandUi.Fade(t.TrackSelected, 120) : Microsoft.UI.Colors.Transparent);
                b.Background = new SolidColorBrush(on ? t.TrackSelected : Microsoft.UI.Colors.Transparent);
                b.Foreground = new SolidColorBrush(on ? t.Ink : t.Ink2);
            }
        }
        for (int i = 0; i < buttons.Length; i++)
        {
            int index = i; var b = buttons[i];
            b.Height = 32; b.Padding = new Thickness(12, 0, 12, 0); b.CornerRadius = new CornerRadius(8); b.BorderThickness = new Thickness(0);
            b.FontSize = 13; b.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold; b.Margin = new Thickness(0);
            b.Click += (_, _) => { selected = index; Paint(); };
            b.Loaded += (_, _) => Paint(); b.ActualThemeChanged += (_, _) => Paint();
            row.Children.Add(b);
        }
        Paint();
        var track = Themed(new Border { Child = row, Padding = new Thickness(3), CornerRadius = new CornerRadius(10), HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Center }, (t, dark) =>
        {
            if (HighContrast) { t.ClearValue(Border.BackgroundProperty); t.BorderThickness = new Thickness(1); t.BorderBrush = SystemText(); return; }
            t.BorderThickness = new Thickness(0); t.Background = new SolidColorBrush(Trail.Of(dark).Track);
        });
        track.Tag = (Action<int>)(index => { selected = index; Paint(); });
        return track;
    }

    /// <summary>
    /// The common engine page: connection strip, object header, view switch row, any further rows, and the last
    /// element filling the rest of the page.
    /// </summary>
    static Grid EnginePage(params FrameworkElement[] rows)
    {
        var page = new Grid { RowSpacing = 12 };
        for (int i = 0; i < rows.Length; i++)
        {
            page.RowDefinitions.Add(new() { Height = i == rows.Length - 1 ? new GridLength(1, GridUnitType.Star) : GridLength.Auto });
            Grid.SetRow(rows[i], i); page.Children.Add(rows[i]);
        }
        return page;
    }

    /// <summary>An inspector that shows the selected row of a result grid, one fact per column.</summary>
    StackPanel RowInspector(ResultGrid grid, Func<string> objectName, string emptyText)
    {
        var panel = new StackPanel();
        void Render()
        {
            panel.Children.Clear();
            if (grid.Selected is not { } row)
            {
                panel.Children.Add(InspectorHeading("Row", "Nothing selected", emptyText));
                return;
            }
            panel.Children.Add(InspectorHeading("Row", objectName(), $"Selected from {grid.Table?.Rows.Count ?? 0:N0} rows"));
            var columns = row.Table.Columns.Cast<System.Data.DataColumn>().Take(40).ToList();
            for (int i = 0; i < columns.Count; i++)
            {
                var value = row[columns[i]] == DBNull.Value ? "NULL" : Convert.ToString(row[columns[i]]) ?? "";
                panel.Children.Add(Fact(columns[i].ColumnName, value, mono: double.TryParse(value, out _), last: i == columns.Count - 1));
            }
            var copy = Button("Copy as JSON", (_, _) => CopyRow(row));
            copy.Margin = new Thickness(0, 10, 0, 0);
            panel.Children.Add(copy);
        }
        grid.SelectionChanged += Render; grid.ViewChanged += Render;
        Render();
        return panel;
    }

    /// <summary>Clicks a button the way UI Automation would, so its own handlers run.</summary>
    static void InvokeButton(Button button)
    {
        if (!button.IsEnabled) return;
        var peer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(button);
        (peer?.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke) as Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)?.Invoke();
    }

    /// <summary>Selects a segment of a <see cref="SegmentedButtons"/> group from code.</summary>
    static void SelectSegment(Border segmented, int index) { if (segmented.Tag is Action<int> select) select(index); }
}
