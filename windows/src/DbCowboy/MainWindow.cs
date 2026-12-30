using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.System;
namespace DbCowboy;

public sealed partial class MainWindow : Window
{
    readonly Grid root = new() { RequestedTheme = ElementTheme.Default };
    readonly TextBlock status = Text("Ready · connect to Postgres", 12);
    readonly InfoBar feedback = new() { IsOpen = false, IsClosable = true };
    readonly InfoBar storageNotice = new() { IsOpen = false, IsClosable = true, Severity = InfoBarSeverity.Warning };
    readonly ComboBox connections = new() { PlaceholderText = "Choose a connection", HorizontalAlignment = HorizontalAlignment.Stretch, DisplayMemberPath = "Name" };
    readonly TextBox filter = new() { PlaceholderText = "Tables, views, functions…" };
    readonly TabView queryTabs = InterfaceTabs.Apply(new TabView { IsAddTabButtonVisible = true, TabWidthMode = TabViewWidthMode.SizeToContent, CanDragTabs = true, CanReorderTabs = true, AllowDropTabs = true },TabPresentation.Document);
    readonly List<QueryTab> queries = [];
    QueryTab ActiveQuery => queryTabs.SelectedItem is TabViewItem item ? queries.First(q => q.Item == item) : queries[0];
    SqlEditor editor => ActiveQuery.Editor;
    ResultGrid results => ActiveQuery.Results;
    readonly CheckBox sqlReadOnly = new() { Content = "Read-only SQL", IsChecked = true, VerticalAlignment = VerticalAlignment.Center };
    readonly CheckBox enableRowEdits = new() { Content = "Row edits", IsChecked = false, VerticalAlignment = VerticalAlignment.Center };
    Button? applyChangesButton, discardChangesButton;
    readonly ResultGrid tableGrid = new(), columnsGrid = new(), indexesGrid = new(), foreignKeysGrid = new(), activityGrid = new();
    readonly TextBlock pageSummary = Text("Open a table from the explorer", 12), changeSummary = Text("No pending changes", 12);
    readonly RelationshipView relationships = new();
    readonly List<PendingChange> pendingChanges = [];
    List<ColumnInfo> currentColumns = []; List<ForeignKeyInfo> foreignKeys = []; List<Completion> completionCatalog = [];
    readonly ComboBox vectorColumn = new() { PlaceholderText = "Dense vector column", MinWidth = 300 }, metric = new() { ItemsSource = new[] { "Cosine", "L2 distance", "Negative inner product" }, SelectedIndex = 0 };
    readonly TextBox vectorInput = new() { PlaceholderText = "Vector array or selected map point", Text = "[0.1,0.2,0.3]", MinWidth = 230 }, vectorDetails = new() { IsReadOnly = true, TextWrapping = TextWrapping.Wrap, AcceptsReturn = true, Text = "Choose a vector column to inspect it. Projections are computed on this computer from the vectors the database returns." };
    readonly Canvas map = new() { Background = new SolidColorBrush(Windows.UI.Color.FromArgb(16, 100, 140, 170)) };
    readonly TextBlock mapCaption = Text("Select a vector column to begin", 12);
    readonly ListView historyList = new() { DisplayMemberPath = "Sql", SelectionMode = ListViewSelectionMode.Single };
    readonly TextBox historySearch = new() { PlaceholderText = "Search query history", Width = 260 };
    readonly ProgressBar progress = new() { IsIndeterminate = true, Visibility = Visibility.Collapsed, Height = 2 };
    readonly Dictionary<string, FrameworkElement> pages = []; readonly Dictionary<Guid, string> passwords = [];
    List<Profile> profiles = []; List<Relation> relations = []; List<QueryLog> history = []; Db? db; CancellationTokenSource? operation; Relation? current; int page; List<string> keys = []; List<PointData> points = []; Projection? projection;
    readonly Button run, cancel, connect; bool dialogOpen, restoringWorkspace; WorkspaceState workspace = new(); readonly DispatcherTimer autosave = new() { Interval = TimeSpan.FromSeconds(2) };
    sealed record PointData(string Metadata, double[] Values);
    static TextBlock Text(string text, double size = 14)
    {
        var label = new TextBlock { Text = text, FontSize = size <= 13 ? size + 1 : size, TextWrapping = TextWrapping.Wrap };
        return Themed(label, (target, dark) => target.Foreground = HighContrast
            ? SystemText() : new SolidColorBrush(SurveyPalette.Color(BrandUi.Palette(dark).Ink)));
    }
    static Button Button(string text, RoutedEventHandler? handler = null, bool accent = false) { var b = new Button { Content = text, Padding = new Thickness(13, 7, 13, 7), VerticalAlignment = VerticalAlignment.Center }; if (handler is not null) b.Click += handler; if (accent) { b.Style = (Style)Application.Current.Resources["AccentButtonStyle"]; BrandAccent(b); } return b; }
    static StackPanel Row(params UIElement[] items) { var p = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 }; foreach (var i in items) p.Children.Add(i); return p; }
    static StackPanel Stack(params UIElement[] items) { var p = new StackPanel { Spacing = 10 }; foreach (var i in items) p.Children.Add(i); return p; }
    static ScrollViewer ScrollTools(FrameworkElement content) => new() { Content = content, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled };
    public MainWindow()
    {
        Title = "DB Cowboy"; Content = root;
        // Each file loads on its own: one that cannot be read is kept as it is and never overwritten this session.
        var unreadable = new List<UnreadableFile>();
        profiles = Store.Load<List<Profile>>(Store.ConnectionsFile, unreadable) ?? [];
        history = Store.Load<List<QueryLog>>(Store.HistoryFile, unreadable) ?? [];
        workspace = Store.Load<WorkspaceState>(WorkspaceState.File, unreadable) ?? new();
        engineConnections = Store.Load<List<EngineConnection>>(EngineConnections.ConnectionsFile, unreadable) ?? [];
        // Retired palettes (Blueprint, Canyon Clay, Midnight Transit) follow the system from now on.
        var chosenAppearance = SurveyPalette.ParsePreference(workspace.Preferences.Theme);
        if (workspace.Preferences.Theme is { } savedTheme && savedTheme != chosenAppearance.ToString())
            workspace.Preferences = workspace.Preferences with { Theme = chosenAppearance.ToString() };
        ApplyAppearance(chosenAppearance);
        Fluent.ReducedMotion = () => workspace.Preferences.ReducedMotion;
        RestorePlacement(); TrackPlacement(); Fluent.FollowContrast(root, ApplyAccentTheme);
        ApplyAccentTheme();root.ActualThemeChanged+=(_,_)=>ApplyAccentTheme();root.Loaded+=(_,_)=>ApplyAccentTheme();
        root.RowDefinitions.Add(new() { Height = GridLength.Auto }); root.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        WatchSystemAppearance();
        root.Children.Add(BuildTitleBar());
        connect = Button("Connect", ConnectClick, true);
        run = Button("Run", RunClick, true); cancel = Button("Cancel", (_, _) => operation?.Cancel()); cancel.IsEnabled = false;
        var footer = BuildStatusStrip();
        BuildPostgresSidebar();
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(queryTabs, "SQL tabs");
        // The SQL command bar and editor view are built in MainWindow.QueryWorkspace.cs.
        pages["Query"] = BuildSqlEditorView();
        queryTabs.TabItemsChanged += (_,_) => { SaveWorkspaceSoon(); RenderTabs(); };
        queryTabs.AddTabButtonClick += (_, _) => AddQuery(); queryTabs.TabCloseRequested += async (_, e) => await CloseQuery(e.Tab);
        queryTabs.SelectionChanged += (_, _) => { SaveWorkspaceSoon(); RenderTabs(); };
        applyChangesButton = Button("Review & apply", ApplyChangesClick, true); discardChangesButton = Button("Discard", DiscardChangesClick); applyChangesButton.IsEnabled = discardChangesButton.IsEnabled = false;
        // The Tables page, including its paging and staging bar, is built in MainWindow.TableWorkspace.cs.
        pages["Table"] = BuildTableWorkspace();
        relationships.OpenRelation += async relation => await OpenRelation(relation, showRows: true);
        tableGrid.FollowReference += FollowForeignKey;
        pages["Vector lab"] = BuildVectorLab();
        // The Activity page is built in MainWindow.Activity.cs.
        pages["Activity"] = BuildActivityPage();
        pages["Home"] = BrandHome();
        pages["Overview"] = BuildDatabaseOverview();
        pages["Connections"]=BuildConnectionLibrary();
        pages["Extensions"]=BuildExtensions();
        pages[MongoRoute] = BuildMongoWorkspace();
        pages[RedisRoute] = BuildRedisWorkspace();
        pages[SqliteRoute] = BuildSqliteWorkspace();
        pages[MySqlRoute] = BuildMySqlWorkspace();
        pages[ArangoRoute] = BuildArangoWorkspace();
        pages[CqlRoute] = BuildCqlWorkspace();
        pages[ExtensionViewPage] = BuildExtensionViewPage();
        pages["Query"] = BuildQueryWorkspace(pages["Query"]);
        foreach (var view in pages.Values) { view.Visibility = Visibility.Collapsed; pageHost.Children.Add(view); }
        var shell = BuildShell(footer);
        Grid.SetRow(shell, 1); root.Children.Add(shell);
        ShowUnreadableFiles(unreadable);
        ShowPage("Home");
        BrandUi.WhenTypingSettles(filter, RenderObjects);
        tableGrid.Inspect += InspectCell;
        root.KeyboardAccelerators.Add(Shortcut(VirtualKey.Enter, VirtualKeyModifiers.Control, () =>
        {
            if (currentRoute == MongoRoute) runMongoQuery?.Invoke();
            else if (currentRoute == RedisRoute) scanRedisKeys?.Invoke();
            else if (currentRoute == SqliteRoute) runSqliteQuery?.Invoke();
            else if (currentRoute == MySqlRoute) runMySqlQuery?.Invoke();
            else if (currentRoute == ArangoRoute) runArangoBrowse?.Invoke();
            else if (currentRoute == CqlRoute) runCqlQuery?.Invoke();
            else RunClick(this, new());
        }));
        root.KeyboardAccelerators.Add(Shortcut(VirtualKey.Enter, VirtualKeyModifiers.Control | VirtualKeyModifiers.Shift, () =>
        {
            if (!IsEngineRoute(currentRoute)) RunAllClick(this, new());
        }));
        root.KeyboardAccelerators.Add(Shortcut(VirtualKey.K, VirtualKeyModifiers.Control, FocusTitleSearch));
        root.KeyboardAccelerators.Add(Shortcut(VirtualKey.T, VirtualKeyModifiers.Control, () => { Navigate("Query"); AddQuery(); }));
        root.KeyboardAccelerators.Add(Shortcut(VirtualKey.Escape, VirtualKeyModifiers.None, () => RouteOperation(currentRoute)?.Cancel()));
        autosave.Tick += (_, _) => { autosave.Stop(); SaveWorkspace(); }; LoadWorkspace(null); RefreshProfiles(); FilterHistory();
        if (Environment.GetCommandLineArgs().Contains("--integration-ui")) { var fixture = new Profile { Id = Guid.Parse("243816d0-aea0-4f06-bce8-e57a33873d53"), Name = "Cowboy lab / Docker", Host = "127.0.0.1", Port = 55439, Database = "cowboy_test", Username = "postgres", Ssl = "Disable", ReadOnly = true }; profiles = [fixture]; passwords[fixture.Id] = ""; RefreshProfiles(fixture); root.Loaded += (_, _) => ConnectClick(this, new()); }
        ScreenTour.Attach(this);
        // Closing: let a running operation cancel first, and never drop staged row changes silently.
        AppWindow.Closing += async (_, e) =>
        {
            if (mongoOperation is not null) { mongoOperation.Cancel(); e.Cancel = true; status.Text = "Stopping MongoDB operation. Close again after it completes."; return; }
            if (redisOperation is not null) { redisOperation.Cancel(); e.Cancel = true; status.Text = "Stopping Redis operation. Close again after it completes."; return; }
            if (sqliteOperation is not null) { sqliteOperation.Cancel(); e.Cancel = true; status.Text = "Stopping SQLite operation. Close again after it completes."; return; }
            if (mySqlOperation is not null) { mySqlOperation.Cancel(); e.Cancel = true; status.Text = "Stopping SQL operation. Close again after it completes."; return; }
            if (arangoOperation is not null) { arangoOperation.Cancel(); e.Cancel = true; status.Text = "Stopping ArangoDB operation. Close again after it completes."; return; }
            if (cqlOperation is not null) { cqlOperation.Cancel(); e.Cancel = true; status.Text = "Stopping CQL operation. Close again after it completes."; return; }
            if (operation != null) { operation.Cancel(); e.Cancel = true; status.Text = "Cancelling operation. Close again after it completes."; return; }
            if (pendingChanges.Count > 0 || EngineChangesPending || DocumentChangesPending || RedisEditsPending) { e.Cancel = true; await Notice("Pending changes", "Apply or discard staged row changes before closing."); return; }
            SaveWorkspace();
            mongoSession?.Dispose();
            redisSession?.Dispose();
            if (db != null) await db.DisposeAsync();
        };
    }
    KeyboardAccelerator Shortcut(VirtualKey key, VirtualKeyModifiers modifiers, Action action) { var a = new KeyboardAccelerator { Key = key, Modifiers = modifiers }; a.Invoked += (_, e) => { e.Handled = true; action(); }; return a; }
    void ShowPage(string name)
    {
        bool extensionModeChanged = (currentRoute == "Extensions") != (name == "Extensions");
        currentRoute=name;
        if (extensionModeChanged) RefreshExtensionChangeControls();
        if(name == "Extensions" && db?.SessionIdentity != extensionSession) _ = reloadExtensions?.Invoke();
        if(name == "Home") refreshHome?.Invoke();
        if(name == "Connections") RenderConnectionLibrary();
        if(name == "Overview") refreshOverview?.Invoke();
        if(name is "Query" or "Table" or "Vector lab" or "Activity")lastWorkspacePage=name;
        // Pages other than SQL and tables become tabs of the PostgreSQL workspace while they are open.
        string pageRoute = name == ExtensionViewPage && currentExtensionKey != null ? ExtensionRoute(currentExtensionKey) : name;
        if (pageRoute is "Overview" or "Activity" or "Extensions" or VectorLabRoute || pageRoute.StartsWith(ExtensionRoutePrefix))
            if (!openPages.Contains(pageRoute)) openPages.Add(pageRoute);
        bool changed=pages[name].Visibility!=Visibility.Visible;
        foreach(var view in pages)view.Value.Visibility=view.Key==name?Visibility.Visible:Visibility.Collapsed;
        // Home and the SQL editor run edge to edge; object pages sit inside the standard page margin.
        pageHost.Padding = name is "Home" or "Query" ? new Thickness(0) : new Thickness(24, 20, 24, 16);
        RefreshShell();
        if(changed)Fluent.PageIn(pages[name],Fluent.PageMotion.Entrance);
    }
    /// <summary>
    /// Opens a page by its route key. Routes that depend on an installed extension ("Vector lab", "ext:…")
    /// only open while that extension is in the connected database.
    /// </summary>
    void Navigate(string name)
    {
        if (name == "Structure") { selectTableView?.Invoke(1); name = "Table"; }
        pendingRoute = null;
        if (!RouteAvailable(name))
        {
            // Right after connecting the extension list is still on its way: remember the request and
            // open SQL meanwhile. RebuildDatabaseNavigation honours it if the page turns out to exist.
            bool listPending = db != null && !ExtensionListIsCurrent && extensionFailedSession != db.SessionIdentity;
            if (!listPending) return;
            pendingRoute = name; name = "Query";
        }
        if (name.StartsWith(ExtensionRoutePrefix)) { showExtensionPage?.Invoke(name[ExtensionRoutePrefix.Length..]); ShowPage(ExtensionViewPage); }
        else if (pages.ContainsKey(name)) ShowPage(name);
    }
}
