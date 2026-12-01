using System.Data;
using System.Globalization;
using Microsoft.Data.Sqlite;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage;
using Windows.Storage.Pickers;

namespace DbCowboy;

public sealed partial class MainWindow
{
    const string SqliteRoute = "SQLite";
    SqliteWorkspace? sqliteSession;
    CancellationTokenSource? sqliteOperation;
    Action? runSqliteQuery;
    Func<string, Task>? openSqlitePath;
    Func<Task>? openSqliteFile;

    FrameworkElement BuildSqliteWorkspace()
    {
        var identity = Text("No file open", 13);
        var notice = Text("Open a local SQLite database file.", 13);
        notice.Name = "SqliteWorkspaceNotice";
        var openFile = Button("Open SQLite file…", accent: true);
        var closeFile = Button("Close file");
        var refresh = Button("Refresh schema");
        var relations = new ListView { SelectionMode = ListViewSelectionMode.Single };
        var sql = new EngineQueryEditor("sqlite", SqlDialect.Sqlite.Language, "SQLite query", height: 120);
        var output = new ResultGrid
        {
            InitialTitle = "SQLite workspace", InitialMessage = "Choose a table in the sidebar or run a SELECT query."
        };
        var header = ObjectHeader("sqlite");
        output.Inspect += InspectCell;
        var (chartHost, chartToggle) = ChartableResults(output, "SQLite");
        var planView = new PlanStepsView { Visibility = Visibility.Collapsed };
        var resultArea = new Grid();
        resultArea.Children.Add(chartHost);
        resultArea.Children.Add(planView);
        var space = new InsightPane(resultArea, "Space", "Show where the space in this SQLite file goes",
            "A treemap of every table and index by the pages it uses, and the free pages a VACUUM would give back");
        var capabilities = new InsightPane(space.Over(), "Capabilities", "Show what this SQLite build and file can do",
            "The SQLite version, the features compiled in, the file's settings and virtual tables, and the quick and foreign-key checks");
        // Full-text search (README, SQLite search): an FTS5 table, a MATCH query, bm25 ranking and marked snippets.
        var searchTable = new ComboBox { Header = "Full-text table", MinWidth = 200 };
        var searchText = new TextBox { Header = "Search", PlaceholderText = "words, \"a phrase\", prefix*, a OR b", MinWidth = 280 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(runSearch, "Run the full-text search");
        var search = new InsightPane(capabilities.Over(), "Search", "Search this file's full-text tables",
            "FTS5 tables with their tokenizer, and a full-text search ranked by bm25 with the matches marked",
            Row(searchTable, searchText, runSearch));
        // JSON columns (README, SQLite JSON): one value of a JSON column as a tree; clicking a node copies its ->> expression.
        var jsonColumn = new ComboBox { Header = "JSON column", MinWidth = 220 };
        AutomationProperties.SetName(jsonColumn, "SQLite JSON column");
        var jsonPrevious = Button("Previous value");
        var jsonNext = Button("Next value");
        jsonPrevious.VerticalAlignment = jsonNext.VerticalAlignment = VerticalAlignment.Bottom;
        var json = new InsightPane(search.Over(), "JSON", "Show the JSON columns in this SQLite file",
            "Columns that hold JSON, found with json_valid over a sample, and one value drawn as a tree with each node's ->> path",
            Row(jsonColumn, jsonPrevious, jsonNext));
        // R*Tree (README, SQLite R*Tree): entries drawn as boxes on two dimensions.
        var rtreeTable = new ComboBox { Header = "R*Tree table", MinWidth = 200 };
        AutomationProperties.SetName(rtreeTable, "SQLite R*Tree table");
        var rtreeAxes = new ComboBox { Header = "Dimensions drawn", MinWidth = 240 };
        AutomationProperties.SetName(rtreeAxes, "R*Tree dimensions drawn");
        var rtree = new InsightPane(json.Over(), "R*Tree", "Show this SQLite file's R*Tree tables",
            "R*Tree tables with their entries drawn as boxes, so coverage and overlap show", Row(rtreeTable, rtreeAxes), figureHeight: 340);
        // Table traits (README, SQLite table traits) and triggers and views (README, SQLite triggers and views).
        var traits = new InsightPane(rtree.Over(), "Traits", "Show each SQLite table's traits and how selective each index is",
            "STRICT, WITHOUT ROWID, AUTOINCREMENT and generated columns for each table, and each index's selectivity from sqlite_stat1");
        var logic = new InsightPane(traits.Over(), "Triggers and views", "Show this SQLite file's triggers and views",
            "Each trigger's timing, event and body, and each view's definition and the tables it reads");
        InsightPane[] panes = [space, capabilities, search, json, rtree, traits, logic];
        void Present(InsightPane pane, InsightReport report)
        {
            foreach (var other in panes) if (other != pane) other.Hide();
            pane.Show(report);
        }
        List<SqliteJson.Column> jsonColumns = [];
        long jsonPosition = 0;
        bool jsonMore = false, filling = false;
        List<(int X, int Y)> rtreePairs = [];
        List<SqliteRecentFile> recentList = Store.Load<List<SqliteRecentFile>>(SqliteRecent.File, []) ?? [];
        AutomationProperties.SetName(relations, "SQLite tables and views");
        var resultHeading = Text("Results", 15);
        var rows = Button("Rows");
        var structure = Button("Columns");
        var indexes = Button("Indexes");
        var foreignKeys = Button("Foreign keys");
        var definition = Button("Copy definition");
        var previous = Button("Previous page");
        var next = Button("Next page");
        var execute = Button("Run", accent: true);
        var explain = Button("Explain plan");
        var integrity = Button("Check file integrity");
        var cancel = Button("Cancel");
        var export = Button("Export visible rows");
        bool replacing = false, pagination = false, more = false, showingPlan = false;
        // Any other result replaces a plan on screen.
        output.ViewChanged += () => { foreach (var pane in panes) pane.Hide(); };
        output.ViewChanged += () => { if (planView.Visibility == Visibility.Visible && !showingPlan) { planView.Visibility = Visibility.Collapsed; chartHost.Visibility = Visibility.Visible; } };
        int page = 0;
        // Reviewed row edits (README, SQLite): the browsed rows' keys (rowid or primary key), read beside the grid.
        EngineEditBar? edits = null;
        IReadOnlyDictionary<DataRow, object?[]>? rowKeys = null;

        void UpdateControls()
        {
            bool idle = sqliteOperation is null, connected = sqliteSession is not null;
            bool selected = connected && relations.SelectedItem is SqliteWorkspace.Relation;
            openFile.IsEnabled = idle;
            closeFile.IsEnabled = refresh.IsEnabled = relations.IsEnabled = integrity.IsEnabled = space.Open.IsEnabled = space.Refresh.IsEnabled = capabilities.Open.IsEnabled = capabilities.Refresh.IsEnabled =
                search.Open.IsEnabled = search.Refresh.IsEnabled = runSearch.IsEnabled = idle && connected;
            foreach (var pane in new[] { json, rtree, traits, logic }) pane.Open.IsEnabled = pane.Refresh.IsEnabled = idle && connected;
            jsonColumn.IsEnabled = rtreeTable.IsEnabled = idle && connected;
            rtreeAxes.IsEnabled = idle && connected && rtreePairs.Count > 1;
            jsonPrevious.IsEnabled = idle && connected && jsonColumn.SelectedItem is not null && jsonPosition > 0;
            jsonNext.IsEnabled = idle && connected && jsonColumn.SelectedItem is not null && jsonMore;
            sql.IsEnabled = idle && connected;
            rows.IsEnabled = structure.IsEnabled = definition.IsEnabled = idle && selected;
            indexes.IsEnabled = foreignKeys.IsEnabled = idle && selected && relations.SelectedItem is SqliteWorkspace.Relation { Kind: "table" };
            previous.IsEnabled = idle && selected && pagination && page > 0;
            next.IsEnabled = idle && selected && pagination && more;
            execute.IsEnabled = explain.IsEnabled = idle && connected && !string.IsNullOrWhiteSpace(sql.Text);
            export.IsEnabled = idle && output.Table is { Columns.Count: > 0 };
            cancel.Visibility = idle ? Visibility.Collapsed : Visibility.Visible;
            var relation = relations.SelectedItem as SqliteWorkspace.Relation;
            header.Set(sqliteSession is { } open ? Path.GetFileName(open.FilePath) : "", relation?.Name ?? "SQLite",
                relation is null ? null : relation.Kind == "table" ? "Table" : char.ToUpperInvariant(relation.Kind[0]) + relation.Kind[1..],
                relation is null ? (connected ? identity.Text : "No file open") : resultHeading.Text.Replace(relation.Name + " · ", ""));
            edits?.Refresh();
            RefreshShell();
        }

        void ResetResult()
        {
            pagination = more = false;
            page = 0;
            rowKeys = null;
            resultHeading.Text = "Results";
            output.Show(new DataTable());
        }

        void UpdateSchema(SqliteWorkspace session, SqliteWorkspace.Overview schema)
        {
            var prior = (relations.SelectedItem as SqliteWorkspace.Relation)?.Name;
            replacing = true;
            relations.ItemsSource = schema.Relations;
            relations.SelectedItem = schema.Relations.FirstOrDefault(item => item.Name == prior);
            replacing = false;
            sql.Catalog = schema.Relations.Select(item => new Completion(item.Name, item.Name, item.Kind == "view" ? "View" : "Table")).ToList();
            ResetResult();
            identity.Text = $"{Path.GetFileName(session.FilePath)} · SQLite {schema.SQLiteVersion} · {schema.JournalMode.ToUpperInvariant()}";
            notice.Text = $"{schema.Relations.Count:N0} tables and views · {schema.FileBytes:N0} bytes";
        }

        async Task Work(string message, Func<CancellationToken, Task> operation, int seconds = 15)
        {
            if (sqliteOperation is not null) return;
            using var cancelRead = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            sqliteOperation = cancelRead;
            notice.Text = message;
            UpdateControls();
            try { await operation(cancelRead.Token); }
            catch (OperationCanceledException) { notice.Text = "SQLite operation stopped."; }
            catch (SqliteException ex) { notice.Text = ex.Message; }
            catch (ArgumentException ex) { notice.Text = ex.Message; }
            catch (InvalidOperationException ex) { notice.Text = ex.Message; }
            catch (IOException ex) { notice.Text = ex.Message; }
            catch (UnauthorizedAccessException) { notice.Text = "SQLite cannot open the selected file with the current permissions."; }
            finally
            {
                sqliteOperation = null;
                UpdateControls();
            }
        }

        Task Browse(int target) => Work("Reading table rows…", async token =>
        {
            if (sqliteSession is not { } session || relations.SelectedItem is not SqliteWorkspace.Relation relation) return;
            var result = await Task.Run(() => session.Browse(relation, target, token), token);
            token.ThrowIfCancellationRequested();
            page = target;
            pagination = true;
            more = result.MoreRows;
            resultHeading.Text = $"{relation.Name} · Page {page + 1:N0}";
            rowKeys = result.Keys;
            output.Show(result.Table);
            notice.Text = $"{result.Table.Rows.Count:N0} rows on this page" + (more ? " · More rows available" : "");
        });

        Task ShowStructure() => Work("Reading column definitions…", async token =>
        {
            if (sqliteSession is not { } session || relations.SelectedItem is not SqliteWorkspace.Relation relation) return;
            var schema = await Task.Run(() => session.Structure(relation, token), token);
            var display = new DataTable { Locale = CultureInfo.InvariantCulture };
            foreach (DataColumn column in schema.Columns) display.Columns.Add(column.ColumnName, typeof(string));
            foreach (DataRow row in schema.Rows)
                display.Rows.Add(row.ItemArray.Select(item =>
                    item is DBNull ? item : Convert.ToString(item, CultureInfo.InvariantCulture)).ToArray());
            token.ThrowIfCancellationRequested();
            pagination = false;
            resultHeading.Text = $"{relation.Name} · Columns";
            output.Show(display);
            notice.Text = $"{display.Rows.Count:N0} columns";
        });

        Task Query(bool plan) => Work(plan ? "Planning SQLite query…" : "Running SQLite query…", async token =>
        {
            if (sqliteSession is not { } session || string.IsNullOrWhiteSpace(sql.Text)) return;
            var statement = sql.Text;
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var result = await Task.Run(() => session.Query(statement, plan, token), token);
            token.ThrowIfCancellationRequested();
            if (!plan) sql.Record(statement, "", result.Table.Rows.Count, clock.ElapsedMilliseconds);
            pagination = false;
            resultHeading.Text = plan ? "SQLite query plan" : "SQLite query results";
            var steps = plan ? PlanSteps.Sqlite(result.Table) : [];
            showingPlan = steps.Count > 0;
            output.Show(result.Table);
            showingPlan = false;
            planView.Visibility = steps.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            chartHost.Visibility = steps.Count > 0 ? Visibility.Collapsed : Visibility.Visible;
            if (steps.Count > 0) planView.Show(steps, PlanSteps.Summary(steps));
            notice.Text = steps.Count > 0
                ? $"Plan with {steps.Count:N0} steps" + (steps.Any(step => step.FullScan) ? " · includes a full table scan" : "")
                : $"{result.Table.Rows.Count:N0} rows" + (result.MoreRows ? " · Preview limited" : "");
        });

        Task ShowMetadata(string title, string empty, string unit,
            Func<SqliteWorkspace, SqliteWorkspace.Relation, CancellationToken, SqliteWorkspace.Result> read) =>
            Work($"Reading {title.ToLowerInvariant()}…", async token =>
            {
                if (sqliteSession is not { } session || relations.SelectedItem is not SqliteWorkspace.Relation { Kind: "table" } relation) return;
                var result = await Task.Run(() => read(session, relation, token), token);
                token.ThrowIfCancellationRequested();
                pagination = more = false;
                resultHeading.Text = $"{relation.Name} · {title}";
                output.Show(result.Table);
                notice.Text = result.Table.Rows.Count == 0 ? empty : $"{result.Table.Rows.Count:N0} {unit}" + (result.MoreRows ? " · Preview limited" : "");
            });

        Task MeasureSpace() => Work("Measuring the SQLite file…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var measure = await Task.Run(() => session.Space(token), token);
            token.ThrowIfCancellationRequested();
            Present(space, SqliteSpace.Report(measure));
            notice.Text = measure.Measured ? $"{measure.Items.Count:N0} tables and indexes measured" : "This SQLite build has no dbstat table; showing file totals.";
        }, seconds: 60);
        space.Open.Click += async (_, _) => await MeasureSpace();
        Task ReadCapabilities() => Work("Reading what this SQLite build and file can do…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var reading = await Task.Run(() => session.Capabilities(token), token);
            token.ThrowIfCancellationRequested();
            Present(capabilities, SqliteCapabilities.Report(reading, Path.GetFileName(session.FilePath)));
            notice.Text = $"SQLite {reading.Version} · {reading.Options.Count:N0} compile options";
        }, seconds: 60);
        capabilities.Open.Click += async (_, _) => await ReadCapabilities();
        capabilities.RefreshRequested += async () => await ReadCapabilities();
        Task Search(bool run) => Work(run ? "Searching…" : "Reading full-text tables…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var reading = await Task.Run(() => session.SearchTables(token), token);
            token.ThrowIfCancellationRequested();
            var chosen = searchTable.SelectedItem as string;
            var names = reading.Tables.Where(t => t.Module == "fts5").Select(t => t.Name).ToList();
            searchTable.ItemsSource = names;
            searchTable.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            if (run && searchTable.SelectedItem is string table && !string.IsNullOrWhiteSpace(searchText.Text))
                found = await Task.Run(() => session.FullText(table, searchText.Text, SearchHits.DefaultLimit, token), token);
            token.ThrowIfCancellationRequested();
            Present(search, SqliteSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{names.Count:N0} FTS5 tables" : $"{found.Hits.Count:N0} matches in {found.Target}";
        }, seconds: 60);
        search.Open.Click += async (_, _) => await Search(false);
        search.RefreshRequested += async () => await Search(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await Search(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await Search(true); } };
        space.RefreshRequested += async () => await MeasureSpace();
        void OpenRelation(InsightPane pane, string key)
        {
            if ((relations.ItemsSource as IEnumerable<SqliteWorkspace.Relation>)?.FirstOrDefault(r => r.Name == key) is not { } relation) return;
            pane.Hide();
            relations.SelectedItem = relation;
        }
        space.Figure.Picked += key => OpenRelation(space, key);

