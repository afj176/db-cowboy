using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

/// <summary>
/// Reviewed document edits in the MongoDB and ArangoDB workspaces (README): the "Enable document edits" toggle, the
/// staging buttons, the pending-changes line, the document dialog (a JSON editor, or field by field) and the review
/// dialog with each change's field diff and exact operation. The same flow and wording as row edits
/// (MainWindow.EngineChanges.cs); the engine reads and writes through <see cref="IDocumentEditor"/>.
/// </summary>
public sealed partial class MainWindow
{
    readonly List<DocumentEditBar> documentEditBars = [];

    /// <summary>Whether any document workspace holds staged changes (closing the window asks to apply or discard them first).</summary>
    bool DocumentChangesPending => documentEditBars.Any(bar => bar.Batch.Count > 0);

    /// <summary>What a workspace gives its document edit bar.</summary>
    /// <param name="Editor">The connected engine, or null.</param>
    /// <param name="Collection">The collection whose documents are browsed, or null (a view mode, a graph, nothing open).</param>
    /// <param name="SelectedKey">The selected document's key, as <see cref="IDocumentEditor.SnapshotDocument"/> takes it, or null.</param>
    /// <param name="Work">The workspace's operation runner: a message, a time limit in seconds, the operation.</param>
    /// <param name="Reload">Reads the collection's current page again.</param>
    /// <param name="Changed">Refreshes the workspace's own controls.</param>
    sealed record DocumentEditHost(Func<IDocumentEditor?> Editor, Func<string?> Collection, Func<string?> SelectedKey, Func<bool> Busy,
        Func<string, int, Func<CancellationToken, Task>, Task> Work, Action<string> Say, Func<Task> Reload, Func<bool> Production, Action Changed);

    DocumentEditBar BuildDocumentEdits(DocumentEditHost host)
    {
        var bar = new DocumentEditBar(this, host);
        documentEditBars.Add(bar);
        return bar;
    }

    sealed class DocumentEditBar
    {
        readonly MainWindow window;
        readonly DocumentEditHost host;
        public DocumentChangeBatch Batch { get; } = new();
        public CheckBox Toggle { get; } = new() { Content = "Enable document edits", IsChecked = false, VerticalAlignment = VerticalAlignment.Center };
        public FrameworkElement View { get; }
        readonly Button insert, edit, delete, review, discard;
        readonly TextBlock note, summary;
        readonly FrameworkElement staging, pendingRow;
        DocumentCollectionEdits? collection;
        bool inspecting;

        public DocumentEditBar(MainWindow window, DocumentEditHost host)
        {
            this.window = window; this.host = host;
            AutomationProperties.SetName(Toggle, "Enable document edits");
            ToolTipService.SetToolTip(Toggle, "Stage inserts, edits and deletes. Review and apply the batch to write them.");
            insert = Button("Insert document", async (_, _) => await Insert());
            edit = Button("Edit selected document", async (_, _) => await Edit());
            delete = Button("Delete selected document", async (_, _) => await Delete());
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
            Toggle.Unchecked += (_, _) => { collection = null; Refresh(); host.Changed(); };
            Refresh();
        }

        /// <summary>Turns document edits off: when a collection opens, and when the connection changes.</summary>
        public void Reset()
        {
            collection = null;
            if (Toggle.IsChecked == true) Toggle.IsChecked = false;
            Refresh();
        }

