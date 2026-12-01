using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using StackExchange.Redis;

namespace DbCowboy;

public sealed partial class MainWindow
{
    const string RedisRoute = "Redis";
    RedisWorkspace? redisSession;
    CancellationTokenSource? redisOperation;
    Action? scanRedisKeys;
    enum RedisPageMove { First, Previous, Next }
    sealed record RedisKeyItem(byte[] Key)
    {
        public override string ToString() => RedisWorkspace.Display(Key);
    }

    FrameworkElement BuildRedisWorkspace()
    {
        var address = new PasswordBox { Header = "Connection URI", PlaceholderText = "redis://localhost:6379/0", MinWidth = 310 };
        var keyPattern = new TextBox { Header = "Key pattern", Text = "*", MinWidth = 150 };
        var fieldPattern = new TextBox { Header = "Hash field pattern", Text = "*", MinWidth = 160 };
        var keyList = new TreeView { SelectionMode = TreeViewSelectionMode.Single, FontFamily = Trail.Mono };
        var results = RedisEntryLook(new ListView { SelectionMode = ListViewSelectionMode.Single, MaxHeight = 420 });
        var value = new TextBox
        {
            Header = "Selected value preview", IsReadOnly = true, TextWrapping = TextWrapping.Wrap,
            FontFamily = Trail.Mono, FontSize = 12.5, MinHeight = 54
        };
        var header = ObjectHeader("redis");
        var keyInspector = new StackPanel();
        inspectors[RedisRoute] = keyInspector;
        CapsHeader(keyPattern);
        AutomationProperties.SetName(keyList, "Redis keys");
        AutomationProperties.SetName(results, "Key entries");
        var identity = Text("Disconnected", 13);
        var details = Text("Select a key to inspect its type, TTL and value.", 13);
        var commandPreview = Text("", 12);
        commandPreview.FontFamily = new FontFamily("Consolas");
        commandPreview.IsTextSelectionEnabled = true;
        var commands = Stack(Eyebrow("Read-only command preview"), commandPreview);
        var commandHint = new TextBlock { FontFamily = Trail.Mono, FontSize = 12, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis, MaxWidth = 420, IsTextSelectionEnabled = true };
        Themed(commandHint, (t, dark) => { if (!HighContrast) t.Foreground = new SolidColorBrush(Trail.Of(dark).Ink3); });
        commands.Visibility = Visibility.Collapsed;
        var previousKeys = Muted("Showing the previous scan. Scan to apply the key pattern.", 12);
        previousKeys.Name = "RedisPreviousKeys";
        var previousFields = Muted("Showing the previous read. Refresh key to apply the field pattern.", 12);
        previousFields.Name = "RedisPreviousFields";
        var notice = Text("Enter a Redis connection URI.", 13);
        notice.Name = "RedisWorkspaceNotice";
        var connectRedis = Button("Connect", accent: true);
        var disconnectRedis = Button("Disconnect");
        var scan = Button("Scan", accent: true);
        var previousKeyPage = Button("Previous keys");
        var nextKeyPage = Button("Next keys");
        var refresh = Button("Refresh key");
        var copyKey = Button("Copy key");
        WrapRow? inspectorActions = null;
        var copyValue = Button("Copy value preview");
        var previousEntries = Button("Previous entries");
        var nextEntries = Button("Next entries");
        var cancelRedis = Button("Cancel");
        var entryTable = Surface(results, 0, 12);
        var fieldsContent = Stack(Row(fieldPattern, previousEntries, nextEntries), previousFields, entryTable, value, copyValue);
        previousEntries.VerticalAlignment = nextEntries.VerticalAlignment = VerticalAlignment.Bottom;
        var metadata = Text("", 13);
        metadata.IsTextSelectionEnabled = true;
        var expiration = Text("", 13);
        expiration.IsTextSelectionEnabled = true;
        // Fields · Key details · TTL: one segmented switch over three panels.
        Button[] keyViews = [new Button { Content = "Entries" }, new Button { Content = "Key details" }, new Button { Content = "TTL" }];
        var keyPanels = new FrameworkElement[] { fieldsContent, Surface(metadata, 18), Surface(expiration, 18) };
        var keyViewSwitch = SegmentedButtons(0, keyViews);
        void ShowKeyView(int index)
        {
            for (int i = 0; i < keyPanels.Length; i++) keyPanels[i].Visibility = i == index ? Visibility.Visible : Visibility.Collapsed;
            SelectSegment(keyViewSwitch, index);
        }
        for (int i = 0; i < keyViews.Length; i++) { int index = i; keyViews[i].Click += (_, _) => ShowKeyView(index); }
        var keyPanelHost = new Grid();
        foreach (var panel in keyPanels) keyPanelHost.Children.Add(panel);
        var inspectorTabs = new ScrollViewer { Content = keyPanelHost, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, Padding = new Thickness(0, 0, 8, 0) };
        ShowKeyView(0);
        long? lastCount = null; long lastTtl = -1;
        IReadOnlyList<RedisWorkspace.Entry> entries = [];
        string keyCursor = "0", fieldCursor = "0", activeKeyPattern = "*", activeFieldPattern = "*";
        string[] keyStarts = ["0"], entryStarts = ["0"];
        string inspectedType = "";
        bool isHash = false, changedList = false;

        bool MatchesKeyPattern() => RedisWorkspace.ScanPattern(keyPattern.Text) == activeKeyPattern;
        bool MatchesFieldPattern() => RedisWorkspace.ScanPattern(fieldPattern.Text) == activeFieldPattern;
        static string[]? PageStarts(string[] starts, string next, bool matches, RedisPageMove move) => move switch
        {
            RedisPageMove.First => ["0"],
            RedisPageMove.Previous when matches && starts.Length > 1 => starts[..^1],
            RedisPageMove.Next when matches && next != "0" => [.. starts.TakeLast(100), next],
            _ => null
        };

        byte[]? SelectedKey() => (keyList.SelectedNode?.Content as RedisKeyItem)?.Key;
        RedisWorkspace.Entry? SelectedEntry()
        {
            var index = results.SelectedIndex;
            return index >= 0 && index < entries.Count ? entries[index] : null;
        }

        ServerPane server = null!;
        Button? memoryOpen = null, modulesOpen = null, searchOpen = null;
        Action? hideModules = null, hideSearch = null, hideExtras = null;
        Action<bool, bool, bool>? updateExtras = null;
        Action? hidePanes = null;

        void UpdateControls()
        {
            var key = SelectedKey();
            bool idle = redisOperation is null, connected = redisSession is not null, selected = key is not null;
            if (server is not null) server.Open.IsEnabled = idle && connected;
            if (memoryOpen is not null) memoryOpen.IsEnabled = idle && connected;
            if (modulesOpen is not null) modulesOpen.IsEnabled = idle && connected;
            if (searchOpen is not null) searchOpen.IsEnabled = idle && connected;
            updateExtras?.Invoke(idle, connected, selected);
            address.IsEnabled = idle;
            connectRedis.Content = connected ? "Switch connection" : "Connect";
            connectRedis.IsEnabled = idle && !string.IsNullOrWhiteSpace(address.Password);
            disconnectRedis.IsEnabled = keyPattern.IsEnabled = scan.IsEnabled = keyList.IsEnabled = idle && connected;
            nextKeyPage.IsEnabled = idle && connected && keyCursor != "0" && MatchesKeyPattern();
            previousKeyPage.IsEnabled = idle && connected && keyStarts.Length > 1 && MatchesKeyPattern();
            previousKeys.Visibility = connected && !MatchesKeyPattern() ? Visibility.Visible : Visibility.Collapsed;
            refresh.IsEnabled = idle && selected;
            copyKey.IsEnabled = idle && selected;
            copyValue.IsEnabled = idle && selected && SelectedEntry() is not null;
            fieldPattern.IsEnabled = idle && selected && isHash;
            nextEntries.IsEnabled = idle && selected && fieldCursor != "0" && (!isHash || MatchesFieldPattern());
            previousEntries.IsEnabled = idle && selected && entryStarts.Length > 1 && (!isHash || MatchesFieldPattern());
            previousFields.Visibility = selected && isHash && !MatchesFieldPattern() ? Visibility.Visible : Visibility.Collapsed;
            cancelRedis.Visibility = idle ? Visibility.Collapsed : Visibility.Visible;
            commands.Visibility = key is not null && isHash ? Visibility.Visible : Visibility.Collapsed;
            inspectorTabs.Visibility = keyViewSwitch.Visibility = selected && metadata.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            string ttlText = lastTtl >= 0 ? "expires in " + RedisWorkspace.DescribeExpiration(lastTtl) : inspectedType.Length > 0 ? RedisWorkspace.DescribeExpiration(lastTtl).ToLowerInvariant() : "";
            string countText = lastCount is { } n ? $"{n:N0} {(isHash ? "fields" : inspectedType == "string" ? "bytes" : "entries")}" : "";
            header.Set(redisSession is { } live ? $"db {live.Target.Database}" + (key is not null && RedisWorkspace.Display(key) is var shownKey && shownKey.Contains(':') ? " / " + shownKey[..shownKey.IndexOf(':')] + ":*" : "") : "",
                key is null ? (connected ? redisSession!.Target.Identity : "Redis") : RedisWorkspace.Display(key),
                key is null || inspectedType.Length == 0 ? null : char.ToUpperInvariant(inspectedType[0]) + inspectedType[1..],
                key is null ? (connected ? notice.Text : "Not connected") : string.Join(" · ", new[] { countText, ttlText }.Where(t => t.Length > 0)),
                mono: key is not null, tone: Tone.Warn);
            commandHint.Text = key is not null && isHash ? RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, "0").Split('\n')[0] : "";
            RenderRedisInspector();
            RefreshShell();
            if (key is not null && isHash)
            {
                commandPreview.Text = "Refresh key\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, "0");
                if (entryStarts.Length > 1 && MatchesFieldPattern())
                    commandPreview.Text += "\nPrevious entries\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, entryStarts[^2]);
                if (fieldCursor != "0" && MatchesFieldPattern())
                    commandPreview.Text += "\nNext entries\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, fieldCursor);
            }
            else commandPreview.Text = "";
            // The full read-only command preview, including the paging reads, is the hint's tooltip.
            ToolTipService.SetToolTip(commandHint, commandPreview.Text.Length > 0 ? commandPreview.Text : null);
            redisEdits?.Refresh();
        }

