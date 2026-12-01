using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Data;
using Microsoft.UI.Xaml.Markup;
using Microsoft.UI.Xaml.Media;
using MongoDB.Bson;
using MongoDB.Driver;

namespace DbCowboy;

public sealed partial class MainWindow
{
    sealed class MongoSourceGroup(string name, IEnumerable<MongoWorkspace.Source> items) : List<MongoWorkspace.Source>(items)
    {
        public string Name { get; } = name;
    }
    const string MongoRoute = "MongoDB";
    MongoWorkspace? mongoSession;
    CancellationTokenSource? mongoOperation;
    Action? runMongoQuery;

    FrameworkElement BuildMongoWorkspace()
    {
        var address = new PasswordBox { Header = "Connection URI", PlaceholderText = "mongodb://localhost:27017/warehouse", MinWidth = 280 };
        var database = new TextBox { Header = "Database override", PlaceholderText = "Use database from URI", MinWidth = 160 };
        var collections = new ListView { SelectionMode = ListViewSelectionMode.Single, MinHeight = 100 };
        var objectSearch = new TextBox { PlaceholderText = "Collections and views…" };
        var catalogEmpty = Text("", 12);
        var groupedCatalog = new CollectionViewSource { IsSourceGrouped = true };
        const string template = "<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>";
        collections.ItemTemplate = (DataTemplate)XamlReader.Load(template + "<TextBlock Text='{Binding Name}' TextTrimming='CharacterEllipsis'/></DataTemplate>");
        collections.GroupStyle.Add(new GroupStyle { HeaderTemplate = (DataTemplate)XamlReader.Load(template +
            "<TextBlock Text='{Binding Name}' FontSize='11' FontWeight='Bold' CharacterSpacing='90' Opacity='0.7' Margin='0,8,0,2'/></DataTemplate>") });
        var documents = new ListView { SelectionMode = ListViewSelectionMode.Single };
        documents.ItemTemplate = (DataTemplate)XamlReader.Load(template + "<StackPanel Spacing='3' Padding='0,12,0,12'>" +
            "<TextBlock Text='{Binding Id}' FontFamily='Cascadia Mono, Consolas' FontSize='11.5' Opacity='0.72' TextTrimming='CharacterEllipsis'/>" +
            "<TextBlock Text='{Binding Title}' FontSize='14' FontWeight='Bold' TextTrimming='CharacterEllipsis'/>" +
            "<TextBlock Text='{Binding Summary}' FontSize='12.5' Opacity='0.78' TextTrimming='CharacterEllipsis'/></StackPanel></DataTemplate>");
        documents.ItemContainerStyle = new Style(typeof(ListViewItem)) { Setters = { new Setter(Control.PaddingProperty, new Thickness(14, 0, 14, 0)), new Setter(FrameworkElement.MarginProperty, new Thickness(0)), new Setter(Control.CornerRadiusProperty, new CornerRadius(0)), new Setter(Control.BorderThicknessProperty, new Thickness(0, 0, 0, 1)) } };
        var operations = new[] { "Documents", "Aggregation", "Indexes", "Validation" }.Select(name => new ComboBoxItem { Content = name }).ToArray();
        var mode = new ComboBox { Header = "Operation", ItemsSource = operations, SelectedIndex = 0 };
        var documentOrder = new ComboBox { Header = "Document order", ItemsSource = new[] { "Server order", "_id ascending", "_id descending" }, SelectedIndex = 0 };
        var scope = new ComboBox { Header = "Preview", ItemsSource = new[] { "Full pipeline", "Stage input", "Stage output" }, SelectedIndex = 0 };
        var stageNumber = new TextBox { Header = "Stage number", Text = "1", MinWidth = 120, Visibility = Visibility.Collapsed };
        var stageControls = Row(scope, stageNumber);
        stageControls.Visibility = Visibility.Collapsed;
        var query = new TextBox
        {
            Header = "Extended JSON filter", Text = "{}", AcceptsReturn = true, TextWrapping = TextWrapping.Wrap,
            FontFamily = Trail.Mono, FontSize = 13, MinHeight = 36, MaxHeight = 160
        };
        var tree = BsonTreeLook(new TreeView { SelectionMode = TreeViewSelectionMode.None });
        var inspector = new StackPanel();
        inspectors[MongoRoute] = inspector;
        var copy = Button("Copy Extended JSON");
        var identity = Text("Disconnected", 13);
        var notice = Text("Enter the connection URI and choose Connect.", 13);
        notice.Name = "MongoPreviewNotice";
        var resultHeading = Eyebrow("Documents");
        resultHeading.Name = "MongoResultHeading";
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(collections, "MongoDB collections and views");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(documents, "MongoDB preview documents");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(tree, "MongoDB BSON inspector");
        var previousPage = Button("Previous page");
        var nextPage = Button("Next page");
        var pageLabel = Muted("");
        var pager = Row(previousPage, pageLabel, nextPage);
        int[] pageStarts = [];
        string? appliedFilter = null;
        MongoWorkspace.DocumentOrder? appliedOrder = null;
        (string Pipeline, int Scope, int? Stage)? appliedAggregation = null;
        bool moreDocuments = false;
        IReadOnlyList<BsonDocument> shown = [];
        BsonDocument? selected = null;
        bool repopulating = false;
        var queryDrafts = new[] { "{}", "[]" };
        IReadOnlyList<MongoWorkspace.Source> sources = [];
        int queryMode = 0;
        // Reviewed document edits (README, MongoDB): staged on the browsed documents of a collection.
        DocumentEditBar? edits = null;

        void ResetQueryDrafts()
        {
            mode.SelectedIndex = 0;
            documentOrder.SelectedIndex = 0;
            scope.SelectedIndex = 0;
            stageNumber.Text = "1";
            queryDrafts[0] = "{}";
            queryDrafts[1] = "[]";
            query.Text = queryDrafts[0];
        }

        MongoWorkspace.DocumentOrder SelectedOrder() => documentOrder.SelectedIndex switch
        {
            1 => MongoWorkspace.DocumentOrder.Ascending,
            2 => MongoWorkspace.DocumentOrder.Descending,
            _ => MongoWorkspace.DocumentOrder.Server
        };

        (string Pipeline, int Scope, int? Stage) CurrentAggregation() => (query.Text, scope.SelectedIndex,
            scope.SelectedIndex is 1 or 2 && int.TryParse(stageNumber.Text, out var stage) && stage > 0 ? stage : null);

        void ShowDocuments(IReadOnlyList<BsonDocument> rows, int offset = 0)
        {
            shown = rows;
            documents.ItemsSource = rows.Select((row, index) => queryMode switch
            {
                3 => new MongoDocumentItem("validator", "Collection validation", ""),
                2 when row.TryGetValue("name", out var name) && name.IsString => new MongoDocumentItem("index", name.AsString, row.TryGetValue("key", out var key) ? MongoWorkspace.ExtendedJson(key) : ""),
                _ => MongoDocumentItem.From(row, (long)offset + index)
            }).ToArray();
            documents.SelectedIndex = rows.Count == 0 ? -1 : 0;
            UpdateDocument();
        }

        void ClearDocuments()
        {
            pageStarts = [];
            appliedFilter = null;
            appliedOrder = null;
            appliedAggregation = null;
            moreDocuments = false;
            ShowDocuments([]);
        }

        void UpdateDocument()
        {
            var index = documents.SelectedIndex;
            selected = index >= 0 && index < shown.Count ? shown[index] : null;
            tree.RootNodes.Clear();
            if (selected is not null) tree.RootNodes.Add(MongoDocumentNode(selected));
            RenderMongoInspector();
        }

        // ---- Inspector: the selected document's shape ----
        void RenderMongoInspector()
        {
            inspector.Children.Clear();
            if (selected is null)
            {
                inspector.Children.Add(InspectorHeading("Document", "Nothing selected", mongoSession is null ? "Connect, then choose a collection in the sidebar." : "Choose a collection, then a document."));
                return;
            }
            var item = documents.SelectedItem as MongoDocumentItem;
            inspector.Children.Add(InspectorHeading(queryMode == 2 ? "Index" : "Document", item?.Title ?? "Document"));
            var nested = selected.Where(e => e.Value.IsBsonDocument).Select(e => e.Name).ToList();
            var arrays = selected.Where(e => e.Value.IsBsonArray).Select(e => $"{e.Name} · {e.Value.AsBsonArray.Count} items").ToList();
            int size = 0; try { size = selected.ToBson().Length; } catch (Exception) { }
            inspector.Children.Add(Fact("Top-level fields", selected.ElementCount.ToString("N0")));
            inspector.Children.Add(Fact("Nested objects", nested.Count == 0 ? "None" : string.Join(", ", nested.Take(6))));
            inspector.Children.Add(Fact("Arrays", arrays.Count == 0 ? "None" : string.Join(", ", arrays.Take(4))));
            inspector.Children.Add(Fact("Size", size > 0 ? $"{size:N0} bytes" : "Unknown", last: true));
            if (copy.Parent is Panel holder) holder.Children.Remove(copy);
            copy.Margin = new Thickness(0, 10, 0, 0);
            inspector.Children.Add(copy);
        }

        var header = ObjectHeader("mongodb");
        ServerPane server = null!;
        Button? schemaOpen = null, searchOpen = null;
        Action? hideSchema = null, hideSearch = null, hideExtras = null;
        Button? extrasOpen = null;
        var modeButtons = operations.Select(option => new Button { Content = option.Content }).ToArray();
        for (int i = 0; i < modeButtons.Length; i++) { int index = i; modeButtons[i].Click += (_, _) => mode.SelectedIndex = index; Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(modeButtons[i], operations[i].Content + " view"); }
        var modeSegments = SegmentedButtons(0, modeButtons);
        var connectMongo = Button("Connect", accent: true);
        var disconnectMongo = Button("Disconnect");
        var refresh = Button("Refresh collections");
        var execute = Button("Run", accent: true);
        // Stable names: the labels change with the connection state and the selected mode.
        connectMongo.Name = "MongoConnect"; execute.Name = "MongoExecute";
        var cancelMongo = Button("Cancel");

        SavedConnectionBar saved = null!;
        saved = SavedConnections("mongodb", () => address.Password, async full =>
        {
            address.Password = full; var before = mongoSession;
            await ConnectMongo();
            return mongoSession is not null && !ReferenceEquals(before, mongoSession);
        }, MongoWorkspace.SplitPassword, () => mongoSession?.DatabaseName);
        connectMongo.Click += async (_, _) => await ConnectMongo();
        address.PasswordChanged += (_, _) => UpdateControls();
        disconnectMongo.Click += async (_, _) =>
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            edits?.Reset();
            server?.Hide();
            hideExtras?.Invoke();
            mongoSession?.Dispose();
            mongoSession = null;
            engineTabs.Remove(MongoRoute);
            objectSearch.Text = "";
            ShowCollections([]);
            ResetQueryDrafts();
            address.Password = "";
            database.Text = "";
            identity.Text = "Disconnected";
            notice.Text = "Enter the connection URI and choose Connect.";
            saved.Disconnected();
            RefreshShell();
            UpdateControls();
        };
        refresh.Click += async (_, _) => await RefreshMongo();
        execute.Click += async (_, _) => await ReadMongo();
        previousPage.Click += async (_, _) => { if (previousPage.IsEnabled) await ReadMongo(pageStarts[..^1]); };
        nextPage.Click += async (_, _) =>
        {
            if (nextPage.IsEnabled) await ReadMongo([.. pageStarts, pageStarts[^1] + shown.Count]);
        };
        query.TextChanged += (_, _) => UpdateControls();
        stageNumber.TextChanged += (_, _) => UpdateControls();
        cancelMongo.Click += (_, _) => mongoOperation?.Cancel();
        copy.Click += (_, _) =>
        {
            if (selected is null) return;
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(MongoWorkspace.ExtendedJson(selected, indent: true));
            SafeClipboard.Set(data);
            notice.Text = "Copied as Extended JSON.";
        };

