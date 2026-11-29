using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// Home ("Where to today?"): Rowdy's welcome, recent connections and the engines to connect to. The PostgreSQL
/// database overview that used to live here is the Overview page of the PostgreSQL workspace.
/// </summary>
public sealed partial class MainWindow
{
    Action? refreshHome, refreshOverview;
    Guid? homeOverviewSession;

    static readonly (string Engine, string Code, string Label)[] HomeEngines =
    [
        ("postgres", "PG", "PostgreSQL"), ("mongodb", "MG", "MongoDB"), ("redis", "RD", "Redis"), ("sqlite", "SQ", "SQLite"),
        ("mysql", "MY", "MySQL · MariaDB"), ("arango", "AR", "ArangoDB"), ("cql", "CQ", "Cassandra · ScyllaDB")
    ];

    /// <summary>A square engine glyph: two white letters on the engine colour.</summary>
    static Border EngineGlyph(string engine, string letters, double size = 34, double radius = 9, double fontSize = 12)
    {
        var text = new TextBlock { Text = letters, FontSize = fontSize, FontWeight = Microsoft.UI.Text.FontWeights.Bold, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var glyph = new Border { Width = size, Height = size, CornerRadius = new CornerRadius(radius), Child = text };
        AutomationProperties.SetAccessibilityView(glyph, Microsoft.UI.Xaml.Automation.Peers.AccessibilityView.Raw);
        return Themed(glyph, (g, dark) =>
        {
            if (HighContrast) { g.ClearValue(Border.BackgroundProperty); g.BorderThickness = new Thickness(1); g.BorderBrush = SystemText(); text.ClearValue(TextBlock.ForegroundProperty); return; }
            g.Background = new SolidColorBrush(Trail.Engine(engine)); text.Foreground = new SolidColorBrush(Microsoft.UI.Colors.White);
        });
    }

    /// <summary>"2 min ago", "Yesterday", "Mon", "Nov 21".</summary>
    static string RelativeTime(DateTimeOffset? at)
    {
        if (at is not { } when) return "Not opened yet";
        var now = DateTimeOffset.Now; var span = now - when;
        if (span.TotalMinutes < 1) return "Just now";
        if (span.TotalMinutes < 60) return $"{(int)span.TotalMinutes} min ago";
        if (when.Date == now.Date) return $"{(int)span.TotalHours} h ago";
        if (when.Date == now.Date.AddDays(-1)) return "Yesterday";
        if (span.TotalDays < 7) return when.LocalDateTime.ToString("ddd");
        return when.LocalDateTime.ToString("MMM d");
    }

    /// <summary>A flat button that shows a hover tint, for rows and tiles drawn by the caller.</summary>
    static Button FlatButton(UIElement content, string name, Action click, double radius = 10, Thickness? padding = null, bool outlined = false)
    {
        var button = new Button { Content = content, HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Padding = padding ?? new Thickness(14, 12, 14, 12), CornerRadius = new CornerRadius(radius), BorderThickness = new Thickness(outlined ? 1 : 0) };
        AutomationProperties.SetName(button, name);
        button.Click += (_, _) => click();
        Themed(button, (b, dark) =>
        {
            string[] keys = ["ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed", "ButtonBorderBrush", "ButtonBorderBrushPointerOver", "ButtonBorderBrushPressed"];
            if (HighContrast) { foreach (var key in keys) b.Resources.Remove(key); b.ClearValue(Control.BackgroundProperty); return; }
            var t = Trail.Of(dark);
            var rest = outlined ? t.Surface : Microsoft.UI.Colors.Transparent;
            var hover = outlined ? (dark ? t.TrackSelected : Windows.UI.Color.FromArgb(255, 0xFF, 0xFB, 0xF8)) : (dark ? t.TrackSelected : Windows.UI.Color.FromArgb(255, 0xF3, 0xF0, 0xE8));
            BrandUi.SetBrush(b.Resources, "ButtonBackground", rest);
            BrandUi.SetBrush(b.Resources, "ButtonBackgroundPointerOver", hover);
            BrandUi.SetBrush(b.Resources, "ButtonBackgroundPressed", hover);
            BrandUi.SetBrush(b.Resources, "ButtonBorderBrush", outlined ? t.Line : Microsoft.UI.Colors.Transparent);
            foreach (var key in new[] { "ButtonBorderBrushPointerOver", "ButtonBorderBrushPressed" }) BrandUi.SetBrush(b.Resources, key, outlined ? t.Accent : Microsoft.UI.Colors.Transparent);
            b.Background = new SolidColorBrush(rest);
            b.BorderBrush = new SolidColorBrush(outlined ? t.Line : Microsoft.UI.Colors.Transparent);
        });
        return button;
    }

    /// <summary>The primary action of a surface: copper, 40px, radius 10.</summary>
    static Button PrimaryButton(string text, RoutedEventHandler click, string? glyph = null)
    {
        var label = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        if (glyph is not null) label.Children.Add(new FontIcon { Glyph = glyph, FontSize = 13 });
        label.Children.Add(new TextBlock { Text = text, FontSize = 14, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
        var button = new Button { Content = label, Height = 40, Padding = new Thickness(18, 0, 18, 0), CornerRadius = new CornerRadius(10), Style = (Style)Application.Current.Resources["AccentButtonStyle"] };
        AutomationProperties.SetName(button, text);
        button.Click += click; BrandAccent(button);
        return button;
    }

    static Button SecondaryButton(string text, RoutedEventHandler click)
    {
        var button = new Button { Content = text, Height = 40, Padding = new Thickness(16, 0, 16, 0), CornerRadius = new CornerRadius(10), FontSize = 14, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
        button.Click += click;
        return button;
    }

    FrameworkElement BrandHome()
    {
        // ---- Welcome ----
        var hero = Mascot("01-welcome", 200);
        var eyebrow = new TextBlock { FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, CharacterSpacing = 30 };
        Themed(eyebrow, (t, dark) => { if (HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(Trail.Of(dark).Accent); });
        var title = Display("Where to today?", 44);
        title.CharacterSpacing = -32; title.LineHeight = 48;
        AutomationProperties.SetHeadingLevel(title, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level1);
        var intro = Text("Pick up a saved connection, or open a new one. Every database gets the same workspace: tabs, an object list and an inspector.", 17);
        intro.FontSize = 17; intro.LineHeight = 25; intro.MaxWidth = 560; intro.HorizontalAlignment = HorizontalAlignment.Left;
        Themed(intro, (t, dark) => { if (!HighContrast) t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink2); });
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, Margin = new Thickness(0, 6, 0, 0) };
        actions.Children.Add(PrimaryButton("New connection", NewConnectionClick, ""));
        actions.Children.Add(SecondaryButton("Open a SQLite file", async (_, _) => { Navigate(SqliteRoute); if (openSqliteFile is not null) await openSqliteFile(); }));
        var words = new StackPanel { Spacing = 14, VerticalAlignment = VerticalAlignment.Center };
        words.Children.Add(eyebrow); words.Children.Add(title); words.Children.Add(intro); words.Children.Add(actions);
        var welcome = new Grid { ColumnSpacing = 40 };
        welcome.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        welcome.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        welcome.Children.Add(hero); Grid.SetColumn(words, 1); welcome.Children.Add(words);

        // ---- Recent connections ----
        var recentRows = new StackPanel { Spacing = 2 };
        var manage = new HyperlinkButton { Content = "Manage", FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Padding = new Thickness(4, 2, 4, 2) };
        manage.Click += (_, _) => Navigate("Connections");
        AutomationProperties.SetName(manage, "Manage connections");
        var recentTitle = Display("Recent connections", 17);
        var recentHead = new Grid { Padding = new Thickness(2, 0, 0, 8) };
        recentHead.Children.Add(recentTitle);
        manage.HorizontalAlignment = HorizontalAlignment.Right; manage.VerticalAlignment = VerticalAlignment.Center;
        recentHead.Children.Add(manage);
        var recentCard = Surface(Stack(recentHead, recentRows), 22);
        recentCard.Padding = new Thickness(22, 22, 22, 14);
        ((StackPanel)recentCard.Child).Spacing = 4;

        FrameworkElement RecentRow(string name, string engine, string detail, bool production, DateTimeOffset? last, Func<Task> open)
        {
            var nameText = new TextBlock { Text = name, FontSize = 14.5, FontWeight = Microsoft.UI.Text.FontWeights.Bold, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
            var nameLine = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            nameLine.Children.Add(nameText);
            if (production) nameLine.Children.Add(ProductionBadge());
            var detailText = Muted(detail, 13); detailText.TextWrapping = TextWrapping.NoWrap; detailText.TextTrimming = TextTrimming.CharacterEllipsis;
            var text = new StackPanel(); text.Children.Add(nameLine); text.Children.Add(detailText);
            var when = Muted(RelativeTime(last), 12); when.VerticalAlignment = VerticalAlignment.Center;
            var row = new Grid { ColumnSpacing = 14 };
            row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            row.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            row.Children.Add(EngineGlyph(engine, Trail.Glyph(name)));
            Grid.SetColumn(text, 1); row.Children.Add(text);
            Grid.SetColumn(when, 2); row.Children.Add(when);
            return FlatButton(row, $"Open {name}, {EngineName(engine)}", async () => await open());
        }

        void RenderRecent()
        {
            recentRows.Children.Clear();
            var entries = profiles.Select(p => (Name: p.Name, Engine: "postgres",
                    Detail: (db?.Profile.Id == p.Id && pgVersion.Length > 0 ? $"PostgreSQL {pgVersion}" : "PostgreSQL") + $" · {p.Host}:{p.Port} / {p.Database}",
                    p.Production, Last: p.LastConnected, Open: (Func<Task>)(() => OpenProfile(p))))
                .Concat(engineConnections.Select(c => (Name: c.Name, Engine: c.Engine, Detail: $"{EngineName(c.Engine)} · {c.Address}", c.Production, Last: c.LastConnected,
                    Open: (Func<Task>)(() => OpenSavedEngine(c)))))
                .OrderByDescending(e => e.Last ?? DateTimeOffset.MinValue).ThenBy(e => e.Name, StringComparer.OrdinalIgnoreCase).Take(5).ToList();
            foreach (var entry in entries) recentRows.Children.Add(RecentRow(entry.Name, entry.Engine, entry.Detail, entry.Production, entry.Last, entry.Open));
            manage.Visibility = profiles.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            if (entries.Count == 0)
            {
                var message = Store.IsUnreadable(Store.ConnectionsFile)
                    ? "Your saved connections could not be read. The notice at the bottom of the window says where the file and its copy are."
                    : "No saved connections yet.";
                var empty = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 16, Padding = new Thickness(4, 8, 4, 12) };
                empty.Children.Add(Mascot("07-empty-search", 88));
                var words = Muted(message, 14); words.VerticalAlignment = VerticalAlignment.Center; words.MaxWidth = 380;
                empty.Children.Add(words);
                recentRows.Children.Add(empty);
            }
            eyebrow.Text = (profiles.Count + engineConnections.Count) > 0 ? "WELCOME BACK" : "WELCOME";
        }

        // ---- Connect to ----
        var engineGrid = new Grid { ColumnSpacing = 10, RowSpacing = 10 };
        engineGrid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        engineGrid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        for (int i = 0; i < HomeEngines.Length; i++)
        {
            var (engine, code, label) = HomeEngines[i];
            if (i % 2 == 0) engineGrid.RowDefinitions.Add(new() { Height = GridLength.Auto });
            var content = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 12 };
            content.Children.Add(EngineGlyph(engine, code, 28, 8, 11));
            var name = new TextBlock { Text = label, FontSize = 13.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
            content.Children.Add(name);
            var tile = FlatButton(content, "New " + label + " connection", async () => await ShowConnectionDialog(engine), 12, new Thickness(14, 12, 14, 12), outlined: true);
            Grid.SetRow(tile, i / 2); Grid.SetColumn(tile, i % 2);
            if (i == HomeEngines.Length - 1 && i % 2 == 0) Grid.SetColumnSpan(tile, 2);
            engineGrid.Children.Add(tile);
        }
        var connectNote = Muted("Paste any connection string into the search bar and DB Cowboy picks the engine for you.", 12.5);
        connectNote.LineHeight = 19;
        var connectCard = Surface(Stack(Display("Connect to", 17), engineGrid, connectNote), 22);
        ((StackPanel)connectCard.Child).Spacing = 14;

        var cards = new Grid { ColumnSpacing = 24, RowSpacing = 24 };
        void ArrangeCards()
        {
            bool narrow = cards.ActualWidth > 0 && cards.ActualWidth < 860;
            cards.ColumnDefinitions.Clear(); cards.RowDefinitions.Clear();
            if (narrow)
            {
                cards.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
                cards.RowDefinitions.Add(new() { Height = GridLength.Auto }); cards.RowDefinitions.Add(new() { Height = GridLength.Auto });
                Grid.SetColumn(connectCard, 0); Grid.SetRow(connectCard, 1);
            }
            else
            {
                cards.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) });
                cards.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
                Grid.SetColumn(connectCard, 1); Grid.SetRow(connectCard, 0);
            }
        }
        cards.Children.Add(recentCard); cards.Children.Add(connectCard);
        recentCard.VerticalAlignment = connectCard.VerticalAlignment = VerticalAlignment.Stretch;
        cards.SizeChanged += (_, _) => ArrangeCards(); ArrangeCards();

        // ---- The read-only promise ----
        var lockIcon = new FontIcon { Glyph = "", FontSize = 16 };
        Themed(lockIcon, (icon, dark) => { if (HighContrast) icon.ClearValue(IconElement.ForegroundProperty); else icon.Foreground = new SolidColorBrush(Trail.Of(dark).Ok); });
        var promise = new TextBlock { FontSize = 13.5, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center };
        promise.Inlines.Add(new Microsoft.UI.Xaml.Documents.Run { Text = "New connections open " });
        promise.Inlines.Add(new Microsoft.UI.Xaml.Documents.Run { Text = "read-only", FontWeight = Microsoft.UI.Text.FontWeights.Bold });
        promise.Inlines.Add(new Microsoft.UI.Xaml.Documents.Run { Text = ". Turn on editing per session when you mean it; every change is reviewed before it runs." });
        Themed(promise, (t, dark) => { if (!HighContrast) t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink2); });
        var promiseRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 12 };
        promiseRow.Children.Add(lockIcon); promiseRow.Children.Add(promise);
        var footer = Themed(new Border { Child = promiseRow, Padding = new Thickness(18, 14, 18, 14), CornerRadius = new CornerRadius(12) }, (b, dark) =>
        {
            if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderThickness = new Thickness(1); b.BorderBrush = SystemText(); return; }
            b.Background = new SolidColorBrush(Trail.Of(dark).Track);
        });

        string build = typeof(MainWindow).Assembly.GetName().Version?.ToString(3) ?? "";
