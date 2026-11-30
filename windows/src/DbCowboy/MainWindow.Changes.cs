using System.Collections.ObjectModel;
using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    static bool SameRelationIdentity(Relation original, Relation candidate) =>
        original.Schema == candidate.Schema && original.Name == candidate.Name && original.Kind == candidate.Kind &&
        (original.ObjectId is null || original.ObjectId == candidate.ObjectId);

    bool StagedTargetUnavailable => pendingChanges.Any(change =>
        !relations.Any(relation => SameRelationIdentity(change.Relation, relation)));

    async Task<bool> CanStage(ChangeKind kind)
    {
        if (operation != null || current == null) return false;
        if (current.Kind is "v" or "m") { await Notice("View is read-only", "Browse views here; use an explicit SQL statement if the database supports writing to this view."); return false; }
        if (enableRowEdits.IsChecked != true) { await Notice("Read-only table", "Enable row edits before staging data changes."); return false; }
        if (kind != ChangeKind.Insert && keys.Count == 0) { await Notice("Primary key required", "Row editing and deletion require a declared primary key. You can still write an explicit SQL statement."); return false; }
        if (!rowEditAccess.Allows(kind)) { await Notice("Row action unavailable", "The current connection cannot stage this action for the table. Refresh the table to check its current permissions."); return false; }
        return true;
    }
    async void InsertRowClick(object sender, RoutedEventArgs e)
    {
        if (!await CanStage(ChangeKind.Insert)) return;
        var fields = currentColumns.Where(c => c.CanAssign(ChangeKind.Insert, keys)).Select(c => new EntryField(c, null, true)).ToList();
        if (!await RowDialog("Insert into " + current!.Name, fields, "Stage insert")) return;
        var values = fields.Where(f => f.Assigned).ToDictionary(f => f.Column.Name, f => f.Assignment);
        pendingChanges.Add(new(ChangeKind.Insert, current!, values, [])); UpdateChanges();
    }
    async void EditRowClick(object sender, RoutedEventArgs e)
    {
        if (!await CanStage(ChangeKind.Update) || tableGrid.Selected is not DataRow row) return;
        var original = PendingChange.Snapshot(row);
        if (AlreadyStaged(original)) { await Notice("Already staged", "This row already has a pending edit or deletion. Apply or discard that batch first."); return; }
        var fields = currentColumns.Where(c => c.CanAssign(ChangeKind.Update, keys)).Select(c => new EntryField(c, original.GetValueOrDefault(c.Name), false)).ToList();
        if (!await RowDialog("Edit row / " + current!.Name, fields, "Stage changes")) return;
        var values = fields.Where(f => f.Assigned).ToDictionary(f => f.Column.Name, f => f.Assignment);
        values = values.Where(v => v.Value != original.GetValueOrDefault(v.Key)).ToDictionary(v => v.Key, v => v.Value);
        if (values.Count == 0) { status.Text = "No changed values to stage."; return; }
        pendingChanges.Add(new(ChangeKind.Update, current!, values, original)); UpdateChanges();
    }
    async void DeleteRowsClick(object sender, RoutedEventArgs e)
    {
        if (!await CanStage(ChangeKind.Delete)) return; int added = 0;
        foreach (var row in tableGrid.SelectedRows)
        {
            var original = PendingChange.Snapshot(row); if (AlreadyStaged(original)) continue;
            pendingChanges.Add(new(ChangeKind.Delete, current!, [], original)); added++;
        }
        UpdateChanges(); status.Text = $"{added} row deletions staged · nothing has been executed";
    }
    bool AlreadyStaged(Dictionary<string, string?> snapshot) => current is { } relation && pendingChanges.Any(change =>
        change.Kind != ChangeKind.Insert && SameRelationIdentity(change.Relation, relation) &&
        keys.All(key => change.Original.GetValueOrDefault(key) == snapshot.GetValueOrDefault(key)));
    void UpdateChanges()
    {
        // Name only the kinds that are staged: "3 pending changes · 2 inserts · 1 delete".
        static string Count(int n, string noun) => n == 0 ? "" : $" · {n} {noun}{(n == 1 ? "" : "s")}";
        int inserts = pendingChanges.Count(c => c.Kind == ChangeKind.Insert), edits = pendingChanges.Count(c => c.Kind == ChangeKind.Update), deletes = pendingChanges.Count(c => c.Kind == ChangeKind.Delete);
        changeSummary.Text = pendingChanges.Count == 0 ? "No pending changes"
            : $"{pendingChanges.Count} pending change{(pendingChanges.Count == 1 ? "" : "s")}" + Count(inserts, "insert") + Count(edits, "edit") + Count(deletes, "delete") + " · nothing has been written yet";
        status.Text = pendingChanges.Count == 0 ? "Changes discarded" : "Changes staged locally · review and apply to commit";
        refreshTableChrome?.Invoke();
        RefreshExtensionChangeControls();
    }
    async void DiscardChangesClick(object sender, RoutedEventArgs e)
    {
        if (operation != null || pendingChanges.Count == 0) return;
        if (!await Confirm("Discard staged changes?", $"Discard {pendingChanges.Count} local changes? No database writes have been made.", "Discard")) return; pendingChanges.Clear(); UpdateChanges();
    }
    async void ApplyChangesClick(object sender, RoutedEventArgs e)
    {
        if (operation != null || dialogOpen || pendingChanges.Count == 0 || db is not { } target) return;
        if (!await ReviewChanges(target) || db != target || operation != null || enableRowEdits.IsChecked != true ||
            pendingChanges.Count == 0 || StagedTargetUnavailable) return;
        var batch = pendingChanges.ToArray();
        await Work(async ct =>
        {
            try { await target.CommitChanges(batch, ct); }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                status.Text = "Apply cancelled · staged changes retained";
                return;
            }
            pendingChanges.Clear();
            UpdateChanges();
            var committed = $"Committed {batch.Length} staged changes";
            try
            {
                if (current is not null && !ct.IsCancellationRequested) await Browse(page, ct, returnToFirstPageIfEmpty: true);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested) { }
            catch (Exception error)
            {
                throw new InvalidOperationException($"{committed}. Refresh the table to see the updated rows. {error.Message}", error);
            }
            status.Text = ct.IsCancellationRequested ? $"{committed} · refresh the table to see the updated rows" : committed;
        });
    }

    sealed record ChangeReviewEntry(int Number, PendingChange Change)
    {
        public string Caption => $"{Number}. {Change.Kind} · {Change.Relation.Schema}.{Change.Relation.Name}";
    }

    async Task<bool> ReviewChanges(Db target)
    {
        var entries = new ObservableCollection<ChangeReviewEntry>(pendingChanges.Select((change, index) => new ChangeReviewEntry(index + 1, change)));
        var changes = new ListView { ItemsSource = entries, DisplayMemberPath = nameof(ChangeReviewEntry.Caption), SelectionMode = ListViewSelectionMode.Single };
        AutomationProperties.SetName(changes, "Staged changes");
        var summary = Text("");
        AutomationProperties.SetLiveSetting(summary, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
        var title = Display("", 15);
        var values = Text("", 13);
        values.IsTextSelectionEnabled = true;
        var original = new Expander { HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch };
        original.Expanding += (_, _) =>
        {
            if (original.Content is not null || changes.SelectedItem is not ChangeReviewEntry entry) return;
            var snapshot = Text(entry.Change.ReviewOriginal(), 13);
            snapshot.IsTextSelectionEnabled = true;
            original.Content = snapshot;
        };
        var remove = Button("Remove selected change");
        var detail = new ScrollViewer { Content = Stack(title, values, original), VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        Grid.SetColumn(detail, 1);
        var columns = new Grid { ColumnSpacing = 16, Height = 300 };
        columns.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
        columns.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) });
        columns.Children.Add(changes);
        columns.Children.Add(detail);

        var guidance = Muted("");
        var body = new StackPanel { Spacing = 10, MinWidth = 520 };
        body.Children.Add(Row(Mascot("06-review-changes", 48), Text($"{target.Profile.Name} · {target.Profile.Host}:{target.Profile.Port} / {target.Profile.Database}")));
        if (target.Profile.Production) body.Children.Add(Pill("Production connection", Tone.Warn));
        body.Children.Add(guidance);
        body.Children.Add(summary);
        body.Children.Add(columns);
        body.Children.Add(remove);
        var dialog = StyleDialog(new ContentDialog
        {
            XamlRoot = root.XamlRoot, Title = "Review staged changes", Content = body, CloseButtonText = "Close",
            DefaultButton = ContentDialogButton.Close, RequestedTheme = root.RequestedTheme
        });

        void ShowSelection()
        {
            var change = (changes.SelectedItem as ChangeReviewEntry)?.Change;
            title.Text = change is null ? "" : $"{change.Kind} · {change.Relation.Qualified}";
            values.Text = change?.ReviewValues() ?? "";
            original.IsExpanded = false;
            original.Content = null;
            original.Header = change?.Kind == ChangeKind.Delete ? "Row to delete" : "Original row";
            original.Visibility = change?.Original.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            remove.IsEnabled = change is not null;
            summary.Text = entries.Count == 0 ? "No staged changes remain" : $"{entries.Count:N0} staged {(entries.Count == 1 ? "change" : "changes")}";
            bool unavailable = StagedTargetUnavailable;
            bool canApply = entries.Count > 0 && enableRowEdits.IsChecked == true && !unavailable;
            guidance.Text = entries.Count == 0 ? ""
                : unavailable ? "A staged table changed or is no longer visible. Remove changes for that table to apply the remaining batch."
                : canApply ? "PostgreSQL applies the remaining changes in one transaction. A conflict rolls back the batch."
                : "You can inspect or remove staged changes. Close this review and enable row edits to apply them.";
            dialog.PrimaryButtonText = canApply ? $"Apply {entries.Count:N0} {(entries.Count == 1 ? "change" : "changes")}" : "";
            dialog.IsPrimaryButtonEnabled = canApply;
        }

        changes.SelectionChanged += (_, _) => ShowSelection();
        remove.Click += (_, _) =>
        {
            if (changes.SelectedItem is not ChangeReviewEntry selected) return;
            var next = Math.Min(changes.SelectedIndex, entries.Count - 2);
            if (!pendingChanges.Remove(selected.Change)) return;
            entries.Remove(selected);
            UpdateChanges();
            changes.SelectedIndex = next;
            ShowSelection();
            if (next >= 0) changes.Focus(FocusState.Programmatic);
        };
        changes.SelectedIndex = 0;
        ShowSelection();
        dialogOpen = true;
        try { return await dialog.ShowAsync() == ContentDialogResult.Primary; }
        finally { dialogOpen = false; }
    }
    sealed class EntryField
    {
        enum FieldMode { Omit, Null, Value }
        public ColumnInfo Column { get; }
        readonly ComboBox mode;
        readonly TextBox value;
        FieldMode Mode => (mode.SelectedItem as ComboBoxItem)?.Tag is FieldMode selected ? selected : FieldMode.Omit;
        public bool Assigned => Mode != FieldMode.Omit;
        public string? Assignment => Mode == FieldMode.Null ? null : value.Text;
        public FrameworkElement View { get; }
        public EntryField(ColumnInfo column, string? original, bool insert)
        {
            Column = column;
            mode = new ComboBox { Width = 170 };
            mode.Items.Add(new ComboBoxItem { Content = insert ? "Use default / omit" : "Keep original", Tag = FieldMode.Omit });
            if (column.Nullable) mode.Items.Add(new ComboBoxItem { Content = "SQL NULL", Tag = FieldMode.Null });
            mode.Items.Add(new ComboBoxItem { Content = "Set value", Tag = FieldMode.Value });
            mode.SelectedIndex = 0;
            value = new TextBox { Text = original ?? "", PlaceholderText = column.Type, IsEnabled = false, MinWidth = 230, TextWrapping = TextWrapping.Wrap };
            mode.SelectionChanged += (_, _) => value.IsEnabled = Mode == FieldMode.Value;
            // One card per column: its name, type and whether it may be NULL, then how to fill it.
            var name = Text(column.Name, 14); name.FontSize = 14; name.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold; name.VerticalAlignment = VerticalAlignment.Center;
            var facts = Row(name, Pill(column.Type));
            if (!column.Nullable) facts.Children.Add(Pill("Required", Tone.Accent));
            if (column.Default != null) facts.Children.Add(Pill("Has a default"));
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(mode, column.Name + " · how to fill");
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(value, column.Name + " · value");
            var input = new Grid { ColumnSpacing = 8 };
            input.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); input.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            input.Children.Add(mode); Grid.SetColumn(value, 1); input.Children.Add(value);
            View = Surface(Stack(ScrollTools(facts), input), 12, 10);
        }
    }
    async Task<bool> RowDialog(string title, List<EntryField> fields, string action)
    {
        if (dialogOpen) return false; var panel = new StackPanel { Spacing = 10, MinWidth = 520, Margin = new Thickness(0, 0, 14, 0) };
        panel.Children.Add(Muted("This stages the change locally. Nothing is written until you review and apply. Values are cast and validated by PostgreSQL; omitted insert fields use their database defaults.", 13));
        foreach (var field in fields) panel.Children.Add(field.View);
        dialogOpen = true;
        try { return await StyleDialog(new ContentDialog { XamlRoot = root.XamlRoot, Title = title, Content = new ScrollViewer { Content = panel, MaxHeight = 550 }, PrimaryButtonText = action, CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = root.RequestedTheme }).ShowAsync() == ContentDialogResult.Primary; } finally { dialogOpen = false; }
    }
}
