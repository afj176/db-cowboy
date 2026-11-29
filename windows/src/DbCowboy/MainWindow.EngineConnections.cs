using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// Saved connections for the engines other than PostgreSQL: a picker, Save connection… and Remove in each engine
/// page's connection row, and the most recent ones on Survey Office. The address is saved without its password; the
/// password is kept for this Windows account, for this session, or asked for each time.
/// </summary>
public sealed partial class MainWindow
{
    List<EngineConnection> engineConnections = [];
    readonly Dictionary<Guid, string> engineSessionPasswords = [];
    /// <summary>The saved connection each engine workspace is connected through, by engine.</summary>
    readonly Dictionary<string, EngineConnection> activeEngineConnections = [];
    readonly Dictionary<string, Func<EngineConnection, Task>> openEngineConnection = [];
    readonly List<Action> refreshEngineBars = [];

    /// <summary>The connection-row controls for one engine. The page calls Connected after each successful connect and Disconnected when it closes.</summary>
    sealed record SavedConnectionBar(ComboBox Picker, Button Save, Button Remove, Border Badge, Action<string> Connected, Action Disconnected);

    static string EngineRoute(string engine) => engine switch
    {
        "mongodb" => MongoRoute, "redis" => RedisRoute, "sqlite" => SqliteRoute, "mysql" => MySqlRoute, "arango" => ArangoRoute, _ => CqlRoute
    };

    /// <summary>The page's title pills, with Production added while it is connected through a saved connection marked so.</summary>
    StackPanel EngineTitle(string engine, params UIElement[] pills)
    {
        var row = Row(pills);
        if (activeEngineConnections.TryGetValue(engine, out var saved) && saved.Production) row.Children.Add(Pill("Production", Tone.Warn));
        return row;
    }

    bool WriteEngineConnections(List<EngineConnection> next)
    {
        try { if (!Store.IsUnreadable(EngineConnections.ConnectionsFile)) Store.Write(EngineConnections.ConnectionsFile, next); }
        catch (Exception ex) { feedback.Title = "Could not save connection"; feedback.Message = ex.Message; feedback.Severity = InfoBarSeverity.Error; feedback.IsOpen = true; status.Text = "Saved connections were not changed · check local storage"; return false; }
        engineConnections = next;
        foreach (var refresh in refreshEngineBars) refresh();
        refreshHome?.Invoke();
        return true;
    }

