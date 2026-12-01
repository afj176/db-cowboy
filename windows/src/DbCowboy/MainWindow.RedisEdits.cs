using System.Collections.ObjectModel;
using System.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

/// <summary>
/// Reviewed typed edits on the selected Redis key (README, Redis): the "Enable edits" toggle, the edit buttons for the
/// key's type, the edit dialog, the pending-changes line and the review dialog with the exact commands, in the same flow
/// and wording as the row edits of the other engines (MainWindow.EngineChanges.cs). RedisWorkspace.Edits.cs reads and
/// writes; the console stays read-only.
/// </summary>
public sealed partial class MainWindow
{
    RedisEditBar? redisEdits;

    /// <summary>Whether the Redis workspace holds staged changes (closing the window asks to apply or discard them first).</summary>
    bool RedisEditsPending => redisEdits?.Batch.Count > 0;

    /// <summary>What the Redis workspace gives its edit bar.</summary>
    /// <param name="Reload">Reads the workspace again after a commit: true scans the keys again, false re-reads the selected key.</param>
    sealed record RedisEditHost(Func<RedisWorkspace?> Session, Func<byte[]?> Key, Func<string> Type, Func<RedisWorkspace.Entry?> Entry,
        Func<long> Ttl, Func<bool> Busy, Func<string, Func<CancellationToken, Task>, int, Task> Work, Action<string> Say,
        Func<bool, Task> Reload, Func<bool> Production, Action Changed);

    sealed class RedisEditBar
    {
        readonly MainWindow window;
        readonly RedisEditHost host;
        public RedisEditBatch Batch { get; } = new();
        public CheckBox Toggle { get; } = new() { Content = "Enable edits", IsChecked = false, VerticalAlignment = VerticalAlignment.Center };
        public FrameworkElement View { get; }
        readonly List<(Button Button, Func<string, bool> Shows, bool NeedsEntry)> actions = [];
        readonly Button review, discard;
        readonly TextBlock note, summary;
        readonly FrameworkElement staging, pendingRow;
        const string Staging = "This stages the change locally. Nothing is written until you review and apply.";