        /// <summary>Says that staged changes must be applied or discarded first, and returns true, before a switch or disconnect.</summary>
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
            var shown = host.Collection();
            if (collection is not null && collection.Collection != shown) collection = null;
            Toggle.IsEnabled = connected && !host.Busy() && !inspecting;
            bool ready = on && Idle && collection is { Editable: true };
            bool picked = host.SelectedKey() is not null;
            insert.IsEnabled = ready;
            edit.IsEnabled = delete.IsEnabled = ready && picked;
            note.Text = !on || !connected ? ""
                : shown is null ? "Open a collection's documents to stage changes. Queries stay read-only."
                : inspecting || collection is null ? "Checking what can be edited…"
                : !collection.Editable ? collection.ReadOnlyReason
                : "";
            var reason = collection is { Editable: false } ? collection.ReadOnlyReason : null;
            ToolTipService.SetToolTip(insert, reason ?? "Stage a new document. Nothing is written until you review and apply.");
            ToolTipService.SetToolTip(edit, reason ?? (picked ? "Stage changes to the selected document" : "Select a document to edit it"));
            ToolTipService.SetToolTip(delete, reason ?? (picked ? "Stage deletion of the selected document" : "Select a document to delete it"));
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            staging.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
            summary.Text = Batch.Summary;
            pendingRow.Visibility = Batch.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            review.IsEnabled = discard.IsEnabled = Batch.Count > 0 && Idle;
            review.Content = on ? "Review and apply" : "Review changes";
            View.Visibility = connected ? Visibility.Visible : Visibility.Collapsed;
        }

        void Changed() { Refresh(); host.Changed(); }

        async Task Inspect()
        {
            collection = null;
            if (host.Editor() is not { } editor || host.Collection() is not { } name) { Changed(); return; }
            inspecting = true;
            Changed();
            DocumentCollectionEdits? read = null;
            try { await host.Work("Checking what can be edited…", 20, async token => read = await editor.InspectDocumentEdits(name, token)); }
            finally { inspecting = false; }
            if (Toggle.IsChecked == true && host.Editor() == editor && host.Collection() == name) collection = read;
            Changed();
            if (collection is not null) host.Say(collection.Editable ? $"Document edits on for {name} · nothing is written until you review and apply" : collection.ReadOnlyReason);
        }

        void Staged() { Changed(); host.Say("Changes staged locally · review and apply to commit"); }

        async Task<DocumentChange?> Snapshot(IDocumentEditor editor, DocumentCollectionEdits edits, DocumentChangeKind kind)
        {
            if (host.SelectedKey() is not { } key) return null;
            DocumentChange? change = null;
            await host.Work("Reading the document…", 20, async token => change = await editor.SnapshotDocument(edits, kind, key, token));
            return change;
        }

        async Task Insert()
        {
            if (host.Editor() is not { } editor || collection is not { Editable: true } edits || !Idle) return;
            if (await DocumentDialog(editor, edits, null, editor.NewDocument(edits)) is not { } change) return;
            if (Batch.Add(change) is { } refused) { await window.Notice("Change not staged", refused); return; }
            Staged();
        }

        async Task Edit()
        {
            if (host.Editor() is not { } editor || collection is not { Editable: true } edits || !Idle) return;
            if (await Snapshot(editor, edits, DocumentChangeKind.Edit) is not { } snapshot) return;
            if (Batch.AlreadyStaged(snapshot.Identity)) { await window.Notice("Already staged", "This document already has a pending edit or deletion. Apply or discard that batch first."); return; }
            if (await DocumentDialog(editor, edits, snapshot, DocumentDiff.Indented(snapshot.OriginalShown!)) is not { } change) return;
            if (Batch.Add(change) is { } refused) { await window.Notice("Change not staged", refused); return; }
            Staged();
        }