#if DEBUG
        // A development build carries the project file's version, not the number of the latest release.
        build += " · development build";
#endif
        var version = Muted("DB Cowboy " + build, 12);
        version.Margin = new Thickness(2, -20, 0, 0);

        var page = new StackPanel { Spacing = 36, MaxWidth = 1120, HorizontalAlignment = HorizontalAlignment.Stretch };
        page.Children.Add(welcome); page.Children.Add(cards); page.Children.Add(footer); page.Children.Add(version);
        var center = new Grid();
        center.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        center.ColumnDefinitions.Add(new() { Width = new GridLength(1120, GridUnitType.Star), MaxWidth = 1120 });
        center.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        Grid.SetColumn(page, 1); center.Children.Add(page);
        var scroll = new ScrollViewer { Content = center, Padding = new Thickness(56, 48, 56, 40), VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        // A narrow window lets Rowdy step aside for the words.
        welcome.SizeChanged += (_, _) => { bool narrow = welcome.ActualWidth < 640; hero.Visibility = narrow ? Visibility.Collapsed : Visibility.Visible; title.FontSize = narrow ? 34 : 44; };
        refreshHome = () => { if (currentRoute == "Home") RenderRecent(); };
        RenderRecent();
        return scroll;
    }

    /// <summary>
    /// The PostgreSQL database overview: headline numbers, what PostgreSQL records about sizes and index use,
    /// installed extensions and recent queries on this connection.
    /// </summary>
    FrameworkElement BuildDatabaseOverview()
    {
        var header = ObjectHeader("postgres");
        header.Set("", "Overview", null, "");
        var tables = Tile("Tables", "–", out var setTables);
        var vectors = Tile("Vector columns", "–", out var setVectors);
        var extensions = Tile("Extensions", "–", out var setExtensions);
        var size = Tile("Database size", "–", out var setSize);
        var overview = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, Visibility = Visibility.Collapsed };
        int vectorColumns = 0; bool? showingVectors = null;
        // The vector tile belongs to databases with a vector extension, like the Vector lab page.
        void ArrangeOverview()
        {
            bool withVectors = vectorColumns > 0 || ExtensionListIsCurrent && extensionStates.Any(e => e.Installed && PgExtensions.PageKey(e) == "vector");
            if (showingVectors == withVectors) return;
            showingVectors = withVectors;
            (overview.Content as Panel)?.Children.Clear();   // release the tiles before they join the new layout
            overview.Content = withVectors ? Flow(170, tables, vectors, extensions, size) : Flow(170, tables, extensions, size);
        }
        ArrangeOverview();

        var recentQueries = new StackPanel { Spacing = 2 };
        var emptyHost = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, Visibility = Visibility.Collapsed };
        var insightsHost = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, Visibility = Visibility.Collapsed };
        DatabaseInsights? insights = null;
        Guid? insightsSession = null;

        void RenderRecentQueries()
        {
            recentQueries.Children.Clear();
            var profileId = db?.Profile.Id;
            foreach (var entry in history.Where(entry => entry.MatchesScope(profileId)).OrderByDescending(q => q.At).Take(5))
            {
                // Preview the statement itself: leading "--" comment lines only add noise.
                var lines = entry.Sql.Split('\n', '\r').SkipWhile(line => line.TrimStart().StartsWith("--", StringComparison.Ordinal) || line.Trim().Length == 0);
                string sql = string.Join(" ", string.Join(" ", lines).Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries));
                if (sql.Length == 0) sql = string.Join(" ", entry.Sql.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries));
                var first = Text(sql.Length > 90 ? sql[..90] + "…" : sql, 13); first.FontFamily = Trail.Mono; first.FontSize = 12.5; first.TextWrapping = TextWrapping.NoWrap; first.TextTrimming = TextTrimming.CharacterEllipsis;
                var second = Muted(HistoryDetail(entry), 12); second.TextWrapping = TextWrapping.NoWrap; second.TextTrimming = TextTrimming.CharacterEllipsis;
                var text = new StackPanel { Spacing = 1 }; text.Children.Add(first); text.Children.Add(second);
                recentQueries.Children.Add(FlatButton(text, "Open query from history", () => OpenSqlDraft("From history", entry.Sql), 8, new Thickness(10, 7, 10, 8)));
            }
            if (recentQueries.Children.Count == 0) recentQueries.Children.Add(Muted("Queries you run on this connection will appear here.", 13));
        }

        async Task LoadOverview()
        {
            var active = db;
            if (active == null) { overview.Visibility = Visibility.Collapsed; homeOverviewSession = null; vectorColumns = 0; return; }
            if (homeOverviewSession == active.SessionIdentity) return;
            homeOverviewSession = active.SessionIdentity; vectorColumns = 0;
            // Skeleton tiles hold the place while PostgreSQL answers.
            showingVectors = null; (overview.Content as Panel)?.Children.Clear(); overview.Content = Flow(170, Enumerable.Range(0, 4).Select(_ => (FrameworkElement)Surface(Fluent.SkeletonValue(), 16)).ToArray()); overview.Visibility = Visibility.Visible;
            try
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(20));
                var facts = await active.Overview(timeout.Token);
                if (!ReferenceEquals(active, db)) return;
                setTables(facts.Tables.ToString("N0"), "in " + facts.Database); setVectors(facts.VectorColumns.ToString("N0"), facts.VectorColumns == 0 ? "none yet" : "ready to explore");
                vectorColumns = facts.VectorColumns; showingVectors = null; ArrangeOverview();
                setExtensions(facts.Extensions.ToString("N0"), "installed"); setSize(facts.Size, "PostgreSQL " + facts.Version.Split(' ')[0]);
                header.Set(active.Profile.Host, facts.Database, "Database", $"{facts.Tables:N0} tables · {facts.Size}");
                overview.Visibility = Visibility.Visible;
            }
            // The overview is a convenience; a role without these privileges still gets a working page.
            catch { if (ReferenceEquals(active, db)) { overview.Visibility = Visibility.Collapsed; showingVectors = null; ArrangeOverview(); } }
        }

        void RenderInsights()
        {
            var active = db;
            if (active == null || insightsSession != active.SessionIdentity) { insightsHost.Visibility = Visibility.Collapsed; return; }
            if (insights == null)
            {
                insightsHost.Content = Stack(Eyebrow("In this database"), Flow(330, Enumerable.Range(0, 3).Select(_ => (FrameworkElement)Surface(Fluent.Skeleton(.5, .95, .8, .9, .6), 18)).ToArray()));
                insightsHost.Visibility = Visibility.Visible; return;
            }
            var cards = new List<FrameworkElement>();
            FrameworkElement tablesBody = insights.LargestTables.Count == 0
                ? Muted("No tables are visible to this role yet.", 13)
                : Bars(insights.LargestTables.Select(table => Bar(table.Schema + "." + table.Name, table.Bytes, table.Size, $"about {table.Rows:N0} rows",
                    async () => { if (relations.FirstOrDefault(r => r.Schema == table.Schema && r.Name == table.Name) is { } relation) await OpenRelation(relation); })).ToList(), Tone.Good);
            cards.Add(Surface(Stack(Display("Largest tables", 17), Muted("Total size, including indexes and TOAST. Select one to open it.", 12), tablesBody), 18));

            string since = insights.StatsReset == null ? "since statistics were last reset" : "since statistics were reset on " + insights.StatsReset;
            FrameworkElement idleBody = insights.IdleIndexes.Count == 0
                ? Muted("Every non-unique index has been scanned " + since + ".", 13)
                : MiniTable(["Index", "Table", "Size"], insights.IdleIndexes.Select(index => new[] { index.Index, index.Schema + "." + index.Table, index.Size }), [1.4, 1.2, .6]);
            cards.Add(Surface(Stack(Display("Indexes never scanned", 17), Muted("Non-unique indexes with zero scans " + since + ". A new or rarely used index also shows up here, so check before dropping one.", 12), idleBody), 18));

            if (ExtensionListIsCurrent)
            {
                var installed = extensionStates.Where(e => e.Installed).ToList();
                var manage = Button("Manage extensions", (_, _) => Navigate("Extensions"));
                cards.Add(Surface(Stack(Display("Installed extensions", 17), Muted($"{installed.Count} in this database. Those with their own page are in the sidebar.", 12),
                    MiniTable(["Extension", "Version", "Page"], installed.Take(8).Select(e => new[] { e.Title, e.InstalledVersion ?? "", PgExtensions.PageKey(e) is { } key ? PgExtensions.Pages.First(p => p.Key == key).Label : "–" }), [1.4, .7, 1]),
                    manage), 18));
            }
            cards.Add(Surface(Stack(Display("Recent queries", 17), recentQueries), 18));
            insightsHost.Content = Stack(Eyebrow("In this database"), Fluent.Stagger(Flow(330, cards.ToArray())));
            insightsHost.Visibility = Visibility.Visible;
        }

        async Task LoadInsights()
        {
            var active = db;
            if (active == null) { insights = null; insightsSession = null; RenderInsights(); return; }
            if (insightsSession == active.SessionIdentity) { RenderInsights(); return; }
            insightsSession = active.SessionIdentity; insights = null; RenderInsights();
            try
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(20));
                var loaded = await active.Insights(timeout.Token);
                if (!ReferenceEquals(active, db)) return;
                insights = loaded; RenderInsights();
            }
            // These summaries are a convenience; a role without access to the statistics views still gets a working page.
            catch { }
        }

        refreshOverview = () =>
        {
            if (currentRoute != "Overview") return;
            emptyHost.Visibility = db is null ? Visibility.Visible : Visibility.Collapsed;
            if (db is null) { header.Set("", "Overview", null, ""); emptyHost.Content = EmptyState("10-offline", "No database connected", "Connect to PostgreSQL to see its tables, sizes, index use and extensions.", PrimaryButton("New connection", NewConnectionClick)); }
            RenderRecentQueries(); ArrangeOverview(); _ = LoadOverview(); _ = LoadInsights();
        };
        var body = new StackPanel { Spacing = 18, Padding = new Thickness(0, 0, 12, 12) };
        body.Children.Add(overview); body.Children.Add(insightsHost); body.Children.Add(emptyHost);
        var scroll = new ScrollViewer { Content = body, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        var page = new Grid { RowSpacing = 18 };
        page.RowDefinitions.Add(new() { Height = GridLength.Auto });
        page.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        page.Children.Add(header.Root);
        Grid.SetRow(scroll, 1); page.Children.Add(scroll);
        return page;
    }
}
