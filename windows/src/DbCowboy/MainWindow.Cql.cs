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
        output.ViewChanged += () => { if (server.Showing && cqlOperation is not null) server.Hide(); };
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
            output.Show(new DataTable());
            heading.Text = "Results";
        }

        async Task Work(string message, Func<CancellationToken, Task> action)
        {
            if (cqlOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(18));
            cqlOperation = token;
            notice.Text = message;
            UpdateControls();
            try { await action(token.Token); }
            catch (OperationCanceledException) { notice.Text = "CQL operation stopped."; }
            catch (DriverException) when (token.IsCancellationRequested) { notice.Text = "CQL operation stopped."; }
            catch (NoHostAvailableException) { notice.Text = "Could not connect. Check the endpoint, credentials and TLS settings."; }
            catch (UnauthorizedException) { notice.Text = "The CQL account cannot read the requested data."; }
            catch (QueryValidationException ex) { notice.Text = ex.Message; }
            catch (DriverException) { notice.Text = "The CQL server could not complete the read."; }
            catch (ArgumentException ex) { notice.Text = ex.Message; }
            finally
            {
                cqlOperation = null;
                UpdateControls();
            }
        }

        void ShowCatalog(CqlWorkspace.Catalogue catalogue)
        {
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
        Task ConnectCql() => Work("Opening CQL connection…", async token =>
        {
            var full = endpoint.Password.Trim();
            var nextSession = new CqlWorkspace(full);
            var catalogue = await nextSession.Discover(token);
            token.ThrowIfCancellationRequested();
            cqlSession = nextSession;
            endpoint.Password = "";
            editor.Text = "";
            editor.Connect(nextSession.Identity);
            saved.Connected(full);
            ShowCatalog(catalogue);
        });
        disconnect.Click += (_, _) =>
        {
            cqlSession = null;
            server.Hide();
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

        // ---- Sidebar, tabs and inspector ----
        engineExplorers[CqlRoute] = EngineExplorer(null, Row(refresh), SidebarGroup("Tables", first: true), SidebarList(tables));
        engineObjects[CqlRoute] = (() => (tables.SelectedItem as CqlWorkspace.Table)?.Name, name =>
        {
            tables.SelectedItem = tables.Items.OfType<CqlWorkspace.Table>().FirstOrDefault(t => t.Name == name);
            return Task.CompletedTask;
        });
        engineDisconnect[CqlRoute] = () => InvokeButton(disconnect);
        inspectors[CqlRoute] = RowInspector(output, () => (tables.SelectedItem as CqlWorkspace.Table)?.Name ?? "Result", "Select a row to see each value here.");

        // ---- Page: connection strip, object header, view switch, query, result ----
        var strip = Surface(ScrollTools(Row(saved.Picker, endpoint, connect, disconnect, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[CqlRoute] = strip;
        var views = SegmentedButtons(0, rows, columns, indexes);
        var modeRow = CommandRow([views], [chartToggle, previous, next, copyCsv, export]);
        var queryCard = Surface(Stack(editor.Editor, CommandRow([run, server.Open, cancel], [editor.Library])), 14);
        heading.Visibility = details.Visibility = Visibility.Collapsed;
        var layout = EnginePage(strip, header.Root, modeRow, queryCard, notice, server.Over());
        UpdateControls();
        return layout;
    }
}