        async Task Delete()
        {
            if (host.Editor() is not { } editor || collection is not { Editable: true } edits || !Idle) return;
            if (await Snapshot(editor, edits, DocumentChangeKind.Delete) is not { } snapshot) return;
            if (Batch.Add(snapshot) is { } refused) { await window.Notice("Change not staged", refused); return; }
            Changed();
            host.Say($"Deletion of {snapshot.Label} staged · nothing has been written yet");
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
            string? oneByOne = null;
            bool known = false;
            await host.Work("Checking how the batch will apply…", 20, async token => { oneByOne = await editor.NonAtomicReason(token); known = true; });
            if (!known) return;
            if (!await ReviewDialog(editor, oneByOne) || host.Editor() != editor || Toggle.IsChecked != true || Batch.Count == 0 || !Idle) return;
            var batch = Batch.Changes.ToArray();
            string? failure = null;
            int written = 0;
            bool applied = false;
            await host.Work($"Applying {batch.Length:N0} {(batch.Length == 1 ? "change" : "changes")}…", 180, async token =>
            {
                try { await editor.ApplyDocumentChanges(batch, token); applied = true; }
                catch (DocumentApplyException error) { failure = error.Message; written = error.Written; }
                catch (OperationCanceledException) { failure = "Apply cancelled; nothing more was written."; }
                catch (Exception error) when (error is InvalidOperationException or IOException or HttpRequestException) { failure = error.Message; }
            });
            if (!applied)
            {
                failure ??= "The batch was not applied.";
                Batch.Applied(batch.Take(written));
                Changed();
                if (written > 0) await host.Reload();
                Changed();
                var kept = Batch.Count == 0 ? "" : $"The {(written > 0 ? "unapplied" : "staged")} changes are kept.";
                host.Say($"{failure} {kept}".Trim());
                await window.Notice("Changes not applied", failure + (Batch.Count == 0 ? "" :
                    $"\n\nThe {(written > 0 ? $"{Batch.Count:N0} unapplied" : "staged")} changes are kept, so you can fix them and apply again, or discard them."));
                return;
            }
            Batch.Clear();
            Changed();
            await host.Reload();
            Changed();
            host.Say($"Committed {batch.Length:N0} {(batch.Length == 1 ? "change" : "changes")}");
        }

        /// <summary>
        /// The document editor: the whole document as JSON, or its top-level fields one by one. Returns the change the
        /// engine checked, or null when cancelled. A document that doesn't check keeps the dialog open with the reason.
        /// </summary>
        async Task<DocumentChange?> DocumentDialog(IDocumentEditor editor, DocumentCollectionEdits edits, DocumentChange? original, string text)
        {
            if (window.dialogOpen) return null;
            var json = new TextBox
            {
                Text = text, AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, FontFamily = Trail.Mono, FontSize = 12.5,
                MinHeight = 320, MaxHeight = 460, MinWidth = 560, IsSpellCheckEnabled = false
            };
            ScrollViewer.SetVerticalScrollBarVisibility(json, ScrollBarVisibility.Auto);
            AutomationProperties.SetName(json, "Document JSON");
            var fields = new StackPanel { Spacing = 8 };
            var addField = Button("Add field");
            var fieldsPanel = new ScrollViewer { Content = Stack(fields, addField), MaxHeight = 460, Visibility = Visibility.Collapsed };
            var asJson = new RadioButton { Content = "JSON document", GroupName = "DocumentForm", IsChecked = true };
            var asFields = new RadioButton { Content = "Fields", GroupName = "DocumentForm" };
            var problem = Text("", 13);
            problem.TextWrapping = TextWrapping.Wrap;
            problem.Foreground = new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.Firebrick);
            problem.Visibility = Visibility.Collapsed;
            AutomationProperties.SetLiveSetting(problem, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Assertive);
            var rows = new List<(TextBox Name, TextBox Value, CheckBox Remove)>();

            void AddRow(string name, string value, bool existing)
            {
                var nameBox = new TextBox { Text = name, PlaceholderText = "field", Width = 170, IsReadOnly = existing, FontFamily = Trail.Mono, FontSize = 12.5 };
                var valueBox = new TextBox { Text = value, PlaceholderText = "JSON value, like \"text\" or 12", TextWrapping = TextWrapping.Wrap, AcceptsReturn = true, FontFamily = Trail.Mono, FontSize = 12.5, MinWidth = 300 };
                var remove = new CheckBox { Content = "Remove", MinWidth = 0 };
                AutomationProperties.SetName(nameBox, "Field name");
                AutomationProperties.SetName(valueBox, (name.Length > 0 ? name : "New field") + " · JSON value");
                AutomationProperties.SetName(remove, "Remove " + (name.Length > 0 ? name : "new field"));
                var line = new Grid { ColumnSpacing = 8 };
                line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
                line.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
                line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
                line.Children.Add(nameBox);
                Grid.SetColumn(valueBox, 1); line.Children.Add(valueBox);
                Grid.SetColumn(remove, 2); line.Children.Add(remove);
                rows.Add((nameBox, valueBox, remove));
                fields.Children.Add(line);
            }