        void ClearInspection()
        {
            isHash = false;
            inspectedType = "";
            entryStarts = ["0"];
            fieldCursor = "0";
            entries = [];
            results.ItemsSource = null;
            value.Text = "";
            details.Text = "Select a key to inspect its type, TTL and value.";
            metadata.Text = expiration.Text = "";
            keyViews[0].Content = "Entries";
            lastCount = null; lastTtl = -1;
            ShowKeyView(0);
        }

        void ShowKeys(RedisWorkspace.ScanPage<byte[]> page)
        {
            changedList = true;
            ClearInspection();
            keyCursor = page.Cursor;
            keyList.SelectedNode = null;
            keyList.RootNodes.Clear();
            foreach (var group in RedisWorkspace.GroupKeys(page.Items))
            {
                var branch = new TreeViewNode { Content = group.Label, IsExpanded = true };
                foreach (var key in group.Keys)
                    branch.Children.Add(new TreeViewNode { Content = new RedisKeyItem(key) });
                keyList.RootNodes.Add(branch);
            }
            changedList = false;
            notice.Text = $"{page.Items.Count:N0} keys on this page" + (keyCursor == "0" ? " · Scan complete" : " · More keys available") +
                (page.Limited ? " · Preview limited. Narrow the key pattern." : "") +
                (redisSession?.Cluster == true ? $" · Cluster node {redisSession.Target.Host}:{redisSession.Target.Port}: its keys only" : "");
        }

