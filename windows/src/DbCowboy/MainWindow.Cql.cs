using System.Data;
using Cassandra;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

public sealed partial class MainWindow
{
    const string CqlRoute = "Cassandra and ScyllaDB";
    CqlWorkspace? cqlSession;
    CancellationTokenSource? cqlOperation;
    Action? runCqlQuery;

    enum CqlPageMove { First, Previous, Next }
    enum CqlReadMode { Rows, Columns, Indexes, Query }

    FrameworkElement BuildCqlWorkspace()
    {
        var endpoint = new PasswordBox { Header = "Connection URI", PlaceholderText = "cassandra://user@localhost:9042/warehouse", MinWidth = 340 };
        var identity = Text("Disconnected", 13);
        var notice = Text("Enter a Cassandra or ScyllaDB connection URI.", 13);
        notice.Name = "CqlWorkspaceNotice";
        var details = Text("Tables", 15);
        var heading = Text("Results", 15);
        var tables = new ListView { SelectionMode = ListViewSelectionMode.Single };
        AutomationProperties.SetName(tables, "CQL tables");
        var editor = new EngineQueryEditor("cql", SqlDialect.Cql.Language, "CQL query", height: 120);
        var output = new ResultGrid { InitialTitle = "CQL workspace", InitialMessage = "Choose a table in the sidebar or run a SELECT query." };
        var header = ObjectHeader("cql");
        output.Inspect += InspectCell;
        var (chartHost, chartToggle) = ChartableResults(output, "CQL");
        var server = new ServerPane(chartHost, "Cassandra and ScyllaDB");
        // The data model card and the tracing timeline (README, Cassandra data model and tracing) lie over the results too.
        var model = new InsightPane(server.Over(), "Data model", "Show how this table's rows are partitioned and sorted",
            "The partition key, the clustering order, and the queries this table can answer");
        var trace = new InsightPane(model.Over(), "Trace", "Run the query with tracing and show each step on a timeline",
            "Runs the query once with tracing on and draws every step the coordinator and replicas recorded");
        // Search: SAI indexes and vector columns, nearest rows with ANN OF (README, Cassandra search).
        var searchColumn = new ComboBox { Header = "Vector column", MinWidth = 240 };
        var searchVector = new TextBox { Header = "Vector", PlaceholderText = "[0.1, 0.2, 0.3]", MinWidth = 300 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(runSearch, "Find the nearest rows");
        var search = new InsightPane(trace.Over(), "Search", "Show this keyspace's indexes and vector columns, and find the nearest rows",
            "Secondary and storage-attached indexes, vector columns, and nearest neighbours with ANN OF on Cassandra 5",
            Row(searchColumn, searchVector, runSearch));
        // The cluster card, hot spots and node health (README, Cassandra cluster), and a table's options and the
        // keyspace's types, views and functions (README, Cassandra schema).
        var cluster = new InsightPane(search.Over(), "Cluster", "Show every node, whether they agree on the schema, and where tablets live",
            "Each node's data center, rack, release, tokens and schema version, and on ScyllaDB 6 each table's tablets by node");
        var hotSpots = new InsightPane(cluster.Over(), "Hot spots", "Show the large partitions, rows and cells ScyllaDB has recorded",
            "ScyllaDB's system.large_partitions, large_rows and large_cells for this keyspace");
        var health = new InsightPane(hotSpots.Over(), "Node health", "Show this node's thread pools, caches, compactions and clients",
            "Pending and blocked work, cache hit rates, running compactions and connected clients from the node's virtual tables");
        var options = new InsightPane(health.Over(), "Table options", "Show this table's compaction, compression, caching and other options",
            "Every option the server stores for the table, each with what it does");
        var objects = new InsightPane(options.Over(), "Types and views", "Show this keyspace's types, materialized views, functions and DESCRIBE output",
            "User-defined types, materialized views with their base tables, functions and aggregates, and the server's DESCRIBE KEYSPACE");
        var panes = new[] { model, trace, search, cluster, hotSpots, health, options, objects };
        var consistency = new ComboBox { ItemsSource = CqlCells.Levels.Select(l => l.Name).ToList(), SelectedIndex = 0, MinWidth = 150, VerticalAlignment = VerticalAlignment.Center };
        AutomationProperties.SetName(consistency, "Read consistency");
        ToolTipService.SetToolTip(consistency, $"Read consistency: {CqlCells.Levels[0].Explanation} {CqlCells.VectorNote}");
        var cellTimes = Button("Write time and TTL");
        AutomationProperties.SetName(cellTimes, "Read the selected row's write times and TTLs");
        ToolTipService.SetToolTip(cellTimes, "Reads the row again by its primary key with WRITETIME() and TTL() for each cell");
        var traceQuery = Button("Trace");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(traceQuery, "Run the query with tracing");
        ToolTipService.SetToolTip(traceQuery, "Runs the query once with tracing on and draws every step the coordinator and replicas recorded");
        var models = new Dictionary<string, CqlModel.Model>(StringComparer.Ordinal);
        output.ViewChanged += () => { if (server.Showing && cqlOperation is not null) server.Hide(); };
        output.ViewChanged += () => { if (cqlOperation is not null) foreach (var pane in panes) pane.Hide(); };
        var connect = Button("Connect", accent: true);
        var disconnect = Button("Disconnect");
        var refresh = Button("Refresh schema");
        var rows = Button("Rows");
        var columns = Button("Columns and keys");
        var indexes = Button("Indexes");
        var run = Button("Run", accent: true);
        var previous = Button("Previous page");
        var next = Button("Next page");
        var copyCsv = Button("Copy CSV");
        var export = Button("Export visible rows");
        var cancel = Button("Cancel");
        CqlWorkspace.Table? tableAddress = null;
        string? queryAddress = null;
        byte[]? continuation = null;
        byte[]? pageStart = null;
        var previousStarts = new List<byte[]?>();
        var activeMode = CqlReadMode.Rows;
        int page = 0;
        bool replacing = false;
        // Reviewed row edits (README, Cassandra and ScyllaDB row edits): the browsed rows' primary keys, read beside the grid.
        EngineEditBar? edits = null;
        IReadOnlyDictionary<DataRow, object?[]>? rowKeys = null;

        bool SameResultSource() => queryAddress is not null ? queryAddress == editor.Text :
            tableAddress is not null && ReferenceEquals(tableAddress, tables.SelectedItem);

        void UpdateControls()
        {
            bool idle = cqlOperation is null, connected = cqlSession is not null, selected = tables.SelectedItem is CqlWorkspace.Table;
            endpoint.IsEnabled = idle;
            connect.Content = connected ? "Switch connection" : "Connect";
            connect.IsEnabled = idle && !string.IsNullOrWhiteSpace(endpoint.Password);
            disconnect.IsEnabled = refresh.IsEnabled = tables.IsEnabled = idle && connected;
            server.Open.IsEnabled = idle && connected;
            model.Open.IsEnabled = model.Refresh.IsEnabled = idle && connected && selected;
            search.Open.IsEnabled = search.Refresh.IsEnabled = runSearch.IsEnabled = idle && connected;
            foreach (var pane in new[] { cluster, hotSpots, health, objects }) pane.Open.IsEnabled = pane.Refresh.IsEnabled = idle && connected;
            options.Open.IsEnabled = options.Refresh.IsEnabled = idle && connected && selected;
            consistency.IsEnabled = idle;
            cellTimes.IsEnabled = idle && connected && output.Selected is not null;
            traceQuery.IsEnabled = trace.Refresh.IsEnabled = idle && connected && !string.IsNullOrWhiteSpace(editor.Text);
            editor.IsEnabled = idle && connected;
            rows.IsEnabled = columns.IsEnabled = indexes.IsEnabled = idle && connected && selected;
            run.IsEnabled = idle && connected && !string.IsNullOrWhiteSpace(editor.Text);
            previous.IsEnabled = idle && previousStarts.Count > 0 && SameResultSource();
            next.IsEnabled = idle && continuation is { Length: > 0 } && SameResultSource();
            copyCsv.IsEnabled = idle && output.Table is { Columns.Count: > 0 };
            export.IsEnabled = copyCsv.IsEnabled;
            cancel.Visibility = idle ? Visibility.Collapsed : Visibility.Visible;
            var table = tables.SelectedItem as CqlWorkspace.Table;
            header.Set(cqlSession?.Identity ?? "", table?.Name ?? (connected ? cqlSession!.Engine : "Cassandra · ScyllaDB"), table is null ? null : "Table",
                table is null ? (connected ? notice.Text : "Not connected") : heading.Text.Replace(table.Name + " · ", "") + (table.DefaultTtl > 0 ? $" · default TTL {table.DefaultTtl:N0} s" : ""));
            edits?.Refresh();
            RefreshShell();
        }

        void ClearResults()
        {
            tableAddress = null;
            queryAddress = null;
            continuation = null;
            pageStart = null;
            previousStarts.Clear();
            page = 0;
            activeMode = CqlReadMode.Rows;
            rowKeys = null;
            output.Show(new DataTable());
            heading.Text = "Results";
        }

        async Task Work(string message, Func<CancellationToken, Task> action, int seconds = 18)
        {
            if (cqlOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            cqlOperation = token;
            notice.Text = message;
            UpdateControls();
            try { await action(token.Token); }
            catch (OperationCanceledException) { notice.Text = "CQL operation stopped."; }
            catch (DriverException) when (token.IsCancellationRequested) { notice.Text = "CQL operation stopped."; }
            catch (NoHostAvailableException) { notice.Text = "Could not connect. Check the endpoint, credentials and TLS settings."; }
            catch (UnavailableException ex) { notice.Text = $"Not enough replicas are up for {ex.Consistency}: {ex.RequiredReplicas:N0} needed, {ex.AliveReplicas:N0} up. Choose a lower read consistency."; }
            catch (UnauthorizedException) { notice.Text = "The CQL account cannot read the requested data."; }
            catch (QueryValidationException ex) { notice.Text = ex.Message; }
            catch (DriverException) { notice.Text = "The CQL server could not complete the read."; }
            catch (ArgumentException ex) { notice.Text = ex.Message; }
            catch (InvalidOperationException ex) { notice.Text = ex.Message; }
            finally
            {
                cqlOperation = null;
                UpdateControls();
            }
        }

        void ShowCatalog(CqlWorkspace.Catalogue catalogue)
        {
            models.Clear();
            replacing = true;
            tables.ItemsSource = catalogue.Tables;
            tables.SelectedIndex = -1;
            replacing = false;
            editor.Catalog = catalogue.Tables.Select(item => new Completion(item.Name, item.Name, "Table")).ToList();
            ClearResults();
            details.Text = "Tables";
            identity.Text = $"{cqlSession!.Engine} · {cqlSession.Identity}";
            notice.Text = string.Join(" · ", new[] { $"{catalogue.Tables.Count:N0} tables", catalogue.ClusterName, catalogue.Version }
                .Where(part => part.Length > 0));
            RefreshShell();
        }

        Task Read(CqlReadMode mode, CqlPageMove move = CqlPageMove.First) => Work("Reading CQL…", async token =>
        {
            if (cqlSession is not { } session) return;
            var source = editor.Text;
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var selected = tables.SelectedItem as CqlWorkspace.Table;
            if (move != CqlPageMove.First && (mode != activeMode || !SameResultSource())) return;
            if (move == CqlPageMove.Next && continuation is not { Length: > 0 }) return;
            if (move == CqlPageMove.Previous && previousStarts.Count == 0) return;
            var paging = move == CqlPageMove.Next ? continuation : move == CqlPageMove.Previous ? previousStarts[^1] : null;
            if (mode == CqlReadMode.Query && move == CqlPageMove.First)
            {
                // Check the WHERE clause against the table's keys first, and explain what the server would refuse.
                var (keyspace, name) = CqlModel.Target(source);
                if (name.Length > 0 && (keyspace.Length == 0 || keyspace == session.Keyspace) &&
                    (tables.ItemsSource as IEnumerable<CqlWorkspace.Table>)?.FirstOrDefault(t => t.Name == name) is { } target)
                {
                    if (!models.TryGetValue(name, out var known)) models[name] = known = await session.Model(target, token);
                    var problem = CqlModel.Check(known, source);
                    if (problem.Length > 0) { notice.Text = problem + " Add ALLOW FILTERING to run it anyway."; return; }
                }
            }
            var response = mode switch
            {
                CqlReadMode.Query => await session.Query(source, paging, token),
                CqlReadMode.Columns when selected is not null => await session.Columns(selected, paging, token),
                CqlReadMode.Indexes when selected is not null => await session.Indexes(selected, paging, token),
                CqlReadMode.Rows when selected is not null => await session.Browse(selected, paging, token),
                _ => null
            };
            if (response is null) return;
            token.ThrowIfCancellationRequested();
            switch (move)
            {
                case CqlPageMove.Next:
                    if (previousStarts.Count == 100) previousStarts.RemoveAt(0);
                    previousStarts.Add(pageStart);
                    page++;
                    break;
                case CqlPageMove.Previous:
                    previousStarts.RemoveAt(previousStarts.Count - 1);
                    page--;
                    break;
                default:
                    previousStarts.Clear();
                    page = 1;
                    break;
            }
            pageStart = paging;
            continuation = response.Continuation;
            activeMode = mode;
            tableAddress = mode == CqlReadMode.Query ? null : selected;
            queryAddress = mode == CqlReadMode.Query ? source : null;
            var title = mode switch
            {
                CqlReadMode.Columns => $"{selected!.Name} · Columns and keys",
                CqlReadMode.Indexes => $"{selected!.Name} · Indexes",
                CqlReadMode.Query => "CQL results",
                _ => selected!.Name
            };
            heading.Text = $"{title} · Page {page:N0}";
            rowKeys = mode == CqlReadMode.Rows ? response.Keys : null;
            output.Show(response.Rows);
            if (mode == CqlReadMode.Query && move == CqlPageMove.First)
                editor.Record(source, "", response.Rows.Rows.Count, clock.ElapsedMilliseconds);
            var units = mode == CqlReadMode.Columns ? "columns" : mode == CqlReadMode.Indexes ? "indexes" : "rows";
            notice.Text = mode == CqlReadMode.Indexes && page == 1 && response.Rows.Rows.Count == 0 && continuation is not { Length: > 0 }
                ? "No secondary indexes are visible for this table."
                : $"{response.Rows.Rows.Count:N0} {units}" + (continuation is { Length: > 0 } ? $" · More {units} available" : "");
        });

        Task ReadServer() => Work("Reading server status…", async token =>
        {
            if (cqlSession is not { } current) return;
            var overview = await current.ServerStatus(token);
            token.ThrowIfCancellationRequested();
            server.Show(overview);
            notice.Text = $"CQL server · {overview.Activity.Rows.Count:N0} active";
        });
        server.Open.Click += async (_, _) => await ReadServer();
        Task ReadModel() => Work("Reading the table's keys…", async token =>
        {
            if (cqlSession is not { } current || tables.SelectedItem is not CqlWorkspace.Table table) return;
            var read = await current.Model(table, token);
            token.ThrowIfCancellationRequested();
            models[table.Name] = read;
            model.Show(CqlModel.Report(read, table.DefaultTtl, table.GraceSeconds));
            notice.Text = $"{table.Name}: {read.Partition.Count:N0} partition key and {read.Clustering.Count:N0} clustering columns";
        });
        model.Open.Click += async (_, _) => await ReadModel();
        Task RunSearch(bool run) => Work(run ? "Searching…" : "Reading indexes and vector columns…", async token =>
        {
            if (cqlSession is not { } current) return;
            var reading = await current.SearchTargets(token);
            token.ThrowIfCancellationRequested();
            var chosen = searchColumn.SelectedItem as string;
            var names = reading.Vectors.Select(CqlSearch.TargetName).ToList();
            searchColumn.ItemsSource = names;
            searchColumn.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            if (run && reading.Vectors.FirstOrDefault(v => CqlSearch.TargetName(v) == searchColumn.SelectedItem as string) is { } column && !string.IsNullOrWhiteSpace(searchVector.Text))
                found = await current.SearchVector(reading, column, searchVector.Text, SearchHits.DefaultLimit, token);
            token.ThrowIfCancellationRequested();
            search.Show(CqlSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{reading.Indexes.Count:N0} indexes · {reading.Vectors.Count:N0} vector columns" : $"{found.Hits.Count:N0} nearest rows in {found.Target}";
        });
        search.Open.Click += async (_, _) => await RunSearch(false);
        search.RefreshRequested += async () => await RunSearch(!string.IsNullOrWhiteSpace(searchVector.Text));
        runSearch.Click += async (_, _) => await RunSearch(true);
        searchVector.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await RunSearch(true); } };
        model.RefreshRequested += async () => await ReadModel();
        model.Figure.Picked += key =>
        {
            if (key != "query" || tables.SelectedItem is not CqlWorkspace.Table table || !models.TryGetValue(table.Name, out var known)) return;
            model.Hide();
            editor.Text = CqlModel.PartitionQuery(known);
            notice.Text = "A one-partition query is in the editor. Replace each ? with a value and run it.";
        };
        Task ReadTrace() => Work("Tracing the query…", async token =>
        {
            if (cqlSession is not { } current || string.IsNullOrWhiteSpace(editor.Text)) return;
            var read = await current.Trace(editor.Text, token);
            token.ThrowIfCancellationRequested();
            trace.Show(CqlTrace.Report(read));
            notice.Text = $"Traced: {read.Events.Count:N0} steps in {Figures.Micros(read.DurationMicros)}";
        });
        traceQuery.Click += async (_, _) => await ReadTrace();
        Task ReadCluster() => Work("Reading the cluster's nodes…", async token =>
        {
            if (cqlSession is not { } current) return;
            var reading = await current.Topology(token);
            token.ThrowIfCancellationRequested();
            cluster.Show(CqlCluster.Report(reading));
            var disagreeing = CqlCluster.Schema(reading.Nodes).Disagreeing.Count;
            notice.Text = $"{reading.Nodes.Count:N0} nodes · " + (disagreeing > 0 ? $"{disagreeing:N0} disagree about the schema" : "schema agreed") +
                (reading.Tablets.Count > 0 ? $" · {reading.Tablets.Count:N0} tables with tablets" : "");
        });
        cluster.Open.Click += async (_, _) => await ReadCluster();
        cluster.RefreshRequested += async () => await ReadCluster();
        Task ReadHotSpots() => Work("Reading large partitions, rows and cells…", async token =>
        {
            if (cqlSession is not { } current) return;
            var spots = await current.HotSpots(token);
            token.ThrowIfCancellationRequested();
            hotSpots.Show(CqlCluster.HotSpots(spots));
            notice.Text = spots.Engine == "ScyllaDB" ? $"{spots.Items.Count:N0} large partitions, rows and cells recorded in {spots.Keyspace}" : "Hot spot tables are ScyllaDB's";
        });
        hotSpots.Open.Click += async (_, _) => await ReadHotSpots();
        hotSpots.RefreshRequested += async () => await ReadHotSpots();
        Task ReadHealth() => Work("Reading node health…", async token =>
        {
            if (cqlSession is not { } current) return;
            var reading = await current.Health(token);
            token.ThrowIfCancellationRequested();
            health.Show(CqlCluster.NodeHealth(reading));
            notice.Text = reading.Pools is { } pools
                ? $"{pools.Rows.Count:N0} thread pools · {pools.Rows.Cast<DataRow>().Count(r => r["pending_tasks"] is string p && p != "0"):N0} with pending tasks"
                : "Node health read";
        });
        health.Open.Click += async (_, _) => await ReadHealth();
        health.RefreshRequested += async () => await ReadHealth();
        Task ReadOptions() => Work("Reading table options…", async token =>
        {
            if (cqlSession is not { } current || tables.SelectedItem is not CqlWorkspace.Table table) return;
            var reading = await current.Options(table, token);
            token.ThrowIfCancellationRequested();
            options.Show(CqlSchema.OptionsReport(reading));
            notice.Text = $"{table.Name}: {reading.Values.Count:N0} options";
        });
        options.Open.Click += async (_, _) => await ReadOptions();
        options.RefreshRequested += async () => await ReadOptions();
        Task ReadObjects() => Work("Reading types, views and functions…", async token =>
        {
            if (cqlSession is not { } current) return;
            var reading = await current.Objects(token);
            token.ThrowIfCancellationRequested();
            objects.Show(CqlSchema.ObjectsReport(reading));
            notice.Text = $"{reading.Types.Count:N0} types · {reading.Views.Count:N0} materialized views · {reading.Functions.Count + reading.Aggregates.Count:N0} functions and aggregates";
        });
        objects.Open.Click += async (_, _) => await ReadObjects();
        objects.RefreshRequested += async () => await ReadObjects();
        consistency.SelectionChanged += (_, _) =>
        {
            var level = consistency.SelectedItem as string ?? "LOCAL_ONE";
            if (cqlSession is { } current) current.ReadConsistency = level;
            ToolTipService.SetToolTip(consistency, $"Read consistency: {CqlCells.Explain(level)} {CqlCells.VectorNote}");
            notice.Text = $"Reads at {level}. {CqlCells.Explain(level)}" + (level == "LOCAL_ONE" ? "" : " Vector searches stay at LOCAL_ONE.");
        };
        trace.RefreshRequested += async () => await ReadTrace();
        server.RefreshRequested += async () => await ReadServer();
        server.Activity.Inspect += InspectCell;
        endpoint.PasswordChanged += (_, _) => UpdateControls();
        editor.Changed += UpdateControls;
        editor.Report = message => notice.Text = message;
        editor.RunRequested += async () => { if (run.IsEnabled) await Read(CqlReadMode.Query); };
        SavedConnectionBar saved = null!;
        saved = SavedConnections("cql", () => endpoint.Password, async full =>
        {
            endpoint.Password = full; var before = cqlSession;
            await ConnectCql();
            return cqlSession is not null && !ReferenceEquals(before, cqlSession);
        }, CqlWorkspace.SplitPassword, () => cqlSession?.Identity);
        connect.Click += async (_, _) => await ConnectCql();
        async Task ConnectCql()
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            await OpenCql();
        }
        Task OpenCql() => Work("Opening CQL connection…", async token =>
        {
            var full = endpoint.Password.Trim();
            var nextSession = new CqlWorkspace(full) { ReadConsistency = consistency.SelectedItem as string ?? "LOCAL_ONE" };
            var catalogue = await nextSession.Discover(token);
            token.ThrowIfCancellationRequested();
            cqlSession = nextSession;
            endpoint.Password = "";
            editor.Text = "";
            editor.Connect(nextSession.Identity);
            saved.Connected(full);
            edits?.Reset();
            ShowCatalog(catalogue);
        });
        disconnect.Click += async (_, _) =>
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            cqlSession = null;
            edits?.Reset();
            server.Hide();
            foreach (var pane in panes) pane.Hide();
            endpoint.Password = "";
            tables.ItemsSource = null;
            editor.Text = "";
            editor.Catalog = [];
            editor.Connect(null);
            details.Text = "Tables";
            identity.Text = "Disconnected";
            ClearResults();
            notice.Text = "Enter a Cassandra or ScyllaDB connection URI.";
            saved.Disconnected();
            RefreshShell();
            UpdateControls();
        };
        refresh.Click += async (_, _) => await Work("Refreshing CQL schema…", async token =>
        {
            if (cqlSession is not { } session) return;
            var catalogue = await session.Discover(token);
            token.ThrowIfCancellationRequested();
            ShowCatalog(catalogue);
        });
        tables.SelectionChanged += async (_, _) =>
        {
            if (replacing || cqlOperation is not null) return;
            edits?.Reset();
            ClearResults();
            UpdateControls();
            if (tables.SelectedItem is not CqlWorkspace.Table selected) { details.Text = "Tables"; return; }
            details.Text = $"{selected.Name} · {(selected.DefaultTtl == 0 ? "No default TTL" : $"{selected.DefaultTtl:N0} s default TTL")} · {selected.GraceSeconds:N0} s GC grace";
            await Read(CqlReadMode.Rows);
        };
        rows.Click += async (_, _) => await Read(CqlReadMode.Rows);
        columns.Click += async (_, _) => await Read(CqlReadMode.Columns);
        indexes.Click += async (_, _) => await Read(CqlReadMode.Indexes);
        run.Click += async (_, _) => await Read(CqlReadMode.Query);
        previous.Click += async (_, _) => await Read(activeMode, CqlPageMove.Previous);
        next.Click += async (_, _) => await Read(activeMode, CqlPageMove.Next);
        copyCsv.Click += (_, _) => { if (copyCsv.IsEnabled) CopyResultCsv(output, notice); };
        export.Click += (_, _) => Export(output.VisibleTable);
        cancel.Click += (_, _) => cqlOperation?.Cancel();
        runCqlQuery = async () => { if (run.IsEnabled) await Read(CqlReadMode.Query); };