            string Composed() => DocumentDiff.Compose(rows.Where(r => r.Remove.IsChecked != true && !(r.Name.Text.Length == 0 && r.Value.Text.Trim().Length == 0))
                .Select(r => new KeyValuePair<string, string>(r.Name.Text, r.Value.Text)));

            void Show(string? message)
            {
                problem.Text = message ?? "";
                problem.Visibility = message is null ? Visibility.Collapsed : Visibility.Visible;
            }

            bool switching = false;
            asFields.Checked += (_, _) =>
            {
                if (switching) return;
                try
                {
                    var parsed = DocumentDiff.Fields(json.Text);
                    rows.Clear(); fields.Children.Clear();
                    foreach (var (name, value) in parsed) AddRow(name, value, true);
                    json.Visibility = Visibility.Collapsed; fieldsPanel.Visibility = Visibility.Visible;
                    Show(null);
                }
                catch (Exception error) when (error is System.Text.Json.JsonException or ArgumentException)
                {
                    Show("Fix the JSON before editing field by field: " + error.Message);
                    switching = true; asJson.IsChecked = true; switching = false;
                }
            };
            asJson.Checked += (_, _) =>
            {
                if (switching) return;
                try
                {
                    json.Text = DocumentDiff.Indented(Composed());
                    fieldsPanel.Visibility = Visibility.Collapsed; json.Visibility = Visibility.Visible;
                    Show(null);
                }
                catch (Exception error) when (error is System.Text.Json.JsonException or ArgumentException)
                {
                    Show(error.Message);
                    switching = true; asFields.IsChecked = true; switching = false;
                }
            };
            addField.Click += (_, _) => AddRow("", "", false);

