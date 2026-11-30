using System.Data;
using System.Globalization;
using Microsoft.Data.Sqlite;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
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
        output.ViewChanged += () => { space.Hide(); capabilities.Hide(); search.Hide(); };
        output.ViewChanged += () => { if (planView.Visibility == Visibility.Visible && !showingPlan) { planView.Visibility = Visibility.Collapsed; chartHost.Visibility = Visibility.Visible; } };
        int page = 0;

        void UpdateControls()
        {
            bool idle = sqliteOperation is null, connected = sqliteSession is not null;
            bool selected = connected && relations.SelectedItem is SqliteWorkspace.Relation;
            openFile.IsEnabled = idle;
            closeFile.IsEnabled = refresh.IsEnabled = relations.IsEnabled = integrity.IsEnabled = space.Open.IsEnabled = space.Refresh.IsEnabled = capabilities.Open.IsEnabled = capabilities.Refresh.IsEnabled =
                search.Open.IsEnabled = search.Refresh.IsEnabled = runSearch.IsEnabled = idle && connected;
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
            RefreshShell();
        }

        void ResetResult()
        {
            pagination = more = false;
            page = 0;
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
            space.Show(SqliteSpace.Report(measure));
            notice.Text = measure.Measured ? $"{measure.Items.Count:N0} tables and indexes measured" : "This SQLite build has no dbstat table; showing file totals.";
        }, seconds: 60);
        space.Open.Click += async (_, _) => await MeasureSpace();
        Task ReadCapabilities() => Work("Reading what this SQLite build and file can do…", async token =>
        {
            if (sqliteSession is not { } session) return;
            var reading = await Task.Run(() => session.Capabilities(token), token);
            token.ThrowIfCancellationRequested();
            capabilities.Show(SqliteCapabilities.Report(reading, Path.GetFileName(session.FilePath)));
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
            search.Show(SqliteSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{names.Count:N0} FTS5 tables" : $"{found.Hits.Count:N0} matches in {found.Target}";
        }, seconds: 60);
        search.Open.Click += async (_, _) => await Search(false);
        search.RefreshRequested += async () => await Search(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await Search(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await Search(true); } };
        space.RefreshRequested += async () => await MeasureSpace();
        space.Figure.Picked += key =>
        {
            if ((relations.ItemsSource as IEnumerable<SqliteWorkspace.Relation>)?.FirstOrDefault(r => r.Name == key) is not { } relation) return;
            space.Hide();
            relations.SelectedItem = relation;
        };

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
        Task OpenPath(string path) => Work("Reading SQLite file…", async token =>
        {
            var session = new SqliteWorkspace(path);
            var schema = await Task.Run(() => session.Discover(token), token);
            token.ThrowIfCancellationRequested();
            relations.ItemsSource = null;
            sqliteSession = session;
            sql.Text = "";
            sql.Connect(session.FilePath);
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
        closeFile.Click += (_, _) =>
        {
            sqliteSession = null;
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
            if (!replacing && sqliteOperation is null) ResetResult();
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
        var strip = Surface(ScrollTools(Row(saved.Picker, openFile, closeFile, integrity, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[SqliteRoute] = strip;
        var views = SegmentedButtons(0, rows, structure, indexes, foreignKeys);
        var modeRow = CommandRow([views], [space.Open, capabilities.Open, search.Open, chartToggle, definition, previous, next, export]);
        var sqlCard = Surface(Stack(sql.Editor, CommandRow([execute, explain, cancel], [sql.Library])), 14);
        resultHeading.Visibility = Visibility.Collapsed;
        var layout = EnginePage(strip, header.Root, modeRow, sqlCard, notice, search.Over());
        UpdateControls();
        return layout;
    }
}
