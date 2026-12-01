using System.Runtime.InteropServices.WindowsRuntime;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media.Imaging;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>The MongoDB views behind the More views menu, laid over the results like Schema and Search.</summary>
    sealed record MongoExtraViews(FrameworkElement Host, Button Menu, Action Hide);

    /// <summary>
    /// Change stream, time series, validation rules, GridFS and index health (README, MongoDB views). Each is an
    /// InsightPane; only one shows at a time. The change stream keeps reading until Stop, Back, or another collection.
    /// </summary>
    MongoExtraViews BuildMongoExtras(FrameworkElement results, Func<string, Func<CancellationToken, Task>, Task> work,
        Func<MongoWorkspace?> session, Func<MongoWorkspace.Source?> selected, Action<string> notice)
    {
        // ---- Change stream ----
        var startStop = Button("Start watching", accent: true);
        AutomationProperties.SetName(startStop, "Start or stop watching the change stream");
        var changes = new InsightPane(results, "Change stream", "Watch this collection's inserts, updates and deletes as they happen",
            "Inserts, updates and deletes on this collection as they happen, newest first", Row(startStop));
        var events = new List<MongoChanges.Event>();
        string watchedCollection = "", watchNote = "";
        DateTime? watchingSince = null;
        CancellationTokenSource? watching = null;
        void ShowChanges() => changes.Show(MongoChanges.Report(watchedCollection, events,
            watchNote == MongoChanges.NeedsReplicaSet ? "Needs a replica set" : watching is null ? "Stopped" : "Watching", watchingSince, watchNote));
        void StopWatching()
        {
            watching?.Cancel();
            watching = null;
            startStop.Content = "Start watching";
        }
        async void Watch(MongoWorkspace.ChangeWatch watch, CancellationTokenSource stop)
        {
            try
            {
                while (!stop.IsCancellationRequested)
                {
                    var arrived = await watch.Next(stop.Token);
                    if (stop.IsCancellationRequested || arrived.Count == 0) continue;
                    MongoChanges.Keep(events, arrived);
                    if (changes.Showing) ShowChanges();
                }
            }
            catch (OperationCanceledException) { }
            catch (Exception error)
            {
                watchNote = $"The change stream stopped: {error.Message}";
            }
            finally
            {
                watch.Dispose();
                stop.Dispose();
                if (ReferenceEquals(watching, stop)) { watching = null; startStop.Content = "Start watching"; if (changes.Showing) ShowChanges(); }
            }
        }
        startStop.Click += async (_, _) =>
        {
            if (watching is not null) { StopWatching(); ShowChanges(); return; }
            await work("Opening the change stream…", async token =>
            {
                if (session() is not { } current || selected() is not { IsView: false } source) return;
                if (source.Name != watchedCollection) { events.Clear(); watchedCollection = source.Name; }
                watchNote = "";
                try
                {
                    var watch = await current.Watch(source.Name, token);
                    var stop = new CancellationTokenSource();
                    watching = stop;
                    watchingSince = DateTime.UtcNow;
                    startStop.Content = "Stop";
                    Watch(watch, stop);
                    notice($"Watching {source.Name}");
                }
                catch (ArgumentException error) when (error.Message == MongoChanges.NeedsReplicaSet) { watchNote = error.Message; startStop.IsEnabled = false; }
                ShowChanges();
            });
        };
        changes.Back.Click += (_, _) => StopWatching();
        changes.RefreshRequested += ShowChanges;

        // ---- Time series ----
        var measure = new ComboBox { Header = "Measure", MinWidth = 200 };
        bool listingMeasures = false;
        var timeSeries = new InsightPane(changes.Over(), "Time series", "Chart this time series collection",
            "A time series collection's newest measurements over its time field, one line per meta field value", Row(measure), 320);
        Task ReadTimeSeries() => work("Reading measurements…", async token =>
        {
            if (session() is not { } current || selected() is not { } source) return;
            var reading = await current.TimeSeries(source.Name, measure.SelectedItem as string ?? "", token);
            listingMeasures = true;
            measure.ItemsSource = reading.Measures;
            measure.SelectedItem = reading.Measure.Length > 0 ? reading.Measure : null;
            measure.Visibility = reading.Measures.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            listingMeasures = false;
            timeSeries.Show(MongoTimeSeries.Report(reading));
            notice(reading.Current is null ? $"{source.Name} is not a time series collection" : $"{reading.Points.Count:N0} measurements from {source.Name}");
        });
        measure.SelectionChanged += async (_, _) => { if (!listingMeasures && timeSeries.Showing) await ReadTimeSeries(); };
        timeSeries.RefreshRequested += async () => await ReadTimeSeries();

        // ---- Validation rules ----
        var rules = new InsightPane(timeSeries.Over(), "Validation rules", "Show this collection's validator as a list of fields",
            "The $jsonSchema validator as fields with their types and rules, plus the validation level and action");
        Task ReadRules() => work("Reading validation rules…", async token =>
        {
            if (session() is not { } current || selected() is not { IsView: false } source) return;
            var reading = await current.ValidationRules(source.Name, token);
            rules.Show(MongoValidation.Report(reading));
            notice(reading.Validator is null ? $"{source.Name} has no validator" : $"Validation rules for {source.Name}");
        });
        rules.RefreshRequested += async () => await ReadRules();

        // ---- GridFS ----
        var bucket = new ComboBox { Header = "Bucket", MinWidth = 200 };
        var picture = new Image { Stretch = Microsoft.UI.Xaml.Media.Stretch.Uniform, MaxHeight = 260, HorizontalAlignment = HorizontalAlignment.Left };
        AutomationProperties.SetName(picture, "GridFS image preview");
        var pictureNote = Muted("", 12);
        var pictureCard = Surface(Stack(picture, pictureNote), 12);
        pictureCard.Visibility = Visibility.Collapsed;
        bool listingBuckets = false;
        var gridFs = new InsightPane(rules.Over(), "GridFS", "Browse the GridFS files in this database",
            "GridFS buckets, their files, and a preview of text or an image read from the chunks", Stack(Row(bucket), pictureCard));
        IReadOnlyList<MongoGridFs.FileEntry> files = [];
        BsonValueKey? chosenFile = null;
        Task ReadGridFs() => work("Reading GridFS files…", async token =>
        {
            if (session() is not { } current) return;
            var buckets = current.GridFsBuckets();
            var name = bucket.SelectedItem as string;
            var near = selected()?.Name is { } collection && (collection.EndsWith(".files", StringComparison.Ordinal) || collection.EndsWith(".chunks", StringComparison.Ordinal))
                ? collection[..collection.LastIndexOf('.')] : null;
            if (name is null || !buckets.Contains(name)) name = near is not null && buckets.Contains(near) ? near : buckets.FirstOrDefault();
            listingBuckets = true;
            bucket.ItemsSource = buckets;
            bucket.SelectedItem = name;
            bucket.Visibility = buckets.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            listingBuckets = false;
            files = name is null ? [] : await current.GridFsFiles(name, token);
            var chosen = files.FirstOrDefault(f => chosenFile is { } key && key.Bucket == name && key.Id.Equals(f.Id));
            MongoGridFs.Preview? preview = chosen is null ? null : await current.GridFsPreview(name!, chosen, token);
            await ShowPicture(preview);
            gridFs.Show(MongoGridFs.Report(name ?? "", buckets, files, chosen, preview));
            notice(name is null ? "No GridFS buckets in this database" : $"{files.Count:N0} files in {name}");
        });
        async Task ShowPicture(MongoGridFs.Preview? preview)
        {
            picture.Source = null;
            pictureNote.Text = "";
            pictureCard.Visibility = preview is { Kind: "png" or "jpeg" or "gif" or "webp", Bytes.Length: > 0 } ? Visibility.Visible : Visibility.Collapsed;
            if (pictureCard.Visibility == Visibility.Collapsed) return;
            try
            {
                using var stream = new Windows.Storage.Streams.InMemoryRandomAccessStream();
                await stream.WriteAsync(preview!.Bytes.AsBuffer());
                stream.Seek(0);
                var bitmap = new BitmapImage();
                await bitmap.SetSourceAsync(stream);
                picture.Source = bitmap;
                pictureNote.Text = $"{bitmap.PixelWidth:N0} × {bitmap.PixelHeight:N0} pixels";
            }
            catch (Exception error) when (error is System.Runtime.InteropServices.COMException or ArgumentException)
            {
                pictureNote.Text = "Windows couldn't decode this image. A WebP image needs the WebP image extension.";
            }
        }
        bucket.SelectionChanged += async (_, _) => { if (!listingBuckets && gridFs.Showing) { chosenFile = null; await ReadGridFs(); } };
        gridFs.Figure.Picked += async key =>
        {
            if (!int.TryParse(key, out var index) || index < 0 || index >= files.Count || bucket.SelectedItem is not string name) return;
            chosenFile = new(name, files[index].Id);
            await ReadGridFs();
            gridFs.ShowSection("Preview");
        };
        gridFs.RefreshRequested += async () => await ReadGridFs();

        // ---- Index health ----
        var health = new InsightPane(gridFs.Over(), "Index health", "Show each index's size and how often it is used",
            "Each index's size from $collStats and its use since the counters started from $indexStats, with unused indexes flagged");
        Task ReadHealth() => work("Reading index sizes and use…", async token =>
        {
            if (session() is not { } current || selected() is not { IsView: false } source) return;
            var reading = await current.IndexHealth(source.Name, token);
            health.Show(MongoIndexHealth.Report(reading));
            var unused = reading.UsageNote.Length > 0 ? 0 : reading.Indexes.Count(MongoIndexHealth.Unused);
            notice($"{reading.Indexes.Count:N0} indexes on {source.Name}" + (unused > 0 ? $" · {unused:N0} unused" : ""));
        });
        health.RefreshRequested += async () => await ReadHealth();

        // ---- The menu: one view at a time ----
        InsightPane[] panes = [changes, timeSeries, rules, gridFs, health];
        void Only(InsightPane? shown)
        {
            foreach (var pane in panes) if (!ReferenceEquals(pane, shown)) pane.Hide();
            if (!ReferenceEquals(shown, changes)) StopWatching();
        }
        var menu = new MenuFlyout();
        var openChanges = new MenuFlyoutItem { Text = "Change stream" };
        var openTimeSeries = new MenuFlyoutItem { Text = "Time series" };
        var openRules = new MenuFlyoutItem { Text = "Validation rules" };
        var openGridFs = new MenuFlyoutItem { Text = "GridFS files" };
        var openHealth = new MenuFlyoutItem { Text = "Index health" };
        foreach (var item in new[] { openChanges, openTimeSeries, openRules, openGridFs, openHealth }) menu.Items.Add(item);
        menu.Opening += (_, _) =>
        {
            bool collection = session() is not null && selected() is { IsView: false };
            openChanges.IsEnabled = openTimeSeries.IsEnabled = openRules.IsEnabled = openHealth.IsEnabled = collection;
            openGridFs.IsEnabled = session() is not null;
        };
        openChanges.Click += async (_, _) =>
        {
            Only(changes);
            await work("Checking for change streams…", async token =>
            {
                if (session() is not { } current || selected() is not { IsView: false } source) return;
                if (source.Name != watchedCollection) { StopWatching(); events.Clear(); watchedCollection = source.Name; watchingSince = null; }
                if (watching is null) watchNote = await current.ChangeStreamNote(token);
                startStop.IsEnabled = watchNote != MongoChanges.NeedsReplicaSet;
                ShowChanges();
                notice(watchNote.Length > 0 ? "Change streams need a replica set" : $"Choose Start watching to follow {source.Name}");
            });
        };
        openTimeSeries.Click += async (_, _) => { Only(timeSeries); measure.SelectedItem = null; await ReadTimeSeries(); };
        openRules.Click += async (_, _) => { Only(rules); await ReadRules(); };
        openGridFs.Click += async (_, _) => { Only(gridFs); await ReadGridFs(); };
        openHealth.Click += async (_, _) => { Only(health); await ReadHealth(); };
        var more = Button("More views");
        more.Flyout = menu;
        AutomationProperties.SetName(more, "More MongoDB views");
        ToolTipService.SetToolTip(more, "Change stream, time series, validation rules, GridFS files and index health");
        return new(health.Over(), more, () => Only(null));
    }

    /// <summary>A GridFS file chosen for preview: its bucket and _id.</summary>
    sealed record BsonValueKey(string Bucket, MongoDB.Bson.BsonValue Id);
}
