using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>The MySQL and MariaDB extras' panes, laid over the workspace's other panes, with their Open buttons.</summary>
    sealed record MySqlExtraPanes(Grid Over, Button[] Opens, Action Hide);

    /// <summary>
    /// Column histograms, time travel, replication, schema objects and activity (README, MySQL and MariaDB extras).
    /// Each pane reads through the workspace's <paramref name="work"/>, so one read runs at a time and reports to its notice.
    /// </summary>
    MySqlExtraPanes BuildMySqlExtras(FrameworkElement below, Func<MySqlWorkspace?> session, Func<bool> busy,
        Func<string, Func<CancellationToken, Task>, Task> work, TextBlock notice)
    {
        bool filling = false;
        var panes = new List<InsightPane>();
        void ShowOnly(InsightPane pane, InsightReport report)
        {
            foreach (var other in panes) if (other != pane) other.Hide();
            pane.Show(report);
        }

        // Histograms: the optimizer's statistics for a column.
        var histogramColumn = new ComboBox { Header = "Column with a histogram", MinWidth = 280 };
        AutomationProperties.SetName(histogramColumn, "Column whose histogram to draw");
        var histograms = new InsightPane(below, "Histograms", "Show the optimizer's column histograms",
            "Buckets, frequencies, histogram type, sampling rate and when each column was last analyzed", Row(histogramColumn), 280);
        panes.Add(histograms);
        Task ReadHistograms() => work("Reading column histograms…", async token =>
        {
            if (session() is not { } current) return;
            var reading = await current.Histograms(histogramColumn.SelectedItem as string ?? "", token);
            token.ThrowIfCancellationRequested();
            var names = reading.Histograms.Select(h => h.Name).ToList();
            filling = true;
            histogramColumn.ItemsSource = names;
            histogramColumn.SelectedItem = names.Contains(reading.Chosen) ? reading.Chosen : names.FirstOrDefault();
            filling = false;
            ShowOnly(histograms, MySqlExtras.HistogramReport(reading));
            notice.Text = reading.Note.Length > 0 ? reading.Note : $"{reading.Histograms.Count:N0} column histograms · {reading.Without.Count:N0} columns without one";
        });
        histograms.Open.Click += async (_, _) => await ReadHistograms();
        histograms.RefreshRequested += async () => await ReadHistograms();
        histogramColumn.SelectionChanged += async (_, _) => { if (!filling && histograms.Showing) await ReadHistograms(); };

        // Time travel: a system-versioned table as of a moment between its earliest row_start and now.
        var travelTable = new ComboBox { Header = "System-versioned table", MinWidth = 220 };
        var travelSlider = new Slider { Header = "Moment, from the earliest change to now", Minimum = 0, Maximum = 1000, StepFrequency = 1, Value = 1000, MinWidth = 380 };
        AutomationProperties.SetName(travelSlider, "Moment to show the table at");
        travelSlider.ThumbToolTipValueConverter = null;
        var travel = new InsightPane(histograms.Over(), "Time travel", "Show a system-versioned table as it was at a moment",
            "The whole table FOR SYSTEM_TIME AS OF a moment you choose (MariaDB)", Row(travelTable, travelSlider), 120);
        panes.Add(travel);
        MySqlExtras.TimeTravelReading? lastTravel = null;
        string? jumpTo = null;
        var settle = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(350) };
        Task ReadTravel() => work("Reading the table as of the chosen moment…", async token =>
        {
            if (session() is not { } current) return;
            var moment = jumpTo;
            jumpTo = null;
            var reading = await current.TimeTravel(travelTable.SelectedItem as string ?? "", travelSlider.Value / 1000, moment, token);
            token.ThrowIfCancellationRequested();
            lastTravel = reading;
            filling = true;
            travelTable.ItemsSource = reading.Tables;
            travelTable.SelectedItem = reading.Table.Length > 0 ? reading.Table : null;
            travelSlider.Value = Math.Round(reading.Fraction * 1000);
            travelSlider.IsEnabled = reading.Rows is not null;
            filling = false;
            ShowOnly(travel, MySqlExtras.TimeTravelReport(reading));
            notice.Text = reading.Rows is null ? reading.Note : $"{reading.Table} as of {reading.Moment} · {reading.Count:N0} rows";
        });
        travel.Open.Click += async (_, _) => await ReadTravel();
        travel.RefreshRequested += async () => await ReadTravel();
        travelTable.SelectionChanged += async (_, _) => { if (!filling && travel.Showing) { travelSlider.Value = 1000; await ReadTravel(); } };
        // The slider reads once it settles, not on every step of a drag.
        travelSlider.ValueChanged += (_, _) => { if (!filling && travel.Showing) { settle.Stop(); settle.Start(); } };
        settle.Tick += async (_, _) =>
        {
            settle.Stop();
            if (busy()) { settle.Start(); return; }
            await ReadTravel();
        };
        travel.Figure.Picked += async key =>
        {
            // A tick on the line is a recorded change: show the table at exactly that moment.
            if (lastTravel is null || !key.StartsWith("change:", StringComparison.Ordinal) ||
                !int.TryParse(key.AsSpan(7), out var index) || index >= lastTravel.Changes.Count) return;
            jumpTo = lastTravel.Changes[index].Moment;
            await ReadTravel();
        };

        // Replication: role, channels, replicas, binary log and Galera.
        var replication = new InsightPane(travel.Over(), "Replication", "Show the server's replication role, channels, lag and errors",
            "The server's role, each replica channel's source, threads, lag, GTID position and errors; connected replicas; Galera status");
        panes.Add(replication);
        Task ReadReplication() => work("Reading replication…", async token =>
        {
            if (session() is not { } current) return;
            var reading = await current.Replication(token);
            token.ThrowIfCancellationRequested();
            ShowOnly(replication, MySqlExtras.ReplicationReport(reading));
            notice.Text = MySqlExtras.Role(reading);
        });
        replication.Open.Click += async (_, _) => await ReadReplication();
        replication.RefreshRequested += async () => await ReadReplication();

        // Schema objects: routines, triggers, events, sequences, invisible indexes, generated and JSON columns.
        var objects = new InsightPane(replication.Over(), "Objects", "Show this database's routines, triggers, events and other schema objects",
            "Routines with parameters and bodies, triggers, events and their schedules, sequences, invisible indexes, generated and JSON columns");
        panes.Add(objects);
        Task ReadObjects() => work("Reading schema objects…", async token =>
        {
            if (session() is not { } current) return;
            var reading = await current.Objects(token);
            token.ThrowIfCancellationRequested();
            ShowOnly(objects, MySqlExtras.ObjectReport(reading));
            notice.Text = $"{reading.Routines?.Rows.Count ?? 0:N0} routines · {reading.Triggers?.Rows.Count ?? 0:N0} triggers · {reading.Events?.Rows.Count ?? 0:N0} events";
        });
        objects.Open.Click += async (_, _) => await ReadObjects();
        objects.RefreshRequested += async () => await ReadObjects();
        objects.Figure.Picked += key => objects.ShowSection(key);

        // Activity: every connection, what it runs, for how long and in what state.
        var hideSleeping = new CheckBox { Content = "Hide sleeping connections", IsChecked = true };
        var activity = new InsightPane(objects.Over(), "Activity", "Show what each connection is running",
            "What each connection is running, for how long and in what state, from performance_schema or the process list", Row(hideSleeping));
        panes.Add(activity);
        Task ReadActivity() => work("Reading connections…", async token =>
        {
            if (session() is not { } current) return;
            var reading = await current.Activity(hideSleeping.IsChecked == true, token);
            token.ThrowIfCancellationRequested();
            ShowOnly(activity, MySqlExtras.ActivityReport(reading));
            notice.Text = $"{reading.Connections.Count:N0} connections from {reading.Source}";
        });
        activity.Open.Click += async (_, _) => await ReadActivity();
        activity.RefreshRequested += async () => await ReadActivity();
        hideSleeping.Checked += async (_, _) => { if (activity.Showing) await ReadActivity(); };
        hideSleeping.Unchecked += async (_, _) => { if (activity.Showing) await ReadActivity(); };

        return new MySqlExtraPanes(activity.Over(), [histograms.Open, travel.Open, replication.Open, objects.Open, activity.Open],
            () => { settle.Stop(); foreach (var pane in panes) pane.Hide(); });
    }
}
