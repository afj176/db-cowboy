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
        var collections = new ListView { Height = 195, SelectionMode = ListViewSelectionMode.Single };
        var graphs = new ListView { Height = 130, SelectionMode = ListViewSelectionMode.Single };
        var documents = new ListView { Height = 155, SelectionMode = ListViewSelectionMode.Single };
        AutomationProperties.SetName(collections, "ArangoDB document and edge collections");
        AutomationProperties.SetName(graphs, "ArangoDB named graphs");
        AutomationProperties.SetName(documents, "ArangoDB documents");
        var field = new TextBox { Header = "Filter field", PlaceholderText = "state", Width = 140 };
        var filter = new TextBox { Header = "JSON value", PlaceholderText = "\"received\"", Width = 155 };
        var document = new TextBox
        {
            Header = "JSON inspector", IsReadOnly = true, FontFamily = new FontFamily("Consolas"),
            TextWrapping = TextWrapping.Wrap, AcceptsReturn = true, Height = 200
        };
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
        var documentsPanel = Stack(Row(field, filter, run), Row(previous, next), previousRead, documents, edgeSection, document, copy);
        var graphPanel = Stack();
        var graphSection = new ContentControl { Content = graphPanel, HorizontalContentAlignment = HorizontalAlignment.Stretch };
        IReadOnlyList<JsonElement> visible = [];
        string? activeField = null;
        string activeFilter = "";
        int page = 0;
        bool more = false, changing = false;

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
            graphSection.Visibility = graph ? Visibility.Visible : Visibility.Collapsed;
            graphSection.IsEnabled = idle;
            documentsPanel.Visibility = graph ? Visibility.Collapsed : Visibility.Visible;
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

        async Task Work(string message, Func<CancellationToken, Task> action)
        {
            if (arangoOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(18));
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

        address.PasswordChanged += (_, _) => UpdateControls();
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
        Task ConnectArango() => Work("Opening ArangoDB…", async token =>
        {
            var full = address.Password.Trim();
            var session = new ArangoWorkspace(full);
            var items = await session.Collections(token);
            token.ThrowIfCancellationRequested();
            arangoSession = session;
            address.Password = "";
            identity.Text = session.Identity;
            graphs.ItemsSource = null;
            SetCollections(items);
            saved.Connected(full);
            UpdateTitleConnection();
        });
        disconnect.Click += (_, _) =>
        {
            arangoSession = null;
            address.Password = "";
            SetCollections([]);
            graphs.ItemsSource = null;
            identity.Text = "Disconnected";
            statusLine.Text = "Enter an ArangoDB connection URI.";
            saved.Disconnected();
            UpdateTitleConnection();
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
            statusLine.Text = $"{items.Count:N0} named graphs";
        });
        collections.SelectionChanged += async (_, _) =>
        {
            if (changing) return;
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
        UpdateControls();

        var workbench = new Grid { ColumnSpacing = 16 };
        workbench.ColumnDefinitions.Add(new() { Width = new GridLength(245) });
        workbench.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        workbench.Children.Add(Surface(Stack(Eyebrow("Collections"), refresh, collections, Eyebrow("Graphs"), loadGraphs, graphs), 12));
        var inspector = Surface(Stack(heading, documentsPanel, graphSection), 12);
        Grid.SetColumn(inspector, 1);
        workbench.Children.Add(inspector);
        return new ScrollViewer
        {
            Content = Stack(PageHeader(Display("ArangoDB", 30), identity, Pill("Read-only", Tone.Good)),
                Surface(ScrollTools(Row(saved.Picker, address, connect, disconnect, cancel, saved.Save, saved.Remove, saved.Badge)), 12), statusLine, workbench)
        };
    }
}