        void UpdateControls()
        {
            bool available = mongoOperation is null;
            if (server is not null) server.Open.IsEnabled = available && mongoSession is not null;
            if (schemaOpen is not null) schemaOpen.IsEnabled = available && mongoSession is not null && collections.SelectedItem is MongoWorkspace.Source;
            if (searchOpen is not null) searchOpen.IsEnabled = available && mongoSession is not null && collections.SelectedItem is MongoWorkspace.Source { IsView: false };
            if (extrasOpen is not null) extrasOpen.IsEnabled = available && mongoSession is not null;
            address.IsEnabled = database.IsEnabled = available;
            connectMongo.Content = mongoSession is null ? "Connect" : "Switch connection";
            connectMongo.IsEnabled = available && !string.IsNullOrWhiteSpace(address.Password);
            disconnectMongo.IsEnabled = refresh.IsEnabled = available && mongoSession is not null;
            collections.IsEnabled = documents.IsEnabled = mode.IsEnabled = query.IsEnabled = scope.IsEnabled = stageNumber.IsEnabled = available;
            objectSearch.IsEnabled = available && mongoSession is not null;
            documentOrder.IsEnabled = available;
            var source = collections.SelectedItem as MongoWorkspace.Source;
            operations[2].IsEnabled = operations[3].IsEnabled = source?.IsView != true;
            execute.IsEnabled = available && mongoSession is not null && source is not null && (!source.IsView || queryMode < 2);
            copy.IsEnabled = available && selected is not null;
            bool paging = pageStarts.Length > 0 && queryMode == 0 && source is { IsView: false };
            bool currentFind = appliedOrder == SelectedOrder() && appliedFilter == query.Text;
            if (queryMode == 0)
                resultHeading.Text = appliedOrder.HasValue && !currentFind ? "Documents · Previous read" : "Documents";
            if (queryMode == 1)
            {
                var title = "Aggregation";
                if (appliedAggregation is { } applied)
                {
                    title += applied.Stage is { } stage ? $" · Stage {stage} {(applied.Scope == 2 ? "output" : "input")}" : " · Full pipeline";
                    if (applied != CurrentAggregation()) title += " · Previous read";
                }
                resultHeading.Text = title;
            }
            pager.Visibility = paging ? Visibility.Visible : Visibility.Collapsed;
            for (int i = 0; i < modeButtons.Length; i++) modeButtons[i].IsEnabled = operations[i].IsEnabled && available;
            header.Set(mongoSession?.DatabaseName ?? "", source?.Name ?? "MongoDB", source is null ? null : source.IsView ? "View" : "Collection",
                source is null ? (mongoSession is null ? "Not connected" : $"{sources.Count:N0} collections and views") : $"{shown.Count:N0} {(queryMode == 2 ? "indexes" : "documents")}" + (moreDocuments ? " shown" : ""), tone: Tone.Good);
            execute.Content = queryMode switch { 3 => "Load validation", 2 => "Load indexes", 1 => "Run", _ => "Find" };
            RefreshShell();
            pageLabel.Text = paging ? $"Page {pageStarts.Length:N0}" : "";
            previousPage.IsEnabled = available && paging && currentFind && pageStarts.Length > 1;
            nextPage.IsEnabled = available && paging && currentFind && moreDocuments && shown.Count > 0 && pageStarts[^1] <= int.MaxValue - shown.Count;
            cancelMongo.Visibility = available ? Visibility.Collapsed : Visibility.Visible;
            edits?.Refresh();
        }

