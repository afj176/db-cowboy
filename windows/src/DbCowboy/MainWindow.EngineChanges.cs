using System.Collections.ObjectModel;
using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

/// <summary>
/// Reviewed row edits in the engine workspaces (MySQL and MariaDB, SQLite; README): the "Enable row edits" toggle, the
/// staging buttons, the pending-changes line, the row dialog and the review dialog, the same flow and wording as
/// PostgreSQL's (MainWindow.Changes.cs). The engine does the reading and writing through <see cref="IEngineEditor"/>.
/// </summary>
public sealed partial class MainWindow
{
    readonly List<EngineEditBar> engineEditBars = [];

    /// <summary>Whether any engine workspace holds staged changes (closing the window asks to apply or discard them first).</summary>
    bool EngineChangesPending => engineEditBars.Any(bar => bar.Batch.Count > 0);

    /// <summary>What a workspace gives its edit bar.</summary>
    /// <param name="Editor">The connected engine, or null.</param>
    /// <param name="Table">The base table whose rows the grid shows, or null (columns, a query, nothing open).</param>
    /// <param name="KeyOf">A browsed row's key, as the engine read it beside the grid.</param>
    /// <param name="Work">The workspace's operation runner: a message, a time limit in seconds, the operation.</param>
    /// <param name="Reload">Reads the table's current page again.</param>
    /// <param name="Changed">Refreshes the workspace's own controls.</param>
    sealed record EngineEditHost(Func<IEngineEditor?> Editor, Func<string?> Table, ResultGrid Grid, Func<DataRow, object?[]?> KeyOf,
        Func<bool> Busy, Func<string, int, Func<CancellationToken, Task>, Task> Work, Action<string> Say, Func<Task> Reload,
        Func<bool> Production, Action Changed);

    EngineEditBar BuildEngineEdits(string engine, EngineEditHost host)
    {
        var bar = new EngineEditBar(this, engine, host);
        engineEditBars.Add(bar);
        return bar;
    }

    sealed class EngineEditBar
    {
        readonly MainWindow window;
        readonly string engine;
        readonly EngineEditHost host;
        public EngineChangeBatch Batch { get; } = new();
        public CheckBox Toggle { get; } = new() { Content = "Enable row edits", IsChecked = false, VerticalAlignment = VerticalAlignment.Center };
        public FrameworkElement View { get; }
        readonly Button insert, edit, delete, review, discard;
        readonly TextBlock note, summary;
        readonly FrameworkElement staging, pendingRow;
        EngineTableEdits? table;
        bool inspecting;

