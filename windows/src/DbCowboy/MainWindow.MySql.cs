using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using MySqlConnector;

namespace DbCowboy;

public sealed partial class MainWindow
{
    const string MySqlRoute = "MySQL and MariaDB";
    MySqlWorkspace? mySqlSession;
    string mySqlEngine = "MySQL / MariaDB";
    CancellationTokenSource? mySqlOperation;
    Action? runMySqlQuery;

    FrameworkElement BuildMySqlWorkspace()
    {
        var endpoint = new PasswordBox
        {
            Header = "Connection URI", PlaceholderText = "mysql://user@localhost:3306/warehouse", MinWidth = 340
        };
        var connect = Button("Connect", accent: true);
        var disconnect = Button("Disconnect");
        var refresh = Button("Refresh schema");
        var schema = new ListView { SelectionMode = ListViewSelectionMode.Single };
        AutomationProperties.SetName(schema, "MySQL and MariaDB tables and views");
        var editor = new EngineQueryEditor("mysql", SqlDialect.MySql.Language, "MySQL query", height: 120);
        var output = new ResultGrid
        {
            InitialTitle = "SQL workspace", InitialMessage = "Choose a table in the sidebar or run a SELECT query."
        };
        var header = ObjectHeader("mysql");
        var heading = Text("Results", 15);
        var versionPair = new ComboBox { Header = "Row comparison", MinWidth = 230 };
        var comparison = new ResultGrid { Height = 160, InitialTitle = "Changed columns" };
        output.Inspect += InspectCell;
        comparison.Inspect += InspectCell;
        var (chartHost, chartToggle) = ChartableResults(output, "MySQL");
        var planView = new PlanStepsView { Visibility = Visibility.Collapsed };
        var comparisonNote = Text("", 12);
        var comparisonPanel = Stack(versionPair, comparisonNote, comparison);
        comparisonPanel.Visibility = Visibility.Collapsed;
        MySqlWorkspace.History? historySnapshot = null;
        var identity = Text("Disconnected", 13);
        var notice = Text("Enter a MySQL or MariaDB connection URI.", 13);
        notice.Name = "MySqlWorkspaceNotice";
        var browse = Button("Rows");
        var columns = Button("Columns");
        var indexes = Button("Indexes");
        var foreignKeys = Button("Foreign keys");
        var history = Button("Version history");
        var previous = Button("Previous page");
        var next = Button("Next page");
        var run = Button("Run", accent: true);
        var plan = Button("Explain plan");
        var digests = Button("Statement digests");
        var cancel = Button("Cancel");
        var copyCsv = Button("Copy CSV");
        var export = Button("Export visible rows");
        int page = 0;
        bool changingRelations = false, paging = false, more = false;

        ServerPane server = null!;
        Button? healthOpen = null, pluginsOpen = null, searchOpen = null;
        Action? hidePlugins = null, hideSearch = null;
        Func<Grid>? pluginsOver = null;
        Action? hideHealth = null;
        MySqlExtraPanes? extraPanes = null;
        // Reviewed row edits (README, MySQL and MariaDB): the browsed rows' keys, read beside the grid.
        EngineEditBar? edits = null;
        IReadOnlyDictionary<DataRow, object?[]>? rowKeys = null;

        void ShowResult(DataTable table)
        {
            server?.Hide();
            hideHealth?.Invoke();
            hidePlugins?.Invoke();
            hideSearch?.Invoke();
            extraPanes?.Hide();
            historySnapshot = null;
            comparisonPanel.Visibility = Visibility.Collapsed;
            versionPair.ItemsSource = null;
            comparison.Show(new DataTable());
            planView.Visibility = Visibility.Collapsed;
            chartHost.Visibility = Visibility.Visible;
            rowKeys = null;
            output.Show(table);
        }

        versionPair.SelectionChanged += (_, _) =>
        {
            var selectedIndex = versionPair.SelectedIndex;
            if (historySnapshot is not { } snapshot || selectedIndex < 0 || selectedIndex >= snapshot.Pairs.Count) return;
            var differences = snapshot.Difference(snapshot.Pairs[selectedIndex]);
            comparison.Show(differences);
            comparisonNote.Text = differences.Rows.Count == 0 ? "No data columns changed." : "";
        };

        void Controls()
        {
            bool idle = mySqlOperation is null, connected = mySqlSession is not null;
            bool selected = connected && schema.SelectedItem is MySqlWorkspace.Relation;
            endpoint.IsEnabled = idle;
            connect.Content = connected ? "Switch connection" : "Connect";
            connect.IsEnabled = idle && !string.IsNullOrWhiteSpace(endpoint.Password);
            disconnect.IsEnabled = refresh.IsEnabled = schema.IsEnabled = digests.IsEnabled = idle && connected;
            if (server is not null) server.Open.IsEnabled = idle && connected;
            if (healthOpen is not null) healthOpen.IsEnabled = idle && connected;
            if (pluginsOpen is not null) pluginsOpen.IsEnabled = idle && connected;
            if (searchOpen is not null) searchOpen.IsEnabled = idle && connected;
            foreach (var open in extraPanes?.Opens ?? []) open.IsEnabled = idle && connected;
            editor.IsEnabled = idle && connected;
            browse.IsEnabled = columns.IsEnabled = idle && selected;
            indexes.IsEnabled = foreignKeys.IsEnabled = idle && connected && schema.SelectedItem is MySqlWorkspace.Relation { HasTableMetadata: true };
            var versioned = connected && schema.SelectedItem is MySqlWorkspace.Relation { HasVersionHistory: true };
            history.Visibility = versioned ? Visibility.Visible : Visibility.Collapsed;
            history.IsEnabled = idle && versioned;
            versionPair.IsEnabled = idle && historySnapshot is { Pairs.Count: > 0 };
            previous.IsEnabled = idle && selected && paging && page > 0;
            next.IsEnabled = idle && selected && paging && more;
            run.IsEnabled = plan.IsEnabled = idle && connected && !string.IsNullOrWhiteSpace(editor.Text);
            cancel.Visibility = idle ? Visibility.Collapsed : Visibility.Visible;
            copyCsv.IsEnabled = idle && output.Table is { Columns.Count: > 0 };
            export.IsEnabled = copyCsv.IsEnabled;
            var relation = schema.SelectedItem as MySqlWorkspace.Relation;
            header.Set(mySqlSession?.Identity ?? "", relation?.Name ?? (connected ? mySqlEngine : "MySQL · MariaDB"),
                relation is null ? null : relation.Kind.Contains("VIEW", StringComparison.OrdinalIgnoreCase) ? "View" : "Table",
                relation is null ? (connected ? notice.Text : "Not connected") : heading.Text.Replace(relation.Name + " · ", ""));
            edits?.Refresh();
            RefreshShell();
        }

        void ShowSchema(MySqlWorkspace.Overview catalog)
        {
            var previousName = (schema.SelectedItem as MySqlWorkspace.Relation)?.Name;
            changingRelations = true;
            schema.ItemsSource = catalog.Relations;
            schema.SelectedItem = catalog.Relations.FirstOrDefault(relation => relation.Name == previousName);
            changingRelations = false;
            mySqlEngine = catalog.Engine;
            editor.Catalog = catalog.Relations.Select(item => new Completion(item.Name, item.Name,
                item.Kind.Contains("VIEW", StringComparison.OrdinalIgnoreCase) ? "View" : "Table")).ToList();
            identity.Text = $"{catalog.Engine} · {mySqlSession!.Identity}";
            notice.Text = $"{catalog.Relations.Count:N0} tables and views · {catalog.Version}";
            paging = more = false;
            heading.Text = "Results";
            ShowResult(new DataTable());
            RefreshShell();
        }

        async Task Work(string message, Func<CancellationToken, Task> operation, int seconds = 20)
        {
            if (mySqlOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            mySqlOperation = token;
            notice.Text = message;
            Controls();
            try { await operation(token.Token); }
            catch (OperationCanceledException) { notice.Text = "SQL operation stopped."; }
            catch (MySqlException ex) when (ex.Number is 1044 or 1045 or 1049)
            { notice.Text = "Check the database name, credentials, and permissions."; }
            catch (MySqlException ex) when (ex.Number is 1064 or 1146 or 1054)
            { notice.Text = ex.Message; }
            catch (MySqlException) { notice.Text = "Could not complete the read. Check the endpoint, TLS, and database permissions."; }
            catch (ArgumentException ex) { notice.Text = ex.Message; }
            catch (InvalidOperationException ex) { notice.Text = ex.Message; }
            finally
            {
                mySqlOperation = null;
                Controls();
            }
        }

        Task ReadTable(int target, bool showStructure) => Work(showStructure ? "Reading columns…" : "Reading rows…", async token =>
        {
            if (mySqlSession is not { } session || schema.SelectedItem is not MySqlWorkspace.Relation relation) return;
            var result = showStructure ? await session.Structure(relation, token) : await session.Browse(relation, target, token);
            token.ThrowIfCancellationRequested();
            ShowResult(result.Table);
            rowKeys = showStructure ? null : result.Keys;
            page = target;
            paging = !showStructure;
            more = result.More;
            heading.Text = showStructure ? $"{relation.Name} · Columns" : $"{relation.Name} · Page {page + 1:N0}";
            notice.Text = $"{result.Table.Rows.Count:N0} {(showStructure ? "columns" : "rows")}" + (result.More ? " · Preview limited" : "");
        });

        Task ShowMetadata(string title, string empty, string units,
            Func<MySqlWorkspace, MySqlWorkspace.Relation, CancellationToken, Task<MySqlWorkspace.Result>> read) =>
            Work($"Reading {title.ToLowerInvariant()}…", async token =>
            {
                if (mySqlSession is not { } session || schema.SelectedItem is not MySqlWorkspace.Relation { HasTableMetadata: true } relation) return;
                var result = await read(session, relation, token);
                token.ThrowIfCancellationRequested();
                paging = more = false;
                heading.Text = $"{relation.Name} · {title}";
                ShowResult(result.Table);
                notice.Text = result.Table.Rows.Count == 0 ? empty : $"{result.Table.Rows.Count:N0} {units}" + (result.More ? " · Preview limited" : "");
            });

        Task Query(bool explain) => Work(explain ? "Planning query…" : "Running query…", async token =>
        {
            if (mySqlSession is not { } session || string.IsNullOrWhiteSpace(editor.Text)) return;
            var text = editor.Text;
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var result = await session.Query(text, explain, token);
            token.ThrowIfCancellationRequested();
            if (!explain) editor.Record(text, "", result.Table.Rows.Count, clock.ElapsedMilliseconds);
            paging = false;
            ShowResult(result.Table);
            heading.Text = explain ? "Query plan" : "Query results";
            notice.Text = $"{result.Table.Rows.Count:N0} rows" + (result.More ? " · Preview limited" : "");
            if (explain && result.Table.Rows.Count > 0 && result.Table.Rows[0][0] is string json)
            {
                try
                {
                    var steps = PlanSteps.MySql(json);
                    planView.Show(steps, PlanSteps.Summary(steps));
                    planView.Visibility = Visibility.Visible;
                    chartHost.Visibility = Visibility.Collapsed;
                    notice.Text = $"Plan with {steps.Count:N0} steps" + (steps.Any(step => step.FullScan) ? " · includes a full table scan" : "");
                }
                catch (System.Text.Json.JsonException) { }
            }
        });

        var results = new Grid { RowSpacing = 12 };
        results.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        results.RowDefinitions.Add(new() { Height = GridLength.Auto });
        results.Children.Add(chartHost);
        results.Children.Add(planView);
        Grid.SetRow(comparisonPanel, 1); results.Children.Add(comparisonPanel);
        server = new ServerPane(results, "MySQL and MariaDB");
        Task ReadServer() => Work("Reading server status…", async token =>
        {
            if (mySqlSession is not { } current) return;
            var overview = await current.ServerStatus(token);
            token.ThrowIfCancellationRequested();
            extraPanes?.Hide();
            server.Show(overview);
            notice.Text = $"MySQL server · {overview.Activity.Rows.Count:N0} active";
        });
        server.Open.Click += async (_, _) => await ReadServer();
        server.RefreshRequested += async () => await ReadServer();
        server.Activity.Inspect += InspectCell;

        // Health: statement digests, full scans, unused and redundant indexes, table I/O, lock waits and the latest
        // deadlock, from the server's own instrumentation (README, MySQL and MariaDB health).
        var health = new InsightPane(server.Over(), "Health", "Show the MySQL or MariaDB server's health",
            "The slowest statements, full scans, unused and redundant indexes, lock waits and the latest deadlock");
        healthOpen = health.Open;
        hideHealth = health.Hide;
        MySqlHealth.Reading? healthReading = null;
        Task ReadHealth() => Work("Reading server health…", async token =>
        {
            if (mySqlSession is not { } current) return;
            var reading = await current.Health(token);
            token.ThrowIfCancellationRequested();
            healthReading = reading;
            extraPanes?.Hide();
            health.Show(MySqlHealth.Report(reading));
            notice.Text = reading.PerformanceSchema ? $"{reading.Digests?.Count ?? 0:N0} statement digests read" : "performance_schema is off on this server";
        });
        health.Open.Click += async (_, _) => await ReadHealth();
        // Plugins: the MySQL and MariaDB equivalent of extensions (README, MySQL plugins).
        var plugins = new InsightPane(health.Over(), "Plugins", "Show the MySQL or MariaDB server's plugins, storage engines and components",
            "Every plugin with its type and status; on MariaDB also the plugins available to install");
        pluginsOpen = plugins.Open;
        hidePlugins = plugins.Hide;
        Task ReadPlugins() => Work("Reading plugins…", async token =>
        {
            if (mySqlSession is not { } current) return;
            var reading = await current.Plugins(token);
            token.ThrowIfCancellationRequested();
            extraPanes?.Hide();
            plugins.Show(MySqlPlugins.Report(reading));
            notice.Text = $"{reading.Plugins.Count:N0} plugins listed";
        });
        plugins.Open.Click += async (_, _) => await ReadPlugins();
        plugins.RefreshRequested += async () => await ReadPlugins();
        // Search: FULLTEXT indexes with MATCH … AGAINST, and vector columns with VEC_DISTANCE on MariaDB (README, MySQL search).
        var searchTarget = new ComboBox { Header = "Full-text index or vector column", MinWidth = 260 };
        var searchText = new TextBox { Header = "Words or vector", PlaceholderText = "parcel shipment   or   [0.1, 0.2, 0.3]", MinWidth = 300 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(runSearch, "Run the search");
        var search = new InsightPane(plugins.Over(), "Search", "Search this database's FULLTEXT indexes and vector columns",
            "FULLTEXT indexes searched with MATCH … AGAINST, and VECTOR columns with their nearest rows on MariaDB",
            Row(searchTarget, searchText, runSearch));
        searchOpen = search.Open;
        hideSearch = search.Hide;
        Task RunSearch(bool run) => Work(run ? "Searching…" : "Reading full-text indexes and vector columns…", async token =>
        {
            if (mySqlSession is not { } current) return;
            var reading = await current.SearchTargets(token);
            token.ThrowIfCancellationRequested();
            var chosen = searchTarget.SelectedItem as string;
            var names = reading.FullTexts.Select(MySqlSearch.TargetName).Concat(reading.Vectors.Select(MySqlSearch.TargetName)).ToList();
            searchTarget.ItemsSource = names;
            searchTarget.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            if (run && searchTarget.SelectedItem is string target && !string.IsNullOrWhiteSpace(searchText.Text))
            {
                if (reading.FullTexts.FirstOrDefault(f => MySqlSearch.TargetName(f) == target) is { } fullText)
                    found = await current.SearchFullText(fullText, reading.Keys.TryGetValue(fullText.Table, out var key) ? key : [], searchText.Text, SearchHits.DefaultLimit, token);
                else if (reading.Vectors.FirstOrDefault(v => MySqlSearch.TargetName(v) == target) is { } column)
                    found = await current.SearchVector(reading, column, searchText.Text, SearchHits.DefaultLimit, token);
            }
            token.ThrowIfCancellationRequested();
            extraPanes?.Hide();
            search.Show(MySqlSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{reading.FullTexts.Count:N0} full-text indexes · {reading.Vectors.Count:N0} vector columns" : $"{found.Hits.Count:N0} results from {found.Target}";
        });
        search.Open.Click += async (_, _) => await RunSearch(false);
        search.RefreshRequested += async () => await RunSearch(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await RunSearch(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await RunSearch(true); } };
        // Histograms, time travel, replication, schema objects and activity (README, MySQL and MariaDB extras).
        extraPanes = BuildMySqlExtras(search.Over(), () => mySqlSession, () => mySqlOperation is not null, (message, operation) => Work(message, operation), notice);
        pluginsOver = () => extraPanes.Over;
        health.RefreshRequested += async () => await ReadHealth();
        health.Figure.Picked += key =>
        {
            // A statement's bar copies its digest into the editor, with ? where its values were.
            if (healthReading?.Digests is not { } digests || !int.TryParse(key, out var index) || index >= digests.Count) return;
            health.Hide();
            editor.Text = digests[index].Text;
            notice.Text = "Statement copied into the editor. Replace each ? with a value before running or explaining it.";
        };
        endpoint.PasswordChanged += (_, _) => Controls();
        history.Click += async (_, _) => await Work("Reading row versions…", async token =>
        {
            if (mySqlSession is not { } session || schema.SelectedItem is not MySqlWorkspace.Relation { HasVersionHistory: true } relation)
                return;
            var result = await session.VersionHistory(relation, token);
            token.ThrowIfCancellationRequested();
            paging = more = false;
            ShowResult(result.Preview.Table);
            historySnapshot = result;
            comparisonPanel.Visibility = Visibility.Visible;
            versionPair.Visibility = comparison.Visibility = result.Pairs.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
            comparisonNote.Text = result.Pairs.Count == 0 ? "No adjacent versions of the same row in this preview." : "";
            var rows = result.Preview.Table.Rows;
            var start = result.Preview.Table.Columns.Count - 2;
            versionPair.ItemsSource = result.Pairs.Select(pair => $"Version {pair.Older + 1} → {pair.Newer + 1} · {rows[pair.Newer][start]}").ToArray();
            versionPair.SelectedIndex = result.Pairs.Count == 0 ? -1 : 0;
            heading.Text = relation.Name + " · Version history";
            notice.Text = $"Showing {rows.Count:N0} row versions" + (result.Preview.More ? " · Preview limited" : "");
        });
        digests.Click += async (_, _) => await Work("Reading statement digests…", async token =>
        {
            if (mySqlSession is not { } session) return;
            var result = await session.StatementDigests(token);
            token.ThrowIfCancellationRequested();
            paging = more = false;
            ShowResult(result.Table);
            heading.Text = "Statement digests by total time";
            notice.Text = result.Table.Rows.Count == 0 ? "No statement digests have been collected for this database."
                : $"Showing {result.Table.Rows.Count:N0} statement digests" + (result.More ? " · Preview limited" : "");
        });
        editor.Changed += Controls;
        editor.Report = message => notice.Text = message;
        editor.RunRequested += async () => { if (run.IsEnabled) await Query(false); };
        SavedConnectionBar saved = null!;
        saved = SavedConnections("mysql", () => endpoint.Password, async full =>
        {
            endpoint.Password = full; var before = mySqlSession;
            await ConnectMySql();
            return mySqlSession is not null && !ReferenceEquals(before, mySqlSession);
        }, MySqlWorkspace.SplitPassword, () => mySqlSession?.Identity);
        connect.Click += async (_, _) => await ConnectMySql();
        async Task ConnectMySql()
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            await OpenMySql();
        }
        Task OpenMySql() => Work("Opening connection…", async token =>
        {
            var full = endpoint.Password.Trim();
            var session = new MySqlWorkspace(full);
            var catalog = await session.Discover(token);
            token.ThrowIfCancellationRequested();
            mySqlSession = session;
            endpoint.Password = "";
            editor.Text = "";
            editor.Connect(session.Identity);
            schema.SelectedIndex = -1;
            saved.Connected(full);
            edits?.Reset();
            ShowSchema(catalog);
        });
        disconnect.Click += async (_, _) =>
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            mySqlSession = null;
            edits?.Reset();
            server.Hide();
            health.Hide();
            hidePlugins?.Invoke();
            hideSearch?.Invoke();
            extraPanes?.Hide();
            endpoint.Password = "";
            schema.ItemsSource = null;
            editor.Text = "";
            editor.Catalog = [];
            editor.Connect(null);
            ShowResult(new DataTable());
            identity.Text = "Disconnected";
            notice.Text = "Enter a MySQL or MariaDB connection URI.";
            heading.Text = "Results";
            paging = more = false;
            saved.Disconnected();
            RefreshShell();
            Controls();
        };
        refresh.Click += async (_, _) => await Work("Refreshing schema…", async token =>
        {
            if (mySqlSession is not { } session) return;
            var catalog = await session.Discover(token);
            token.ThrowIfCancellationRequested();
            ShowSchema(catalog);
        });
        schema.SelectionChanged += async (_, _) =>
        {
            Controls();
            if (changingRelations || mySqlOperation is not null || schema.SelectedItem is null) return;
            edits?.Reset();
            paging = false;
            heading.Text = "Results";
            ShowResult(new DataTable());
            await ReadTable(0, false);
        };
        browse.Click += async (_, _) => await ReadTable(0, false);
        columns.Click += async (_, _) => await ReadTable(0, true);
        indexes.Click += async (_, _) => await ShowMetadata("Indexes", "No indexes are visible for this table.", "index terms",
            (session, relation, token) => session.Indexes(relation, token));
        foreignKeys.Click += async (_, _) => await ShowMetadata("Foreign keys", "No foreign keys are visible for this table.", "column mappings",
            (session, relation, token) => session.ForeignKeys(relation, token));
        previous.Click += async (_, _) => await ReadTable(page - 1, false);
        next.Click += async (_, _) => await ReadTable(page + 1, false);
        run.Click += async (_, _) => await Query(false);
        plan.Click += async (_, _) => await Query(true);
        cancel.Click += (_, _) => mySqlOperation?.Cancel();
        copyCsv.Click += (_, _) => { if (copyCsv.IsEnabled) CopyResultCsv(output, notice); };
        export.Click += (_, _) => Export(output.VisibleTable);
        runMySqlQuery = async () => { if (run.IsEnabled) await Query(false); };

        edits = BuildEngineEdits("MySQL or MariaDB", new EngineEditHost(
            () => mySqlSession,
            () => paging && mySqlSession is not null && schema.SelectedItem is MySqlWorkspace.Relation { HasTableMetadata: true } shown ? shown.Name : null,
            output,
            row => rowKeys is not null && rowKeys.TryGetValue(row, out var key) ? key : null,
            () => mySqlOperation is not null,
            (message, seconds, operation) => Work(message, operation, seconds),
            text => notice.Text = text,
            () => ReadTable(page, false),
            () => activeEngineConnections.TryGetValue("mysql", out var active) && active.Production,
            Controls));

        // ---- Sidebar, tabs and inspector ----
        engineExplorers[MySqlRoute] = EngineExplorer(null, Row(refresh), SidebarGroup("Tables and views", first: true), SidebarList(schema));
        engineObjects[MySqlRoute] = (() => (schema.SelectedItem as MySqlWorkspace.Relation)?.Name, name =>
        {
            schema.SelectedItem = (schema.ItemsSource as IEnumerable<MySqlWorkspace.Relation>)?.FirstOrDefault(r => r.Name == name);
            return Task.CompletedTask;
        });
        engineDisconnect[MySqlRoute] = () => InvokeButton(disconnect);
        inspectors[MySqlRoute] = RowInspector(output, () => (schema.SelectedItem as MySqlWorkspace.Relation)?.Name ?? "Result", "Select a row to see each value here.");

        // ---- Page: connection strip, object header, view switch, query, result ----
        var strip = Surface(ScrollTools(Row(saved.Picker, endpoint, connect, disconnect, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[MySqlRoute] = strip;
        var views = SegmentedButtons(0, browse, columns, indexes, foreignKeys, history);
        var modeRow = CommandRow([views], [chartToggle, previous, next, copyCsv, export]);
        var queryCard = Surface(Stack(editor.Editor, CommandRow([run, plan, digests, server.Open, health.Open, pluginsOpen!, searchOpen!, .. extraPanes!.Opens, cancel], [editor.Library])), 14);
        heading.Visibility = Visibility.Collapsed;
        var layout = EnginePage(strip, header.Root, modeRow, edits.View, queryCard, notice, pluginsOver!());
        Controls();
        return layout;
    }
}