    /// <summary>
    /// Builds the saved-connection controls for <paramref name="engine"/>. <paramref name="typed"/> reads the address
    /// box; <paramref name="connect"/> fills it with a full address, connects, and says whether that worked;
    /// <paramref name="split"/> is the engine's own parser, returning the address without its password and the password;
    /// <paramref name="identity"/> is the name the workspace shows for its current connection.
    /// </summary>
    SavedConnectionBar SavedConnections(string engine, Func<string> typed, Func<string, Task<bool>> connect,
        Func<string, (string Address, string Password)> split, Func<string?> identity)
    {
        string label = EngineConnections.Label(engine);
        var picker = new ComboBox { Header = "Saved connections", MinWidth = 190, MaxWidth = 260 };
        AutomationProperties.SetName(picker, label + " saved connections");
        var save = Button("Save connection…");
        ToolTipService.SetToolTip(save, "Save this address without its password");
        var remove = Button("Remove");
        AutomationProperties.SetName(remove, "Remove the selected saved connection");
        var badge = Pill("Production", Tone.Warn);
        badge.VerticalAlignment = VerticalAlignment.Center;
        string? lastAddress = null; Guid? pending = null, chosen = null; bool refreshing = false;

        void Show()
        {
            var list = EngineConnections.Ordered(engineConnections, engine).ToList();
            Guid? selected = activeEngineConnections.TryGetValue(engine, out var active) ? active.Id : chosen;
            refreshing = true;
            try
            {
                picker.ItemsSource = list;
                picker.SelectedItem = list.FirstOrDefault(c => c.Id == selected);
                picker.IsEnabled = list.Count > 0;
                picker.PlaceholderText = list.Count == 0 ? "No saved connections yet" : "Choose a saved connection";
            }
            finally { refreshing = false; }
            remove.IsEnabled = picker.SelectedItem is EngineConnection;
            badge.Visibility = active?.Production == true ? Visibility.Visible : Visibility.Collapsed;
        }

        async Task Open(EngineConnection saved)
        {
            chosen = saved.Id; Show();
            if (await EnginePassword(saved) is not { } credential) { status.Text = "Connection cancelled"; return; }
            var (password, prompted) = credential;
            string full;
            try { full = engine == "sqlite" ? saved.Address : EngineAddress.WithPassword(saved.Address, password); }
            catch (ArgumentException ex) { await Notice("Open " + saved.Name, ex.Message); return; }
            pending = saved.Id; bool ok;
            try { ok = await connect(full); } finally { pending = null; }
            if (ok)
            {
                if (saved.PasswordPolicy == "session") engineSessionPasswords[saved.Id] = password;
                // A password asked for because the kept one could not be read here replaces it.
                if (saved.PasswordPolicy == "system" && prompted && password.Length > 0) try { EngineConnections.SetSecret(saved.Id, password); } catch (Exception) { }
            }
            else engineSessionPasswords.Remove(saved.Id);
            Show();
        }

        void Connected(string full)
        {
            lastAddress = full;
            string address; try { address = split(full).Address; } catch (ArgumentException) { address = full; }
            var match = engineConnections.FirstOrDefault(c => c.Id == pending) ?? EngineConnections.Ordered(engineConnections, engine).FirstOrDefault(c => c.Address == address);
            chosen = match?.Id;
            if (match is null) activeEngineConnections.Remove(engine);
            else { match = match with { LastConnected = DateTimeOffset.Now }; activeEngineConnections[engine] = match; WriteEngineConnections(EngineConnections.Upsert(engineConnections, match)); }
            Show();
        }

        void Disconnected() { lastAddress = null; chosen = null; activeEngineConnections.Remove(engine); Show(); }

        picker.SelectionChanged += async (_, _) =>
        {
            remove.IsEnabled = picker.SelectedItem is EngineConnection;
            if (refreshing || picker.SelectedItem is not EngineConnection saved) return;
            if (activeEngineConnections.TryGetValue(engine, out var active) && active.Id == saved.Id) return;
            await Open(saved);
        };

        save.Click += async (_, _) =>
        {
            string now = typed().Trim(), full = now.Length > 0 ? now : lastAddress ?? "";
            bool tested = lastAddress != null && full == lastAddress;
            if (full.Length == 0) { await Notice("Save connection", engine == "sqlite" ? "Open a SQLite file first." : $"Enter a {label} connection URI, or connect first."); return; }
            (string Address, string Password) parts;
            try { parts = engine == "sqlite" ? (full, "") : split(full); }
            catch (ArgumentException ex) { await Notice("Save connection", ex.Message); return; }
            var existing = activeEngineConnections.TryGetValue(engine, out var active) && active.Address == parts.Address ? active
                : EngineConnections.Ordered(engineConnections, engine).FirstOrDefault(c => c.Address == parts.Address);
            var draft = existing ?? new EngineConnection { Engine = engine, Address = parts.Address, Name = (tested ? identity() : null) ?? parts.Address };
            if (await EditEngineConnection(draft, existing == null, tested) is not { } edited) return;
            edited = edited with { Address = parts.Address, LastConnected = tested ? DateTimeOffset.Now : draft.LastConnected };
            if (engine != "sqlite")
            {
                try { EngineConnections.SetSecret(edited.Id, edited.PasswordPolicy == "system" ? parts.Password : null); }
                catch (Exception ex) { feedback.Title = "Could not keep the password"; feedback.Message = ex.Message; feedback.Severity = InfoBarSeverity.Error; feedback.IsOpen = true; return; }
                if (edited.PasswordPolicy == "session" && parts.Password.Length > 0) engineSessionPasswords[edited.Id] = parts.Password; else engineSessionPasswords.Remove(edited.Id);
            }
            if (tested) { activeEngineConnections[engine] = edited; chosen = edited.Id; }
            if (!WriteEngineConnections(EngineConnections.Upsert(engineConnections, edited))) return;
            status.Text = (Store.IsUnreadable(EngineConnections.ConnectionsFile) ? "Saved for this session only · " : "Saved connection · ") + edited.Name;
            UpdateTitleConnection();
        };

        remove.Click += async (_, _) =>
        {
            if (picker.SelectedItem is not EngineConnection saved) return;
            if (!await Confirm("Remove saved connection?", saved.Name + "\n\nRemoves this saved connection and any password kept for it. The database is unaffected" +
                (activeEngineConnections.TryGetValue(engine, out var active) && active.Id == saved.Id ? ", and the open session stays open until you disconnect." : "."), "Remove")) return;
            try { EngineConnections.SetSecret(saved.Id, null); }
            catch (Exception ex) { feedback.Title = "Could not remove the kept password"; feedback.Message = ex.Message; feedback.Severity = InfoBarSeverity.Error; feedback.IsOpen = true; return; }
            engineSessionPasswords.Remove(saved.Id);
            if (activeEngineConnections.TryGetValue(engine, out active) && active.Id == saved.Id) activeEngineConnections.Remove(engine);
            if (chosen == saved.Id) chosen = null;
            if (WriteEngineConnections(engineConnections.Where(c => c.Id != saved.Id).ToList())) status.Text = "Saved connection removed · " + saved.Name;
            UpdateTitleConnection();
        };

        refreshEngineBars.Add(Show);
        openEngineConnection[engine] = Open;
        Show();
        return new(picker, save, remove, badge, Connected, Disconnected);
    }