        edits = BuildEngineEdits("Cassandra or ScyllaDB", new EngineEditHost(
            () => cqlSession,
            () => cqlSession is not null && activeMode == CqlReadMode.Rows && tableAddress is { } shown && ReferenceEquals(shown, tables.SelectedItem) ? shown.Name : null,
            output,
            row => rowKeys is not null && rowKeys.TryGetValue(row, out var key) ? key : null,
            () => cqlOperation is not null,
            (message, seconds, operation) => Work(message, operation, seconds),
            text => notice.Text = text,
            () => Read(CqlReadMode.Rows),
            () => activeEngineConnections.TryGetValue("cql", out var active) && active.Production,
            UpdateControls));

        // ---- Sidebar, tabs and inspector ----
        engineExplorers[CqlRoute] = EngineExplorer(null, Row(refresh), SidebarGroup("Tables", first: true), SidebarList(tables));
        engineObjects[CqlRoute] = (() => (tables.SelectedItem as CqlWorkspace.Table)?.Name, name =>
        {
            tables.SelectedItem = tables.Items.OfType<CqlWorkspace.Table>().FirstOrDefault(t => t.Name == name);
            return Task.CompletedTask;
        });
        engineDisconnect[CqlRoute] = () => InvokeButton(disconnect);
        // Write time and TTL (README, Cassandra cells): the selected row read again by its primary key.
        var cellFacts = new StackPanel();
        string? CellTable()
        {
            if (activeMode == CqlReadMode.Rows && tableAddress is { } shown) return shown.Name;
            if (activeMode != CqlReadMode.Query || queryAddress is null || cqlSession is null) return null;
            var (keyspace, name) = CqlModel.Target(queryAddress);
            return name.Length > 0 && (keyspace.Length == 0 || keyspace == cqlSession.Keyspace) ? name : null;
        }
        void ClearCells() { cellFacts.Children.Clear(); UpdateControls(); }
        output.SelectionChanged += ClearCells;
        output.ViewChanged += ClearCells;
        cellTimes.Click += async (_, _) => await Work("Reading write times and TTLs…", async token =>
        {
            if (cqlSession is not { } current || output.Selected is not { } row) return;
            if (CellTable() is not { } table)
            {
                notice.Text = "Write times need rows read from one table of this keyspace: browse a table, or run a SELECT on one.";
                return;
            }
            var (key, cells) = await current.CellTimes(table, c => row.Table.Columns.Contains(c) ? row[c] is string text ? text : "NULL" : null, token);
            token.ThrowIfCancellationRequested();
            var now = CqlCells.Now();
            cellFacts.Children.Clear();
            cellFacts.Children.Add(InspectorHeading("Write time and TTL", table, key));
            for (int i = 0; i < cells.Count; i++) cellFacts.Children.Add(Fact(cells[i].Column, CqlCells.Describe(cells[i], now), last: i == cells.Count - 1));
            notice.Text = $"{cells.Count(c => c.WriteTime is not null):N0} cells with a write time, {cells.Count(c => c.Ttl is not null):N0} with a TTL, read at {current.ReadConsistency}";
        });
        var rowInspector = new StackPanel { Spacing = 12 };
        rowInspector.Children.Add(RowInspector(output, () => (tables.SelectedItem as CqlWorkspace.Table)?.Name ?? "Result", "Select a row to see each value here."));
        rowInspector.Children.Add(cellTimes);
        rowInspector.Children.Add(cellFacts);
        inspectors[CqlRoute] = rowInspector;

        // ---- Page: connection strip, object header, view switch, query, result ----
        var strip = Surface(ScrollTools(Row(saved.Picker, endpoint, connect, disconnect, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[CqlRoute] = strip;
        var views = SegmentedButtons(0, rows, columns, indexes);
        var modeRow = CommandRow([views], [model.Open, options.Open, objects.Open, search.Open, chartToggle, previous, next, copyCsv, export]);
        var queryCard = Surface(Stack(editor.Editor, CommandRow([run, traceQuery, consistency, server.Open, cluster.Open, hotSpots.Open, health.Open, cancel], [editor.Library])), 14);
        heading.Visibility = details.Visibility = Visibility.Collapsed;
        var layout = EnginePage(strip, header.Root, modeRow, edits.View, queryCard, notice, objects.Over());
        UpdateControls();
        return layout;
    }
}
