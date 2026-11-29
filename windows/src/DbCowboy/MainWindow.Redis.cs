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
        var keyList = new TreeView { Height = 340, SelectionMode = TreeViewSelectionMode.Single };
        var results = new ListView { Height = 255, SelectionMode = ListViewSelectionMode.Single };
        var value = new TextBox
        {
            Header = "Selected value preview", IsReadOnly = true, TextWrapping = TextWrapping.Wrap,
            FontFamily = new FontFamily("Consolas"), MinHeight = 54
        };
        AutomationProperties.SetName(keyList, "Redis keys");
        AutomationProperties.SetName(results, "Key entries");
        var identity = Text("Disconnected", 13);
        var details = Text("Select a key to inspect its type, TTL and value.", 13);
        var commandPreview = Text("", 12);
        commandPreview.FontFamily = new FontFamily("Consolas");
        commandPreview.IsTextSelectionEnabled = true;
        var commands = Stack(Eyebrow("Read-only command preview"), commandPreview);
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
        var copyValue = Button("Copy value preview");
        var previousEntries = Button("Previous entries");
        var nextEntries = Button("Next entries");
        var cancelRedis = Button("Cancel");
        var fieldsTab = new PivotItem { Header = "Entries", Content = Stack(fieldPattern, Row(previousEntries, nextEntries), commands, previousFields, results, value, copyValue) };
        var metadata = Text("", 13);
        metadata.IsTextSelectionEnabled = true;
        var expiration = Text("", 13);
        expiration.IsTextSelectionEnabled = true;
        var inspectorTabs = new Pivot();
        inspectorTabs.Items.Add(fieldsTab);
        inspectorTabs.Items.Add(new PivotItem { Header = "Key details", Content = Stack(metadata, Text("Write actions are disabled for this read-only session.", 12)) });
        inspectorTabs.Items.Add(new PivotItem { Header = "TTL", Content = expiration });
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

        void UpdateControls()
        {
            var key = SelectedKey();
            bool idle = redisOperation is null, connected = redisSession is not null, selected = key is not null;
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
            inspectorTabs.Visibility = selected && metadata.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            if (key is not null && isHash)
            {
                commandPreview.Text = "Refresh key\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, "0");
                if (entryStarts.Length > 1 && MatchesFieldPattern())
                    commandPreview.Text += "\nPrevious entries\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, entryStarts[^2]);
                if (fieldCursor != "0" && MatchesFieldPattern())
                    commandPreview.Text += "\nNext entries\n" + RedisWorkspace.HashCommandPreview(key, fieldPattern.Text, fieldCursor);
            }
            else commandPreview.Text = "";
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
            fieldsTab.Header = "Entries";
            inspectorTabs.SelectedIndex = 0;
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
                (page.Limited ? " · Preview limited. Narrow the key pattern." : "");
        }

        async Task Work(string message, Func<CancellationToken, Task> action)
        {
            if (redisOperation is not null) return;
            using var token = new CancellationTokenSource(TimeSpan.FromSeconds(15));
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
            fieldsTab.Header = isHash ? "Fields" : "Entries";
            details.Text = missing ? "The key has expired or been removed." :
                $"{RedisWorkspace.Display(key)} · {result.Type} · {(result.TtlMilliseconds >= 0 ? $"Expires in {ttl}" : ttl)}";
            metadata.Text = $"Logical database  db{session.Target.Database}\n" +
                (missing ? "Key unavailable" : $"Type  {result.Type}") +
                (result.Count is { } count ? $"\n{(isHash ? "Fields" : result.Type == "string" ? "Bytes" : "Entries")}  {count:N0}" : "");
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
        Task ConnectRedis() => Work("Opening Redis…", async token =>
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
                ShowKeys(page);
                saved.Connected(full);
                UpdateTitleConnection();
            }
            finally
            {
                if (!ReferenceEquals(redisSession, next)) next.Dispose();
            }
        });
        disconnectRedis.Click += (_, _) =>
        {
            redisSession?.Dispose();
            redisSession = null;
            address.Password = "";
            keyStarts = ["0"];
            ShowKeys(new RedisWorkspace.ScanPage<byte[]>([], "0", false));
            identity.Text = "Disconnected";
            notice.Text = "Enter a Redis connection URI.";
            saved.Disconnected();
            UpdateTitleConnection();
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
        keyList.SelectionChanged += async (_, _) =>
        {
            if (changedList) return;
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

        var workbench = new Grid { ColumnSpacing = 16 };
        workbench.ColumnDefinitions.Add(new() { Width = new GridLength(300) });
        workbench.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        workbench.Children.Add(Surface(Stack(Eyebrow("Keys"), Row(keyPattern, scan), Row(previousKeyPage, nextKeyPage), previousKeys, keyList), 12));
        var inspector = Surface(Stack(Eyebrow("Key inspector"), details, Row(refresh, copyKey), inspectorTabs), 12);
        Grid.SetColumn(inspector, 1);
        workbench.Children.Add(inspector);
        return new ScrollViewer
        {
            Content = Stack(PageHeader(Display("Redis", 30), identity, Pill("Read-only", Tone.Good)),
                Surface(ScrollTools(Row(saved.Picker, address, connectRedis, disconnectRedis, cancelRedis, saved.Save, saved.Remove, saved.Badge)), 12), notice, workbench)
        };
    }
}