        public RedisEditBar(MainWindow window, RedisEditHost host)
        {
            this.window = window; this.host = host;
            AutomationProperties.SetName(Toggle, "Enable edits");
            ToolTipService.SetToolTip(Toggle, "Stage typed edits to this key, then review the exact commands before they are written in one transaction.");
            Action("New key…", _ => true, false, CreateKey);
            Action("Set value…", t => t == "string", false, () => Edit(RedisEditKind.StringSet));
            Action("Set field…", t => t == "hash", false, () => Edit(RedisEditKind.HashSet));
            Action("Delete field", t => t == "hash", true, () => Now(RedisEditKind.HashDelete));
            Action("Push left…", t => t == "list", false, () => Edit(RedisEditKind.ListPushLeft));
            Action("Push right…", t => t == "list", false, () => Edit(RedisEditKind.ListPushRight));
            Action("Set element…", t => t == "list", true, () => Edit(RedisEditKind.ListSet));
            Action("Remove element", t => t == "list", true, () => Now(RedisEditKind.ListRemove));
            Action("Add member…", t => t == "set", false, () => Edit(RedisEditKind.SetAdd));
            Action("Remove member", t => t == "set", true, () => Now(RedisEditKind.SetRemove));
            Action("Set score…", t => t == "zset", false, () => Edit(RedisEditKind.ZsetAdd));
            Action("Remove member", t => t == "zset", true, () => Now(RedisEditKind.ZsetRemove));
            Action("Add entry…", t => t == "stream", false, () => Edit(RedisEditKind.StreamAdd));
            Action("Delete entry", t => t == "stream", true, () => Now(RedisEditKind.StreamDelete));
            Action("Set JSON path…", t => t == "ReJSON-RL", false, () => Edit(RedisEditKind.JsonSet));
            Action("Set TTL…", t => t is not ("" or "none"), false, () => Edit(RedisEditKind.Expire));
            Action("Remove TTL", t => t is not ("" or "none"), false, () => Now(RedisEditKind.Persist));
            Action("Rename…", t => t is not ("" or "none"), false, () => Edit(RedisEditKind.Rename));
            Action("Delete key", t => t is not ("" or "none"), false, () => Now(RedisEditKind.Delete));
            review = Button("Review and apply", async (_, _) => await Review(), true);
            discard = Button("Discard", async (_, _) => await Discard());
            note = Muted("", 13);
            note.TextWrapping = TextWrapping.Wrap;
            summary = Text("No pending changes", 12);
            summary.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            summary.VerticalAlignment = VerticalAlignment.Center;
            AutomationProperties.SetLiveSetting(summary, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
            var stagingRow = new WrapRow(actions.Select(a => (UIElement)a.Button));
            staging = stagingRow;
            var pending = CommandRow([summary], [review, discard]);
            pendingRow = pending;
            View = Surface(Stack(Toggle, stagingRow, note, pending), 12);
            Toggle.Checked += (_, _) =>
            {
                Changed();
                if (host.Key() is { } key) host.Say($"Edits on for {RedisWorkspace.Display(key)} · nothing is written until you review and apply");
            };
            Toggle.Unchecked += (_, _) => Changed();
            Refresh();
        }

        void Action(string caption, Func<string, bool> shows, bool needsEntry, Func<Task> act)
        {
            var button = Button(caption, async (_, _) => { if (Idle) await act(); });
            actions.Add((button, shows, needsEntry));
        }

        /// <summary>Turns edits off: when another key is chosen, and when the connection changes. The batch stays.</summary>
        public void Reset()
        {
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

        bool Idle => !host.Busy() && !window.dialogOpen;

        public void Refresh()
        {
            bool on = Toggle.IsChecked == true, connected = host.Session() is not null;
            var type = host.Key() is null ? "" : host.Type();
            Toggle.IsEnabled = connected && host.Key() is not null && type is not ("" or "none") && !host.Busy();
            foreach (var (button, shows, needsEntry) in actions)
            {
                var create = ReferenceEquals(button, actions[0].Button);
                button.Visibility = on && (create || shows(type)) ? Visibility.Visible : Visibility.Collapsed;
                button.IsEnabled = on && Idle && (!needsEntry || host.Entry() is not null);
                ToolTipService.SetToolTip(button, needsEntry && host.Entry() is null ? "Select an entry first" : null);
            }
            note.Text = on && host.Key() is not null && RedisEdits.CreatableTypes.All(t => t.Type != type) && type is not ("" or "none")
                ? $"A {RedisEdits.TypeLabel(type)} key can be renamed, deleted or given a TTL here; its contents can't be edited." : "";
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            staging.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
            summary.Text = Batch.Summary;
            pendingRow.Visibility = Batch.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            review.IsEnabled = discard.IsEnabled = Batch.Count > 0 && Idle;
            review.Content = on ? "Review and apply" : "Review changes";
            View.Visibility = connected ? Visibility.Visible : Visibility.Collapsed;
        }

        void Changed() { Refresh(); host.Changed(); }

        static byte[] Utf8(string text) => Encoding.UTF8.GetBytes(text);

        /// <summary>Checks a change against the key as it is now and stages it, or says why it can't be.</summary>
        async Task Stage(RedisChange draft)
        {
            if (host.Session() is not { } session) return;
            RedisChange? staged = null;
            string? refused = null;
            await host.Work("Checking the change…", async token =>
            {
                try { staged = await session.StageEdit(draft, token); }
                catch (ArgumentException error) { refused = error.Message; }
            }, 20);
            if (refused is null && staged is not null && host.Session() == session) refused = Batch.Add(staged, session.Cluster);
            else if (staged is null && refused is null) return; // The workspace already said why the read failed.
            Changed();
            if (refused is not null) { await window.Notice("Change not staged", refused); return; }
            host.Say("Changes staged locally · review and apply to commit");
        }

        /// <summary>A change that needs nothing more than the selection: a removal, Remove TTL, Delete key.</summary>
        async Task Now(RedisEditKind kind)
        {
            if (host.Key() is not { } key) return;
            var entry = host.Entry();
            var draft = new RedisChange(kind, key);
            switch (kind)
            {
                case RedisEditKind.HashDelete or RedisEditKind.ZsetRemove or RedisEditKind.StreamDelete when entry is not null:
                    draft = draft with { Part = Utf8(entry.Name) }; break;
                case RedisEditKind.SetRemove when entry is not null:
                    draft = draft with { Part = Utf8(entry.Value) }; break;
                case RedisEditKind.ListRemove when entry is not null && long.TryParse(entry.Name, out var position):
                    draft = draft with { Index = position - 1 }; break;
                case RedisEditKind.HashDelete or RedisEditKind.ZsetRemove or RedisEditKind.StreamDelete or RedisEditKind.SetRemove or RedisEditKind.ListRemove:
                    return;
            }
            await Stage(draft);
        }

        /// <summary>A change with a dialog: its fields start from the key's current value.</summary>
        async Task Edit(RedisEditKind kind)
        {
            if (host.Session() is not { } session || host.Key() is not { } key) return;
            var entry = host.Entry();
            var shown = RedisWorkspace.Display(key);
            long index = kind == RedisEditKind.ListSet && entry is not null && long.TryParse(entry.Name, out var position) ? position - 1 : 0;
            string part = kind switch
            {
                RedisEditKind.HashSet or RedisEditKind.ZsetAdd => entry?.Name ?? "",
                RedisEditKind.JsonSet => entry?.Name ?? "$",
                _ => ""
            };
            string? current = null;
            bool reads = kind is RedisEditKind.StringSet or RedisEditKind.ListSet || part.Length > 0 && kind is RedisEditKind.HashSet or RedisEditKind.ZsetAdd or RedisEditKind.JsonSet;
            if (reads)
                await host.Work("Reading the value…", async token => current = await session.EditText(kind, key, Utf8(part), index, token), 20);
            var fields = new List<(string Label, TextBox Box)>();
            TextBox Field(string label, string text, bool multiline = false)
            {
                var box = new TextBox { Header = label, Text = text, MinWidth = 420, AcceptsReturn = multiline, TextWrapping = multiline ? TextWrapping.Wrap : TextWrapping.NoWrap };
                if (multiline) box.MinHeight = 90;
                AutomationProperties.SetName(box, label);
                fields.Add((label, box));
                return box;
            }
            TextBox? partBox = null, valueBox = null, scoreBox = null;
            switch (kind)
            {
                case RedisEditKind.StringSet: valueBox = Field("Value", current ?? "", true); break;
                case RedisEditKind.HashSet: partBox = Field("Field", part); valueBox = Field("Value", current ?? "", true); break;
                case RedisEditKind.ListPushLeft or RedisEditKind.ListPushRight: valueBox = Field("Value", "", true); break;
                case RedisEditKind.ListSet: valueBox = Field("Value", current ?? "", true); break;
                case RedisEditKind.SetAdd: partBox = Field("Member", ""); break;
                case RedisEditKind.ZsetAdd: partBox = Field("Member", part); scoreBox = Field("Score", current ?? ""); break;
                case RedisEditKind.StreamAdd: valueBox = Field("Fields, one per line as name=value", "", true); break;
                case RedisEditKind.JsonSet: partBox = Field("JSON path", part); valueBox = Field("JSON value", current ?? "", true); break;
                case RedisEditKind.Expire: valueBox = Field("Time to live in seconds", host.Ttl() > 0 ? (host.Ttl() / 1000.0).ToString("0.###", System.Globalization.CultureInfo.InvariantCulture) : ""); break;
                case RedisEditKind.Rename: partBox = Field("New name", shown); break;
            }
            var hint = reads && current is null && kind is RedisEditKind.StringSet or RedisEditKind.ListSet or RedisEditKind.HashSet
                ? "The current value isn't text under 1 MB; enter the new value." : "";
            if (!await EditDialog($"{RedisEdits.KindName(kind)} · {shown}", fields.Select(f => (FrameworkElement)f.Box).ToList(), hint)) return;
            var draft = new RedisChange(kind, key);
            string? problem = null;
            switch (kind)
            {
                case RedisEditKind.StreamAdd:
                    draft = draft with { Fields = RedisEdits.ParseFields(valueBox!.Text, out problem) }; break;
                case RedisEditKind.Expire:
                    problem = RedisEdits.ParseTtl(valueBox!.Text, out var milliseconds);
                    draft = draft with { Milliseconds = milliseconds }; break;
                default:
                    draft = draft with
                    {
                        Part = partBox is null ? [] : Utf8(kind == RedisEditKind.JsonSet ? partBox.Text.Trim() : partBox.Text),
                        Value = valueBox is null ? [] : Utf8(valueBox.Text),
                        Score = scoreBox?.Text ?? "",
                        Index = index
                    };
                    break;
            }
            if (problem is not null) { await window.Notice("Change not staged", problem); return; }
            await Stage(draft);
        }

        /// <summary>A new key: its name, type and first value.</summary>
        async Task CreateKey()
        {
            if (host.Session() is null) return;
            var name = new TextBox { Header = "Key", MinWidth = 420, PlaceholderText = "edits:new" };
            var type = new ComboBox { Header = "Type", MinWidth = 200 };
            foreach (var (_, label) in RedisEdits.CreatableTypes) type.Items.Add(label);
            type.SelectedIndex = 0;
            var part = new TextBox { Header = "Field", MinWidth = 420 };
            var score = new TextBox { Header = "Score", MinWidth = 200, Text = "0" };
            var value = new TextBox { Header = "Value", MinWidth = 420, AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, MinHeight = 90 };
            foreach (var box in new[] { name, part, score, value }) AutomationProperties.SetName(box, (string)box.Header);
            AutomationProperties.SetName(type, "Type");
            string Chosen() => RedisEdits.CreatableTypes[Math.Max(0, type.SelectedIndex)].Type;
            void Shape()
            {
                var t = Chosen();
                part.Header = t == "hash" ? "Field" : "Member";
                part.Visibility = t is "hash" or "set" or "zset" ? Visibility.Visible : Visibility.Collapsed;
                score.Visibility = t == "zset" ? Visibility.Visible : Visibility.Collapsed;
                value.Header = t == "stream" ? "Fields, one per line as name=value" : t == "ReJSON-RL" ? "JSON value" : "Value";
                value.Visibility = t is "set" or "zset" ? Visibility.Collapsed : Visibility.Visible;
                AutomationProperties.SetName(part, (string)part.Header);
                AutomationProperties.SetName(value, (string)value.Header);
            }
            type.SelectionChanged += (_, _) => Shape();
            Shape();
            if (!await EditDialog("New key", [name, type, part, score, value], "")) return;
            var t = Chosen();
            var draft = new RedisChange(RedisEditKind.Create, Utf8(name.Text)) { Type = t, Part = Utf8(part.Text), Score = score.Text, Value = Utf8(value.Text) };
            string? problem = null;
            if (t == "stream") draft = draft with { Fields = RedisEdits.ParseFields(value.Text, out problem), Value = [] };
            if (problem is not null) { await window.Notice("Change not staged", problem); return; }
            await Stage(draft);
        }

        async Task<bool> EditDialog(string title, List<FrameworkElement> inputs, string hint)
        {
            if (window.dialogOpen) return false;
            var panel = new StackPanel { Spacing = 10, MinWidth = 460, Margin = new Thickness(0, 0, 14, 0) };
            panel.Children.Add(Muted(Staging, 13));
            if (hint.Length > 0) panel.Children.Add(Muted(hint, 13));
            foreach (var input in inputs) panel.Children.Add(input);
            window.dialogOpen = true;
            try
            {
                return await StyleDialog(new ContentDialog
                {
                    XamlRoot = window.root.XamlRoot, Title = title, Content = new ScrollViewer { Content = panel, MaxHeight = 550 },
                    PrimaryButtonText = "Stage change", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = window.root.RequestedTheme
                }).ShowAsync() == ContentDialogResult.Primary;
            }
            finally { window.dialogOpen = false; Refresh(); }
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
            if (Batch.Count == 0 || !Idle || host.Session() is not { } session) return;
            if (!await ReviewDialog(session) || host.Session() != session || Toggle.IsChecked != true || Batch.Count == 0 || !Idle) return;
            var batch = Batch.Changes.ToArray();
            string? failure = null;
            IReadOnlyList<RedisChange> written = [];
            bool applied = false;
            string Count(int n) => $"{n:N0} {(n == 1 ? "change" : "changes")}";
            await host.Work($"Applying {Count(batch.Length)}…", async token =>
            {
                try { await session.ApplyEdits(batch, token); applied = true; }
                catch (OperationCanceledException) { failure = "Apply cancelled before Redis ran the batch; nothing was written."; }
                catch (RedisPartialApplyException error) { failure = error.Message; written = error.Written; }
                catch (Exception error) when (error is InvalidOperationException or IOException) { failure = error.Message; }
            }, 60);
            if (!applied)
            {
                foreach (var change in written) Batch.Remove(change);
                failure ??= "The batch was not applied; nothing was written.";
                Changed();
                host.Say(failure + " The staged changes are kept.");
                await window.Notice("Changes not applied", failure + "\n\nThe staged changes are kept, so you can fix them and apply again, or discard them.");
                if (written.Count > 0) await host.Reload(true);
                return;
            }
            Batch.Clear();
            Changed();
            await host.Reload(batch.Any(c => c.Kind is RedisEditKind.Create or RedisEditKind.Rename or RedisEditKind.Delete));
            Changed();
            host.Say($"Committed {Count(batch.Length)}");
        }

        sealed record ReviewEntry(int Number, RedisChange Change)
        {
            public string Caption => Change.Caption(Number);
        }

        async Task<bool> ReviewDialog(RedisWorkspace session)
        {
            var entries = new ObservableCollection<ReviewEntry>(Batch.Changes.Select((change, index) => new ReviewEntry(index + 1, change)));
            var changes = new ListView { ItemsSource = entries, DisplayMemberPath = nameof(ReviewEntry.Caption), SelectionMode = ListViewSelectionMode.Single };
            AutomationProperties.SetName(changes, "Staged changes");
            var count = Text("");
            AutomationProperties.SetLiveSetting(count, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
            var title = Display("", 15);
            TextBlock Heading(string text) { var heading = Text(text, 12); heading.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold; return heading; }
            var values = Text("", 13);
            values.IsTextSelectionEnabled = true;
            values.TextWrapping = TextWrapping.Wrap;
            var state = Text("", 13);
            state.IsTextSelectionEnabled = true;
            var commands = Text("", 12);
            commands.IsTextSelectionEnabled = true;
            commands.TextWrapping = TextWrapping.Wrap;
            commands.FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas");
            AutomationProperties.SetName(commands, "Commands that will run, with their values");
            var remove = Button("Remove selected change");
            var detail = new ScrollViewer
            {
                Content = Stack(title, Heading("Before → after"), values, Heading("Key when staged"), state, Heading("Commands that will run"), commands),
                VerticalScrollBarVisibility = ScrollBarVisibility.Auto
            };
            Grid.SetColumn(detail, 1);
            var columns = new Grid { ColumnSpacing = 16, Height = 340 };
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) });
            columns.ColumnDefinitions.Add(new() { Width = new GridLength(3, GridUnitType.Star) });
            columns.Children.Add(changes);
            columns.Children.Add(detail);
            var guidance = Muted("");
            guidance.TextWrapping = TextWrapping.Wrap;
            var body = new StackPanel { Spacing = 10, MinWidth = 600 };
            body.Children.Add(Row(Mascot("06-review-changes", 48), Text($"Redis · {session.Target.Identity}")));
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
                title.Text = change?.Title ?? "";
                values.Text = change is null ? "" : RedisEdits.Describe(change);
                state.Text = change is null ? "" : change.Original.Review + (change.Destination is { } destination ? $"\nNew name when staged: {destination.Review}" : "");
                commands.Text = change is null ? "" : "MULTI\n" + string.Join("\n", RedisEdits.Commands(change).Select(RedisEdits.Show)) + "\nEXEC";
                remove.IsEnabled = change is not null;
                count.Text = entries.Count == 0 ? "No staged changes remain" : $"{entries.Count:N0} staged {(entries.Count == 1 ? "change" : "changes")}";
                bool canApply = entries.Count > 0 && Toggle.IsChecked == true;
                guidance.Text = entries.Count == 0 ? ""
                    : canApply ? "Redis applies the remaining changes in one MULTI … EXEC transaction. First WATCH and a fresh TYPE and DUMP of each key check that nothing changed since staging; a conflict writes nothing." +
                        (session.Cluster ? " Every key in the batch is in one hash slot." : "")
                    : "You can inspect or remove staged changes. Close this review and enable edits to apply them.";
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