        async Task Work(string description, Func<CancellationToken, Task> action, int seconds = 20)
        {
            if (mongoOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            mongoOperation = token;
            notice.Text = description;
            UpdateControls();
            try { await action(token.Token); }
            catch (OperationCanceledException) { notice.Text = "MongoDB operation stopped."; }
            catch (TimeoutException) { notice.Text = "MongoDB timed out. Check the endpoint, network, and TLS settings."; }
            catch (MongoAuthenticationException) { notice.Text = "MongoDB rejected the credentials. Check the user and authentication database."; }
            catch (MongoCommandException error) { notice.Text = $"MongoDB declined the operation (server code {error.Code})."; }
            catch (MongoConfigurationException) { notice.Text = "Check the MongoDB URI and connection options."; }
            catch (MongoException) { notice.Text = "MongoDB could not complete the operation. Check the connection and database."; }
            catch (ArgumentException error) { notice.Text = error.Message; }
            catch (System.Text.Json.JsonException) { notice.Text = "Enter valid Extended JSON."; }
            catch (FormatException) { notice.Text = "Check the connection URI or the Extended JSON syntax."; }
            finally
            {
                mongoOperation = null;
                UpdateControls();
            }
        }

        void ShowCollections(IReadOnlyList<MongoWorkspace.Source> catalog, string? previous = null)
        {
            sources = catalog;
            var filter = objectSearch.Text.Trim();
            var visible = sources.Where(source => filter.Length == 0 || source.Name.Contains(filter, StringComparison.OrdinalIgnoreCase)).ToArray();
            repopulating = true;
            groupedCatalog.Source = new[]
            {
                new MongoSourceGroup("COLLECTIONS", visible.Where(source => !source.IsView)),
                new MongoSourceGroup("VIEWS", visible.Where(source => source.IsView))
            }.Where(group => group.Count > 0).ToArray();
            collections.ItemsSource = groupedCatalog.View;
            collections.SelectedItem = visible.FirstOrDefault(source => source.Name == previous);
            repopulating = false;
            catalogEmpty.Text = sources.Count == 0 ? "No readable collections or views." : "No matching objects.";
            catalogEmpty.Visibility = mongoSession is not null && visible.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
            if (collections.SelectedItem is MongoWorkspace.Source { IsView: true } && queryMode >= 2) mode.SelectedIndex = 0;
            if (collections.SelectedItem is null) ClearDocuments();
            UpdateControls();
        }

        objectSearch.TextChanged += (_, _) => ShowCollections(sources, (collections.SelectedItem as MongoWorkspace.Source)?.Name);

        async Task ConnectMongo()
        {
            if (edits is not null && await edits.BlocksSwitch()) return;
            await OpenMongo();
        }
        Task OpenMongo() => Work("Connecting to MongoDB…", async token =>
        {
            var full = address.Password.Trim();
            var next = new MongoWorkspace(full, database.Text);
            bool attached = false;
            try
            {
                var names = await next.RefreshCollections(token);
                token.ThrowIfCancellationRequested();
                bool switching = mongoSession is not null;
                mongoSession?.Dispose();
                mongoSession = next;
                attached = true;
                edits?.Reset();
                objectSearch.Text = "";
                ShowCollections(names);
                if (switching) ResetQueryDrafts();
                identity.Text = $"{next.DatabaseName} · Read-only";
                notice.Text = names.Count == 0 ? "No collections or views are visible to this MongoDB user." :
                    $"{names.Count:N0} readable objects · Select one to preview documents.";
                address.Password = "";
                database.Text = "";
                saved.Connected(full);
                RefreshShell();
            }
            finally { if (!attached) next.Dispose(); }
        });

        Task RefreshMongo() => Work("Refreshing collections…", async token =>
        {
            if (mongoSession is not { } session) return;
            var previous = collections.SelectedItem as MongoWorkspace.Source;
            var refreshed = await session.RefreshCollections(token);
            token.ThrowIfCancellationRequested();
            ShowCollections(refreshed, previous?.Name);
            if (collections.SelectedItem is MongoWorkspace.Source current && current.IsView != previous?.IsView) ClearDocuments();
            notice.Text = "Collections and views refreshed.";
        });

        Task ReadMongo(int[]? requestedPages = null) => Work(queryMode switch { 3 => "Reading validation…", 2 => "Reading indexes…", _ => "Reading documents…" }, async token =>
        {
            if (mongoSession is not { } session || collections.SelectedItem is not MongoWorkspace.Source source ||
                (source.IsView && queryMode >= 2)) return;
            var name = source.Name;
            var aggregate = queryMode == 1;
            var indexes = queryMode == 2;
            var validation = queryMode == 3;
            var order = SelectedOrder();
            bool canPage = queryMode == 0 && !source.IsView && order != MongoWorkspace.DocumentOrder.Server;
            int[] pages = canPage ? requestedPages ?? [0] : [];
            int offset = pages.Length == 0 ? 0 : pages[^1];
            var aggregation = CurrentAggregation();
            var input = aggregation.Pipeline;
            MongoWorkspace.StagePreview? stage = null;
            string previewLabel = "";
            if (aggregate && aggregation.Scope is 1 or 2)
            {
                if (aggregation.Stage is not { } number)
                    throw new ArgumentException("Enter a positive stage number.");
                stage = new(number, aggregation.Scope == 2);
                previewLabel = $"Stage {number} {(stage.Value.Output ? "output" : "input")} · ";
            }
            var result = queryMode switch
            {
                3 => await session.Validation(name, token),
                2 => await session.Indexes(name, token),
                _ => await session.Read(name, input, aggregate, token, stage, order, offset)
            };
            token.ThrowIfCancellationRequested();
            pageStarts = pages;
            appliedFilter = queryMode == 0 ? input : null;
            appliedOrder = queryMode == 0 ? order : null;
            appliedAggregation = aggregate ? aggregation : null;
            moreDocuments = result.Limited;
            ShowDocuments(result.Documents, offset);
            notice.Text = validation
                ? result.Documents.Count == 0 ? $"No validation rules or settings configured for {name}." : $"Validation settings for {name}."
                : $"{name} · {previewLabel}{result.Documents.Count:N0} {(indexes ? "indexes" : "documents")}" +
                  (result.Limited ? canPage ? " · More documents available" : " · Preview limited" : "");
        });

        runMongoQuery = async () => { if (execute.IsEnabled) await ReadMongo(); };
        mode.SelectionChanged += (_, _) =>
        {
            if (mode.SelectedIndex < 0) return;
            if (queryMode < queryDrafts.Length) queryDrafts[queryMode] = query.Text;
            queryMode = mode.SelectedIndex;
            bool showsQuery = queryMode < queryDrafts.Length;
            stageControls.Visibility = queryMode == 1 ? Visibility.Visible : Visibility.Collapsed;
            documentOrder.Visibility = queryMode == 0 ? Visibility.Visible : Visibility.Collapsed;
            query.Visibility = showsQuery ? Visibility.Visible : Visibility.Collapsed;
            query.Header = queryMode == 1 ? "Extended JSON pipeline" : "Extended JSON filter";
            if (showsQuery) query.Text = queryDrafts[queryMode];
            resultHeading.Text = queryMode switch { 3 => "Validation", 2 => "Indexes", _ => "Documents" };
            SelectSegment(modeSegments, queryMode);
            edits?.Reset();
            ClearDocuments();
            UpdateControls();
        };
        documentOrder.SelectionChanged += async (_, _) =>
        {
            if (queryMode != 0) return;
            if (collections.SelectedItem is MongoWorkspace.Source) await ReadMongo();
        };
        scope.SelectionChanged += (_, _) =>
        {
            stageNumber.Visibility = scope.SelectedIndex == 0 ? Visibility.Collapsed : Visibility.Visible;
            UpdateControls();
        };
        documents.SelectionChanged += (_, _) => { UpdateDocument(); UpdateControls(); };
        collections.SelectionChanged += async (_, _) =>
        {
            if (repopulating) return;
            hideSchema?.Invoke();
            hideSearch?.Invoke();
            hideExtras?.Invoke();
            var selected = collections.SelectedItem as MongoWorkspace.Source;
            if (selected?.IsView == true && queryMode >= 2) mode.SelectedIndex = 0;
            edits?.Reset();
            ClearDocuments();
            UpdateControls();
            if (selected is not null) await ReadMongo();
        };
        UpdateControls();

        // ---- Sidebar: the collections and views ----
        SidebarList(collections);
        engineExplorers[MongoRoute] = EngineExplorer(SidebarFind("Find", objectSearch), Row(refresh), catalogEmpty, collections);
        engineObjects[MongoRoute] = (() => (collections.SelectedItem as MongoWorkspace.Source)?.Name,
            name => { collections.SelectedItem = sources.FirstOrDefault(s => s.Name == name); return Task.CompletedTask; });
        engineDisconnect[MongoRoute] = () => InvokeButton(disconnectMongo);

        // ---- Page: connection strip, object header, view switch, filter, documents beside the field tree ----
        var strip = Surface(ScrollTools(Row(saved.Picker, address, database, connectMongo, disconnectMongo, saved.Save, saved.Remove, saved.Badge)), 12);
        strip.Margin = new Thickness(0, 0, 0, 16);
        engineConnectionStrips[MongoRoute] = strip;
        execute.Height = 36; execute.Padding = new Thickness(16, 0, 16, 0); execute.VerticalAlignment = VerticalAlignment.Bottom;
        var modeRow = new Grid { ColumnSpacing = 8 };
        modeRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        modeRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        modeRow.Children.Add(modeSegments);
        var modeTools = Row(cancelMongo); Grid.SetColumn(modeTools, 1); modeRow.Children.Add(modeTools);
        var serverSlot = new ContentControl();
        modeTools.Children.Insert(0, serverSlot);
        mode.Visibility = Visibility.Collapsed;   // the segments above drive it
        var filterRow = new Grid { ColumnSpacing = 8 };
        filterRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        foreach (var _ in new[] { 0, 1, 2 }) filterRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        filterRow.Children.Add(query);
        Grid.SetColumn(documentOrder, 1); filterRow.Children.Add(documentOrder);
        Grid.SetColumn(stageControls, 2); filterRow.Children.Add(stageControls);
        Grid.SetColumn(execute, 3); filterRow.Children.Add(execute);
        filterRow.Children.Add(mode);
        documentOrder.VerticalAlignment = stageControls.VerticalAlignment = VerticalAlignment.Bottom;

        var listColumn = new Grid();
        listColumn.RowDefinitions.Add(new() { Height = GridLength.Auto });
        listColumn.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        listColumn.RowDefinitions.Add(new() { Height = GridLength.Auto });
        resultHeading.Margin = new Thickness(14, 12, 14, 4);
        listColumn.Children.Add(resultHeading);
        Grid.SetRow(documents, 1); listColumn.Children.Add(documents);
        pager.Margin = new Thickness(10, 6, 10, 8);
        Grid.SetRow(pager, 2); listColumn.Children.Add(pager);
        var listPane = Themed(new Border { Child = listColumn, Width = 300, BorderThickness = new Thickness(0, 0, 1, 0) }, (b, dark) => b.BorderBrush = HighContrast ? SystemText() : BrandUi.LineBrush(dark));
        var treeScroll = new ScrollViewer { Content = tree, Padding = new Thickness(0, 4, 0, 8), HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        var browser = new Grid();
        browser.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        browser.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        browser.Children.Add(listPane);
        Grid.SetColumn(treeScroll, 1); browser.Children.Add(treeScroll);
        var card = Surface(browser, 0, 12);
        server = new ServerPane(card, "MongoDB");
        serverSlot.Content = server.Open;
        Task ReadServer() => Work("Reading server status…", async token =>
        {
            if (mongoSession is not { } current) return;
            var overview = await current.ServerStatus(token);
            token.ThrowIfCancellationRequested();
            server.Show(overview);
            notice.Text = $"MongoDB server · {overview.Activity.Rows.Count:N0} active";
        });
        server.Open.Click += async (_, _) => await ReadServer();
        server.RefreshRequested += async () => await ReadServer();
        server.Activity.Inspect += InspectCell;
        execute.Click += (_, _) => server.Hide();

        // Schema: field paths, presence and BSON types from a random sample (README, MongoDB schema).
        var schema = new InsightPane(server.Over(), "Schema", "Show the shape of this collection's documents",
            "Every field in a sample of documents: how often it appears, its BSON types, and examples");
        modeTools.Children.Insert(0, schema.Open);
        schemaOpen = schema.Open;
        hideSchema = schema.Hide;
        MongoSchema.Analysis? sampledShape = null;
        Task ReadSchema() => Work("Sampling documents…", async token =>
        {
            if (mongoSession is not { } current || collections.SelectedItem is not MongoWorkspace.Source source) return;
            var (sample, estimated) = await current.Sample(source.Name, MongoSchema.SampleSize, token);
            token.ThrowIfCancellationRequested();
            var analysis = await Task.Run(() => MongoSchema.Analyze(sample), token);
            sampledShape = analysis;
            schema.Show(MongoSchema.Report(source.Name, analysis, estimated));
            notice.Text = $"{analysis.Fields.Count:N0} field paths in {analysis.Sampled:N0} sampled documents";
        });
        schema.Open.Click += async (_, _) => await ReadSchema();
        schema.RefreshRequested += async () => await ReadSchema();
        schema.Figure.Picked += async path =>
        {
            if (sampledShape?.Fields.FirstOrDefault(f => f.Path == path) is not { } field) return;
            schema.Hide();
            server.Hide();
            mode.SelectedIndex = 0;
            SelectSegment(modeSegments, 0);
            query.Text = MongoSchema.FilterFor(field);
            await ReadMongo();
        };
        execute.Click += (_, _) => schema.Hide();
        // Search: Atlas Search and Vector Search indexes, $search and $vectorSearch (README, MongoDB search).
        var searchIndex = new ComboBox { Header = "Search index", MinWidth = 220 };
        var searchText = new TextBox { Header = "Words or vector", PlaceholderText = "cold crate   or   [0.1, 0.2, 0.3]", MinWidth = 300 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(runSearch, "Run the search");
        var search = new InsightPane(schema.Over(), "Search", "Search this collection with its Atlas Search or Vector Search indexes",
            "This collection's search and vector indexes, a $search for words or a $vectorSearch from a vector",
            Row(searchIndex, searchText, runSearch));
        modeTools.Children.Insert(1, search.Open);
        searchOpen = search.Open;
        hideSearch = search.Hide;
        Task RunSearch(bool run) => Work(run ? "Searching…" : "Reading search indexes…", async token =>
        {
            if (mongoSession is not { } current || collections.SelectedItem is not MongoWorkspace.Source source) return;
            var reading = await current.SearchIndexes(source.Name, token);
            token.ThrowIfCancellationRequested();
            var chosen = searchIndex.SelectedItem as string;
            var names = reading.Indexes.Select(i => i.Name).ToList();
            searchIndex.ItemsSource = names;
            searchIndex.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            if (run && reading.Indexes.FirstOrDefault(i => i.Name == searchIndex.SelectedItem as string) is { } index && !string.IsNullOrWhiteSpace(searchText.Text))
                found = await current.Search(source.Name, index, searchText.Text, SearchHits.DefaultLimit, token);
            token.ThrowIfCancellationRequested();
            search.Show(MongoSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{reading.Indexes.Count:N0} search indexes on {source.Name}" : $"{found.Hits.Count:N0} results from {found.Target}";
        });
        search.Open.Click += async (_, _) => await RunSearch(false);
        search.RefreshRequested += async () => await RunSearch(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await RunSearch(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await RunSearch(true); } };
        execute.Click += (_, _) => search.Hide();
        // Change stream, time series, validation rules, GridFS and index health (README, MongoDB views).
        var extras = BuildMongoExtras(search.Over(), (message, operation) => Work(message, operation), () => mongoSession, () => collections.SelectedItem as MongoWorkspace.Source, text => notice.Text = text);
        modeTools.Children.Insert(2, extras.Menu);
        extrasOpen = extras.Menu;
        hideExtras = extras.Hide;
        execute.Click += (_, _) => extras.Hide();
        foreach (var other in new[] { server.Open, schema.Open, search.Open }) other.Click += (_, _) => extras.Hide();

        edits = BuildDocumentEdits(new DocumentEditHost(
            () => mongoSession,
            () => queryMode == 0 && mongoSession is not null && collections.SelectedItem is MongoWorkspace.Source source ? source.Name : null,
            () => queryMode == 0 && selected is not null && selected.TryGetValue("_id", out var id) ? MongoWorkspace.DocumentKey(id) : null,
            () => mongoOperation is not null,
            (message, seconds, operation) => Work(message, operation, seconds),
            text => notice.Text = text,
            () => ReadMongo(pageStarts.Length > 0 ? pageStarts : null),
            () => activeEngineConnections.TryGetValue("mongodb", out var active) && active.Production,
            UpdateControls));

        var page = new Grid { RowSpacing = 12 };
        foreach (var height in new[] { GridLength.Auto, GridLength.Auto, GridLength.Auto, GridLength.Auto, GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star) })
            page.RowDefinitions.Add(new() { Height = height });
        page.Children.Add(strip);
        Grid.SetRow(header.Root, 1); page.Children.Add(header.Root);
        Grid.SetRow(modeRow, 2); page.Children.Add(modeRow);
        Grid.SetRow(edits.View, 3); page.Children.Add(edits.View);
        Grid.SetRow(filterRow, 4); page.Children.Add(filterRow);
        Grid.SetRow(notice, 5); page.Children.Add(notice);
        var cardHost = extras.Host;
        Grid.SetRow(cardHost, 6); page.Children.Add(cardHost);
        RenderMongoInspector();
        UpdateControls();
        return page;
    }

    /// <summary>One row of the documents list: the id in mono, a title from the document, and a short summary.</summary>
    [Microsoft.UI.Xaml.Data.Bindable]
    public sealed class MongoDocumentItem(string id, string title, string summary)
    {
        public string Id { get; } = id;
        public string Title { get; } = title;
        public string Summary { get; } = summary;
        public override string ToString() => Title;

        internal static MongoDocumentItem From(BsonDocument row, long index)
        {
            string id = row.TryGetValue("_id", out var value) && !value.IsBsonDocument && !value.IsBsonArray ? Short(Scalar(value), 60) : $"Document {index + 1}";
            var scalars = row.Where(e => e.Name != "_id" && !e.Value.IsBsonDocument && !e.Value.IsBsonArray && !e.Value.IsBsonNull).ToList();
            var named = scalars.FirstOrDefault(e => e.Name is "name" or "title" or "label" or "username" or "email" && e.Value.IsString);
            string title = named.Name is not null ? named.Value.AsString
                : scalars.Count > 0 ? string.Join(" · ", scalars.Take(2).Select(e => Scalar(e.Value))) : MongoPreviewTitle(row, index);
            var rest = scalars.Where(e => e.Name != named.Name).Skip(named.Name is not null ? 0 : 2).Take(3).Select(e => $"{e.Name} {Scalar(e.Value)}");
            var shapes = row.Where(e => e.Value.IsBsonDocument || e.Value.IsBsonArray).Take(2)
                .Select(e => e.Value.IsBsonArray ? $"{e.Name} [{e.Value.AsBsonArray.Count}]" : $"{e.Name} {{…}}");
            return new(id, Short(title, 80), Short(string.Join(" · ", rest.Concat(shapes)), 120));
        }
        static string Scalar(BsonValue value) => FriendlyValue(value);
        static string Short(string text, int length) => text.Length > length ? text[..(length - 1)] + "…" : text;
    }

    /// <summary>
    /// Draws BSON tree nodes ("name · Type · value") as the typed field tree: the key, the value coloured by its
    /// type, and the type as a small tag on the right. The nodes keep their text for automation and copying.
    /// </summary>
    static TreeView BsonTreeLook(TreeView tree)
    {
        tree.ItemTemplate = (DataTemplate)XamlReader.Load("<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'><Grid/></DataTemplate>");
        void Draw(ListViewBase list)
        {
            list.ContainerContentChanging += (_, e) =>
            {
                if (e.ItemContainer.ContentTemplateRoot is not Grid cell) return;
                cell.Children.Clear(); cell.ColumnDefinitions.Clear();
                if (e.InRecycleQueue) return;
                var node = e.Item as TreeViewNode;
                string text = node?.Content as string ?? e.Item?.ToString() ?? "";
                var parts = text.Split(" · ", 3);
                bool dark = cell.ActualTheme == ElementTheme.Dark;
                var t = Trail.Of(dark);
                cell.ColumnSpacing = 10; cell.MinHeight = 30;
                cell.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
                cell.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
                cell.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
                var key = new TextBlock { Text = parts[0], FontFamily = Trail.Mono, FontSize = 12.5, FontWeight = Microsoft.UI.Text.FontWeights.Medium, VerticalAlignment = VerticalAlignment.Center };
                cell.Children.Add(key);
                if (parts.Length < 2) { key.FontFamily = Brand.Display; key.TextWrapping = TextWrapping.Wrap; return; }
                string type = parts[1];
                string shown = parts.Length > 2 ? ReadableJson(type, parts[2]) : type is "Document" ? $"{{{node?.Children.Count ?? 0} fields}}" : type is "Array" ? $"[{node?.Children.Count ?? 0} items]" : "";
                var colour = BrandUi.HighContrast ? (Windows.UI.Color?)null : type switch
                {
                    "String" => t.OkText,
                    "Int32" or "Int64" or "Double" or "Decimal128" => dark ? Windows.UI.Color.FromArgb(255, 0xC9, 0xA6, 0xE8) : Windows.UI.Color.FromArgb(255, 0x7A, 0x4B, 0x9C),
                    "ObjectId" => dark ? t.Accent : Windows.UI.Color.FromArgb(255, 0x8A, 0x3A, 0x12),
                    "Document" or "Array" or "Null" => t.Ink3,
                    _ => t.Ink
                };
                var value = new TextBlock { Text = shown, FontFamily = Trail.Mono, FontSize = 12.5, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
                if (colour is { } c) value.Foreground = new SolidColorBrush(c);
                Grid.SetColumn(value, 1); cell.Children.Add(value);
                var tagText = new TextBlock { Text = type == "Document" ? "Object" : type, FontFamily = Trail.Mono, FontSize = 11, FontWeight = Microsoft.UI.Text.FontWeights.Medium };
                var tag = new Border { Child = tagText, Padding = new Thickness(6, 2, 6, 2), CornerRadius = new CornerRadius(5), VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 8, 0) };
                if (!BrandUi.HighContrast) { tag.Background = new SolidColorBrush(t.Sunk); tagText.Foreground = new SolidColorBrush(t.Ink3); }
                Grid.SetColumn(tag, 2); cell.Children.Add(tag);
                ToolTipService.SetToolTip(cell, text);
            };
        }
        // Fields are drawn with the theme's colours, so a theme change draws them again.
        tree.ActualThemeChanged += (_, _) =>
        {
            var nodes = tree.RootNodes.ToList();
            tree.RootNodes.Clear();
            foreach (var node in nodes) tree.RootNodes.Add(node);
        };
        tree.Loaded += (_, _) =>
        {
            if (tree.Tag is "drawn") return;
            static ListViewBase? Find(DependencyObject parent)
            {
                for (int i = 0; i < VisualTreeHelper.GetChildrenCount(parent); i++)
                {
                    var child = VisualTreeHelper.GetChild(parent, i);
                    if (child is ListViewBase list) return list;
                    if (Find(child) is { } found) return found;
                }
                return null;
            }
            if (Find(tree) is { } list) { tree.Tag = "drawn"; Draw(list); }
        };
        return tree;
    }

    /// <summary>A value as people read it: numbers and dates plainly, ObjectIds as their hex, the rest as Extended JSON.</summary>
    internal static string FriendlyValue(BsonValue value) => value.BsonType switch
    {
        BsonType.String => value.AsString,
        BsonType.ObjectId => value.AsObjectId.ToString(),
        BsonType.Int32 or BsonType.Int64 or BsonType.Double or BsonType.Decimal128 or BsonType.Boolean => value.ToString() ?? "",
        BsonType.DateTime => value.ToUniversalTime().ToString("yyyy-MM-dd HH:mm:ss'Z'", System.Globalization.CultureInfo.InvariantCulture),
        _ => MongoWorkspace.ExtendedJson(value)
    };

    /// <summary>Shortens an Extended JSON scalar for display in the field tree.</summary>
    static string ReadableJson(string type, string json)
    {
        var match = System.Text.RegularExpressions.Regex.Match(json, @"^\{\s*""\$(numberInt|numberLong|numberDouble|numberDecimal|oid|date)""\s*:\s*(\{\s*""\$numberLong""\s*:\s*)?""?([^""}]*)""?\s*\}?\s*\}$");
        if (!match.Success) return json;
        return type == "ObjectId" ? $"ObjectId(\"{match.Groups[3].Value}\")" : match.Groups[3].Value;
    }

    static string MongoPreviewTitle(BsonDocument row, long index)
    {
        var id = row.TryGetValue("_id", out var value) && !value.IsBsonDocument && !value.IsBsonArray
            ? MongoWorkspace.ExtendedJson(value) : $"Document {index + 1}";
        return id.Length > 100 ? id[..97] + "…" : id;
    }

    static TreeViewNode MongoDocumentNode(BsonDocument document)
    {
        int budget = 2_000;
        TreeViewNode Node(string name, BsonValue value, int depth)
        {
            budget--;
            var node = new TreeViewNode { Content = $"{name} · {value.BsonType}", IsExpanded = depth == 0 };
            if (value.IsBsonDocument || value.IsBsonArray)
            {
                IEnumerable<(string Name, BsonValue Value)> children = value.IsBsonDocument
                    ? value.AsBsonDocument.Select(item => (item.Name, item.Value))
                    : value.AsBsonArray.Select((item, index) => ($"[{index}]", item));
                foreach (var child in children)
                {
                    if (budget <= 0 || depth >= 12)
                    {
                        node.Children.Add(new TreeViewNode { Content = "Preview limited. Copy Extended JSON for the full document." });
                        break;
                    }
                    node.Children.Add(Node(child.Name, child.Value, depth + 1));
                }
            }
            else
            {
                var text = MongoWorkspace.ExtendedJson(value);
                node.Content = $"{node.Content} · {(text.Length <= 220 ? text : text[..217] + "…")}";
            }
            return node;
        }
        return Node("Document", document, 0);
    }
}