        public EngineEditBar(MainWindow window, string engine, EngineEditHost host)
        {
            this.window = window; this.engine = engine; this.host = host;
            AutomationProperties.SetName(Toggle, "Enable row edits");
            ToolTipService.SetToolTip(Toggle, $"Stage inserts, edits and deletes. Review and apply the batch to write to {engine}.");
            insert = Button("Insert row", async (_, _) => await Insert());
            ToolTipService.SetToolTip(insert, "Stage a new row. Nothing is written until you review and apply.");
            edit = Button("Edit selected row", async (_, _) => await Edit());
            ToolTipService.SetToolTip(edit, "Stage changes to the selected row");
            delete = Button("Delete selected rows", async (_, _) => await Delete());
            ToolTipService.SetToolTip(delete, "Stage deletion of the selected rows");
            review = Button("Review and apply", async (_, _) => await Review(), true);
            discard = Button("Discard", async (_, _) => await Discard());
            note = Muted("", 13);
            note.TextWrapping = TextWrapping.Wrap;
            summary = Text("No pending changes", 12);
            summary.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            summary.VerticalAlignment = VerticalAlignment.Center;
            AutomationProperties.SetLiveSetting(summary, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
            var stagingRow = Row(insert, edit, delete);
            staging = stagingRow;
            var top = CommandRow([Toggle], [stagingRow]);
            var pending = CommandRow([summary], [review, discard]);
            pendingRow = pending;
            View = Surface(Stack(top, note, pending), 12);
            Toggle.Checked += async (_, _) => await Inspect();
            Toggle.Unchecked += (_, _) => { table = null; Refresh(); host.Changed(); };
            host.Grid.SelectionChanged += Refresh;
            Refresh();
        }

        /// <summary>Turns row edits off: when a table opens, and when the connection or file changes.</summary>
        public void Reset()
        {
            table = null;
            if (Toggle.IsChecked == true) Toggle.IsChecked = false;
            Refresh();
        }

        /// <summary>
        /// Says (in a dialog) that staged changes must be applied or discarded first, and returns true, when the
        /// workspace is about to switch connection, reconnect or close the file with changes staged.
        /// </summary>
        public async Task<bool> BlocksSwitch()
        {
            if (Batch.Count == 0) return false;
            await window.Notice("Pending changes", "Apply or discard staged changes before switching or reconnecting.");
            return true;
        }

        bool Idle => !host.Busy() && !inspecting && !window.dialogOpen;

        public void Refresh()
        {
            bool on = Toggle.IsChecked == true, connected = host.Editor() is not null;
            var shown = host.Table();
            if (table is not null && table.Table != shown) table = null;
            Toggle.IsEnabled = connected && !host.Busy() && !inspecting;
            bool ready = on && Idle && table is not null;
            insert.IsEnabled = ready && table!.CanInsert;
            edit.IsEnabled = ready && table!.CanChangeRows && host.Grid.Selected is not null;
            delete.IsEnabled = ready && table!.CanChangeRows && host.Grid.SelectedRows.Count > 0;
            note.Text = !on || !connected ? ""
                : shown is null ? "Open a table's rows to stage changes. The query editor stays read-only."
                : inspecting || table is null ? "Checking what can be edited…"
                : !table.Editable ? table.ReadOnlyReason
                : table.KeyReason.Length > 0 ? table.KeyReason
                : table.Assignable.Count() < table.Columns.Count ? $"{Names(table.GeneratedColumns)} {(table.GeneratedColumns.Count() == 1 ? "is a generated column" : "are generated columns")} and can't be assigned."
                : "";
            ToolTipService.SetToolTip(insert, table is { CanInsert: false } ? table.InsertReason : "Stage a new row. Nothing is written until you review and apply.");
            ToolTipService.SetToolTip(edit, table is { CanChangeRows: false } ? table.ChangeReason : host.Grid.Selected is null ? "Select a row to edit it" : "Stage changes to the selected row");
            ToolTipService.SetToolTip(delete, table is { CanChangeRows: false } ? table.ChangeReason : host.Grid.SelectedRows.Count == 0 ? "Select rows to delete them" : "Stage deletion of the selected rows");
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            staging.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
            summary.Text = Batch.Summary;
            pendingRow.Visibility = Batch.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            review.IsEnabled = discard.IsEnabled = Batch.Count > 0 && Idle;
            review.Content = on ? "Review and apply" : "Review changes";
            View.Visibility = connected ? Visibility.Visible : Visibility.Collapsed;
        }

        static string Names(IEnumerable<EngineColumn> columns)
        {
            var names = columns.Select(c => c.Name).ToList();
            return names.Count <= 1 ? string.Concat(names) : string.Join(", ", names[..^1]) + " and " + names[^1];
        }

        void Changed() { Refresh(); host.Changed(); }

        async Task Inspect()
        {
            table = null;
            if (host.Editor() is not { } editor || host.Table() is not { } name) { Changed(); return; }
            inspecting = true;
            Changed();
            EngineTableEdits? read = null;
            try { await host.Work("Checking what can be edited…", 20, async token => read = await editor.InspectEdits(name, token)); }
            finally { inspecting = false; }
            if (Toggle.IsChecked == true && host.Editor() == editor && host.Table() == name) table = read;
            Changed();
            if (table is not null) host.Say(table.Editable ? $"Row edits on for {name} · nothing is written until you review and apply" : table.ReadOnlyReason);
        }

        void Staged() { Changed(); host.Say("Changes staged locally · review and apply to commit"); }

        async Task<EngineChange?> Snapshot(IEngineEditor editor, EngineTableEdits edits, DataRow row, EngineChangeKind kind)
        {
            if (host.KeyOf(row) is not { } key) { host.Say("Read the table again before staging a change to this row."); return null; }
            EngineChange? change = null;
            await host.Work("Reading the row…", 20, async token => change = await editor.SnapshotRow(edits, kind, key, token));
            return change;
        }

        async Task Insert()
        {
            if (host.Editor() is not { } editor || table is not { CanInsert: true } edits || !Idle) return;
            var fields = edits.Assignable.Select(c => new EngineEntryField(c, null, true)).ToList();
            if (!await RowDialog(editor, edits, "Insert into " + edits.Table, fields, "Stage insert")) return;
            var values = fields.Where(f => f.Assigned).ToDictionary(f => f.Column.Name, f => f.Assignment);
            if (await Invalid(editor, edits, values)) return;
            var change = new EngineChange(EngineChangeKind.Insert, edits, values, []);
            if (editor is IEngineStepwiseEditor stepwise && stepwise.CheckChange(change) is { } whole) { await window.Notice("Change not staged", whole); return; }
            if (Batch.Add(change) is { } refused) { await window.Notice("Change not staged", refused); return; }
            Staged();
        }

        async Task Edit()
        {
            if (host.Editor() is not { } editor || table is not { CanChangeRows: true } edits || host.Grid.Selected is not { } row || !Idle) return;
            if (await Snapshot(editor, edits, row, EngineChangeKind.Update) is not { } snapshot) return;
            if (Batch.AlreadyStaged(snapshot.Identity)) { await window.Notice("Already staged", "This row already has a pending edit or deletion. Apply or discard that batch first."); return; }
            var fields = edits.Assignable.Where(c => !edits.Key.Contains(c.Name))
                .Select(c => new EngineEntryField(c, EngineChange.FieldText(snapshot.OriginalValue(c.Name)), false)).ToList();
            if (!await RowDialog(editor, edits, "Edit row / " + edits.Table, fields, "Stage changes")) return;
            var values = fields.Where(f => f.Assigned && f.Assignment != EngineChange.FieldText(snapshot.OriginalValue(f.Column.Name)))
                .ToDictionary(f => f.Column.Name, f => f.Assignment);
            if (values.Count == 0) { host.Say("No changed values to stage."); return; }
            if (await Invalid(editor, edits, values)) return;
            if (Batch.Add(snapshot with { Values = values }) is { } refused) { await window.Notice("Change not staged", refused); return; }
            Staged();
        }

        async Task<bool> Invalid(IEngineEditor editor, EngineTableEdits edits, Dictionary<string, string?> values)
        {
            var problems = values.Select(v => editor.CheckValue(edits.Column(v.Key)!, v.Value)).OfType<string>().ToList();
            if (problems.Count == 0) return false;
            await window.Notice("Change not staged", string.Join("\n", problems));
            return true;
        }

        async Task Delete()
        {
            if (host.Editor() is not { } editor || table is not { CanChangeRows: true } edits || !Idle) return;
            int added = 0, skipped = 0;
            string? refused = null;
            foreach (var row in host.Grid.SelectedRows)
            {
                // A row that can't be read again stops here; the workspace has already said why.
                if (await Snapshot(editor, edits, row, EngineChangeKind.Delete) is not { } snapshot) { Changed(); return; }
                if (Batch.AlreadyStaged(snapshot.Identity)) { skipped++; continue; }
                if ((refused = Batch.Add(snapshot)) is not null) break;
                added++;
            }
            Changed();
            if (refused is not null) await window.Notice("Change not staged", refused);
            host.Say($"{added:N0} row deletion{(added == 1 ? "" : "s")} staged" + (skipped > 0 ? $" · {skipped:N0} already staged" : "") + " · nothing has been written yet");
        }

        async Task Discard()
        {
            if (Batch.Count == 0 || !Idle) return;
            if (!await window.Confirm("Discard staged changes?", $"Discard {Batch.Count:N0} local changes? No database writes have been made.", "Discard")) return;
            Batch.Clear();
            Changed();
            host.Say("Changes discarded");
        }

        async Task Review()
        {
            if (Batch.Count == 0 || !Idle || host.Editor() is not { } editor) return;
            if (!await ReviewDialog(editor) || host.Editor() != editor || Toggle.IsChecked != true || Batch.Count == 0 || !Idle) return;
            var batch = Batch.Changes.ToArray();
            string? failure = null;
            bool applied = false;
            // A stepwise engine (Cassandra, ScyllaDB) may stop part way: what it wrote leaves the batch, the rest stays.
            EnginePartialApplyException? partial = null;
            await host.Work($"Applying {batch.Length:N0} {(batch.Length == 1 ? "change" : "changes")}…", 180, async token =>
            {
                try { await editor.ApplyChanges(batch, token); applied = true; }
                catch (EnginePartialApplyException error) { partial = error; failure = error.Message; }
                catch (OperationCanceledException) { failure = "Apply cancelled; the entire batch was rolled back. The staged changes are kept."; }
                catch (Exception error) when (error is InvalidOperationException or IOException or UnauthorizedAccessException) { failure = error.Message; }
            });
            if (partial is not null)
            {
                foreach (var written in batch.Take(partial.Applied)) Batch.Remove(written);
                Changed();
                if (partial.Applied > 0) { await host.Reload(); Changed(); }
                host.Say(partial.Message);
                await window.Notice("Changes not applied", partial.Message + "\n\nFix or remove the unapplied changes and apply again, or discard them.");
                return;
            }
            if (!applied)
            {
                failure ??= "The batch was not applied; the entire batch was rolled back.";
                Changed();
                host.Say(failure + " The staged changes are kept.");
                await window.Notice("Changes not applied", failure + "\n\nThe staged changes are kept, so you can fix them and apply again, or discard them.");
                return;
            }
            Batch.Clear();
            Changed();
            await host.Reload();
            Changed();
            host.Say($"Committed {batch.Length:N0} {(batch.Length == 1 ? "change" : "changes")}");
        }

        async Task<bool> RowDialog(IEngineEditor editor, EngineTableEdits edits, string title, List<EngineEntryField> fields, string action)
        {
            if (window.dialogOpen) return false;
            var panel = new StackPanel { Spacing = 10, MinWidth = 520, Margin = new Thickness(0, 0, 14, 0) };
            var casting = editor.EngineName == "SQLite"
                ? "SQLite stores each value using its column's affinity"
                : $"Values are cast to each column's type by {editor.EngineName}";
            var valueNote = editor is IEngineStepwiseEditor stepwise ? stepwise.ValueNote : $"{casting}; omitted insert fields use their database defaults.";
            panel.Children.Add(Muted($"This stages the change locally. Nothing is written until you review and apply. {valueNote}", 13));
            if (edits.GeneratedColumns.Any())
                panel.Children.Add(Muted($"{Names(edits.GeneratedColumns)} {(edits.GeneratedColumns.Count() == 1 ? "is a generated column" : "are generated columns")} and can't be assigned.", 13));
            foreach (var field in fields) panel.Children.Add(field.View);
            window.dialogOpen = true;
            try
            {
                return await StyleDialog(new ContentDialog
                {
                    XamlRoot = window.root.XamlRoot, Title = title, Content = new ScrollViewer { Content = panel, MaxHeight = 550 },
                    PrimaryButtonText = action, CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = window.root.RequestedTheme
                }).ShowAsync() == ContentDialogResult.Primary;
            }
            finally { window.dialogOpen = false; Refresh(); }
        }

        sealed record ReviewEntry(int Number, EngineChange Change)
        {
            public string Caption => Change.Caption(Number);
        }

        async Task<bool> ReviewDialog(IEngineEditor editor)
        {
            var entries = new ObservableCollection<ReviewEntry>(Batch.Changes.Select((change, index) => new ReviewEntry(index + 1, change)));
            var changes = new ListView { ItemsSource = entries, DisplayMemberPath = nameof(ReviewEntry.Caption), SelectionMode = ListViewSelectionMode.Single };
            AutomationProperties.SetName(changes, "Staged changes");
            var count = Text("");
            AutomationProperties.SetLiveSetting(count, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
            var title = Display("", 15);
            var values = Text("", 13);
            values.IsTextSelectionEnabled = true;
            var statementHeading = Text("Statement", 12);
            statementHeading.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            var statement = Text("", 12);
            statement.IsTextSelectionEnabled = true;
            statement.FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas");
            AutomationProperties.SetName(statement, "Statement that will run, with its parameter values");
            var original = new Expander { HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch };
            original.Expanding += (_, _) =>
            {
                if (original.Content is not null || changes.SelectedItem is not ReviewEntry entry) return;
                var snapshot = Text(entry.Change.ReviewOriginal(), 13);
                snapshot.IsTextSelectionEnabled = true;
                original.Content = snapshot;
            };
            var remove = Button("Remove selected change");
            var detail = new ScrollViewer { Content = Stack(title, values, original, statementHeading, statement), VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
            Grid.SetColumn(detail, 1);
            var columns = new Grid { ColumnSpacing = 16, Height = 320 };
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) });
            columns.Children.Add(changes);
            columns.Children.Add(detail);

            var guidance = Muted("");
            var body = new StackPanel { Spacing = 10, MinWidth = 560 };
            body.Children.Add(Row(Mascot("06-review-changes", 48), Text($"{editor.EngineName} · {editor.Target}")));
            if (host.Production()) body.Children.Add(Pill("Production connection", Tone.Warn));
            body.Children.Add(guidance);
            body.Children.Add(count);
            body.Children.Add(columns);
            body.Children.Add(remove);
            var dialog = StyleDialog(new ContentDialog
            {
                XamlRoot = window.root.XamlRoot, Title = "Review staged changes", Content = body, CloseButtonText = "Close",
                DefaultButton = ContentDialogButton.Close, RequestedTheme = window.root.RequestedTheme
            });

            void ShowSelection()
            {
                var change = (changes.SelectedItem as ReviewEntry)?.Change;
                title.Text = change is null ? "" : $"{change.Kind} · {change.Table.Table}";
                values.Text = change is null ? "" : editor is IEngineStepwiseEditor stepwise ? stepwise.ReviewValues(change) : change.ReviewValues(editor.EngineName);
                try { statement.Text = change is null ? "" : string.Join("\n\n", editor.Plan(change).Select(s => s.Review())); }
                catch (InvalidOperationException error) { statement.Text = error.Message; }
                statementHeading.Visibility = change is null ? Visibility.Collapsed : Visibility.Visible;
                original.IsExpanded = false;
                original.Content = null;
                original.Header = change?.Kind == EngineChangeKind.Delete ? "Row to delete" : "Original row";
                original.Visibility = change?.Original.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
                remove.IsEnabled = change is not null;
                count.Text = entries.Count == 0 ? "No staged changes remain" : $"{entries.Count:N0} staged {(entries.Count == 1 ? "change" : "changes")}";
                bool canApply = entries.Count > 0 && Toggle.IsChecked == true;
                guidance.Text = entries.Count == 0 ? ""
                    : canApply ? (editor as IEngineStepwiseEditor)?.ApplyGuidance ?? $"{editor.EngineName} applies the remaining changes in one transaction. A conflict rolls back the batch."
                    : "You can inspect or remove staged changes. Close this review and enable row edits to apply them.";
                dialog.PrimaryButtonText = canApply ? $"Apply {entries.Count:N0} {(entries.Count == 1 ? "change" : "changes")}" : "";
                dialog.IsPrimaryButtonEnabled = canApply;
            }

            changes.SelectionChanged += (_, _) => ShowSelection();
            remove.Click += (_, _) =>
            {
                if (changes.SelectedItem is not ReviewEntry selected) return;
                var next = Math.Min(changes.SelectedIndex, entries.Count - 2);
                if (!Batch.Remove(selected.Change)) return;
                entries.Remove(selected);
                Changed();
                changes.SelectedIndex = next;
                ShowSelection();
                if (next >= 0) changes.Focus(FocusState.Programmatic);
            };
            changes.SelectedIndex = 0;
            ShowSelection();
            window.dialogOpen = true;
            window.engineReviewOpen = dialog;
            try { return await dialog.ShowAsync() == ContentDialogResult.Primary; }
            finally { window.dialogOpen = false; window.engineReviewOpen = null; Refresh(); }
        }
    }

