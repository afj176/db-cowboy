using System.Text.Json;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

public sealed partial class MainWindow
{
    const string ArangoRoute = "ArangoDB";
    ArangoWorkspace? arangoSession;
    CancellationTokenSource? arangoOperation;
    Action? runArangoBrowse;

    FrameworkElement BuildArangoWorkspace()
    {
        var address = new PasswordBox { Header = "Connection URI", PlaceholderText = "http://user@localhost:8529/warehouse", MinWidth = 345 };
        AutomationProperties.SetName(address, "ArangoDB connection URI");
        var collections = new ListView { SelectionMode = ListViewSelectionMode.Single };
        var graphs = new ListView { SelectionMode = ListViewSelectionMode.Single };
        var documents = new ListView { SelectionMode = ListViewSelectionMode.Single };
        documents.ItemContainerStyle = new Style(typeof(ListViewItem)) { Setters = { new Setter(Control.PaddingProperty, new Thickness(14, 10, 14, 10)), new Setter(FrameworkElement.MarginProperty, new Thickness(0)), new Setter(Control.CornerRadiusProperty, new CornerRadius(0)), new Setter(Control.FontFamilyProperty, Trail.Mono), new Setter(Control.FontSizeProperty, 12.5) } };
        AutomationProperties.SetName(collections, "ArangoDB document and edge collections");
        AutomationProperties.SetName(graphs, "ArangoDB named graphs");
        AutomationProperties.SetName(documents, "ArangoDB documents");
        var field = new TextBox { Header = "Filter field", PlaceholderText = "state", Width = 140 };
        var filter = new TextBox { Header = "JSON value", PlaceholderText = "\"received\"", Width = 155 };
        var document = new TextBox
        {
            Header = "JSON inspector", IsReadOnly = true, FontFamily = Trail.Mono, FontSize = 12.5,
            TextWrapping = TextWrapping.Wrap, AcceptsReturn = true, MinHeight = 220
        };
        var header = ObjectHeader("arango");
        var identity = Text("Disconnected", 13);
        var statusLine = Text("Enter an ArangoDB connection URI.", 13);
        var heading = Text("Documents", 15);
        var previousRead = Muted("Previous read · Browse to apply the edited filter.", 12);
        previousRead.Name = "ArangoPreviousRead";
        var connect = Button("Connect", accent: true);
        AutomationProperties.SetName(connect, "Connect to ArangoDB");
        var disconnect = Button("Disconnect");
        var refresh = Button("Refresh collections");
        var loadGraphs = Button("Load graphs");
        var run = Button("Browse", accent: true);
        var previous = Button("Previous page");
        var next = Button("Next page");
        var cancel = Button("Cancel");
        var copy = Button("Copy JSON");
        var edgeEndpoints = Stack();
        var edgeSection = new ContentControl { Content = edgeEndpoints, HorizontalContentAlignment = HorizontalAlignment.Stretch };
        // Documents on the left as a list, the selected one's JSON and edge endpoints on the right.
        run.VerticalAlignment = previous.VerticalAlignment = next.VerticalAlignment = VerticalAlignment.Bottom;
        var filterRow = Row(field, filter, run, previous, next);
        var documentList = Themed(new Border { Child = documents, Width = 300, BorderThickness = new Thickness(0, 0, 1, 0) }, (b, dark) => b.BorderBrush = HighContrast ? SystemText() : BrandUi.LineBrush(dark));
        var detailScroll = new ScrollViewer { Content = Stack(edgeSection, document, copy), Padding = new Thickness(16, 12, 16, 12), VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        var browser = new Grid();
        browser.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        browser.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        browser.Children.Add(documentList);
        Grid.SetColumn(detailScroll, 1); browser.Children.Add(detailScroll);
        // Reviewed document edits (README, ArangoDB): the bar sits above the filter, on the documents view only.
        var editSlot = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch };
        DocumentEditBar? edits = null;
        var documentsPanel = EnginePage(editSlot, filterRow, previousRead, Surface(browser, 0, 12));
        var graphPanel = Stack();
        var graphSection = new ContentControl { Content = graphPanel, HorizontalContentAlignment = HorizontalAlignment.Stretch };
        // ---- AQL view: editor, bind parameters, results or plan ----
        var documentsView = new Button { Content = "Documents" };
        var aqlView = new Button { Content = "AQL" };
        ServerPane server = null!;
        AutomationProperties.SetName(documentsView, "Documents view");
        AutomationProperties.SetName(aqlView, "AQL view");
        var views = SegmentedButtons(0, documentsView, aqlView);
        var aql = new EngineQueryEditor(ArangoRoute, EditorLanguage.Aql, "AQL query", height: 180);
        var editor = aql.Editor;
        var bindParameters = new TextBox
        {
            Header = "Bind parameters (JSON)", PlaceholderText = "{\"state\": \"received\"}", FontFamily = Trail.Mono, FontSize = 12.5,
            AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, MinHeight = 34, MaxHeight = 120
        };
        AutomationProperties.SetName(bindParameters, "AQL bind parameters");
        var runAql = Button("Run", accent: true);
        var explainAql = Button("Explain");
        var profileAql = Button("Profile");
        runAql.Name = "ArangoRunAql"; explainAql.Name = "ArangoExplainAql"; profileAql.Name = "ArangoProfileAql";
        AutomationProperties.SetName(runAql, "Run AQL query");
        AutomationProperties.SetName(explainAql, "Explain AQL query");
        AutomationProperties.SetName(profileAql, "Profile AQL query");
        ToolTipService.SetToolTip(profileAql, "Run the query with profiling and show each plan step's own time and row counts");
        var results = new ListView { SelectionMode = ListViewSelectionMode.Single, ItemContainerStyle = documents.ItemContainerStyle };
        AutomationProperties.SetName(results, "AQL results");
        var resultJson = new TextBox
        {
            Header = "JSON inspector", IsReadOnly = true, FontFamily = Trail.Mono, FontSize = 12.5,
            TextWrapping = TextWrapping.Wrap, AcceptsReturn = true, MinHeight = 220
        };
        var copyResult = Button("Copy JSON");
        var resultSummary = Muted("Run a query to see its results here. Queries are checked by ArangoDB and refused if they would change data.", 12.5);
        resultSummary.TextWrapping = TextWrapping.Wrap;
        var planView = new PlanStepsView { Visibility = Visibility.Collapsed };
        var resultList = Themed(new Border { Child = results, Width = 300, BorderThickness = new Thickness(0, 0, 1, 0) }, (b, dark) => b.BorderBrush = HighContrast ? SystemText() : BrandUi.LineBrush(dark));
        var resultDetail = new ScrollViewer { Content = Stack(resultJson, copyResult), Padding = new Thickness(16, 12, 16, 12), VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        var resultBrowser = new Grid();
        resultBrowser.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        resultBrowser.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        resultBrowser.Children.Add(resultList);
        Grid.SetColumn(resultDetail, 1); resultBrowser.Children.Add(resultDetail);
        var resultArea = new Grid();
        resultArea.Children.Add(resultBrowser);
        resultArea.Children.Add(planView);
        var aqlPanel = EnginePage(Surface(Stack(editor, bindParameters, CommandRow([runAql, explainAql, profileAql], [aql.Library])), 14), resultSummary, Surface(resultArea, 0, 12));
        aqlPanel.Visibility = Visibility.Collapsed;
        IReadOnlyList<JsonElement> aqlRows = [];
        bool aqlMode = false;

        IReadOnlyList<JsonElement> visible = [];
        string? activeField = null;
        string activeFilter = "";
        int page = 0;
        bool more = false, changing = false;

        Button? explorerOpen = null, servicesOpen = null, searchOpen = null, collectionsOpen = null, queriesOpen = null;
        Action? hideServices = null, hideSearch = null, hideCollections = null, hideQueries = null;
        Func<Grid>? servicesOver = null;
        Action? hideExplorer = null;
        void UpdateControls()
        {
            bool idle = arangoOperation is null, connected = arangoSession is not null;
            bool collection = connected && collections.SelectedItem is ArangoWorkspace.Collection;
            bool graph = connected && graphs.SelectedItem is ArangoWorkspace.Graph;
            bool matching = activeField == field.Text && activeFilter == filter.Text;
            address.IsEnabled = idle;
            connect.Content = connected ? "Switch connection" : "Connect";
            connect.IsEnabled = idle && !string.IsNullOrWhiteSpace(address.Password);
            disconnect.IsEnabled = refresh.IsEnabled = loadGraphs.IsEnabled = collections.IsEnabled = graphs.IsEnabled = idle && connected;
            run.IsEnabled = field.IsEnabled = filter.IsEnabled = idle && collection;
            previous.IsEnabled = idle && collection && matching && page > 0;
            next.IsEnabled = idle && collection && matching && more;
            previousRead.Visibility = collection && activeField is not null && !matching ? Visibility.Visible : Visibility.Collapsed;
            copy.IsEnabled = idle && documents.SelectedIndex >= 0;
            edgeSection.IsEnabled = idle;
            edgeSection.Visibility = edgeEndpoints.Children.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
            cancel.Visibility = idle ? Visibility.Collapsed : Visibility.Visible;
            graphSection.Visibility = !aqlMode && graph ? Visibility.Visible : Visibility.Collapsed;
            if (explorerOpen is not null) explorerOpen.IsEnabled = idle && graph;
            if (servicesOpen is not null) servicesOpen.IsEnabled = idle && connected;
            if (searchOpen is not null) searchOpen.IsEnabled = idle && connected;
            if (collectionsOpen is not null) collectionsOpen.IsEnabled = idle && connected;
            if (queriesOpen is not null) queriesOpen.IsEnabled = idle && connected;
            graphSection.IsEnabled = idle;
            documentsPanel.Visibility = aqlMode || graph ? Visibility.Collapsed : Visibility.Visible;
            aqlPanel.Visibility = aqlMode ? Visibility.Visible : Visibility.Collapsed;
            bool written = !string.IsNullOrWhiteSpace(editor.Text);
            runAql.IsEnabled = explainAql.IsEnabled = profileAql.IsEnabled = idle && connected && written;
            aql.IsEnabled = bindParameters.IsEnabled = idle && connected;
            if (server is not null) server.Open.IsEnabled = idle && connected;
            copyResult.IsEnabled = idle && results.SelectedIndex >= 0;
            edits?.Refresh();
            var chosen = collections.SelectedItem as ArangoWorkspace.Collection;
            var chosenGraph = graphs.SelectedItem as ArangoWorkspace.Graph;
            if (aqlMode)
            {
                header.Set(arangoSession?.Identity ?? "", "AQL query", "Read-only", connected ? $"{collections.Items.Count:N0} collections" : "Not connected", tone: Tone.Good);
                RefreshShell();
                return;
            }
            header.Set(arangoSession?.Identity ?? "", chosenGraph?.Name ?? chosen?.Name ?? "ArangoDB",
                chosenGraph is not null ? "Graph" : chosen is null ? null : chosen.Edge ? "Edge collection" : "Collection",
                chosenGraph is not null ? $"{chosenGraph.Edges.Count:N0} edge definitions" : chosen is null ? (connected ? statusLine.Text : "Not connected") : heading.Text.Replace("Documents · ", ""), tone: Tone.Good);
            RefreshShell();
        }

        void ShowDocuments(IReadOnlyList<JsonElement> items)
        {
            visible = items;
            document.Text = "";
            edgeEndpoints.Children.Clear();
            documents.ItemsSource = items.Select((item, index) =>
            {
                if (item.ValueKind != JsonValueKind.Object) return $"Document {index + 1}";
                var key = item.TryGetProperty("_key", out var identifier) ? identifier.GetString() : null;
                if (collections.SelectedItem is ArangoWorkspace.Collection { Edge: true } &&
                    ArangoWorkspace.ReadEdgeEndpoint(item, "_from") is { } start && ArangoWorkspace.ReadEdgeEndpoint(item, "_to") is { } end)
                    return $"{key} · {start.Identifier} → {end.Identifier}";
                return key ?? $"Document {index + 1}";
            }).ToArray();
            documents.SelectedIndex = items.Count == 0 ? -1 : 0;
        }

        void ClearPreview()
        {
            page = 0;
            more = false;
            activeField = null;
            heading.Text = "Documents";
            ShowDocuments([]);
        }

        async Task Work(string message, Func<CancellationToken, Task> action, int seconds = 18)
        {
            if (arangoOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            arangoOperation = token;
            statusLine.Text = message;
            UpdateControls();
            try { await action(token.Token); }
            catch (OperationCanceledException) { statusLine.Text = "ArangoDB operation stopped."; }
            catch (HttpRequestException ex) when (ex.StatusCode is not null) { statusLine.Text = ex.Message; }
            catch (HttpRequestException) { statusLine.Text = "Could not contact ArangoDB. Check the endpoint and TLS settings."; }
            catch (JsonException) { statusLine.Text = "Check the JSON value and the ArangoDB response."; }
            catch (InvalidDataException ex) { statusLine.Text = ex.Message; }
            catch (ArgumentException ex) { statusLine.Text = ex.Message; }
            finally
            {
                arangoOperation = null;
                UpdateControls();
            }
        }

        void PresentPage(ArangoWorkspace.Collection collection, int target, string fieldName, string value, ArangoWorkspace.Preview preview)
        {
            page = target;
            more = preview.More;
            activeField = fieldName;
            activeFilter = value;
            heading.Text = $"{collection.Name} · {(collection.Edge ? "Edges" : "Documents")} · Page {page + 1:N0}";
            ShowDocuments(preview.Documents);
            statusLine.Text = $"{visible.Count:N0} documents on this page" + (preview.More ? " · More documents available" : "");
        }

        Task Browse(int target) => Work("Reading ArangoDB documents…", async token =>
        {
            if (arangoSession is not { } session || collections.SelectedItem is not ArangoWorkspace.Collection collection) return;
            var fieldName = field.Text;
            var value = filter.Text;
            var preview = await session.Browse(collection, target, ArangoWorkspace.ParseFilter(fieldName, value), token);
            token.ThrowIfCancellationRequested();
            PresentPage(collection, target, fieldName, value, preview);
        });

        void SelectCollection(ArangoWorkspace.Collection target, string fieldName, string value)
        {
            if (!Equals(collections.SelectedItem, target)) edits?.Reset();
            changing = true;
            graphs.SelectedIndex = -1;
            collections.SelectedItem = target;
            changing = false;
            field.Text = fieldName;
            filter.Text = value;
        }

        async Task OpenCollection(ArangoWorkspace.Collection target)
        {
            if (arangoOperation is not null) return;
            SelectCollection(target, "", "");
            ClearPreview();
            await Browse(0);
        }

        Task FollowEdge(ArangoWorkspace.Collection target, ArangoWorkspace.EdgeEndpoint endpoint) =>
            Work("Opening ArangoDB document…", async token =>
            {
                if (arangoSession is not { } session) return;
                var query = endpoint.FilterValue;
                var result = await session.Browse(target, 0, ArangoWorkspace.ParseFilter("_id", query), token);
                token.ThrowIfCancellationRequested();
                if (result.Documents.Count == 0)
                {
                    statusLine.Text = $"Document {endpoint.Identifier} is unavailable. The edge is still open.";
                    return;
                }
                SelectCollection(target, "_id", query);
                PresentPage(target, 0, "_id", query, result);
            });

        void ShowEdgeEndpoints(JsonElement item)
        {
            if (collections.SelectedItem is not ArangoWorkspace.Collection { Edge: true }) return;
            foreach (var (member, role) in new[] { ("_from", "From"), ("_to", "To") })
            {
                if (ArangoWorkspace.ReadEdgeEndpoint(item, member) is not { } endpoint) continue;
                var target = collections.Items.OfType<ArangoWorkspace.Collection>().FirstOrDefault(entry => entry.Name == endpoint.Collection);
                var button = Button(endpoint.Identifier);
                button.IsEnabled = target is not null;
                AutomationProperties.SetName(button, $"{role}, {endpoint.Identifier}");
                if (target is null) ToolTipService.SetToolTip(button, "Collection unavailable on this connection.");
                else button.Click += async (_, _) => await FollowEdge(target, endpoint);
                edgeEndpoints.Children.Add(Row(Eyebrow(role), button));
            }
        }

        void SetCollections(IReadOnlyList<ArangoWorkspace.Collection> items)
        {
            changing = true;
            collections.ItemsSource = items;
            collections.SelectedIndex = -1;
            changing = false;
            ClearPreview();
            statusLine.Text = $"{items.Count:N0} collections";
            ShowGraph();
        }

        void ShowGraph()
        {
            hideExplorer?.Invoke();
            graphPanel.Children.Clear();
            if (graphs.SelectedItem is not ArangoWorkspace.Graph graph)
            {
                if (collections.SelectedItem is null) heading.Text = "Documents";
                UpdateControls();
                return;
            }
            heading.Text = $"{graph.Name} · Named graph";
            void AddCollections(StackPanel section, string role, IReadOnlyList<string> names)
            {
                section.Children.Add(Eyebrow(role));
                foreach (var name in names)
                {
                    var target = collections.Items.OfType<ArangoWorkspace.Collection>().FirstOrDefault(item => item.Name == name);
                    var action = Button(name);
                    action.HorizontalAlignment = HorizontalAlignment.Left;
                    action.IsEnabled = target is not null;
                    AutomationProperties.SetName(action, $"{role}, {name}");
                    if (target is null) ToolTipService.SetToolTip(action, "Collection unavailable on this connection.");
                    else action.Click += async (_, _) => await OpenCollection(target);
                    section.Children.Add(action);
                }
            }

            foreach (var edge in graph.Edges)
            {
                var section = Stack();
                AddCollections(section, "Edge collection", [edge.Collection]);
                AddCollections(section, "From", edge.From);
                AddCollections(section, "To", edge.To);
                graphPanel.Children.Add(Surface(section, 10));
            }
            if (graph.OrphanCollections.Count > 0) AddCollections(graphPanel, "Orphan vertex collections", graph.OrphanCollections);
            if (graphPanel.Children.Count == 0) graphPanel.Children.Add(Text("No collections are declared for this graph.", 13));
            UpdateControls();
        }

        void ShowMode(bool query)
        {
            if (query) edits?.Reset();
            server?.Hide();
            hideExplorer?.Invoke();
            hideServices?.Invoke();
            hideSearch?.Invoke();
            hideCollections?.Invoke();
            hideQueries?.Invoke();
            aqlMode = query;
            if (views.Tag is Action<int> select) select(query ? 1 : 0);
            UpdateControls();
            if (query) editor.Input.Focus(FocusState.Programmatic);
        }

        void LoadRecent() => aql.Connect(arangoSession?.Identity);

        void SetCatalog(IReadOnlyList<ArangoWorkspace.Collection> items, IReadOnlyList<ArangoWorkspace.Graph>? named = null) =>
            editor.Catalog = items.Select(item => new Completion(item.Name, item.Name, item.Edge ? "Edge collection" : "Collection"))
                .Concat((named ?? []).Select(graph => new Completion(graph.Name, $"'{graph.Name}'", "Graph"))).ToList();

        static string Describe(JsonElement item, int index) => item.ValueKind switch
        {
            JsonValueKind.Object when item.TryGetProperty("_id", out var id) && id.ValueKind == JsonValueKind.String => id.GetString()!,
            JsonValueKind.Object => $"Object {index + 1} · {item.EnumerateObject().Count():N0} fields",
            JsonValueKind.Array => $"Array {index + 1} · {item.GetArrayLength():N0} items",
            JsonValueKind.String => item.GetString() is { } text && text.Length > 60 ? text[..60] + "…" : item.GetString() ?? "",
            _ => item.GetRawText()
        };

        void ShowPlan(ArangoWorkspace.AqlPlan plan)
        {
            planView.Show(plan.Steps.Select(step => new PlanStep(step.Depth, step.Label, step.Detail, step.Items, step.Cost, step.FullScan)).ToArray(),
                new[] { $"Estimated cost {plan.Cost:N1}",
                        plan.Indexes.Count == 0 ? "No index is used." : "Indexes used: " + string.Join(", ", plan.Indexes),
                        plan.Rules.Count == 0 ? "No optimizer rules applied." : "Optimizer rules: " + string.Join(", ", plan.Rules) }
                    .Concat(plan.Warnings.Select(warning => "Warning: " + warning)), "items");
            resultBrowser.Visibility = Visibility.Collapsed;
            planView.Visibility = Visibility.Visible;
        }

        Task RunQuery(bool explain) => Work(explain ? "Explaining the AQL query…" : "Running the AQL query…", async token =>
        {
            if (arangoSession is not { } session) return;
            var text = editor.Text;
            var parameters = bindParameters.Text;
            var clock = System.Diagnostics.Stopwatch.StartNew();
            if (explain)
            {
                var plan = await session.ExplainAql(text, parameters, token);
                token.ThrowIfCancellationRequested();
                ShowPlan(plan);
                resultSummary.Text = $"Plan with {plan.Steps.Count:N0} steps · estimated cost {plan.Cost:N1}" +
                    (plan.Steps.Any(step => step.FullScan) ? " · includes a full collection scan" : "");
                statusLine.Text = "Plan ready.";
                return;
            }
            var result = await session.RunAql(text, parameters, token);
            token.ThrowIfCancellationRequested();
            aqlRows = result.Rows;
            resultBrowser.Visibility = Visibility.Visible;
            planView.Visibility = Visibility.Collapsed;
            resultJson.Text = "";
            results.ItemsSource = aqlRows.Select(Describe).ToArray();
            results.SelectedIndex = aqlRows.Count == 0 ? -1 : 0;
            var scanned = result.ScannedFull + result.ScannedIndex;
            resultSummary.Text = (aqlRows.Count == 0 ? "No results" : $"{aqlRows.Count:N0} results") +
                (result.More ? $" · showing the first {ArangoWorkspace.AqlRowLimit:N0}" : "") +
                $" · {result.Seconds * 1000:N1} ms on the server · {scanned:N0} documents scanned" +
                (result.ScannedFull > 0 ? $" ({result.ScannedFull:N0} by full scan)" : "") +
                string.Concat(result.Warnings.Select(warning => " · Warning: " + warning));
            statusLine.Text = "Query finished.";
            aql.Record(text, parameters, aqlRows.Count, clock.ElapsedMilliseconds);
        });

        // Profile (README, ArangoDB queries): the query runs read-only with profiling, and the plan shows each step's
        // own time, rows out against the estimate, and calls.
        Task ProfileQuery() => Work("Profiling the AQL query…", async token =>
        {
            if (arangoSession is not { } session) return;
            var profile = await session.ProfileAql(editor.Text, bindParameters.Text, token);
            token.ThrowIfCancellationRequested();
            planView.Show(profile.Steps.Select(p => new PlanStep(p.Step.Depth, p.Step.Label, p.Step.Detail, p.Calls == 0 ? null : p.Items, p.Step.Cost,
                p.Step.FullScan, ArangoQueries.StepNote(p))).ToArray(), ArangoQueries.Summary(profile), "out");
            resultBrowser.Visibility = Visibility.Collapsed;
            planView.Visibility = Visibility.Visible;
            var slowest = profile.Steps.OrderByDescending(p => p.Seconds).FirstOrDefault();
            resultSummary.Text = $"Profiled in {profile.Seconds * 1000:N2} ms · {profile.Rows:N0} rows" + (profile.More ? " and more" : "") +
                (slowest is { Seconds: > 0 } ? $" · most time in {slowest.Step.Label.ToLowerInvariant()} ({slowest.Share:P0})" : "");
            statusLine.Text = "Profile ready.";
        });
        profileAql.Click += async (_, _) => await ProfileQuery();

        address.PasswordChanged += (_, _) => UpdateControls();
        documentsView.Click += (_, _) => ShowMode(false);
        aqlView.Click += (_, _) => ShowMode(true);
        aql.Changed += UpdateControls;
        aql.Report = message => statusLine.Text = message;
        aql.CurrentParameters = () => bindParameters.Text.Trim();
        aql.Opened += parameters => bindParameters.Text = parameters;
        aql.RunRequested += async () => { if (runAql.IsEnabled) await RunQuery(false); };
        runAql.Click += async (_, _) => await RunQuery(false);
        explainAql.Click += async (_, _) => await RunQuery(true);
        results.SelectionChanged += (_, _) =>
        {
            var index = results.SelectedIndex;
            resultJson.Text = index >= 0 && index < aqlRows.Count
                ? JsonSerializer.Serialize(aqlRows[index], new JsonSerializerOptions { WriteIndented = true }) : "";
            UpdateControls();
        };
        copyResult.Click += (_, _) =>
        {
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(resultJson.Text);
            SafeClipboard.Set(data);
            statusLine.Text = "Result copied.";
        };
        field.TextChanged += (_, _) => UpdateControls();
        filter.TextChanged += (_, _) => UpdateControls();
        SavedConnectionBar saved = null!;
        saved = SavedConnections("arango", () => address.Password, async full =>
        {
            address.Password = full; var before = arangoSession;
            await ConnectArango();
            return arangoSession is not null && !ReferenceEquals(before, arangoSession);
        }, ArangoWorkspace.SplitPassword, () => arangoSession?.Identity);
        connect.Click += async (_, _) => await ConnectArango();
        async Task ConnectArango()
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            await OpenArango();
        }
        Task OpenArango() => Work("Opening ArangoDB…", async token =>
        {
            var full = address.Password.Trim();
            var session = new ArangoWorkspace(full);
            var items = await session.Collections(token);
            token.ThrowIfCancellationRequested();
            arangoSession = session;
            edits?.Reset();
            address.Password = "";
            identity.Text = session.Identity;
            graphs.ItemsSource = null;
            SetCollections(items);
            SetCatalog(items);
            if (string.IsNullOrWhiteSpace(editor.Text) && items.FirstOrDefault(item => !item.Edge) is { } starter)
                editor.Text = $"FOR doc IN {starter.Name}\r  SORT doc._key\r  LIMIT 20\r  RETURN doc";
            LoadRecent();
            saved.Connected(full);
            RefreshShell();
        });
        disconnect.Click += async (_, _) =>
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            arangoSession = null;
            edits?.Reset();
            server.Hide();
            address.Password = "";
            SetCollections([]);
            graphs.ItemsSource = null;
            identity.Text = "Disconnected";
            statusLine.Text = "Enter an ArangoDB connection URI.";
            editor.Catalog = [];
            results.ItemsSource = null;
            aqlRows = [];
            resultJson.Text = "";
            planView.Show([], []);
            LoadRecent();
            saved.Disconnected();
            RefreshShell();
            UpdateControls();
        };
        refresh.Click += async (_, _) => await Work("Refreshing ArangoDB collections…", async token =>
        {
            if (arangoSession is { } session) SetCollections(await session.Collections(token));
        });
        loadGraphs.Click += async (_, _) => await Work("Reading named graphs…", async token =>
        {
            if (arangoSession is not { } session) return;
            var items = await session.Graphs(token);
            var selected = (graphs.SelectedItem as ArangoWorkspace.Graph)?.Name;
            graphs.ItemsSource = items;
            graphs.SelectedItem = items.FirstOrDefault(item => item.Name == selected);
            SetCatalog(collections.Items.OfType<ArangoWorkspace.Collection>().ToArray(), items);
            statusLine.Text = $"{items.Count:N0} named graphs";
        });
        collections.SelectionChanged += async (_, _) =>
        {
            if (changing) return;
            edits?.Reset();
            if (collections.SelectedItem is not null && aqlMode) ShowMode(false);
            if (collections.SelectedItem is ArangoWorkspace.Collection target) await OpenCollection(target);
            else
            {
                ClearPreview();
                UpdateControls();
            }
        };
        graphs.SelectionChanged += (_, _) =>
        {
            if (graphs.SelectedItem is ArangoWorkspace.Graph)
            {
                edits?.Reset();
                if (aqlMode) ShowMode(false);
                changing = true;
                collections.SelectedIndex = -1;
                changing = false;
                ClearPreview();
            }
            ShowGraph();
        };
        documents.SelectionChanged += (_, _) =>
        {
            var index = documents.SelectedIndex;
            edgeEndpoints.Children.Clear();
            document.Text = index >= 0 && index < visible.Count
                ? JsonSerializer.Serialize(visible[index], new JsonSerializerOptions { WriteIndented = true }) : "";
            if (index >= 0 && index < visible.Count) ShowEdgeEndpoints(visible[index]);
            UpdateControls();
        };
        run.Click += async (_, _) => await Browse(0);
        previous.Click += async (_, _) => { if (previous.IsEnabled) await Browse(page - 1); };
        next.Click += async (_, _) => { if (next.IsEnabled) await Browse(page + 1); };
        cancel.Click += (_, _) => arangoOperation?.Cancel();
        copy.Click += (_, _) =>
        {
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(document.Text);
            SafeClipboard.Set(data);
            statusLine.Text = "Document copied.";
        };
        runArangoBrowse = async () => { if (run.IsEnabled) await Browse(0); };
        edits = BuildDocumentEdits(new DocumentEditHost(
            () => arangoSession,
            () => !aqlMode && arangoSession is not null && graphs.SelectedItem is null && collections.SelectedItem is ArangoWorkspace.Collection shown ? shown.Name : null,
            () => documents.SelectedIndex is var index && index >= 0 && index < visible.Count && visible[index].ValueKind == JsonValueKind.Object &&
                visible[index].TryGetProperty("_key", out var key) && key.ValueKind == JsonValueKind.String ? key.GetString() : null,
            () => arangoOperation is not null,
            (message, seconds, operation) => Work(message, operation, seconds),
            text => statusLine.Text = text,
            () => Browse(page),
            () => activeEngineConnections.TryGetValue("arango", out var active) && active.Production,
            UpdateControls));
        editSlot.Content = edits.View;

        // ---- Sidebar and tabs ----
        engineExplorers[ArangoRoute] = EngineExplorer(null, Row(refresh, loadGraphs), SidebarGroup("Collections", first: true), SidebarList(collections), SidebarGroup("Graphs"), SidebarList(graphs));
        engineObjects[ArangoRoute] = (() => (graphs.SelectedItem as ArangoWorkspace.Graph)?.Name ?? (collections.SelectedItem as ArangoWorkspace.Collection)?.Name, name =>
        {
            if (collections.Items.OfType<ArangoWorkspace.Collection>().FirstOrDefault(c => c.Name == name) is { } found) collections.SelectedItem = found;
            else if (graphs.Items.OfType<ArangoWorkspace.Graph>().FirstOrDefault(g => g.Name == name) is { } graph) graphs.SelectedItem = graph;
            return Task.CompletedTask;
        });
        engineDisconnect[ArangoRoute] = () => InvokeButton(disconnect);

        // ---- Page: connection strip, object header, documents or the selected graph ----
        var strip = Surface(ScrollTools(Row(saved.Picker, address, connect, disconnect, cancel, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[ArangoRoute] = strip;
        heading.Visibility = Visibility.Collapsed;
        var body = new Grid();
        body.Children.Add(documentsPanel);
        body.Children.Add(new ScrollViewer { Content = graphSection, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
        body.Children.Add(aqlPanel);
        server = new ServerPane(body, "ArangoDB");
        Task ReadServer() => Work("Reading server status…", async token =>
        {
            if (arangoSession is not { } current) return;
            var overview = await current.ServerStatus(token);
            token.ThrowIfCancellationRequested();
            server.Show(overview);
            statusLine.Text = $"ArangoDB server · {overview.Activity.Rows.Count:N0} active";
        });
        server.Open.Click += async (_, _) => await ReadServer();
        server.RefreshRequested += async () => await ReadServer();
        server.Activity.Inspect += InspectCell;

        // The graph explorer (README, ArangoDB graph): a start document, depth, direction or a path target.
        var startDocument = new TextBox { Header = "Start document", PlaceholderText = "collection/key", MinWidth = 220 };
        var depth = new ComboBox { Header = "Depth", ItemsSource = new[] { "1", "2", "3" }, SelectedIndex = 0 };
        var direction = new ComboBox { Header = "Direction", ItemsSource = new[] { "Any", "Outbound", "Inbound" }, SelectedIndex = 0 };
        var pathTarget = new TextBox { Header = "Shortest path to (optional)", PlaceholderText = "collection/key", MinWidth = 220 };
        var draw = Button("Draw", accent: true);
        draw.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(draw, "Draw the graph from the start document");
        var explorer = new InsightPane(server.Over(), "Explore", "Explore this named graph from a document",
            "Draw a document's neighbours, expand them by clicking, or find the shortest path between two documents",
            Row(startDocument, depth, direction, pathTarget, draw), figureHeight: 470);
        var explored = new ArangoGraph();
        async Task Traverse(string from, bool fresh, CancellationToken token)
        {
            if (arangoSession is not { } current) return;
            var (query, parameters) = fresh && explored.Target.Length > 0
                ? ArangoGraph.ShortestPath(explored.Graph, from, explored.Target)
                : ArangoGraph.Traversal(explored.Graph, from, fresh ? explored.Depth : 1, fresh ? explored.Direction : "ANY");
            var result = await current.RunAql(query, parameters, token);
            token.ThrowIfCancellationRequested();
            if (fresh) explored.Clear();
            foreach (var row in result.Rows) explored.Merge(row, fresh);
            if (!fresh) explored.Select(from);
            explorer.Show(explored.Report());
            statusLine.Text = $"{explored.Nodes.Count:N0} documents and {explored.Edges.Count:N0} edges drawn";
        }
        Task Explore() => Work("Drawing the graph…", async token =>
        {
            if (arangoSession is not { } current || graphs.SelectedItem is not ArangoWorkspace.Graph graph) return;
            if (string.IsNullOrWhiteSpace(startDocument.Text))
            {
                // Start from the first document of the graph's first vertex collection.
                var first = graph.Edges.SelectMany(e => e.From).Concat(graph.OrphanCollections)
                    .Select(name => collections.Items.OfType<ArangoWorkspace.Collection>().FirstOrDefault(c => c.Name == name)).FirstOrDefault(c => c is not null);
                if (first is null) return;
                var preview = await current.Browse(first, 0, null, token);
                if (preview.Documents.FirstOrDefault() is { } document && document.TryGetProperty("_id", out var id)) startDocument.Text = id.GetString() ?? "";
            }
            explored.Graph = graph.Name;
            explored.Start = startDocument.Text.Trim();
            explored.Depth = depth.SelectedIndex + 1;
            explored.Direction = ArangoGraph.Directions[Math.Max(0, direction.SelectedIndex)];
            explored.Target = pathTarget.Text.Trim();
            await Traverse(explored.Start, true, token);
        });
        explorerOpen = explorer.Open;
        // Services: Foxx services and user-defined AQL functions (README, ArangoDB services).
        var services = new InsightPane(explorer.Over(), "Services", "Show this database's Foxx services and AQL functions",
            "Foxx microservices mounted in this database and user-defined AQL functions");
        servicesOpen = services.Open;
        hideServices = services.Hide;
        Task ReadServices() => Work("Reading services…", async token =>
        {
            if (arangoSession is not { } current) return;
            var reading = await current.Services(token);
            token.ThrowIfCancellationRequested();
            services.Show(ArangoServices.Report(reading));
            statusLine.Text = $"{reading.Services.Count:N0} Foxx services · {reading.Functions.Count:N0} AQL functions";
        });
        services.Open.Click += async (_, _) => await ReadServices();
        services.RefreshRequested += async () => await ReadServices();
        // Search: views, analyzers and vector indexes (README, ArangoDB search).
        var searchTarget = new ComboBox { Header = "View, vector index or analyzer", MinWidth = 260 };
        var searchText = new TextBox { Header = "Words, vector or text", PlaceholderText = "parcel shipment   or   [0.1, 0.2, 0.3]", MinWidth = 300 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(runSearch, "Run the search");
        var search = new InsightPane(services.Over(), "Search", "Search this database's views and vector indexes, or try an analyzer",
            "ArangoSearch and search-alias views ranked by BM25, vector indexes by their metric, and how an analyzer splits text",
            Row(searchTarget, searchText, runSearch));
        searchOpen = search.Open;
        hideSearch = search.Hide;
        Task RunSearch(bool run) => Work(run ? "Searching…" : "Reading views, analyzers and vector indexes…", async token =>
        {
            if (arangoSession is not { } current) return;
            var reading = await current.SearchTargets(token);
            token.ThrowIfCancellationRequested();
            var chosen = searchTarget.SelectedItem as string;
            var names = reading.Views.Select(ArangoSearch.TargetName).Concat(reading.Vectors.Select(ArangoSearch.TargetName))
                .Concat(reading.Analyzers.Select(ArangoSearch.TargetName)).ToList();
            searchTarget.ItemsSource = names;
            searchTarget.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            ArangoSearch.Analyzer? tried = null;
            IReadOnlyList<string>? tokens = null;
            if (run && searchTarget.SelectedItem is string target && !string.IsNullOrWhiteSpace(searchText.Text))
            {
                if (reading.Views.FirstOrDefault(v => ArangoSearch.TargetName(v) == target) is { } view)
                    found = await current.SearchView(view, searchText.Text, SearchHits.DefaultLimit, token);
                else if (reading.Vectors.FirstOrDefault(v => ArangoSearch.TargetName(v) == target) is { } vectors)
                    found = await current.SearchVector(vectors, searchText.Text, SearchHits.DefaultLimit, token);
                else if (reading.Analyzers.FirstOrDefault(a => ArangoSearch.TargetName(a) == target) is { } analyzer)
                    (tried, tokens) = (analyzer, await current.Tokens(analyzer.Name, searchText.Text, token));
            }
            token.ThrowIfCancellationRequested();
            search.Show(ArangoSearch.Report(reading, found, "", tried, tokens));
            statusLine.Text = found is not null ? $"{found.Hits.Count:N0} results from {found.Target}"
                : tokens is not null ? $"{tokens.Count:N0} tokens" : $"{reading.Views.Count:N0} views · {reading.Vectors.Count:N0} vector indexes";
        });
        search.Open.Click += async (_, _) => await RunSearch(false);
        search.RefreshRequested += async () => await RunSearch(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await RunSearch(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await RunSearch(true); } };
        // Collections: every index, the collection figures and schema rules (README, ArangoDB collections).
        var collectionsPane = new InsightPane(search.Over(), "Collections", "Show every collection's indexes, figures and schema rules",
            "Indexes of every type with their options and memory, document counts and sizes, and JSON Schema rules");
        collectionsOpen = collectionsPane.Open;
        hideCollections = collectionsPane.Hide;
        Task ReadCollections() => Work("Reading indexes and collection figures…", async token =>
        {
            if (arangoSession is not { } current) return;
            var reading = await current.CollectionDetails(token);
            token.ThrowIfCancellationRequested();
            collectionsPane.Show(ArangoCollections.Report(reading));
            statusLine.Text = $"{reading.Collections.Count:N0} collections · {reading.Indexes.Count:N0} indexes";
        });
        collectionsPane.Open.Click += async (_, _) => await ReadCollections();
        collectionsPane.RefreshRequested += async () => await ReadCollections();
        // Queries: running and slow AQL queries and the tracking settings (README, ArangoDB queries). Read only.
        var queriesPane = new InsightPane(collectionsPane.Over(), "Queries", "Show running and slow AQL queries",
            "AQL queries running now and recent slow ones with their bind variables, and the query tracking settings");
        queriesOpen = queriesPane.Open;
        hideQueries = queriesPane.Hide;
        Task ReadQueries() => Work("Reading running and slow queries…", async token =>
        {
            if (arangoSession is not { } current) return;
            var reading = await current.Queries(token);
            token.ThrowIfCancellationRequested();
            queriesPane.Show(ArangoQueries.Report(reading));
            statusLine.Text = $"{reading.Running.Count:N0} running · {reading.Slow.Count:N0} slow";
        });
        queriesPane.Open.Click += async (_, _) => await ReadQueries();
        queriesPane.RefreshRequested += async () => await ReadQueries();
        servicesOver = queriesPane.Over;
        hideExplorer = explorer.Hide;
        explorer.Open.Click += async (_, _) => await Explore();
        draw.Click += async (_, _) => await Explore();
        explorer.RefreshRequested += async () => await Explore();
        explorer.Figure.Picked += async id => await Work("Drawing neighbours…", token => Traverse(id, false, token));
        var layout = EnginePage(strip, header.Root, CommandRow([views], [explorer.Open, servicesOpen!, searchOpen!, collectionsOpen!, queriesOpen!, server.Open]), statusLine, servicesOver!());
        UpdateControls();
        return layout;
    }
}