        async Task Work(string message, Func<CancellationToken, Task> action, int seconds = 15)
        {
            if (redisOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
            redisOperation = token;
            notice.Text = message;
            UpdateControls();
            try { await action(token.Token); }
            catch (OperationCanceledException) { notice.Text = "Redis operation stopped."; }
            catch (RedisTimeoutException) { notice.Text = "Redis timed out. Check the endpoint and network."; }
            catch (RedisConnectionException) { notice.Text = "Could not connect to Redis. Check the endpoint, TLS and credentials."; }
            catch (RedisServerException ex)
            {
                notice.Text = ex.Message.StartsWith("WRONGTYPE", StringComparison.Ordinal)
                    ? "The Redis key changed type. Refresh its value."
                    : "Redis declined the read. Check the account’s read permissions and database number.";
            }
            catch (RedisException) { notice.Text = "Redis could not complete the read."; }
            catch (InvalidDataException ex) { notice.Text = ex.Message; }
            catch (ArgumentException ex) { notice.Text = ex.Message; }
            finally
            {
                redisOperation = null;
                UpdateControls();
            }
        }

        Task Search(RedisPageMove move)
        {
            var starts = PageStarts(keyStarts, keyCursor, MatchesKeyPattern(), move);
            if (starts is null) return Task.CompletedTask;
            return Work("Scanning keys…", async token =>
            {
                if (redisSession is not { } session) return;
                var pattern = RedisWorkspace.ScanPattern(keyPattern.Text);
                var page = await session.ScanKeys(pattern, starts[^1], token);
                token.ThrowIfCancellationRequested();
                activeKeyPattern = pattern;
                keyStarts = starts;
                ShowKeys(page);
            });
        }

        Task Inspect(RedisPageMove move) => PageStarts(entryStarts, fieldCursor, !isHash || MatchesFieldPattern(), move) is not { } starts
            ? Task.CompletedTask : Work("Reading key…", async token =>
        {
            if (redisSession is not { } session || SelectedKey() is not { } key) return;
            var filter = RedisWorkspace.ScanPattern(fieldPattern.Text);
            var result = await session.Inspect(key, filter, starts[^1], token);
            token.ThrowIfCancellationRequested();
            if (move != RedisPageMove.First && result.Type != inspectedType)
                throw new ArgumentException("The Redis key changed type or expired. Refresh key to start again.");
            inspectedType = result.Type;
            entryStarts = starts;
            isHash = result.Type == "hash";
            fieldCursor = result.Cursor;
            activeFieldPattern = filter;
            entries = result.Entries;
            results.ItemsSource = entries.Select(entry => $"{entry.Name}    {entry.Value}").ToArray();
            results.SelectedIndex = entries.Count == 0 ? -1 : 0;
            value.Text = entries.Count == 0 ? "" : entries[0].Value;
            var ttl = RedisWorkspace.DescribeExpiration(result.TtlMilliseconds);
            var missing = result.Type == "none";
            keyViews[0].Content = isHash ? "Fields" : "Entries";
            lastCount = result.Count; lastTtl = result.TtlMilliseconds;
            details.Text = missing ? "The key has expired or been removed." :
                $"{RedisWorkspace.Display(key)} · {RedisModules.TypeName(result.Type)} · {(result.TtlMilliseconds >= 0 ? $"Expires in {ttl}" : ttl)}";
            metadata.Text = $"Logical database  db{session.Target.Database}\n" +
                (missing ? "Key unavailable" : $"Type  {RedisModules.TypeName(result.Type)}") +
                (result.Count is { } count ? $"\n{(isHash ? "Fields" : result.Type == "string" ? "Bytes" : result.Type == "TSDB-TYPE" ? "Samples" : result.Type == "ReJSON-RL" ? "Values" : "Entries")}  {count:N0}" : "");
            expiration.Text = result.TtlMilliseconds >= 0
                ? $"Expires in {ttl}\nPTTL at last read  {result.TtlMilliseconds:N0} ms\nRefresh key to read the current TTL."
                : ttl;
            notice.Text = $"{result.Entries.Count:N0} entries displayed" + (fieldCursor == "0" ? "" : " · More entries available") +
                (result.Limited ? " · Preview limited" : "");
        });

        address.PasswordChanged += (_, _) => UpdateControls();
        keyPattern.TextChanged += (_, _) => UpdateControls();
        fieldPattern.TextChanged += (_, _) => UpdateControls();
        SavedConnectionBar saved = null!;
        saved = SavedConnections("redis", () => address.Password, async full =>
        {
            address.Password = full; var before = redisSession;
            await ConnectRedis();
            return redisSession is not null && !ReferenceEquals(before, redisSession);
        }, RedisWorkspace.SplitPassword, () => redisSession?.Target.Identity);
        connectRedis.Click += async (_, _) => await ConnectRedis();
        async Task ConnectRedis()
        {
            // Staged edits belong to this connection: they are applied or discarded before it changes.
            if (redisEdits is not null && await redisEdits.BlocksSwitch()) return;
            await OpenRedis();
        }
        Task OpenRedis() => Work("Opening Redis…", async token =>
        {
            var full = address.Password.Trim();
            var next = await RedisWorkspace.Connect(full, token);
            try
            {
                var pattern = RedisWorkspace.ScanPattern(keyPattern.Text);
                var page = await next.ScanKeys(pattern, "0", token);
                token.ThrowIfCancellationRequested();
                var previous = redisSession;
                redisSession = next;
                previous?.Dispose();
                activeKeyPattern = pattern;
                keyStarts = ["0"];
                identity.Text = next.Target.Identity;
                address.Password = "";
                redisEdits?.Reset();
                ShowKeys(page);
                saved.Connected(full);
                RefreshShell();
            }
            finally
            {
                if (!ReferenceEquals(redisSession, next)) next.Dispose();
            }
        });
        disconnectRedis.Click += async (_, _) =>
        {
            if (redisEdits is not null && await redisEdits.BlocksSwitch()) return;
            redisEdits?.Reset();
            hidePanes?.Invoke();
            redisSession?.Dispose();
            redisSession = null;
            address.Password = "";
            keyStarts = ["0"];
            ShowKeys(new RedisWorkspace.ScanPage<byte[]>([], "0", false));
            identity.Text = "Disconnected";
            notice.Text = "Enter a Redis connection URI.";
            saved.Disconnected();
            RefreshShell();
            UpdateControls();
        };
        scan.Click += async (_, _) => await Search(RedisPageMove.First);
        previousKeyPage.Click += async (_, _) => await Search(RedisPageMove.Previous);
        nextKeyPage.Click += async (_, _) => await Search(RedisPageMove.Next);
        refresh.Click += async (_, _) => await Inspect(RedisPageMove.First);
        copyKey.Click += (_, _) =>
        {
            if (redisOperation is not null || SelectedKey() is not { } key) return;
            var copy = RedisWorkspace.ClipboardKey(key);
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(copy.Text);
            SafeClipboard.Set(data);
            notice.Text = copy.Escaped ? "Key copied as a Redis CLI argument." : "Key copied.";
        };
        copyValue.Click += (_, _) =>
        {
            if (redisOperation is not null || SelectedEntry() is not { } entry) return;
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(entry.Value);
            SafeClipboard.Set(data);
            notice.Text = "Value preview copied.";
        };
        previousEntries.Click += async (_, _) => await Inspect(RedisPageMove.Previous);
        nextEntries.Click += async (_, _) => await Inspect(RedisPageMove.Next);
        cancelRedis.Click += (_, _) => redisOperation?.Cancel();
        // A theme change redraws the key list; the selection is kept without reading the key again.
        keyList.ActualThemeChanged += (_, _) =>
        {
            var chosen = keyList.SelectedNode; var nodes = keyList.RootNodes.ToList();
            changedList = true;
            keyList.RootNodes.Clear(); foreach (var node in nodes) keyList.RootNodes.Add(node); keyList.SelectedNode = chosen;
            // The tree reports the restored selection later; it is ignored until the queue has drained.
            keyList.DispatcherQueue.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.Low, () => changedList = false);
        };
        keyList.SelectionChanged += async (_, _) =>
        {
            if (changedList) return;
            // A chosen key shows in the inspector, so the Server or Memory view steps aside.
            if (keyList.SelectedItem is not null) hidePanes?.Invoke();
            // Edits are off whenever another key is chosen; a batch staged on another key stays for review.
            redisEdits?.Reset();
            ClearInspection();
            fieldPattern.Text = "*";
            UpdateControls();
            if (SelectedKey() is not null) await Inspect(RedisPageMove.First);
        };
        results.SelectionChanged += (_, _) =>
        {
            value.Text = SelectedEntry()?.Value ?? "";
            UpdateControls();
        };
        scanRedisKeys = async () => { if (scan.IsEnabled) await Search(RedisPageMove.First); };
        UpdateControls();