    /// <summary>The password for a saved connection under its policy, asking when it has to. Null when the user cancels.</summary>
    async Task<(string Password, bool Prompted)?> EnginePassword(EngineConnection saved)
    {
        if (saved.Engine == "sqlite") return ("", false);
        if (saved.PasswordPolicy == "session" && engineSessionPasswords.TryGetValue(saved.Id, out var kept)) return (kept, false);
        if (saved.PasswordPolicy == "system")
        {
            // No kept password means the address needs none. One that cannot be read on this account is asked for.
            try { return (EngineConnections.Secret(saved.Id) ?? "", false); }
            catch (Exception) { }
        }
        if (dialogOpen) return null;
        var password = new PasswordBox { Header = "Password", PasswordRevealMode = PasswordRevealMode.Peek };
        var address = Muted(EngineConnections.Label(saved.Engine) + " · " + saved.Address, 12);
        address.IsTextSelectionEnabled = true; address.TextWrapping = TextWrapping.Wrap;
        var dialog = StyleDialog(new ContentDialog
        {
            XamlRoot = root.XamlRoot, Title = "Connect to " + saved.Name,
            Content = Stack(address, Muted("The address is saved. Only the password is needed; leave it empty for a server that does not require one.", 12), password),
            PrimaryButtonText = "Connect", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = root.RequestedTheme
        });
        dialog.Opened += (_, _) => password.Focus(FocusState.Programmatic);
        dialogOpen = true;
        try { return await dialog.ShowAsync() == ContentDialogResult.Primary ? (password.Password, true) : null; }
        finally { dialogOpen = false; }
    }

    /// <summary>The Save connection dialog: name, where the password is kept, favorite and production.</summary>
    async Task<EngineConnection?> EditEngineConnection(EngineConnection draft, bool isNew, bool tested)
    {
        if (dialogOpen) return null;
        var name = new TextBox { Header = "Name", Text = draft.Name, MaxLength = 80 };
        var address = Muted(draft.Address, 12);
        address.FontFamily = new FontFamily("Cascadia Mono, Consolas"); address.IsTextSelectionEnabled = true; address.TextWrapping = TextWrapping.Wrap;
        var policy = new ComboBox { Header = "Password", ItemsSource = EngineConnections.PolicyLabels, SelectedIndex = Math.Max(0, Array.IndexOf(EngineConnections.Policies, draft.PasswordPolicy)), HorizontalAlignment = HorizontalAlignment.Stretch };
        ToolTipService.SetToolTip(policy, "Saved passwords are protected for your Windows account. A session password is forgotten when DB Cowboy closes. The address itself never holds the password.");
        if (draft.Engine == "sqlite") policy.Visibility = Visibility.Collapsed;
        var favorite = new CheckBox { Content = "Favorite", IsChecked = draft.Favorite };
        var production = new CheckBox { Content = "Production · show the Production badge in this workspace", IsChecked = draft.Production };
        var note = Themed(Text(tested ? "Connected with this address." : "This address has not been tested. Connect first to check it, or save it as it is.", 12),
            (t, dark) => { if (!HighContrast) t.Foreground = new SolidColorBrush(ToneColor(tested ? Tone.Good : Tone.Warn, dark)); });
        note.TextWrapping = TextWrapping.Wrap;
        var panel = Stack(Row(Mascot("03-connect", 44), Stack(Eyebrow(EngineConnections.Label(draft.Engine)), address)), note, name, policy, favorite, production);
        panel.MinWidth = 380; panel.MaxWidth = 520;
        var dialog = StyleDialog(new ContentDialog
        {
            XamlRoot = root.XamlRoot, Title = isNew ? "Save connection" : "Update saved connection", Content = panel,
            PrimaryButtonText = "Save", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary, RequestedTheme = root.RequestedTheme
        });
        name.TextChanged += (_, _) => dialog.IsPrimaryButtonEnabled = name.Text.Trim().Length > 0;
        dialog.IsPrimaryButtonEnabled = name.Text.Trim().Length > 0;
        dialog.Opened += (_, _) => { name.Focus(FocusState.Programmatic); name.SelectAll(); };
        dialogOpen = true;
        try
        {
            if (await dialog.ShowAsync() != ContentDialogResult.Primary) return null;
            return draft with
            {
                Name = name.Text.Trim(), Favorite = favorite.IsChecked == true, Production = production.IsChecked == true,
                PasswordPolicy = EngineConnections.Policies[Math.Max(0, policy.SelectedIndex)]
            };
        }
        finally { dialogOpen = false; }
    }
}