    /// <summary>The review dialog of an engine workspace while it is open (the startup check closes it).</summary>
    ContentDialog? engineReviewOpen;

    /// <summary>One column in the engine row dialog: keep or default, NULL when nullable, or a value; with its type and facts.</summary>
    sealed class EngineEntryField
    {
        enum FieldMode { Omit, Null, Value }
        public EngineColumn Column { get; }
        readonly ComboBox mode;
        readonly TextBox value;
        FieldMode Mode => (mode.SelectedItem as ComboBoxItem)?.Tag is FieldMode selected ? selected : FieldMode.Omit;
        public bool Assigned => Mode != FieldMode.Omit;
        public string? Assignment => Mode == FieldMode.Null ? null : value.Text;
        public FrameworkElement View { get; }

        public EngineEntryField(EngineColumn column, string? original, bool insert)
        {
            Column = column;
            mode = new ComboBox { Width = 170 };
            mode.Items.Add(new ComboBoxItem { Content = insert ? "Use default / omit" : "Keep original", Tag = FieldMode.Omit });
            if (column.Nullable) mode.Items.Add(new ComboBoxItem { Content = "SQL NULL", Tag = FieldMode.Null });
            mode.Items.Add(new ComboBoxItem { Content = "Set value", Tag = FieldMode.Value });
            mode.SelectedIndex = 0;
            value = new TextBox
            {
                Text = original ?? "", PlaceholderText = column.Hex ? "hexadecimal bytes, like CAFE01" : column.Type, IsEnabled = false,
                MinWidth = 230, TextWrapping = TextWrapping.Wrap
            };
            mode.SelectionChanged += (_, _) => value.IsEnabled = Mode == FieldMode.Value;
            var name = Text(column.Name, 14); name.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold; name.VerticalAlignment = VerticalAlignment.Center;
            var facts = Row(name, Pill(column.Type));
            if (!column.Optional) facts.Children.Add(Pill("Required", Tone.Accent));
            if (column.HasDefault) facts.Children.Add(Pill("Has a default"));
            if (column.AutoIncrement) facts.Children.Add(Pill("Auto increment"));
            if (column.Hex) facts.Children.Add(Pill("Hexadecimal"));
            AutomationProperties.SetName(mode, column.Name + " · how to fill");
            AutomationProperties.SetName(value, column.Name + " · value");
            var input = new Grid { ColumnSpacing = 8 };
            input.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); input.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            input.Children.Add(mode); Grid.SetColumn(value, 1); input.Children.Add(value);
            View = Surface(Stack(ScrollTools(facts), input), 12, 10);
        }
    }
}