        Task ReadJson(long position) => Work("Reading JSON columns…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var chosen = jsonColumns.FirstOrDefault(c => c.Label == jsonColumn.SelectedItem as string);
            var reading = await Task.Run(() =>
            {
                var read = session.Json(chosen?.Table, chosen?.Name, position, token);
                return read.Chosen is null && read.Columns.FirstOrDefault(SqliteJson.IsJson) is { } first ? session.Json(first.Table, first.Name, 0, token) : read;
            }, token);
            token.ThrowIfCancellationRequested();
            jsonColumns = reading.Columns.Where(SqliteJson.IsJson).ToList();
            jsonPosition = reading.Position;
            jsonMore = reading.MoreValues;
            filling = true;
            jsonColumn.ItemsSource = jsonColumns.Select(c => c.Label).ToList();
            jsonColumn.SelectedItem = reading.Chosen?.Label;
            filling = false;
            Present(json, SqliteJson.Report(reading));
            notice.Text = !reading.Available ? "This SQLite build has no JSON functions." : $"{jsonColumns.Count:N0} JSON columns";
        }, seconds: 60);
        json.Open.Click += async (_, _) => await ReadJson(jsonPosition);
        json.RefreshRequested += async () => await ReadJson(jsonPosition);
        jsonColumn.SelectionChanged += async (_, _) => { if (!filling) await ReadJson(0); };
        jsonPrevious.Click += async (_, _) => await ReadJson(Math.Max(0, jsonPosition - 1));
        jsonNext.Click += async (_, _) => await ReadJson(jsonPosition + 1);
        json.Figure.Picked += path =>
        {
            if (jsonColumns.FirstOrDefault(c => c.Label == jsonColumn.SelectedItem as string) is not { } column) return;
            var data = new DataPackage();
            var expression = SqliteJson.Extract(column.Name, path);
            data.SetText(expression);
            SafeClipboard.Set(data);
            notice.Text = $"Copied {expression}";
        };

        Task ReadRtree() => Work("Reading R*Tree tables…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var name = rtreeTable.SelectedItem as string;
            var (x, y) = rtreeAxes.SelectedIndex is >= 0 and var index && index < rtreePairs.Count ? rtreePairs[index] : (0, 1);
            var reading = await Task.Run(() => session.Rtree(name, x, y, token), token);
            token.ThrowIfCancellationRequested();
            filling = true;
            rtreeTable.ItemsSource = reading.Tables.Select(t => t.Name).ToList();
            rtreeTable.SelectedItem = reading.Chosen?.Name;
            var dimensions = reading.Chosen?.Dimensions ?? [];
            rtreePairs = [.. Enumerable.Range(0, dimensions.Count).SelectMany(i => Enumerable.Range(i + 1, Math.Max(0, dimensions.Count - i - 1)).Select(j => (i, j)))];
            rtreeAxes.ItemsSource = rtreePairs.Select(p => $"{dimensions[p.X].Min}–{dimensions[p.X].Max} across, {dimensions[p.Y].Min}–{dimensions[p.Y].Max} up").ToList();
            rtreeAxes.SelectedIndex = rtreePairs.IndexOf((Math.Min(reading.X, reading.Y), Math.Max(reading.X, reading.Y)));
            filling = false;
            Present(rtree, SqliteRtree.Report(reading));
            notice.Text = reading.Tables.Count == 0 ? "No R*Tree tables in this file." : !reading.Compiled ? "This SQLite build has no R*Tree module." : $"{reading.Entries.Count:N0} entries drawn";
        }, seconds: 60);
        rtree.Open.Click += async (_, _) => await ReadRtree();
        rtree.RefreshRequested += async () => await ReadRtree();
        rtreeTable.SelectionChanged += async (_, _) => { if (!filling) { filling = true; rtreeAxes.SelectedIndex = -1; filling = false; await ReadRtree(); } };
        rtreeAxes.SelectionChanged += async (_, _) => { if (!filling) await ReadRtree(); };

        Task ReadTraits() => Work("Reading table traits…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var reading = await Task.Run(() => session.Traits(token), token);
            token.ThrowIfCancellationRequested();
            Present(traits, SqliteTraits.Report(reading));
            notice.Text = reading.Analyzed ? $"{reading.Tables.Count:N0} tables · {reading.Indexes.Count:N0} indexes analysed" : $"{reading.Tables.Count:N0} tables · ANALYZE hasn't run on this file";
        }, seconds: 60);
        traits.Open.Click += async (_, _) => await ReadTraits();
        traits.RefreshRequested += async () => await ReadTraits();
        traits.Figure.Picked += key => OpenRelation(traits, key);

        Task ReadLogic() => Work("Reading triggers and views…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var reading = await Task.Run(() => session.TriggersAndViews(token), token);
            token.ThrowIfCancellationRequested();
            Present(logic, SqliteTriggers.Report(reading));
            notice.Text = $"{reading.Triggers.Count:N0} triggers · {reading.Views.Count:N0} views";
        }, seconds: 60);
        logic.Open.Click += async (_, _) => await ReadLogic();
        logic.RefreshRequested += async () => await ReadLogic();
        logic.Figure.Picked += key => OpenRelation(logic, key);

        Task CheckIntegrity() => Work("Checking SQLite file integrity…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var result = await Task.Run(() => session.CheckIntegrity(token), token);
            token.ThrowIfCancellationRequested();
            pagination = more = false;
            resultHeading.Text = "SQLite file integrity";
            output.Show(result.Table);
            space.Hide();
            notice.Text = result.Table.Rows.Count == 1 && (string)result.Table.Rows[0][0] == "ok"
                ? "SQLite reported no integrity errors."
                : $"SQLite reported integrity errors · {result.Table.Rows.Count:N0} messages shown" +
                    (result.MoreRows ? " · Check stopped at the report limit." : "");
        });

        // SQLite has no address box or password: a saved connection is the file path, and Save connection… saves the open file.
        SavedConnectionBar saved = null!;
        saved = SavedConnections("sqlite", () => "", async path =>
        {
            var before = sqliteSession;
            await OpenPath(path);
            return sqliteSession is not null && !ReferenceEquals(before, sqliteSession);
        }, path => (path, ""), () => sqliteSession is { } open ? Path.GetFileName(open.FilePath) : null);
        // Recent files (README, SQLite recent files): kept in local settings only, newest first, with size and when opened.
        var recentFiles = new DropDownButton { Content = "Recent files", VerticalAlignment = VerticalAlignment.Bottom };
        AutomationProperties.SetName(recentFiles, "Recent SQLite files");
        ToolTipService.SetToolTip(recentFiles, "SQLite files opened recently. You can also drop a file on the window to open it.");
        var recentMenu = new MenuFlyout();
        recentFiles.Flyout = recentMenu;
        recentMenu.Opening += (_, _) =>
        {
            recentMenu.Items.Clear();
            foreach (var file in recentList)
            {
                var savedName = EngineConnections.Ordered(engineConnections, "sqlite").FirstOrDefault(c => string.Equals(c.Address, file.Path, StringComparison.OrdinalIgnoreCase))?.Name;
                var exists = File.Exists(file.Path);
                var item = new MenuFlyoutItem { Text = SqliteRecent.Label(file, DateTimeOffset.Now, savedName) + (exists ? "" : " · missing"), IsEnabled = exists && sqliteOperation is null };
                ToolTipService.SetToolTip(item, file.Path);
                var path = file.Path;
                item.Click += async (_, _) => await OpenPath(path);
                recentMenu.Items.Add(item);
            }
            if (recentList.Count == 0) { recentMenu.Items.Add(new MenuFlyoutItem { Text = "No recent files yet", IsEnabled = false }); return; }
            recentMenu.Items.Add(new MenuFlyoutSeparator());
            var clear = new MenuFlyoutItem { Text = "Clear recent files" };
            clear.Click += (_, _) => { recentList = []; KeepRecent(); };
            recentMenu.Items.Add(clear);
        };
        void KeepRecent()
        {
            try { Store.Write(SqliteRecent.File, recentList); }
            catch (Exception) { notice.Text += " · Recent files are kept for this session only."; }
        }
        // Dropping a file anywhere on the window opens it here, read-only.
        root.AllowDrop = true;
        root.DragOver += (_, e) =>
        {
            if (!e.DataView.Contains(StandardDataFormats.StorageItems)) return;
            e.AcceptedOperation = DataPackageOperation.Link;
            e.DragUIOverride.Caption = "Open in SQLite (read-only)";
        };
        root.Drop += async (_, e) =>
        {
            if (!e.DataView.Contains(StandardDataFormats.StorageItems)) return;
            var deferral = e.GetDeferral();
            IReadOnlyList<IStorageItem> items;
            try { items = await e.DataView.GetStorageItemsAsync(); }
            finally { deferral.Complete(); }
            if (SqliteRecent.Dropped(items.OfType<IStorageFile>().Select(f => f.Path)) is not { } dropped) { status.Text = "Drop a SQLite database file to open it."; return; }
            Navigate(SqliteRoute);
            await OpenPath(dropped);
        };

        async Task OpenPath(string path)
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            await OpenFilePath(path);
        }
        Task OpenFilePath(string path) => Work("Reading SQLite file…", async token =>
        {
            var session = new SqliteWorkspace(path);
            var schema = await Task.Run(() => session.Discover(token), token);
            token.ThrowIfCancellationRequested();
            foreach (var pane in panes) pane.Hide();
            jsonColumns = []; jsonPosition = 0; jsonMore = false; rtreePairs = [];
            filling = true;
            jsonColumn.ItemsSource = null; rtreeTable.ItemsSource = null; rtreeAxes.ItemsSource = null;
            filling = false;
            recentList = SqliteRecent.Add(recentList, session.FilePath, schema.FileBytes, DateTimeOffset.Now);
            KeepRecent();
            relations.ItemsSource = null;
            sqliteSession = session;
            sql.Text = "";
            sql.Connect(session.FilePath);
            edits?.Reset();
            UpdateSchema(session, schema);
            saved.Connected(session.FilePath);
            RefreshShell();
        });

        openFile.Click += async (_, _) =>
        {
            Windows.Storage.StorageFile? file;
            try
            {
                var picker = new FileOpenPicker();
                picker.FileTypeFilter.Add("*");
                WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
                file = await picker.PickSingleFileAsync();
            }
            catch (Exception ex)
            {
                await Notice("Open SQLite file", ex.Message);
                return;
            }
            if (file is not null) await OpenPath(file.Path);
        };
        closeFile.Click += async (_, _) =>
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            sqliteSession = null;
            edits?.Reset();
            relations.ItemsSource = null;
            sql.Text = "";
            sql.Catalog = [];
            sql.Connect(null);
            ResetResult();
            identity.Text = "No file open";
            notice.Text = "Open a local SQLite database file.";
            saved.Disconnected();
            RefreshShell();
            UpdateControls();
        };
        refresh.Click += async (_, _) => await Work("Refreshing SQLite schema…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var schema = await Task.Run(() => session.Discover(token), token);
            token.ThrowIfCancellationRequested();
            UpdateSchema(session, schema);
        });
        relations.SelectionChanged += async (_, _) =>
        {
            if (!replacing && sqliteOperation is null) { edits?.Reset(); ResetResult(); }
            UpdateControls();
            if (!replacing && sqliteOperation is null && relations.SelectedItem is SqliteWorkspace.Relation) await Browse(0);
        };
        definition.Click += (_, _) =>
        {
            if (relations.SelectedItem is not SqliteWorkspace.Relation relation) return;
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(relation.Definition);
            SafeClipboard.Set(data);
            notice.Text = "Definition copied.";
        };
        rows.Click += async (_, _) => await Browse(0);
        structure.Click += async (_, _) => await ShowStructure();
        indexes.Click += async (_, _) => await ShowMetadata("Indexes", "No indexes defined for this table.", "index terms",
            (session, relation, token) => session.Indexes(relation, token));
        foreignKeys.Click += async (_, _) => await ShowMetadata("Foreign keys", "No foreign keys defined for this table.", "column mappings",
            (session, relation, token) => session.ForeignKeys(relation, token));
        previous.Click += async (_, _) => await Browse(page - 1);
        next.Click += async (_, _) => await Browse(page + 1);
        execute.Click += async (_, _) => await Query(false);
        explain.Click += async (_, _) => await Query(true);
        integrity.Click += async (_, _) => await CheckIntegrity();
        export.Click += (_, _) =>
        {
            if (sqliteSession is not { } source) return;
            Export(output.VisibleTable, destination => source.ProtectsExportDestination(destination) ||
                (sqliteSession is { } current && current != source && current.ProtectsExportDestination(destination)));
        };
        cancel.Click += (_, _) => sqliteOperation?.Cancel();
        sql.Changed += UpdateControls;
        sql.Report = message => notice.Text = message;
        sql.RunRequested += async () => { if (execute.IsEnabled) await Query(false); };
        runSqliteQuery = async () => { if (execute.IsEnabled) await Query(false); };
        openSqlitePath = OpenPath;
        openSqliteFile = () => { InvokeButton(openFile); return Task.CompletedTask; };

        edits = BuildEngineEdits("the SQLite file", new EngineEditHost(
            () => sqliteSession,
            () => pagination && sqliteSession is not null && relations.SelectedItem is SqliteWorkspace.Relation { Kind: "table" } shown ? shown.Name : null,
            output,
            row => rowKeys is not null && rowKeys.TryGetValue(row, out var key) ? key : null,
            () => sqliteOperation is not null,
            (message, seconds, operation) => Work(message, operation, seconds),
            text => notice.Text = text,
            () => Browse(page),
            () => activeEngineConnections.TryGetValue("sqlite", out var active) && active.Production,
            UpdateControls));

        // ---- Sidebar, tabs and inspector ----
        engineExplorers[SqliteRoute] = EngineExplorer(null, Row(refresh), SidebarGroup("Tables and views", first: true), SidebarList(relations));
        engineObjects[SqliteRoute] = (() => (relations.SelectedItem as SqliteWorkspace.Relation)?.Name, name =>
        {
            relations.SelectedItem = (relations.ItemsSource as IEnumerable<SqliteWorkspace.Relation>)?.FirstOrDefault(r => r.Name == name);
            return Task.CompletedTask;
        });
        engineDisconnect[SqliteRoute] = () => InvokeButton(closeFile);
        inspectors[SqliteRoute] = RowInspector(output, () => (relations.SelectedItem as SqliteWorkspace.Relation)?.Name ?? "Result", "Select a row to see each value here.");

        // ---- Page: file strip, object header, view switch, query, result ----
        var strip = Surface(ScrollTools(Row(saved.Picker, openFile, recentFiles, closeFile, integrity, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[SqliteRoute] = strip;
        var views = SegmentedButtons(0, rows, structure, indexes, foreignKeys);
        var modeRow = CommandRow([views], [space.Open, capabilities.Open, search.Open, json.Open, rtree.Open, traits.Open, logic.Open, chartToggle, definition, previous, next, export]);
        var sqlCard = Surface(Stack(sql.Editor, CommandRow([execute, explain, cancel], [sql.Library])), 14);
        resultHeading.Visibility = Visibility.Collapsed;
        var layout = EnginePage(strip, header.Root, modeRow, edits.View, sqlCard, notice, logic.Over());
        UpdateControls();
        return layout;
    }
}
