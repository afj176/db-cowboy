using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using StackExchange.Redis;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>
    /// The Redis views beyond keys, memory, modules and search: Live server, Slow log, Streams, Pub/Sub, Key shape,
    /// Console and Cluster. Each is an insight pane laid over the one before; Root is the last of them.
    /// </summary>
    sealed record RedisExtraPanes(Grid Root, FrameworkElement Buttons, Action Hide, Action<bool, bool, bool> Update);

    RedisExtraPanes BuildRedisExtras(FrameworkElement under, Func<string, Func<CancellationToken, Task>, int, Task> work,
        Func<byte[]?> selectedKey, TextBlock notice)
    {
        // Live server (README, Redis live server): INFO every two seconds, drawn as sparklines while the pane shows.
        var live = new InsightPane(under, "Live", "Show this Redis server's memory, throughput and hit rate as they change",
            "Memory, fragmentation, operations per second, cache hit rate and clients, read every 2 seconds and drawn as sparklines");
        var history = new List<RedisLive.Sample>();
        var liveTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(RedisLive.IntervalSeconds) };
        bool sampling = false;
        async Task Sample()
        {
            if (sampling || redisSession is not { } current) return;
            sampling = true;
            try
            {
                using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(5));
                history = RedisLive.Add(history, await current.LiveSample(limit.Token));
                if (ReferenceEquals(current, redisSession) && live.Showing) live.Show(RedisLive.Report(history));
            }
            catch (Exception error) when (error is RedisException or OperationCanceledException or TimeoutException) { notice.Text = "Redis didn't answer INFO in time; the live view keeps trying."; }
            finally { sampling = false; }
        }
        liveTimer.Tick += async (_, _) =>
        {
            if (!live.Showing || redisSession is null) { liveTimer.Stop(); return; }
            await Sample();
        };
        live.Open.Click += async (_, _) =>
        {
            history = [];
            await work("Reading INFO…", async token =>
            {
                if (redisSession is not { } current) return;
                history = RedisLive.Add(history, await current.LiveSample(token));
                live.Show(RedisLive.Report(history));
                notice.Text = "Live server · read every 2 seconds while this view is open";
            }, 15);
            if (live.Showing) liveTimer.Start();
        };
        live.RefreshRequested += async () => await Sample();

        // Slow log and latency (README, Redis slow log and latency).
        var latency = new InsightPane(live.Over(), "Slow log", "Show this Redis server's slow log and latency events",
            "The slowest recent commands from SLOWLOG GET, and latency events from LATENCY LATEST and LATENCY HISTORY drawn as a chart");
        Task ReadLatency() => work("Reading the slow log and latency monitor…", async token =>
        {
            if (redisSession is not { } current) return;
            var reading = await current.Latency(token);
            latency.Show(RedisLatency.Report(reading));
            notice.Text = $"{reading.Slow.Count:N0} slow log entries · {reading.Events.Count:N0} latency events";
        }, 30);
        latency.Open.Click += async (_, _) => await ReadLatency();
        latency.RefreshRequested += async () => await ReadLatency();

        // Streams and consumer groups (README, Redis streams).
        var streamPicker = new ComboBox { Header = "Stream", MinWidth = 280 };
        AutomationProperties.SetName(streamPicker, "Stream to read");
        var streams = new InsightPane(latency.Over(), "Streams", "Show this Redis database's streams and their consumer groups",
            "Streams with their consumer groups' lag and pending entries, consumers' idle time, and stuck consumers", Row(streamPicker));
        bool listingStreams = false;
        Task ReadStreams() => work("Reading streams…", async token =>
        {
            if (redisSession is not { } current) return;
            var chosen = (streamPicker.SelectedItem as string ?? "") is var picked && picked.StartsWith("Stream · ", StringComparison.Ordinal) ? picked["Stream · ".Length..] : "";
            var reading = await current.Streams(chosen, token);
            listingStreams = true;
            var names = reading.Streams.Select(s => RedisStreams.TargetName(s.Key)).ToList();
            streamPicker.ItemsSource = names;
            streamPicker.SelectedItem = reading.Key.Length > 0 ? RedisStreams.TargetName(reading.Key) : null;
            listingStreams = false;
            streams.Show(RedisStreams.Report(reading));
            notice.Text = reading.Key.Length == 0 ? $"{reading.Streams.Count:N0} streams in the sample" : $"{reading.Key} · {reading.Groups.Count:N0} consumer groups";
        }, 45);
        streams.Open.Click += async (_, _) => await ReadStreams();
        streams.RefreshRequested += async () => await ReadStreams();
        streamPicker.SelectionChanged += async (_, _) => { if (!listingStreams && streams.Showing) await ReadStreams(); };

        // Pub/Sub (README, Redis Pub/Sub): channels, and a bounded live view of a channel or pattern.
        var listenTo = new TextBox { Header = "Channel or pattern", PlaceholderText = "news   or   alerts:*", MinWidth = 280 };
        var listen = Button("Listen", accent: true);
        var stop = Button("Stop");
        listen.VerticalAlignment = stop.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(listen, "Listen to the channel or pattern");
        AutomationProperties.SetName(stop, "Stop listening");
        var pubsub = new InsightPane(streams.Over(), "Pub/Sub", "Show this Redis server's Pub/Sub channels and listen to one",
            "Active channels and subscriber counts, and the messages on a channel or pattern as they arrive", Row(listenTo, listen, stop));
        RedisWorkspace.Listener? listener = null;
        RedisPubSub.Overview overview = new();
        var feedTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        long shown = -1;
        void ShowPubSub() => pubsub.Show(RedisPubSub.Report(overview, listener?.Feed));
        void PubSubControls() { listen.IsEnabled = redisSession is not null && listener is not { Feed.Listening: true }; stop.IsEnabled = listener is { Feed.Listening: true }; }
        feedTimer.Tick += (_, _) =>
        {
            if (listener is not { } current || !current.Feed.Listening) { feedTimer.Stop(); return; }
            if (pubsub.Showing && current.Feed.Received != shown) { shown = current.Feed.Received; ShowPubSub(); }
        };
        async Task StopListening()
        {
            feedTimer.Stop();
            if (listener is { } current) await current.Stop();
            PubSubControls();
        }
        Task ReadPubSub() => work("Reading Pub/Sub channels…", async token =>
        {
            if (redisSession is not { } current) return;
            overview = await current.PubSub(token);
            ShowPubSub();
            notice.Text = $"{overview.Channels.Count:N0} active channels";
        }, 20);
        pubsub.Open.Click += async (_, _) => { await ReadPubSub(); PubSubControls(); };
        pubsub.RefreshRequested += async () => await ReadPubSub();
        listen.Click += async (_, _) =>
        {
            await StopListening();
            await work("Subscribing…", async token =>
            {
                if (redisSession is not { } current) return;
                listener = await current.Listen(listenTo.Text, token);
                shown = -1;
                overview = await current.PubSub(token);
                ShowPubSub();
                feedTimer.Start();
                notice.Text = $"Listening to {listener.Feed.Target}";
            }, 20);
            PubSubControls();
        };
        listenTo.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter && listen.IsEnabled) { e.Handled = true; InvokeButton(listen); } };
        stop.Click += async (_, _) => { await StopListening(); ShowPubSub(); notice.Text = "Stopped listening."; };
        PubSubControls();

        // Key shape (README, Redis key shape): the selected key's histogram, positions, estimate or bits.
        var shape = new InsightPane(pubsub.Over(), "Key shape", "Show the shape of the selected Redis key",
            "A sorted set's score histogram, a geo set's coordinates, a HyperLogLog's cardinality, or a bitmap's set bits");
        Task ReadShape() => work("Reading the key's shape…", async token =>
        {
            if (redisSession is not { } current || selectedKey() is not { } key) return;
            var read = await current.Shape(key, token);
            shape.Show(RedisTypes.Report(read));
            notice.Text = $"{read.Key} · {read.Kind}";
        }, 30);
        shape.Open.Click += async (_, _) => await ReadShape();
        shape.RefreshRequested += async () => await ReadShape();

        // Console (README, Redis console): reads only, with completion and syntax help.
        var line = new AutoSuggestBox { Header = "Command", PlaceholderText = "GET shipment:summary", MinWidth = 420, FontFamily = Trail.Mono };
        var runLine = Button("Run", accent: true);
        runLine.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(line, "Redis command");
        AutomationProperties.SetName(runLine, "Run the command");
        var help = Muted("Commands the server flags as writing or administrative are refused before they are sent.", 12);
        help.FontFamily = Trail.Mono;
        help.TextWrapping = TextWrapping.Wrap;
        help.IsTextSelectionEnabled = true;
        var console = new InsightPane(shape.Over(), "Console", "Run read-only Redis commands",
            "Redis commands with completion and syntax help; anything the server flags as writing or administrative is refused",
            Stack(Row(line, runLine), help));
        IReadOnlyCollection<string> names = [];
        int helpRequest = 0;
        line.TextChanged += async (_, e) =>
        {
            if (redisSession is not { } current) return;
            if (e.Reason == AutoSuggestionBoxTextChangeReason.UserInput) line.ItemsSource = RedisConsole.Complete(line.Text, names);
            var request = ++helpRequest;
            try
            {
                using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(5));
                var text = await current.CommandHelp(line.Text, limit.Token);
                if (request == helpRequest) help.Text = text.Length > 0 ? text : "Commands the server flags as writing or administrative are refused before they are sent.";
            }
            catch (Exception error) when (error is RedisException or OperationCanceledException or TimeoutException) { }
        };
        line.SuggestionChosen += (_, e) => { line.Text = (e.SelectedItem as string) + " "; };
        Task RunLine() => work("Running…", async token =>
        {
            if (redisSession is not { } current) return;
            var run = await current.RunCommand(line.Text, token);
            console.Show(RedisConsole.Report(run));
            notice.Text = run.Refused.Length > 0 ? "Refused: " + run.Refused : $"{run.Arguments[0].ToUpperInvariant()} took {run.Milliseconds:0.0} ms";
        }, 30);
        line.QuerySubmitted += async (_, e) => { if (e.ChosenSuggestion is null) await RunLine(); };
        runLine.Click += async (_, _) => await RunLine();
        console.Open.Click += async (_, _) => await work("Reading the command list…", async token =>
        {
            if (redisSession is not { } current) return;
            names = await current.CommandNames(token);
            console.Show(new InsightReport([], null, names.Count == 0
                ? "This server or account can't list commands (COMMAND LIST needs Redis 7 and +command|list), so there is no completion; commands still run when COMMAND INFO says they read."
                : $"{names.Count:N0} commands. Type one and press Enter; Tab or the list completes the name, and its syntax shows under the box.", []));
            notice.Text = "Console · read-only";
        }, 20);
        console.RefreshRequested += async () => { if (!string.IsNullOrWhiteSpace(line.Text)) await RunLine(); };

        // Cluster (README, Redis cluster): shards, slots, nodes, and a key's slot and owner.
        var clusterKey = new TextBox { Header = "Key", PlaceholderText = "{cargo}:north", MinWidth = 280, FontFamily = Trail.Mono };
        var findSlot = Button("Find slot", accent: true);
        findSlot.VerticalAlignment = VerticalAlignment.Bottom;
        AutomationProperties.SetName(findSlot, "Find the key's hash slot and owner");
        var cluster = new InsightPane(console.Over(), "Cluster", "Show this Redis Cluster's shards, slots and nodes",
            "Cluster state, shards with their slot ranges, node roles and health, and which node owns a key", Row(clusterKey, findSlot));
        Task ReadCluster() => work("Reading the cluster…", async token =>
        {
            if (redisSession is not { } current) return;
            var reading = await current.ClusterState(clusterKey.Text, token);
            cluster.Show(RedisCluster.Report(reading));
            if (reading.LookupKey.Length > 0) cluster.ShowSection("Key slot");
            notice.Text = reading.Enabled ? $"{reading.Shards.Count:N0} shards · {reading.Info.GetValueOrDefault("cluster_state", "")}" : "Not a cluster";
        }, 20);
        cluster.Open.Click += async (_, _) => await ReadCluster();
        cluster.RefreshRequested += async () => await ReadCluster();
        findSlot.Click += async (_, _) => await ReadCluster();
        clusterKey.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; await ReadCluster(); } };

        InsightPane[] panes = [live, latency, streams, pubsub, shape, console, cluster];
        void Hide()
        {
            liveTimer.Stop();
            _ = StopListening();
            foreach (var pane in panes) pane.Hide();
        }
        void Update(bool idle, bool connected, bool selected)
        {
            foreach (var pane in panes) pane.Open.IsEnabled = idle && connected;
            shape.Open.IsEnabled = idle && connected && selected;
            runLine.IsEnabled = findSlot.IsEnabled = streamPicker.IsEnabled = idle && connected;
            if (!connected && listener is { Feed.Listening: true }) _ = StopListening();
            else PubSubControls();
            if (idle) { listen.IsEnabled = connected && listener is not { Feed.Listening: true }; }
            else listen.IsEnabled = false;
        }
        var buttons = new WrapRow([live.Open, latency.Open, streams.Open, pubsub.Open, shape.Open, console.Open, cluster.Open]);
        return new(cluster.Over(), buttons, Hide, Update);
    }
}
