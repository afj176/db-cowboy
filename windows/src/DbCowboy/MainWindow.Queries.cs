using System.Data;
using System.Diagnostics;
using System.Text.Json;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;
namespace DbCowboy;

public sealed partial class MainWindow
{
    static SqlSpan? SqlRange(SqlEditor editor, string document, bool all)
    {
        if (all) return new(0, document.Length);
        var cursor = editor.SelectedSpan;
        var selection = new SqlSpan(Math.Clamp(cursor.Start, 0, document.Length), Math.Clamp(cursor.End, 0, document.Length));
        return selection.Start < selection.End && !document.AsSpan(selection.Start, selection.End - selection.Start).IsWhiteSpace()
            ? selection : SqlLanguage.CurrentStatementSpan(document, editor.Caret);
    }

    async void RunClick(object sender, RoutedEventArgs e) => await Execute(all: false);
    async void RunAllClick(object sender, RoutedEventArgs e) => await Execute(all: true);

    Task<bool> ReviewSqlWrite(Db connection, string sql)
    {
        var profile = connection.Profile;
        var host = profile.Host.Contains(':') && !profile.Host.StartsWith('[') ? $"[{profile.Host}]" : profile.Host;
        var preview = new TextBox
        {
            Header = "SQL to execute", Text = sql, IsReadOnly = true, AcceptsReturn = true,
            Height = 260, TextWrapping = TextWrapping.Wrap,
            FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas"), FontSize = 13
        };
        ScrollViewer.SetVerticalScrollBarVisibility(preview, ScrollBarVisibility.Auto);
        var target = Stack(Display(profile.Name, 17), Muted($"{profile.Username}@{host}:{profile.Port}/{profile.Database}", 13));
        if (profile.Production) target.Children.Add(Pill("Production connection", Tone.Warn));
        var review = Stack(target, Text("DB Cowboy will commit these statements in one transaction if all succeed.", 13), preview);
        return Confirm("Execute with writes enabled?", review, "Execute & commit");
    }

    async Task Execute(bool all)
    {
        if (dialogOpen) return;
        var tab = ActiveQuery;
        var document = tab.Editor.Text;
        var range = SqlRange(tab.Editor, document, all) ?? new SqlSpan(0, 0);
        var sql = range.TextIn(document);
        var spans = SqlLanguage.StatementSpans(sql).Select(span => new SqlSpan(span.Start + range.Start, span.End + range.Start)).ToArray();
        if (spans.Length == 0) { status.Text = "Place the caret inside a statement, select SQL, or choose Run all."; return; }
        var statements = spans.Select(span => span.TextIn(document)).ToArray();
        await Work(async ct =>
        {
            var active = Connected();
            var useReadOnly = sqlReadOnly.IsChecked != false;
            SqlLanguage.ValidateManagedBatch(sql);
            if (!useReadOnly && !await ReviewSqlWrite(active, sql)) { status.Text = "Execution dismissed."; return; }
            var timer = Stopwatch.StartNew();
            QueryResult result;
            int failedStatement = -1;
            try
            {
                ct.ThrowIfCancellationRequested();
                if (db != active || (!useReadOnly && sqlReadOnly.IsChecked != false))
                {
                    status.Text = "The connection or write mode changed. Review the SQL again.";
                    return;
                }
                result = await active.QueryEditor(statements, ct, useReadOnly, index => failedStatement = index);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                status.Text = useReadOnly ? "Query cancelled" : "SQL cancelled · transaction rolled back";
                return;
            }
            catch (Npgsql.PostgresException ex)
            {
                if (failedStatement >= 0) MarkSqlError(tab, document, spans[failedStatement], ex.Position);
                throw;
            }

            timer.Stop();
            tab.Show(result, timer.ElapsedMilliseconds);
            Navigate("Query");
            var completed = $"Query complete · {timer.ElapsedMilliseconds:N0} ms" + (useReadOnly ? "" : " · transaction committed");
            status.Text = completed;
            RecordHistory(active, sql, result.Results.Sum(t => t.Rows.Count), timer.ElapsedMilliseconds);
            SaveWorkspaceSoon();

            if (useReadOnly) return;
            try
            {
                await ReloadSchema(ct);
                status.Text = completed + $" · schema reloaded · {RelationCount()}";
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                status.Text = completed + " · schema refresh cancelled";
            }
            catch (Exception error)
            {
                status.Text = completed + " · schema refresh failed";
                await Notice("Schema refresh failed after commit", Describe(error));
            }
        });
    }
    async void ExplainClick(object sender, RoutedEventArgs e)
    {
        const string prefix = "EXPLAIN (VERBOSE, FORMAT JSON)\n";
        var tab = ActiveQuery;
        var document = tab.Editor.Text;
        if (SqlRange(tab.Editor, document, all: false) is not { } range) return;
        var spans = SqlLanguage.StatementSpans(range.TextIn(document)).ToArray();
        if (spans.Length != 1) { status.Text = "Select one statement to explain."; return; }
        var span = new SqlSpan(spans[0].Start + range.Start, spans[0].End + range.Start);
        var sql = span.TextIn(document);
        await Work(async ct =>
        {
            var active = Connected();
            var timer = Stopwatch.StartNew();
            QueryResult result;
            try { result = await active.Query(prefix + sql, ct, true); }
            catch (Npgsql.PostgresException ex)
            {
                MarkSqlError(tab, document, span, ex.Position - prefix.Length);
                throw;
            }
            timer.Stop();
            if (result.Table.Rows.Count == 0) return;
            tab.ShowPlan((string)result.Table.Rows[0][0]);
            status.Text = "Estimated query plan ready";
            RecordHistory(active, sql, 0, timer.ElapsedMilliseconds, explained: true);
        });
    }