            var panel = new StackPanel { Spacing = 10, MinWidth = 600, Margin = new Thickness(0, 0, 14, 0) };
            var format = editor.EngineName == "MongoDB"
                ? "Write the document as relaxed Extended JSON: ObjectIds as {\"$oid\": …}, dates as {\"$date\": …}, decimals as {\"$numberDecimal\": …}. Fields you leave as they were keep their BSON types."
                : edits.Edge ? "Write the edge as JSON. _from and _to are document _ids, collection/key." : "Write the document as JSON.";
            panel.Children.Add(Muted($"This stages the change locally. Nothing is written until you review and apply. {format}", 13));
            if (original is not null) panel.Children.Add(Muted($"{(editor.EngineName == "MongoDB" ? "_id" : "_key and _id")} can't change; to move a document, insert a copy and delete it.", 13));
            panel.Children.Add(Row(asJson, asFields));
            panel.Children.Add(json);
            panel.Children.Add(fieldsPanel);
            panel.Children.Add(problem);
            var dialog = StyleDialog(new ContentDialog
            {
                XamlRoot = window.root.XamlRoot, Title = original is null ? "Insert into " + edits.Collection : $"Edit document / {edits.Collection} / {original.Label}",
                Content = new ScrollViewer { Content = panel, MaxHeight = 620 }, PrimaryButtonText = original is null ? "Stage insert" : "Stage changes",
                CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = window.root.RequestedTheme
            });
            DocumentChange? result = null;
            dialog.PrimaryButtonClick += (_, args) =>
            {
                try
                {
                    var written = asFields.IsChecked == true ? Composed() : json.Text;
                    result = editor.CheckDocument(edits, original, written);
                }
                catch (Exception error) when (error is ArgumentException or System.Text.Json.JsonException or FormatException)
                {
                    Show(error.Message);
                    args.Cancel = true;
                }
            };
            window.dialogOpen = true;
            try { return await dialog.ShowAsync() == ContentDialogResult.Primary ? result : null; }
            finally { window.dialogOpen = false; Refresh(); }
        }

        sealed record ReviewEntry(int Number, DocumentChange Change)
        {
            public string Caption => Change.Caption(Number);
        }

        async Task<bool> ReviewDialog(IDocumentEditor editor, string? oneByOne)
        {
            var entries = new ObservableCollection<ReviewEntry>(Batch.Changes.Select((change, index) => new ReviewEntry(index + 1, change)));
            var changes = new ListView { ItemsSource = entries, DisplayMemberPath = nameof(ReviewEntry.Caption), SelectionMode = ListViewSelectionMode.Single };
            AutomationProperties.SetName(changes, "Staged changes");
            var count = Text("");
            AutomationProperties.SetLiveSetting(count, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
            var title = Display("", 15);
            var diffHeading = Text("Changes", 12);
            diffHeading.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            var diff = Text("", 12.5);
            diff.IsTextSelectionEnabled = true;
            diff.FontFamily = Trail.Mono;
            AutomationProperties.SetName(diff, "Field changes: added, removed and changed paths");
            var operationHeading = Text("Operation", 12);
            operationHeading.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            var operation = Text("", 12);
            operation.IsTextSelectionEnabled = true;
            operation.FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas");
            AutomationProperties.SetName(operation, "Operation that will run, with its values");
            var original = new Expander { HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch };
            original.Expanding += (_, _) =>
            {
                if (original.Content is not null || changes.SelectedItem is not ReviewEntry entry || entry.Change.OriginalShown is null) return;
                var snapshot = Text(DocumentDiff.Indented(entry.Change.OriginalShown), 12);
                snapshot.IsTextSelectionEnabled = true;
                snapshot.FontFamily = Trail.Mono;
                original.Content = snapshot;
            };
            var remove = Button("Remove selected change");
            var detail = new ScrollViewer { Content = Stack(title, diffHeading, diff, original, operationHeading, operation), VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto };
            Grid.SetColumn(detail, 1);
            var columns = new Grid { ColumnSpacing = 16, Height = 360 };
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) });
            columns.Children.Add(changes);
            columns.Children.Add(detail);

            var guidance = Muted("");
            guidance.TextWrapping = TextWrapping.Wrap;
            var body = new StackPanel { Spacing = 10, MinWidth = 640 };
            body.Children.Add(Row(Mascot("06-review-changes", 48), Text($"{editor.EngineName} · {editor.Target}")));
            if (host.Production()) body.Children.Add(Pill("Production connection", Tone.Warn));
            if (oneByOne is not null)
            {
                var warning = Text($"{oneByOne} The changes are applied one by one, in order; the first conflict or error stops the batch, and the changes before it stay written.", 13);
                warning.TextWrapping = TextWrapping.Wrap;
                body.Children.Add(Pill("Not atomic", Tone.Warn));
                body.Children.Add(warning);
            }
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
                title.Text = change?.Title ?? "";
                diff.Text = change?.ReviewDiff(editor.EngineName) ?? "";
                try { operation.Text = change is null ? "" : string.Join("\n\n", editor.Plan(change)); }
                catch (Exception error) when (error is InvalidOperationException or FormatException) { operation.Text = error.Message; }
                diffHeading.Visibility = operationHeading.Visibility = change is null ? Visibility.Collapsed : Visibility.Visible;
                original.IsExpanded = false;
                original.Content = null;
                original.Header = change?.Kind == DocumentChangeKind.Delete ? "Document to delete" : "Original document";
                original.Visibility = change?.OriginalShown is not null ? Visibility.Visible : Visibility.Collapsed;
                remove.IsEnabled = change is not null;
                count.Text = entries.Count == 0 ? "No staged changes remain" : $"{entries.Count:N0} staged {(entries.Count == 1 ? "change" : "changes")}";
                bool canApply = entries.Count > 0 && Toggle.IsChecked == true;
                guidance.Text = entries.Count == 0 ? ""
                    : !canApply ? "You can inspect or remove staged changes. Close this review and enable document edits to apply them."
                    : oneByOne is null ? $"{editor.EngineName} applies the remaining changes in one transaction. A conflict rolls back the batch."
                    : "A document that changed since it was staged is a conflict and stops the batch there.";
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
}