        // ---- Sidebar: match keys, scan pages, keys grouped by prefix ----
        scan.VerticalAlignment = VerticalAlignment.Bottom;
        var match = new Grid { ColumnSpacing = 8, Padding = new Thickness(12, 12, 12, 6) };
        match.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        match.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        match.Children.Add(keyPattern); Grid.SetColumn(scan, 1); match.Children.Add(scan);
        engineExplorers[RedisRoute] = EngineExplorer(match, Stack(Row(previousKeyPage, nextKeyPage), previousKeys), SidebarList(keyList));
        engineObjects[RedisRoute] = (() => SelectedKey() is { } current ? RedisWorkspace.Display(current) : null, name =>
        {
            var node = keyList.RootNodes.SelectMany(branch => branch.Children).FirstOrDefault(n => n.Content?.ToString() == name);
            if (node is not null) keyList.SelectedNode = node;
            return Task.CompletedTask;
        });
        engineDisconnect[RedisRoute] = () => InvokeButton(disconnectRedis);

        // ---- Inspector: the key's facts ----
        void RenderRedisInspector()
        {
            keyInspector.Children.Clear();
            if (SelectedKey() is not { } key || inspectedType.Length == 0)
            {
                keyInspector.Children.Add(InspectorHeading("Key", "Nothing selected", redisSession is null ? "Connect, then choose a key in the sidebar." : "Choose a key in the sidebar."));
                return;
            }
            keyInspector.Children.Add(InspectorHeading("Key", RedisWorkspace.Display(key), mono: true));
            keyInspector.Children.Add(Fact("Type", char.ToUpperInvariant(inspectedType[0]) + inspectedType[1..] + (lastCount is { } n ? $" · {n:N0} {(isHash ? "fields" : inspectedType == "string" ? "bytes" : "entries")}" : "")));
            keyInspector.Children.Add(Fact("Expires in", RedisWorkspace.DescribeExpiration(lastTtl)));
            keyInspector.Children.Add(Fact("Logical database", redisSession is { } live ? $"db {live.Target.Database}" : "", last: true));
            // A control can have one parent: empty the previous row before the buttons join the new one. (Parent is
            // not reliable for the children of a custom panel once that panel has left the tree.)
            inspectorActions?.Children.Clear();
            inspectorActions = new WrapRow([copyKey, refresh]) { Margin = new Thickness(0, 10, 0, 0) };
            keyInspector.Children.Add(inspectorActions);
        }