    void MarkSqlError(QueryTab tab, string document, SqlSpan statement, int position)
    {
        if (currentRoute == "Query" && ReferenceEquals(tab, ActiveQuery) && tab.Editor.Text == document &&
            SqlLanguage.ErrorSpan(document, statement, position) is { } error)
            tab.Editor.MarkError(error);
    }

    void RecordHistory(Db connection, string sql, int rows, long elapsedMilliseconds, bool explained = false)
    {
        history.Insert(0, new(DateTime.Now, connection.Profile.Name, sql, rows, elapsedMilliseconds, connection.Profile.Id, explained));
        if (history.Count > 250) history.RemoveRange(250, history.Count - 250);
        SaveHistory(history);
        FilterHistory();
    }
    async void InspectCell(DataRow row, int column)
    {
        if (dialogOpen) return;
        var cell = CellInspection.From(row[column]);
        var box = new TextBox
        {
            Text = cell.Raw ?? "SQL NULL", IsReadOnly = true, AcceptsReturn = true,
            TextWrapping = TextWrapping.Wrap, MaxHeight = 440, MinWidth = 520,
            FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas"), FontSize = 13
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, "Cell value");
        var content = Stack(Text(row.Table.Columns[column].ColumnName, 14));
        if (cell.FormattedJson is { } formatted)
        {
            var preview = new CheckBox { Content = "Formatted JSON" };
            preview.Checked += (_, _) => box.Text = formatted;
            preview.Unchecked += (_, _) => box.Text = cell.Raw ?? "";
            content.Children.Add(preview);
        }
        content.Children.Add(box);
        dialogOpen = true;
        try
        {
            var answer = await StyleDialog(new ContentDialog
            {
                XamlRoot = root.XamlRoot, Title = "Cell value", Content = content,
                PrimaryButtonText = cell.Raw is null ? "" : cell.FormattedJson is null ? "Copy value" : "Copy original value",
                CloseButtonText = "Close",
                DefaultButton = ContentDialogButton.Close, RequestedTheme = root.RequestedTheme
            }).ShowAsync();
            if (answer == ContentDialogResult.Primary && cell.Raw is { } raw)
            {
                var data = new Windows.ApplicationModel.DataTransfer.DataPackage(); data.SetText(raw);
                SafeClipboard.Set(data);
                status.Text = "Cell value copied";
            }
        }
        finally { dialogOpen = false; }
    }
    void CopyRow(DataRow? row) { if (row == null) return; var json = JsonSerializer.Serialize(PendingChange.Snapshot(row), new JsonSerializerOptions { WriteIndented = true }); var data = new Windows.ApplicationModel.DataTransfer.DataPackage(); data.SetText(json); SafeClipboard.Set(data); status.Text = "Row copied as JSON."; }
    async void OpenSqlClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new FileOpenPicker();
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            picker.FileTypeFilter.Add(".sql");
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;
            var bytes = await File.ReadAllBytesAsync(file.Path);
            OpenSqlDraft(Path.GetFileNameWithoutExtension(file.Name), bytes);
        }
        catch (Exception ex) { await Notice("Open SQL", ex.Message); }
    }

    void OpenSqlDraft(string title, ReadOnlySpan<byte> bytes)
    {
        var sql = SqlLanguage.DecodeFile(bytes);
        AddQuery(new(Guid.NewGuid(), title, sql));
        Navigate("Query");
    }
    async void SaveSqlClick(object sender, RoutedEventArgs e)
    {
        try { var tab = ActiveQuery; var picker = new FileSavePicker { SuggestedFileName = tab.Name }; WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this)); picker.FileTypeChoices.Add("SQL", new[] { ".sql" }); var file = await picker.PickSaveFileAsync(); if (file != null) { await File.WriteAllTextAsync(file.Path, tab.Editor.Text.Replace("\r", "\r\n")); status.Text = "Saved " + file.Name; } } catch (Exception ex) { await Notice("Save SQL", ex.Message); }
    }
    static void CopyResultCsv(ResultGrid grid, TextBlock message)
    {
        var visible = grid.VisibleTable;
        if (visible.Columns.Count == 0) return;
        try
        {
            var package = new Windows.ApplicationModel.DataTransfer.DataPackage();
            package.SetText(Db.CsvText(visible));
            message.Text = SafeClipboard.Set(package)
                ? $"Copied {visible.Rows.Count:N0} visible rows as CSV."
                : "Could not copy the results to the clipboard. Another app may be using it.";
        }
        catch (System.Runtime.InteropServices.COMException)
        {
            message.Text = "Could not copy the results to the clipboard.";
        }
    }

    async void Export(DataTable? table, Func<string, bool>? protectedDestination = null)
    {
        if (table == null || table.Columns.Count == 0) { status.Text = "There are no result columns to export."; return; }
        try
        {
            var picker = new FileSavePicker { SuggestedFileName = "results" };
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            picker.FileTypeChoices.Add("CSV", new[] { ".csv" });
            picker.FileTypeChoices.Add("JSON", new[] { ".json" });
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;
            if (protectedDestination?.Invoke(file.Path) == true)
            {
                await Notice("Export", "Choose a separate file for the export.");
                return;
            }
            if (file.FileType == ".json")
                await File.WriteAllTextAsync(file.Path, JsonSerializer.Serialize(table.Rows.Cast<DataRow>().Select(PendingChange.Snapshot),
                    new JsonSerializerOptions { WriteIndented = true }));
            else Db.Csv(table, file.Path);
            status.Text = $"Exported {table.Rows.Count:N0} visible rows to {file.Name}";
        }
        catch (Exception ex) { await Notice("Export", ex.Message); }
    }
    void HistoryLoadClick(object sender, RoutedEventArgs e)
    {
        if (historyList.SelectedItem is not QueryLog entry) return;
        if (queries.Count >= MaxQueryTabs) { status.Text = "Close a query tab before opening this draft."; return; }
        AddQuery(new(Guid.NewGuid(), entry.At.ToString("HH:mm") + " / " + entry.Connection, entry.Sql));
        Navigate("Query");
    }
    /// <summary>Everything the title bar search can run: commands, pages, saved connections, tables and favorite queries.</summary>
    Dictionary<string, Action> PaletteCommands()
    {
        var commands = new Dictionary<string, Action>();
        if (queries.Count == 0) return commands;
        bool engineRoute = currentRoute is MongoRoute or RedisRoute or SqliteRoute or MySqlRoute or ArangoRoute or CqlRoute;
        var currentOperation = currentRoute switch
        {
            MongoRoute => mongoOperation,
            RedisRoute => redisOperation,
            SqliteRoute => sqliteOperation,
            MySqlRoute => mySqlOperation,
            ArangoRoute => arangoOperation,
            CqlRoute => cqlOperation,
            _ => operation
        } ?? operation;
        void Add(string title, Action action, bool enabled = true)
        {
            if (!enabled || commands.TryAdd(title, action)) return;
            for (int suffix = 2; !commands.TryAdd($"{title} · {suffix}", action); suffix++) { }
        }
        void QueryPage(Action action) { Navigate("Query"); action(); }
        void TableView(int section) { Navigate("Table"); selectTableView?.Invoke(section); }

        var idle = currentOperation is null && !dialogOpen;
        var connected = db is not null;
        var active = ActiveQuery;
        var position = queryTabs.TabItems.IndexOf(active.Item);
        var hasDraft = !string.IsNullOrWhiteSpace(active.Editor.Text);
        ResultGrid? grid = currentRoute switch
        {
            "Query" => results,
            "Table" => tableSection switch
            {
                "Data" => tableGrid,
                "Columns" => columnsGrid,
                "Indexes" => indexesGrid,
                "Foreign keys" => foreignKeysGrid,
                _ => null
            },
            _ => null
        };
        Add("Cancel active operation", () => currentOperation?.Cancel(), currentOperation is not null);
        Add("Connect to PostgreSQL", () => ConnectClick(this, new()), idle && pendingChanges.Count == 0);
        Add("New connection", () => NewConnectionClick(this, new()), idle);
        Add("Connection library", () => ConnectionsClick(this, new()), idle);
        Add("Edit selected connection", async () => await EditConnection(connections.SelectedItem as Profile),
            idle && connections.SelectedItem is Profile);
        Add("Disconnect PostgreSQL", () => DisconnectClick(this, new()), idle && connected && !engineRoute && pendingChanges.Count == 0);
        Add("New SQL tab", () => QueryPage(() => AddQuery()), idle && queries.Count < 30);
        Add("Reopen closed query", ReopenQuery, idle && CanReopenQuery);
        Add("Move SQL tab left", () => QueryPage(() => MoveQuery(active.Item, -1)), idle && position > 0);
        Add("Move SQL tab right", () => QueryPage(() => MoveQuery(active.Item, 1)), idle && position >= 0 && position < queryTabs.TabItems.Count - 1);
        Add("Open SQL file", () => OpenSqlClick(this, new()), idle && queries.Count < 30);
        Add("Save SQL file", () => SaveSqlClick(this, new()), idle);
        Add("Query library", () => SnippetsClick(this, new()), idle);
        Add("Save snippet", () => SaveSnippetClick(this, new()), idle && hasDraft);
        Add("Complete SQL", () => QueryPage(editor.Complete), idle);
        Add("Format SQL", () => QueryPage(editor.Format), idle && hasDraft);
        Add("Chart results", () => QueryPage(() => active.ShowChart()), idle && results.Table is { Rows.Count: > 0 });
        Add("Saved charts", async () => { Navigate("Query"); await ShowSavedCharts(); }, idle && active.SavedCharts.Count > 0);
        Add("Export visible results (CSV or JSON)", () => Export(grid?.VisibleTable), idle && grid?.Table is not null);
        Add("Copy selected row as JSON", () => CopyRow(grid?.Selected), idle && grid?.Selected is not null);
        Add("Query history", () =>
        {
            Navigate("Activity");
            DispatcherQueue.TryEnqueue(() => historySearch.Focus(FocusState.Programmatic));
        });
        Add("Current sessions", () => { Navigate("Activity"); ActivityClick(this, new()); }, idle && connected);
        Add("Session log", () => openSessionLog?.Invoke());
        Add("Refresh schema", () => RefreshClick(this, new()), idle && connected);
        Add("Resume last table", async () => await ResumeLastTable(),
            idle && connected && (current is not null || lastTable is not null));
        Add("Refresh table view", () => ReloadClick(this, new()), idle && CanRefreshTableView);
        Add("Query this table in SQL", async () => await OpenTableDraft(), idle && current is not null && queries.Count < 30);
        Add("Relationship diagram", () => TableView(4), current is not null);
        Add("Table overview", () => TableView(5), current is not null);
        Add("Follow foreign key", async () => { if (tableGrid.Selected is { } row) await OpenReferenceDrafts(row); },
            idle && currentRoute == "Table" && tableSection == "Data" && tableGrid.Selected is not null && queries.Count < 30);
        if (!engineRoute)
        {
            Add("Run current statement", () => RunClick(this, new()), idle && connected && hasDraft);
            Add("Run all statements", () => RunAllClick(this, new()), idle && connected && hasDraft);
            Add("Explain query plan", () => QueryPage(() => ExplainClick(this, new())), idle && connected && hasDraft);
        }
        else if (idle)
        {
            if (currentRoute == MongoRoute) Add("Run MongoDB query", () => runMongoQuery?.Invoke(), mongoSession is not null);
            else if (currentRoute == RedisRoute) Add("Scan Redis keys", () => scanRedisKeys?.Invoke(), redisSession is not null);
            else if (currentRoute == SqliteRoute) Add("Run SQLite query", () => runSqliteQuery?.Invoke(), sqliteSession is not null);
            else if (currentRoute == MySqlRoute) Add("Run MySQL or MariaDB query", () => runMySqlQuery?.Invoke(), mySqlSession is not null);
            else if (currentRoute == ArangoRoute) Add("Browse ArangoDB documents", () => runArangoBrowse?.Invoke(), arangoSession is not null);
            else Add("Run CQL query", () => runCqlQuery?.Invoke(), cqlSession is not null);
        }
        foreach (var (route, label) in new[] { ("Home", "Home"), ("Connections", "Connection library"), ("Overview", "Overview"), ("Query", "SQL"), ("Table", "Tables"), ("Extensions", "Extensions"), ("Activity", "Activity"),
            (MongoRoute, "MongoDB"), (RedisRoute, "Redis"), (SqliteRoute, "SQLite"), (MySqlRoute, "MySQL and MariaDB"), (ArangoRoute, "ArangoDB"), (CqlRoute, "Cassandra and ScyllaDB") })
            Add("Open / " + label, () => Navigate(route));
        foreach (var (page, _) in AvailableExtensionPages()) Add("Open / " + page.Label, () => Navigate(ExtensionRoute(page.Key)));
        foreach (var saved in engineConnections)
            Add($"Connect / {saved.Name} · {EngineConnections.Label(saved.Engine)}", async () => await OpenSavedEngine(saved), idle);
        if (idle && pendingChanges.Count == 0)
        {
            foreach (var profile in ConnectionProfiles.Ordered(profiles))
            {
                var label = $"Connect / {profile.Name} · {profile.Username}@{profile.Host}:{profile.Port}/{profile.Database}";
                if (commands.ContainsKey(label)) label += " · " + profile.Id.ToString()[..8];
                Add(label, async () => await ConnectProfile(profile));
            }
        }
        if (idle && connected)
        {
            foreach (var relation in relations)
            {
                var label = $"Browse / {relation.Schema}.{relation.Name}";
                if (commands.ContainsKey(label)) label = "Browse / " + relation.Qualified;
                Add(label, async () => await OpenRelation(relation));
            }
        }
        foreach (var query in queries.Where(query => query.Favorite))
        {
            var label = "Favorite / " + query.Name;
            if (commands.ContainsKey(label)) label += $" · Tab {queryTabs.TabItems.IndexOf(query.Item) + 1}";
            Add(label, () => { queryTabs.SelectedItem = query.Item; Navigate("Query"); });
        }
        return commands;
    }
}