        // ---- Page: connection strip, key header, Fields · Key details · TTL ----
        var strip = Surface(ScrollTools(Row(saved.Picker, address, connectRedis, disconnectRedis, cancelRedis, saved.Save, saved.Remove, saved.Badge)), 12);
        engineConnectionStrips[RedisRoute] = strip;
        var viewRow = new Grid { ColumnSpacing = 12 };
        viewRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        viewRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        viewRow.Children.Add(keyViewSwitch);
        server = new ServerPane(inspectorTabs, "Redis");
        Task ReadServer() => Work("Reading server status…", async token =>
        {
            if (redisSession is not { } current) return;
            var overview = await current.ServerStatus(token);
            token.ThrowIfCancellationRequested();
            server.Show(overview);
            notice.Text = $"Redis server · {overview.Activity.Rows.Count:N0} active";
        });
        server.Open.Click += async (_, _) => await ReadServer();
        server.RefreshRequested += async () => await ReadServer();
        server.Activity.Inspect += InspectCell;
        // Memory: a sample of keys measured with MEMORY USAGE, grouped by prefix (README, Redis memory).
        var memory = new InsightPane(server.Over(), "Memory", "Show where this Redis database's memory goes",
            "A treemap of key prefixes by memory, the biggest keys, and their encodings, from a sample of keys");
        memoryOpen = memory.Open;
        hidePanes = () => { memory.Hide(); server.Hide(); hideModules?.Invoke(); hideSearch?.Invoke(); hideExtras?.Invoke(); };
        Task ReadMemory() => Work("Measuring keys…", async token =>
        {
            if (redisSession is not { } current) return;
            var sample = await current.Memory(token);
            token.ThrowIfCancellationRequested();
            memory.Show(RedisMemory.Report(sample));
            notice.Text = $"{sample.Keys.Count:N0} keys measured";
        }, seconds: 60);
        memory.Open.Click += async (_, _) => await ReadMemory();
        memory.RefreshRequested += async () => await ReadMemory();
        memory.Figure.Picked += async prefix =>
        {
            // A prefix lists its keys.
            memory.Hide();
            server.Hide();
            keyPattern.Text = RedisMemory.Pattern(prefix);
            await Search(RedisPageMove.First);
        };
        // Modules: Redis's equivalent of extensions (README, Redis modules).
        var modules = new InsightPane(memory.Over(), "Modules", "Show this Redis server's modules, Search indexes and module keys",
            "The loaded modules (JSON, Search, time series, probabilistic types), Search indexes and the module keys in a sample");
        modulesOpen = modules.Open;
        Task ReadModules() => Work("Reading modules…", async token =>
        {
            if (redisSession is not { } current) return;
            var reading = await current.Modules(token);
            token.ThrowIfCancellationRequested();
            modules.Show(RedisModules.Report(reading));
            notice.Text = $"{reading.Modules.Count:N0} modules · {reading.Keys.Count:N0} module keys in the sample";
        }, seconds: 45);
        modules.Open.Click += async (_, _) => await ReadModules();
        modules.RefreshRequested += async () => await ReadModules();
        hideModules = modules.Hide;
        // Search: Search indexes with FT.SEARCH and KNN, and vector sets with VSIM (README, Redis search).
        var searchTarget = new ComboBox { Header = "Index or vector set", MinWidth = 240 };
        var searchText = new TextBox { Header = "Query or vector", PlaceholderText = "cold @kind:{fresh}   or   [0.1, 0.2, 0.3]", MinWidth = 300 };
        var runSearch = Button("Search", accent: true);
        runSearch.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(runSearch, "Run the search");
        var search = new InsightPane(modules.Over(), "Search", "Search this Redis server's Search indexes and vector sets",
            "Search indexes and vector sets: full-text queries with FT.SEARCH, nearest neighbours with KNN and VSIM",
            Row(searchTarget, searchText, runSearch));
        searchOpen = search.Open;
        hideSearch = search.Hide;
        Task RunSearch(bool run) => Work(run ? "Searching…" : "Reading Search indexes and vector sets…", async token =>
        {
            if (redisSession is not { } current) return;
            var reading = await current.SearchTargets(token);
            token.ThrowIfCancellationRequested();
            var chosen = searchTarget.SelectedItem as string;
            var names = reading.Indexes.Select(RedisSearch.TargetName).Concat(reading.Sets.Select(RedisSearch.TargetName)).ToList();
            searchTarget.ItemsSource = names;
            searchTarget.SelectedItem = names.Contains(chosen ?? "") ? chosen : names.FirstOrDefault();
            SearchHits.Search? found = null;
            if (run && searchTarget.SelectedItem is string target && !string.IsNullOrWhiteSpace(searchText.Text))
            {
                if (reading.Indexes.FirstOrDefault(i => RedisSearch.TargetName(i) == target) is { } index)
                    found = await current.SearchIndex(index, searchText.Text, SearchHits.DefaultLimit, token);
                else if (reading.Sets.FirstOrDefault(v => RedisSearch.TargetName(v) == target) is { } set)
                    found = await current.SearchVectorSet(set, searchText.Text, SearchHits.DefaultLimit, token);
            }
            token.ThrowIfCancellationRequested();
            search.Show(RedisSearch.Report(reading, found, ""));
            notice.Text = found is null ? $"{reading.Indexes.Count:N0} Search indexes · {reading.Sets.Count:N0} vector sets" : $"{found.Hits.Count:N0} results from {found.Target}";
        }, seconds: 45);
        search.Open.Click += async (_, _) => await RunSearch(false);
        search.RefreshRequested += async () => await RunSearch(!string.IsNullOrWhiteSpace(searchText.Text));
        runSearch.Click += async (_, _) => await RunSearch(true);
        searchText.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await RunSearch(true); } };
        // Live server, slow log, streams, Pub/Sub, key shape, console and cluster (README, Redis views).
        var extras = BuildRedisExtras(search.Over(), (message, action, seconds) => Work(message, action, seconds), SelectedKey, notice);
        hideExtras = extras.Hide;
        updateExtras = extras.Update;
        var hintRow = Row(server.Open, memory.Open, modules.Open, search.Open, commandHint);
        Grid.SetColumn(hintRow, 1); viewRow.Children.Add(hintRow);
        details.Visibility = Visibility.Collapsed;
        // Reviewed typed edits on the selected key (README, Redis). The console stays read-only.
        redisEdits = new RedisEditBar(this, new RedisEditHost(
            () => redisSession, SelectedKey, () => inspectedType, SelectedEntry, () => lastTtl,
            () => redisOperation is not null,
            (message, action, seconds) => Work(message, action, seconds),
            text => notice.Text = text,
            async rescan => { if (rescan) await Search(RedisPageMove.First); else await Inspect(RedisPageMove.First); },
            () => activeEngineConnections.TryGetValue("redis", out var active) && active.Production,
            UpdateControls));
        var page = EnginePage(strip, header.Root, viewRow, redisEdits.View, extras.Buttons, notice, extras.Root);
        RenderRedisInspector();
        UpdateControls();
        return page;
    }

    /// <summary>A text box header drawn as a caps label.</summary>
    static void CapsHeader(TextBox box) =>
        box.HeaderTemplate = (DataTemplate)Microsoft.UI.Xaml.Markup.XamlReader.Load("<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>" +
            "<TextBlock Text='{Binding}' FontSize='11' FontWeight='Bold' CharacterSpacing='90' Opacity='0.72' Margin='4,0,0,0'/></DataTemplate>");

    /// <summary>Draws "name    value" entries as a two-column Field / Value table with row lines.</summary>
    static ListView RedisEntryLook(ListView list)
    {
        list.ItemTemplate = (DataTemplate)Microsoft.UI.Xaml.Markup.XamlReader.Load("<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'><Grid/></DataTemplate>");
        list.ItemContainerStyle = new Style(typeof(ListViewItem)) { Setters = { new Setter(Control.PaddingProperty, new Thickness(0)), new Setter(FrameworkElement.MarginProperty, new Thickness(0)), new Setter(Control.CornerRadiusProperty, new CornerRadius(0)), new Setter(Control.MinHeightProperty, 40d), new Setter(Control.HorizontalContentAlignmentProperty, HorizontalAlignment.Stretch) } };
        // Rows are drawn with the theme's colours, so a theme change draws them again.
        void Paint(Grid cell)
        {
            if (BrandUi.HighContrast || cell.Children.Count == 0) return;
            bool dark = cell.ActualTheme == ElementTheme.Dark;
            var t = Trail.Of(dark);
            cell.BorderBrush = new SolidColorBrush(t.RowLine);
            ((TextBlock)cell.Children[0]).Foreground = new SolidColorBrush(dark ? Windows.UI.Color.FromArgb(255, 0xA9, 0xC7, 0xBA) : t.OkText);
        }
        list.ActualThemeChanged += (_, _) =>
        {
            for (int i = 0; i < list.Items.Count; i++)
                if (list.ContainerFromIndex(i) is ListViewItem { ContentTemplateRoot: Grid cell }) Paint(cell);
        };
        list.ContainerContentChanging += (_, e) =>
        {
            if (e.ItemContainer.ContentTemplateRoot is not Grid cell) return;
            cell.Children.Clear(); cell.ColumnDefinitions.Clear();
            if (e.InRecycleQueue) return;
            var text = e.Item?.ToString() ?? "";
            int split = text.IndexOf("    ", StringComparison.Ordinal);
            string name = split < 0 ? text : text[..split], shown = split < 0 ? "" : text[(split + 4)..];
            cell.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            cell.ColumnDefinitions.Add(new() { Width = new GridLength(1.4, GridUnitType.Star) });
            cell.Height = 40; cell.BorderThickness = new Thickness(0, 0, 0, 1);
            var key = new TextBlock { Text = name, FontFamily = Trail.Mono, FontSize = 12.5, Margin = new Thickness(16, 0, 16, 0), VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
            var value = new TextBlock { Text = shown, FontSize = 13.5, Margin = new Thickness(16, 0, 16, 0), VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
            cell.Children.Add(key); Grid.SetColumn(value, 1); cell.Children.Add(value);
            Paint(cell);
            ToolTipService.SetToolTip(cell, text);
        };
        return list;
    }
}
