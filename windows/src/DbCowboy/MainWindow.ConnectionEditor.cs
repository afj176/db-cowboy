using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Windows.Storage.Pickers;

namespace DbCowboy;

/// <summary>
/// The one New connection dialog for every engine: the engine list on the left (with Rowdy), and on the right the
/// engine's fields, how the password is kept, how the connection opens, TLS and SSH, and the staged check.
/// PostgreSQL saves a connection profile; the other engines save a saved engine connection.
/// </summary>
public sealed partial class MainWindow
{
    enum EditorOutcome { Cancel, Save, Connect }

    static readonly string[] TlsModes = ["VerifyFull", "VerifyCA", "Require", "Prefer", "Disable"];
    static readonly string[] TlsLabels =
    [
        "Verify full · encrypt, check certificate and host name",
        "Verify CA · encrypt, check certificate only",
        "Require · encrypt, no identity check",
        "Prefer · encrypt if the server offers it",
        "Disable · no encryption"
    ];
    static readonly string[] TlsShort = ["verify-full", "verify-ca", "require", "prefer", "off"];

    /// <summary>A labelled field: the label above, the field, and an error line the setter fills or clears.</summary>
    static (StackPanel Row, Action<string?> Error) FormRow(string label, FrameworkElement field)
    {
        var caption = new TextBlock { Text = label, FontSize = 12.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 6) };
        Themed(caption, (c, dark) => { if (HighContrast) c.ClearValue(TextBlock.ForegroundProperty); else c.Foreground = new SolidColorBrush(Trail.Of(dark).Ink2); });
        var error = Themed(new TextBlock { FontSize = 12, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Margin = new Thickness(0, 4, 0, 0) }, (e, dark) => { if (!HighContrast) e.Foreground = new SolidColorBrush(ToneColor(Tone.Warn, dark)); });
        var cell = new StackPanel();
        if (label.Length > 0) cell.Children.Add(caption);
        cell.Children.Add(field); cell.Children.Add(error);
        if (label.Length > 0 && AutomationProperties.GetName(field).Length == 0) AutomationProperties.SetName(field, label);
        return (cell, message => { error.Text = message ?? ""; error.Visibility = string.IsNullOrEmpty(message) ? Visibility.Collapsed : Visibility.Visible; });
    }

    /// <summary>Lays fields on a six-column grid: each entry says how many columns it spans.</summary>
    static Grid FieldGrid(params (FrameworkElement Field, int Span)[] fields)
    {
        var grid = new Grid { ColumnSpacing = 12, RowSpacing = 14 };
        for (int i = 0; i < 6; i++) grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        int column = 0, row = 0;
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        foreach (var (field, span) in fields)
        {
            if (column + span > 6) { column = 0; row++; grid.RowDefinitions.Add(new() { Height = GridLength.Auto }); }
            Grid.SetRow(field, row); Grid.SetColumn(field, column); Grid.SetColumnSpan(field, span);
            grid.Children.Add(field);
            column += span;
        }
        return grid;
    }

    /// <summary>A text field in the dialog's look: 38px, radius 9.</summary>
    static T Field<T>(T box, bool mono = false) where T : Control
    {
        box.MinHeight = 38; box.CornerRadius = new CornerRadius(9); box.FontSize = 14; box.HorizontalAlignment = HorizontalAlignment.Stretch;
        if (mono) { box.FontFamily = Trail.Mono; box.FontSize = 13; }
        return box;
    }

    /// <summary>A labelled segmented choice; returns the control and reports the selected index.</summary>
    static (StackPanel Row, Border Segments) Choice(string label, string[] options, int selected, Action<int> chose, string? note = null)
    {
        var buttons = options.Select((text, i) => { var b = new Button { Content = text, HorizontalAlignment = HorizontalAlignment.Stretch }; int index = i; b.Click += (_, _) => chose(index); AutomationProperties.SetName(b, label + ": " + text); return b; }).ToArray();
        var segments = SegmentedButtons(selected, buttons);
        segments.HorizontalAlignment = HorizontalAlignment.Stretch;
        var (row, _) = FormRow(label, segments);
        if (note is not null) { var n = Muted(note, 12); n.Margin = new Thickness(0, 6, 0, 0); row.Children.Add(n); }
        return (row, segments);
    }

    /// <summary>A disclosure row: a chevron and a label that shows or hides a panel.</summary>
    static Button Disclosure(Func<string> label, FrameworkElement panel)
    {
        var chevron = new FontIcon { Glyph = "\uE76C", FontSize = 11 };
        var text = new TextBlock { FontSize = 13.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
        var content = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        content.Children.Add(chevron); content.Children.Add(text);
        var button = new Button { Content = content, Padding = new Thickness(2, 4, 6, 4), BorderThickness = new Thickness(0), Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent) };
        BrandUi.SetBrush(button.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
        void Render()
        {
            text.Text = label();
            bool open = panel.Visibility == Visibility.Visible;
            chevron.Glyph = open ? "\uE70D" : "\uE76C";
            AutomationProperties.SetName(button, text.Text + (open ? ", expanded" : ", collapsed"));
        }
        button.Click += (_, _) => { panel.Visibility = panel.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible; Render(); };
        button.Tag = (Action)Render;
        Render();
        return button;
    }
    static void RefreshDisclosure(Button button) { if (button.Tag is Action render) render(); }

    async Task<string?> PickFile(params string[] extensions)
    {
        try
        {
            var picker = new FileOpenPicker();
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            foreach (var extension in extensions) picker.FileTypeFilter.Add(extension);
            picker.FileTypeFilter.Add("*");
            return (await picker.PickSingleFileAsync())?.Path;
        }
        catch (Exception) { return null; }
    }

    /// <summary>
    /// The fields as a postgresql:// URL without the password: postgresql://user@host:5432/database, with sslmode only
    /// when it differs from what the host gets by default. Anything a URL cannot say falls back to the exporter.
    /// </summary>
    static string UrlForm(Profile draft)
    {
        const string empty = "postgresql://user@host:5432/database";
        if (draft.Host.Trim().Length == 0 || draft.Username.Trim().Length == 0) return empty;
        if (draft.Host.Contains('/') || draft.Host.Contains(',') || draft.Host.Contains(' '))
        {
            try { return ConnectionUrl.Export(draft); } catch (ArgumentException) { return empty; }
        }
        string host = draft.Host.Contains(':') && !draft.Host.StartsWith('[') ? $"[{draft.Host}]" : draft.Host;
        string url = $"postgresql://{Uri.EscapeDataString(draft.Username)}@{host}:{draft.Port}/{Uri.EscapeDataString(draft.Database)}";
        if (draft.Ssl != ConnectionProfiles.DefaultTls(draft.Host))
            url += "?sslmode=" + draft.Ssl switch { "VerifyFull" => "verify-full", "VerifyCA" => "verify-ca", "Require" => "require", "Prefer" => "prefer", _ => "disable" };
        return url;
    }

    /// <summary>Opens the New connection dialog on an engine, optionally filled from a pasted connection string.</summary>
    Task<bool> ShowConnectionDialog(string? engine, string? pasted = null) => EditConnection(null, engine: engine ?? "postgres", pasted: pasted);

    /// <summary>Which engine a pasted connection string is for, or null.</summary>
    static string? EngineForConnectionString(string text)
    {
        var value = text.Trim();
        int colon = value.IndexOf("://", StringComparison.Ordinal);
        if (colon <= 0) return value.EndsWith(".db", StringComparison.OrdinalIgnoreCase) || value.EndsWith(".sqlite", StringComparison.OrdinalIgnoreCase) || value.EndsWith(".sqlite3", StringComparison.OrdinalIgnoreCase) ? "sqlite"
            : value.Contains("Host=", StringComparison.OrdinalIgnoreCase) && value.Contains(';') ? "postgres" : null;
        return value[..colon].ToLowerInvariant() switch
        {
            "postgres" or "postgresql" => "postgres", "mongodb" or "mongodb+srv" => "mongodb", "redis" or "rediss" => "redis",
            "mysql" or "mariadb" => "mysql", "arangodb" or "arango" or "http" or "https" => "arango", "cassandra" or "scylla" or "scylladb" or "cql" => "cql",
            "sqlite" or "file" => "sqlite", _ => null
        };
    }

    async Task<bool> EditConnection(Profile? prior, bool asNew = false, string engine = "postgres", string? pasted = null)
    {
        if (operation != null || dialogOpen || connectingProfile != null) return false;
        bool isNew = prior == null || asNew;
        var p = prior ?? new Profile { Name = "", Ssl = "Disable" };
        string chosenEngine = prior != null ? "postgres" : engine;

        // ---- What the connection is to you -------------------------------------------------------------
        var name = Field(new TextBox { Text = p.Name, MaxLength = 80 });
        AutomationProperties.SetName(name, "Name");
        int art = Math.Max(0, Array.IndexOf(IdentityNames, p.Identity));
        var artInitial = new TextBlock { FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 14 };
        var artTiles = IdentityNames.Select((identity, i) =>
        {
            var tile = new ToggleButton { Width = 36, Height = 36, Padding = new Thickness(0), Content = i == 0 ? artInitial : new Image { Width = 26, Height = 26, Source = Asset(IdentityFiles[i], 26) } };
            AutomationProperties.SetName(tile, i == 0 ? "No art, show the initial" : identity + " art"); ToolTipService.SetToolTip(tile, i == 0 ? "Initial" : identity);
            return BrandControl(tile);
        }).ToArray();
        string[] tagNames = ["No tag", "Local", "Development", "Staging"];
        int savedTag = Array.IndexOf(Profile.Tags, p.Tag);
        var tag = new ComboBox { ItemsSource = tagNames, SelectedIndex = savedTag is >= 0 and < 4 ? savedTag : 0, MinWidth = 150 };
        AutomationProperties.SetName(tag, "Tag");
        var production = new CheckBox { Content = "Production", IsChecked = p.Production };
        ToolTipService.SetToolTip(production, "Shows the Production badge and asks for extra care before any write.");
        int storeIndex = p.AskPassword ? 2 : p.Secret.Length > 0 || isNew ? 0 : 1;
        // The segmented choices are built before the change handler exists; they call it through this.
        Action changedLater = () => { };
        int safetyIndex = p.ReadOnly ? 0 : 1;

        // ---- How to reach it ---------------------------------------------------------------------------
        var url = Field(new TextBox { PlaceholderText = "postgresql://user@host:5432/database" }, mono: true);
        AutomationProperties.SetName(url, "PostgreSQL URL");
        var host = Field(new TextBox { Text = p.Host });
        AutomationProperties.SetName(host, "Host");
        var port = Field(new NumberBox { Value = p.Port, Minimum = 1, Maximum = 65535, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Hidden });
        AutomationProperties.SetName(port, "Port");
        var user = Field(new TextBox { Text = p.Username });
        AutomationProperties.SetName(user, "User");
        var password = Field(new PasswordBox { PasswordRevealMode = PasswordRevealMode.Peek });
        AutomationProperties.SetName(password, "Password");
        var database = Field(new TextBox { Text = p.Database });
        AutomationProperties.SetName(database, "Database");
        var tls = new ComboBox { ItemsSource = TlsLabels, SelectedIndex = Math.Max(0, Array.IndexOf(TlsModes, p.Ssl)), HorizontalAlignment = HorizontalAlignment.Stretch };
        AutomationProperties.SetName(tls, "TLS mode");
        string keyFile = p.ClientKey, certFile = p.ClientCertificate, caFile = p.RootCertificate;
        Button CertButton(string label) { var b = new Button { HorizontalAlignment = HorizontalAlignment.Stretch, Padding = new Thickness(6, 6, 6, 6) }; AutomationProperties.SetName(b, label); return BrandControl(b); }
        Button keyButton = CertButton("Client key"), certButton = CertButton("Client certificate"), caButton = CertButton("CA certificate");
        var clearCerts = new Button { Content = "−", Padding = new Thickness(11, 6, 11, 6) };
        AutomationProperties.SetName(clearCerts, "Clear certificate files"); ToolTipService.SetToolTip(clearCerts, "Clear certificate files");
        var certRow = new Grid { ColumnSpacing = 6 };
        foreach (var _ in new[] { 0, 1, 2 }) certRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        certRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        certRow.Children.Add(keyButton); Grid.SetColumn(certButton, 1); certRow.Children.Add(certButton); Grid.SetColumn(caButton, 2); certRow.Children.Add(caButton); Grid.SetColumn(clearCerts, 3); certRow.Children.Add(clearCerts);
        var certNote = Muted("", 12);

        // ---- Over SSH ----------------------------------------------------------------------------------
        var overSsh = new CheckBox { Content = "Connect through an SSH server", IsChecked = p.Ssh };
        AutomationProperties.SetName(overSsh, "Over SSH");
        var sshHost = Field(new TextBox { Text = p.SshHost, PlaceholderText = "bastion.example.com" });
        AutomationProperties.SetName(sshHost, "SSH host");
        var sshPort = Field(new NumberBox { Value = p.SshPort, Minimum = 1, Maximum = 65535, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Hidden });
        AutomationProperties.SetName(sshPort, "SSH port");
        var sshUser = Field(new TextBox { Text = p.SshUser });
        AutomationProperties.SetName(sshUser, "SSH user");
        var sshPassword = Field(new PasswordBox { PasswordRevealMode = PasswordRevealMode.Peek, PlaceholderText = p.SshSecret.Length > 0 ? "Saved · type to replace" : "" });
        AutomationProperties.SetName(sshPassword, "SSH credential");
        string sshKeyFile = p.SshKeyFile; bool sshSecretChanged = false;
        var sshKeyButton = CertButton("SSH private key"); var sshKeyClear = new Button { Content = "−", Padding = new Thickness(11, 6, 11, 6) };
        AutomationProperties.SetName(sshKeyClear, "Clear the SSH private key");
        var sshSecretRow = new Grid { ColumnSpacing = 8 };
        sshSecretRow.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); sshSecretRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); sshSecretRow.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        sshSecretRow.Children.Add(sshPassword); Grid.SetColumn(sshKeyButton, 1); sshSecretRow.Children.Add(sshKeyButton); Grid.SetColumn(sshKeyClear, 2); sshSecretRow.Children.Add(sshKeyClear);
        string hostKey = p.SshHostKey, hostKeyHost = p.SshHost; int hostKeyPort = p.SshPort; bool connectAfterTrust = false;
        var hostKeyNote = Muted("", 12); hostKeyNote.IsTextSelectionEnabled = true;
        var forgetHostKey = new HyperlinkButton { Content = "Reset recorded host key", Padding = new Thickness(0), FontSize = 12 };
        var sshNote = Muted("The database host and port above are looked up from the SSH server. The SSH password or passphrase is saved for this Windows account.", 12);

        // ---- Rows and groups ---------------------------------------------------------------------------
        var urlNote = Muted("", 12); urlNote.Visibility = Visibility.Collapsed; urlNote.Margin = new Thickness(0, 6, 0, 0);
        var copyUrl = new HyperlinkButton { Content = "Copy PostgreSQL URL", FontSize = 12, Padding = new Thickness(0) };
        ToolTipService.SetToolTip(copyUrl, "Copy the database endpoint and TLS settings without passwords. Configure SSH separately.");
        AutomationProperties.SetLiveSetting(urlNote, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
        var (urlRow, _) = FormRow("Connection string", url);
        urlRow.Children.Add(urlNote);
        var (hostFormRow, hostError) = FormRow("Host", host);
        var (portFormRow, portError) = FormRow("Port", port);
        var (userRow, userError) = FormRow("User", user);
        var (passwordFormRow, passwordError) = FormRow("Password", password);
        var (databaseRow, databaseError) = FormRow("Database", database);
        var (nameRow, _) = FormRow("Name", name);
        var fields = FieldGrid((hostFormRow, 4), (portFormRow, 2), (userRow, 3), (passwordFormRow, 3), (databaseRow, 3), (nameRow, 3));
        var (storeRow, _) = Choice("Remember password", ["Credential store", "This session", "Ask"], storeIndex, i => { storeIndex = i; changedLater(); });
        ToolTipService.SetToolTip(storeRow, "Saved passwords are protected for your Windows account. A session password is forgotten when DB Cowboy closes.");
        var (safetyRow, _) = Choice("Opens as", ["Read-only", "Editable"], safetyIndex, i => { safetyIndex = i; changedLater(); });
        var choices = new Grid { ColumnSpacing = 16 };
        choices.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); choices.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        choices.Children.Add(storeRow); Grid.SetColumn(safetyRow, 1); choices.Children.Add(safetyRow);

        var (tlsRow, _) = FormRow("TLS mode", tls);
        var certCell = Stack(certRow, certNote); certCell.Spacing = 4;
        var (certFormRow, certError) = FormRow("Certificate files", certCell);
        var tlsPanel = Stack(tlsRow, certFormRow, copyUrl); tlsPanel.Spacing = 12; tlsPanel.Visibility = Visibility.Collapsed;
        var sshHostGrid = new Grid { ColumnSpacing = 12 };
        sshHostGrid.ColumnDefinitions.Add(new() { Width = new GridLength(2, GridUnitType.Star) }); sshHostGrid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        var (sshHostFormRow, sshHostError) = FormRow("SSH host", sshHost);
        var (sshPortRow, _) = FormRow("SSH port", sshPort);
        sshHostGrid.Children.Add(sshHostFormRow); Grid.SetColumn(sshPortRow, 1); sshHostGrid.Children.Add(sshPortRow);
        var (sshUserRow, sshUserError) = FormRow("SSH user", sshUser);
        var (sshSecretFormRow, sshSecretError) = FormRow("SSH password", sshSecretRow);
        var sshGroup = Stack(sshHostGrid, sshUserRow, sshSecretFormRow, Row(hostKeyNote, forgetHostKey), sshNote); sshGroup.Spacing = 12;
        var sshPanel = Stack(overSsh, sshGroup); sshPanel.Spacing = 12; sshPanel.Visibility = p.Ssh ? Visibility.Visible : Visibility.Collapsed;
        var artRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        foreach (var tile in artTiles) artRow.Children.Add(tile);
        var (artFormRow, _) = FormRow("Art", artRow);
        var (tagRow, _) = FormRow("Tag", tag);
        var morePanel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 24, Visibility = Visibility.Collapsed };
        morePanel.Children.Add(artFormRow); morePanel.Children.Add(tagRow);
        var tlsToggle = Disclosure(() => "TLS: " + TlsShort[Math.Max(0, tls.SelectedIndex)], tlsPanel);
        var sshToggle = Disclosure(() => "SSH tunnel: " + (overSsh.IsChecked == true ? "on" : "off"), sshPanel);
        var moreToggle = Disclosure(() => "Tag and art", morePanel);
        var toggles = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 18 };
        toggles.Children.Add(tlsToggle); toggles.Children.Add(sshToggle); toggles.Children.Add(moreToggle); toggles.Children.Add(production);
        var postgresForm = Stack(urlRow, fields, choices, toggles, tlsPanel, sshPanel, morePanel);
        postgresForm.Spacing = 16;

        // ---- The staged check, on a soft teal panel ------------------------------------------------------
        var headline = new TextBlock { FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 13, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
        var stepList = new WrapRow([]);
        var stepDetail = Muted("", 12); stepDetail.Visibility = Visibility.Collapsed; stepDetail.IsTextSelectionEnabled = true;
        var advice = Muted("", 12); advice.Visibility = Visibility.Collapsed;
        var fixes = new WrapRow([]);
        var checkStack = Stack(stepList, headline, stepDetail, advice, fixes); checkStack.Spacing = 8;
        var checkPanel = Themed(new Border { Child = checkStack, Padding = new Thickness(16, 14, 16, 14), CornerRadius = new CornerRadius(12) }, (b, dark) =>
        {
            if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderThickness = new Thickness(1); b.BorderBrush = SystemText(); return; }
            b.Background = new SolidColorBrush(Trail.Of(dark).OkSoft);
        });
        AutomationProperties.SetName(checkPanel, "Connection check");
        // Screen readers hear the outcome of a check without moving focus.
        AutomationProperties.SetLiveSetting(headline, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);

        // ---- Engine fields for the other engines -------------------------------------------------------
        var engineUrl = Field(new TextBox(), mono: true);
        AutomationProperties.SetName(engineUrl, "Connection string");
        var engineHost = Field(new TextBox { PlaceholderText = "localhost" });
        AutomationProperties.SetName(engineHost, "Engine host");
        var enginePort = Field(new TextBox());
        AutomationProperties.SetName(enginePort, "Engine port");
        var engineUser = Field(new TextBox());
        AutomationProperties.SetName(engineUser, "Engine user");
        var enginePassword = Field(new PasswordBox { PasswordRevealMode = PasswordRevealMode.Peek });
        AutomationProperties.SetName(enginePassword, "Engine password");
        var engineDatabase = Field(new TextBox());
        AutomationProperties.SetName(engineDatabase, "Engine database");
        var engineName = Field(new TextBox { MaxLength = 80 });
        AutomationProperties.SetName(engineName, "Connection name");
        var sqlitePath = Field(new TextBox { PlaceholderText = "C:\\data\\field-notes.db" }, mono: true);
        AutomationProperties.SetName(sqlitePath, "SQLite file");
        var chooseFile = new Button { Content = "Choose file…", MinHeight = 38, CornerRadius = new CornerRadius(9) };
        var engineFavorite = new CheckBox { Content = "Favorite" };
        var engineProduction = new CheckBox { Content = "Production" };
        int engineStore = 0;
        string engineScheme = "", engineQuery = "";
        bool engineFilling = false;
        var (engineUrlRow, engineUrlError) = FormRow("Connection string", engineUrl);
        var (engineHostRow, _) = FormRow("Host", engineHost);
        var (enginePortRow, _) = FormRow("Port", enginePort);
        var (engineUserRow, _) = FormRow("User", engineUser);
        var (enginePasswordRow, _) = FormRow("Password", enginePassword);
        var (engineDatabaseRow, _) = FormRow("Database", engineDatabase);
        var (engineNameRow, engineNameError) = FormRow("Name", engineName);
        var sqliteCell = new Grid { ColumnSpacing = 8 };
        sqliteCell.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); sqliteCell.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        sqliteCell.Children.Add(sqlitePath); Grid.SetColumn(chooseFile, 1); sqliteCell.Children.Add(chooseFile);
        var (sqliteRow, sqliteError) = FormRow("Database file", sqliteCell);
        var engineFields = FieldGrid((engineHostRow, 4), (enginePortRow, 2), (engineUserRow, 3), (enginePasswordRow, 3), (engineDatabaseRow, 3), (engineNameRow, 3));
        var (engineStoreRow, _) = Choice("Remember password", ["Credential store", "This session", "Ask"], 0, i => engineStore = i);
        var openNote = Muted("", 12);
        var (engineOpensRow, _) = FormRow("Opens as", Stack(Pill("Read-only", Tone.Good), openNote));
        var engineChoices = new Grid { ColumnSpacing = 16 };
        engineChoices.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); engineChoices.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        engineChoices.Children.Add(engineStoreRow); Grid.SetColumn(engineOpensRow, 1); engineChoices.Children.Add(engineOpensRow);
        var engineToggles = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 18 };
        engineToggles.Children.Add(engineFavorite); engineToggles.Children.Add(engineProduction);
        var engineForm = Stack(engineUrlRow, sqliteRow, engineFields, engineChoices, engineToggles);
        engineForm.Spacing = 16;

        // ---- Header, engine list and footer -------------------------------------------------------------
        var dialogTitle = Display("", 22);
        dialogTitle.CharacterSpacing = -20;
        AutomationProperties.SetHeadingLevel(dialogTitle, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level1);
        var subline = Muted("Paste a connection string or fill in the fields. Nothing is saved until you connect.", 13.5);
        var note = "";
        ContentDialog dialog = null!; var outcome = EditorOutcome.Cancel; CancellationTokenSource? checking = null; CheckResult? last = null;
        var close = new Button { Content = new FontIcon { Glyph = "\uE711", FontSize = 13 }, Width = 32, Height = 32, Padding = new Thickness(0), BorderThickness = new Thickness(0), Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent), VerticalAlignment = VerticalAlignment.Top };
        BrandUi.SetBrush(close.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
        AutomationProperties.SetName(close, "Close"); ToolTipService.SetToolTip(close, "Close");
        close.Click += (_, _) => { checking?.Cancel(); dialog.Hide(); };
        var cancelButton = SecondaryButton("Cancel", (_, _) => { checking?.Cancel(); dialog.Hide(); });
        Button saveButton = null!, testButton = null!, connectButton = null!;
        var formHost = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, IsTabStop = false };
        var engineButtons = new List<(string Engine, Button Button, Border Bar)>();

        // ---- State -------------------------------------------------------------------------------------
        bool passwordChanged = false, tlsChosen = !isNew, filling = false;
        if (!p.AskPassword)
        {
            try { password.Password = passwords.GetValueOrDefault(p.Id) ?? Store.Unprotect(p.Secret); }
            catch { note = "The saved password could not be read on this Windows account. Enter it again."; }
        }
        int PortOf(NumberBox box, int fallback) => double.IsFinite(box.Value) && box.Value == Math.Truncate(box.Value) && box.Value is >= 1 and <= 65535 ? (int)box.Value : fallback;
        string AutoName() => ConnectionProfiles.DefaultName(database.Text, host.Text);
        string TagValue() => production.IsChecked == true ? "Production" : Profile.Tags[Math.Max(0, tag.SelectedIndex)];

        // The profile without its secrets: enough for the preview and the plan of the check.
        Profile Draft() => p with
        {
            Name = name.Text.Trim().Length > 0 ? name.Text.Trim() : AutoName(), Host = host.Text.Trim(), Port = PortOf(port, 5432), Database = database.Text.Trim(), Username = user.Text.Trim(),
            Ssl = TlsModes[Math.Max(0, tls.SelectedIndex)], RootCertificate = caFile, ClientCertificate = certFile, ClientKey = keyFile,
            AskPassword = storeIndex == 2, ReadOnly = safetyIndex == 0, Tag = TagValue(), Production = production.IsChecked == true, Identity = IdentityNames[art],
            Ssh = overSsh.IsChecked == true, SshHost = sshHost.Text.Trim(), SshPort = PortOf(sshPort, 22), SshUser = sshUser.Text.Trim(), SshKeyFile = sshKeyFile,
            SshHostKey = sshHost.Text.Trim() == hostKeyHost && PortOf(sshPort, 22) == hostKeyPort ? hostKey : ""
        };
        Profile Value() => Draft() with
        {
            Secret = storeIndex != 0 ? "" : !passwordChanged && p.Secret.Length > 0 ? p.Secret :
                password.Password.Length > 0 ? Store.Protect(password.Password) : "",
            SshSecret = overSsh.IsChecked != true ? "" : sshSecretChanged
                ? (sshPassword.Password.Length > 0 ? Store.Protect(sshPassword.Password) : "") : p.SshSecret
        };

        var credentialRoute = p;
        void RebindCredentials()
        {
            var draft = Draft();
            var sameSsh = ConnectionProfiles.SameSshAuthentication(credentialRoute, draft);
            var samePostgres = ConnectionProfiles.SamePostgresAuthentication(credentialRoute, draft);
            credentialRoute = draft;
            if (sameSsh && samePostgres) return;
            filling = true;
            try
            {
                if (!samePostgres)
                {
                    if (password.Password.Length > 0 || !passwordChanged && p.Secret.Length > 0)
                        password.PlaceholderText = "Re-enter the password for this endpoint";
                    password.Password = "";
                    passwordChanged = true;
                }
                if (!sameSsh)
                {
                    sshPassword.Password = "";
                    sshPassword.PlaceholderText = "Enter the credential for this SSH route";
                    sshSecretChanged = true;
                }
            }
            finally { filling = false; }
        }

        void CopyUrl()
        {
            urlNote.Visibility = Visibility.Visible;
            try
            {
                var draft = Draft() with { Port = PortOf(port, 0) };
                var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
                data.SetText(ConnectionUrl.Export(draft));
                SafeClipboard.Set(data);
                urlNote.Text = draft.Ssh ? "Copied PostgreSQL URL without passwords. Configure SSH separately." :
                    "Copied PostgreSQL URL without passwords.";
            }
            catch (ArgumentException error) { urlNote.Text = error.Message; }
            catch (System.Runtime.InteropServices.COMException) { urlNote.Text = "Could not copy the PostgreSQL URL."; }
        }

        void RenderSteps(IReadOnlyList<CheckStep> steps)
        {
            stepList.Children.Clear();
            var details = new List<string>();
            foreach (var step in steps)
            {
                FrameworkElement mark;
                if (step.State == CheckState.Running) mark = new ProgressRing { Width = 15, Height = 15, IsActive = true };
                else
                {
                    var (glyph, tone) = step.State switch { CheckState.Ok => ("\uE930", Tone.Good), CheckState.Failed => ("\uEA39", Tone.Warn), CheckState.Skipped => ("\uE738", Tone.Neutral), _ => ("\uEA3A", Tone.Neutral) };
                    mark = Themed(new FontIcon { Glyph = glyph, FontSize = 15 }, (icon, dark) => { if (!HighContrast) icon.Foreground = new SolidColorBrush(ToneColor(tone, dark)); });
                }
                mark.VerticalAlignment = VerticalAlignment.Center;
                var title = new TextBlock { Text = step.Title, FontSize = 12.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
                var tone2 = step.State switch { CheckState.Ok => Tone.Good, CheckState.Failed => Tone.Warn, _ => Tone.Neutral };
                Themed(title, (t, dark) => { if (HighContrast) t.ClearValue(TextBlock.ForegroundProperty); else t.Foreground = new SolidColorBrush(tone2 == Tone.Neutral ? Trail.Of(dark).Ink2 : ToneColor(tone2, dark)); });
                var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Margin = new Thickness(0, 0, 8, 0) };
                row.Children.Add(mark); row.Children.Add(title);
                string state = step.State switch { CheckState.Ok => "done", CheckState.Failed => "failed", CheckState.Running => "in progress", CheckState.Skipped => "skipped", _ => "not tried yet" };
                AutomationProperties.SetName(row, $"{step.Title}, {state}" + (step.Detail.Length > 0 ? ", " + step.Detail : ""));
                if (step.Detail.Length > 0) { ToolTipService.SetToolTip(row, step.Detail); details.Add(step.Title + ": " + step.Detail); }
                stepList.Children.Add(row);
            }
            stepDetail.Text = string.Join("\n", details);
            stepDetail.Visibility = details.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        void RefreshCerts()
        {
            void Show(Button button, string label, string path) { button.Content = path.Length > 0 ? label + " ✓" : label + "…"; ToolTipService.SetToolTip(button, path.Length > 0 ? path : "Choose a PEM file"); }
            Show(keyButton, "Key", keyFile); Show(certButton, "Cert", certFile); Show(caButton, "CA cert", caFile);
            var applied = new[] { ("Key", keyFile), ("Cert", certFile), ("CA cert", caFile) }.Where(f => f.Item2.Length > 0).Select(f => f.Item1 + ": " + System.IO.Path.GetFileName(f.Item2)).ToList();
            certNote.Text = applied.Count > 0 ? string.Join(" · ", applied) : "No certificate files applied. A CA cert is only needed when the server's certificate comes from a private authority.";
            clearCerts.Visibility = applied.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        void RefreshSsh()
        {
            bool on = overSsh.IsChecked == true;
            sshGroup.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
            sshKeyButton.Content = sshKeyFile.Length > 0 ? "Key ✓" : "Private key…";
            ToolTipService.SetToolTip(sshKeyButton, sshKeyFile.Length > 0 ? sshKeyFile : "Sign in with a private key file instead of a password");
            sshKeyClear.Visibility = sshKeyFile.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            ((TextBlock)sshSecretFormRow.Children[0]).Text = sshKeyFile.Length > 0 ? "SSH passphrase" : "SSH password";
            string recorded = Draft().SshHostKey;
            hostKeyNote.Text = recorded.Length > 0 ? "Host key " + recorded : "On the first connection you confirm the server's host key, unless your known_hosts already lists it.";
            forgetHostKey.Visibility = recorded.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            RefreshDisclosure(sshToggle); RefreshDisclosure(tlsToggle);
        }

        void ClearErrors() { foreach (var clear in new[] { hostError, portError, userError, passwordError, databaseError, certError, sshHostError, sshUserError, sshSecretError }) clear(null); }

        // Any edit makes an earlier check out of date.
        void Changed()
        {
            if (filling) return;
            RebindCredentials();
            last = null; headline.Visibility = advice.Visibility = Visibility.Collapsed; fixes.Children.Clear(); ClearErrors();
            var draft = Draft();
            name.PlaceholderText = AutoName();
            artInitial.Text = draft.Name.Length > 0 ? draft.Name[..1].ToUpperInvariant() : "?";
            // The fields read back as a connection string (never with the password) until one is pasted.
            url.PlaceholderText = UrlForm(draft with { Port = PortOf(port, 5432) });
            RefreshSsh(); RenderSteps(ConnectionCheck.Plan(draft));
            if (isNew && chosenEngine == "postgres") dialogTitle.Text = "New PostgreSQL connection";
        }

        bool Validate(bool requireSshCredential = false)
        {
            RebindCredentials();
            ClearErrors(); bool ok = true;
            void Need(bool valid, Action<string?> error, string message, Control focus) { if (valid) return; error(message); if (ok) focus.Focus(FocusState.Programmatic); ok = false; }
            Need(host.Text.Trim().Length > 0, hostError, "Enter the host", host);
            Need(PortOf(port, 0) > 0, portError, "A whole number from 1 to 65535", port);
            Need(user.Text.Trim().Length > 0, userError, "Enter the user to sign in as", user);
            Need(database.Text.Trim().Length > 0, databaseError, "Enter the database name", database);
            if (certFile.Length == 0 != (keyFile.Length == 0)) { tlsPanel.Visibility = Visibility.Visible; RefreshDisclosure(tlsToggle); }
            Need(certFile.Length == 0 == (keyFile.Length == 0), certError, "A client cert and its key go together: apply both or neither", keyFile.Length == 0 ? keyButton : certButton);
            if (overSsh.IsChecked == true)
            {
                Need(sshHost.Text.Trim().Length > 0, sshHostError, "Enter the SSH host", sshHost);
                Need(PortOf(sshPort, 0) > 0, sshHostError, "Port is a whole number from 1 to 65535", sshPort);
                Need(sshUser.Text.Trim().Length > 0, sshUserError, "Enter the SSH user", sshUser);
                if (requireSshCredential)
                    Need(sshKeyFile.Length > 0 || sshPassword.Password.Length > 0 || (!sshSecretChanged && p.SshSecret.Length > 0),
                        sshSecretError, "Enter the SSH password, or choose a private key", sshPassword);
            }
            return ok;
        }

        void SetBusy(bool busy)
        {
            formHost.Opacity = busy ? .6 : 1; formHost.IsHitTestVisible = !busy;
            saveButton.IsEnabled = testButton.IsEnabled = connectButton.IsEnabled = !busy;
            foreach (var (_, button, _) in engineButtons) button.IsEnabled = !busy && prior == null;
        }

        void ShowResult(CheckResult result)
        {
            last = result; RenderSteps(result.Steps);
            headline.Text = result.Headline; headline.Visibility = Visibility.Visible;
            if (!HighContrast) headline.Foreground = new SolidColorBrush(ToneColor(result.Ok ? Tone.Good : Tone.Warn, headline.ActualTheme == ElementTheme.Dark));
            advice.Text = result.Advice; advice.Visibility = result.Advice.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            fixes.Children.Clear();
            if (result.Ok) return;
            var failed = result.Steps.FirstOrDefault(s => s.State == CheckState.Failed);
            // The fix sits beside the failure and acts on the same control the form uses.
            switch (result.Fix)
            {
                case "ca":
                    tlsPanel.Visibility = Visibility.Visible; RefreshDisclosure(tlsToggle);
                    fixes.Children.Add(Button("CA cert…", async (_, _) => await ChooseCa()));
                    if (TlsModes[tls.SelectedIndex] is "VerifyFull" or "VerifyCA") fixes.Children.Add(Button("Set Require", (_, _) => tls.SelectedIndex = Array.IndexOf(TlsModes, "Require")));
                    break;
                case "tls": tlsPanel.Visibility = Visibility.Visible; RefreshDisclosure(tlsToggle); tls.Focus(FocusState.Programmatic); break;
                case "cert": tlsPanel.Visibility = Visibility.Visible; RefreshDisclosure(tlsToggle); certError(failed?.Detail); (certFile.Length == 0 ? certButton : keyButton).Focus(FocusState.Programmatic); break;
                case "password": passwordError(failed?.Detail); password.Focus(FocusState.Programmatic); break;
                case "database": databaseError(failed?.Detail); database.Focus(FocusState.Programmatic); break;
                case "host": hostError(failed?.Detail); host.Focus(FocusState.Programmatic); break;
                case "port": portError(failed?.Detail); port.Focus(FocusState.Programmatic); break;
                case "ssh":
                    sshPanel.Visibility = Visibility.Visible; RefreshDisclosure(sshToggle);
                    if (result.Raw.Contains(nameof(SshHostKeyChangedException))) fixes.Children.Add(Button("Reset recorded host key", (_, _) => { hostKey = ""; Changed(); }));
                    else sshHost.Focus(FocusState.Programmatic);
                    break;
                case "hostkey":
                    // The handshake stopped before anything was sent. Only a confirmed key is recorded, and then the
                    // same check runs again with that key required.
                    var fingerprint = Muted(result.Advice[(result.Advice.LastIndexOf('\n') + 1)..], 13);
                    fingerprint.FontFamily = Trail.Mono; fingerprint.IsTextSelectionEnabled = true;
                    advice.Text = result.Advice[..result.Advice.LastIndexOf('\n')];
                    fixes.Children.Add(fingerprint);
                    fixes.Children.Add(Button("Trust and connect", async (_, _) =>
                    {
                        hostKey = result.HostKey; hostKeyHost = sshHost.Text.Trim(); hostKeyPort = PortOf(sshPort, 22); RefreshSsh();
                        if (await RunCheck() && connectAfterTrust) { outcome = EditorOutcome.Connect; dialog.Hide(); }
                    }, true));
                    fixes.Children.Add(Button("Cancel", (_, _) => Changed()));
                    return;
            }
            fixes.Children.Add(Button("Copy diagnostic summary", (_, _) => CopyDiagnostic(result.DiagnosticSummary, "Diagnostic summary copied")));
            fixes.Children.Add(Button("Copy technical details", (_, _) =>
            {
                var details = string.Join("\n", result.Steps.Select(s => $"{s.State}: {s.Title}" + (s.Detail.Length > 0 ? " · " + s.Detail : "")));
                CopyDiagnostic($"{result.Headline}\n{details}\n\n{result.Raw}", "Technical details copied");
            }));
        }

        void CopyDiagnostic(string text, string message)
        {
            try
            {
                var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
                data.SetText(text);
                SafeClipboard.Set(data);
                status.Text = message;
            }
            catch (System.Runtime.InteropServices.COMException) { status.Text = "Could not copy the diagnostic to the clipboard."; }
        }

        async Task<bool> RunCheck()
        {
            if (checking != null || !Validate(requireSshCredential: true)) return false;
            Profile candidate;
            try { candidate = Value(); } catch (Exception e) { headline.Text = e.Message; headline.Visibility = Visibility.Visible; return false; }
            checking = new(); SetBusy(true); headline.Visibility = advice.Visibility = Visibility.Collapsed; fixes.Children.Clear();
            try
            {
                var result = await ConnectionCheck.Run(candidate, password.Password, RenderSteps, checking.Token);
                // Trust on first use: a key seen now is kept with the connection when it is saved.
                if (result.HostKey.Length > 0 && candidate.SshHostKey.Length == 0 && result.Fix != "hostkey") { hostKey = result.HostKey; hostKeyHost = candidate.SshHost; hostKeyPort = candidate.SshPort; RefreshSsh(); }
                ShowResult(result);
                return result.Ok;
            }
            catch (OperationCanceledException) { RenderSteps(ConnectionCheck.Plan(candidate)); return false; }
            catch (Exception e) { RenderSteps(ConnectionCheck.Plan(candidate)); headline.Text = e.Message; headline.Visibility = Visibility.Visible; return false; }
            finally { checking.Dispose(); checking = null; SetBusy(false); }
        }

        async Task ChooseCa() { if (await PickFile(".pem", ".crt", ".cer") is { } path) { caFile = path; RefreshCerts(); Changed(); } }

        // ---- Engine connection strings, both ways ------------------------------------------------------
        string Escape(string value) => Uri.EscapeDataString(value);
        string DefaultPort(string e) => e switch { "mongodb" => "27017", "redis" => "6379", "mysql" => "3306", "arango" => "8529", "cql" => "9042", _ => "" };
        string DefaultScheme(string e) => e switch { "mongodb" => "mongodb", "redis" => "redis", "mysql" => "mysql", "arango" => "http", "cql" => "cassandra", _ => "" };
        string EngineUri(bool withPassword)
        {
            if (chosenEngine == "sqlite") return sqlitePath.Text.Trim();
            var scheme = engineScheme.Length > 0 ? engineScheme : DefaultScheme(chosenEngine);
            var credentials = engineUser.Text.Trim().Length > 0
                ? Escape(engineUser.Text.Trim()) + (withPassword && enginePassword.Password.Length > 0 ? ":" + Escape(enginePassword.Password) : "") + "@"
                : withPassword && enginePassword.Password.Length > 0 ? ":" + Escape(enginePassword.Password) + "@" : "";
            var hostText = engineHost.Text.Trim().Length > 0 ? engineHost.Text.Trim() : "localhost";
            var portText = enginePort.Text.Trim();
            var path = engineDatabase.Text.Trim();
            return $"{scheme}://{credentials}{hostText}{(portText.Length > 0 ? ":" + portText : "")}/{Uri.EscapeDataString(path).Replace("%2F", "/")}{engineQuery}";
        }
        void FillEngineUrl()
        {
            if (engineFilling || chosenEngine is "postgres" or "sqlite") return;
            engineFilling = true;
            try { engineUrl.Text = EngineUri(withPassword: false); } finally { engineFilling = false; }
        }
        void ReadEngineUrl()
        {
            if (engineFilling || chosenEngine is "postgres" or "sqlite") return;
            var text = engineUrl.Text.Trim();
            if (text.Length == 0) return;
            engineUrlError(null);
            if (!Uri.TryCreate(text, UriKind.Absolute, out var uri) || uri.Host.Length == 0) { engineUrlError("That doesn't read as a connection string for this engine."); return; }
            engineFilling = true;
            try
            {
                engineScheme = uri.Scheme;
                engineQuery = uri.Query;
                engineHost.Text = uri.Host;
                enginePort.Text = uri.IsDefaultPort || uri.Port < 0 ? "" : uri.Port.ToString();
                var info = uri.UserInfo.Split(':', 2);
                engineUser.Text = Uri.UnescapeDataString(info[0]);
                if (info.Length > 1) enginePassword.Password = Uri.UnescapeDataString(info[1]);
                engineDatabase.Text = Uri.UnescapeDataString(uri.AbsolutePath.Trim('/'));
                if (engineName.Text.Trim().Length == 0) engineName.PlaceholderText = EngineDefaultName();
                // The pasted text can hold the password, so what stays on screen is the address without it.
                engineUrl.Text = EngineUri(withPassword: false);
            }
            finally { engineFilling = false; }
        }
        string EngineDefaultName() => chosenEngine == "sqlite"
            ? System.IO.Path.GetFileName(sqlitePath.Text.Trim()) is { Length: > 0 } file ? file : "SQLite file"
            : (engineDatabase.Text.Trim().Length > 0 ? engineDatabase.Text.Trim() + " on " : "") + (engineHost.Text.Trim().Length > 0 ? engineHost.Text.Trim() : "localhost");

        void ShowEngineSteps(CheckState state, string detail = "")
        {
            string target = chosenEngine == "sqlite" ? "Open " + EngineDefaultName() : "Open " + (engineDatabase.Text.Trim().Length > 0 ? engineDatabase.Text.Trim() : EngineName(chosenEngine));
            var steps = chosenEngine == "sqlite"
                ? new List<CheckStep> { new("file", "Find the file", state == CheckState.Failed ? CheckState.Failed : state, detail), new("open", target, state == CheckState.Failed ? CheckState.Skipped : state) }
                : [new("reach", "Reached host", state, state == CheckState.Failed ? detail : ""), new("signin", "Signed in", state == CheckState.Failed ? CheckState.Skipped : state), new("open", target, state == CheckState.Failed ? CheckState.Skipped : state)];
            RenderSteps(steps);
        }

        async Task<bool> TestEngine()
        {
            if (checking != null) return false;
            var full = EngineUri(withPassword: true);
            if (chosenEngine == "sqlite" && full.Length == 0) { sqliteError("Choose a SQLite database file"); return false; }
            checking = new(TimeSpan.FromSeconds(20)); SetBusy(true); headline.Visibility = advice.Visibility = Visibility.Collapsed;
            ShowEngineSteps(CheckState.Running);
            try
            {
                string summary;
                switch (chosenEngine)
                {
                    case "sqlite":
                        if (!File.Exists(full)) throw new FileNotFoundException("The file does not exist or cannot be read from this account.");
                        summary = "The file is there. It opens read-only."; break;
                    case "mongodb":
                        using (var mongo = new MongoWorkspace(full, "")) { var names = await mongo.RefreshCollections(checking.Token); summary = $"{names.Count:N0} readable collections and views."; }
                        break;
                    case "redis":
                        using (var redis = await RedisWorkspace.Connect(full, checking.Token)) summary = "Connected to " + redis.Target.Identity + ".";
                        break;
                    case "mysql":
                        await new MySqlWorkspace(full).Discover(checking.Token); summary = "Signed in and read the schema."; break;
                    case "arango":
                        var collections = await new ArangoWorkspace(full).Collections(checking.Token); summary = $"{collections.Count:N0} collections."; break;
                    default:
                        await new CqlWorkspace(full).Discover(checking.Token); summary = "Signed in and read the keyspace."; break;
                }
                ShowEngineSteps(CheckState.Ok);
                headline.Text = "Connection works · " + summary; headline.Visibility = Visibility.Visible;
                if (!HighContrast) headline.Foreground = new SolidColorBrush(ToneColor(Tone.Good, headline.ActualTheme == ElementTheme.Dark));
                return true;
            }
            catch (Exception error)
            {
                var message = error is OperationCanceledException ? "The check stopped or timed out." : error.Message;
                ShowEngineSteps(CheckState.Failed, message);
                headline.Text = "Could not connect"; headline.Visibility = Visibility.Visible;
                if (!HighContrast) headline.Foreground = new SolidColorBrush(ToneColor(Tone.Warn, headline.ActualTheme == ElementTheme.Dark));
                return false;
            }
            finally { checking?.Dispose(); checking = null; SetBusy(false); }
        }

        /// <summary>Saves the engine connection (address without its password; the secret per policy) and returns it with the full address.</summary>
        (EngineConnection Saved, string Full)? SaveEngine()
        {
            engineNameError(null); engineUrlError(null); sqliteError(null);
            var full = EngineUri(withPassword: true);
            if (full.Length == 0) { if (chosenEngine == "sqlite") sqliteError("Choose a SQLite database file"); else engineUrlError("Enter a connection string or the host"); return null; }
            (string Address, string Password) parts;
            try
            {
                parts = chosenEngine switch
                {
                    "sqlite" => (full, ""), "mongodb" => MongoWorkspace.SplitPassword(full), "redis" => RedisWorkspace.SplitPassword(full),
                    "mysql" => MySqlWorkspace.SplitPassword(full), "arango" => ArangoWorkspace.SplitPassword(full), _ => CqlWorkspace.SplitPassword(full)
                };
            }
            catch (ArgumentException error) { engineUrlError(error.Message); return null; }
            string policy = chosenEngine == "sqlite" ? "system" : EngineConnections.Policies[engineStore];
            var existing = engineConnections.FirstOrDefault(c => c.Engine == chosenEngine && c.Address == parts.Address);
            var saved = (existing ?? new EngineConnection { Engine = chosenEngine, Address = parts.Address }) with
            {
                Name = engineName.Text.Trim().Length > 0 ? engineName.Text.Trim() : EngineDefaultName(),
                PasswordPolicy = policy, Favorite = engineFavorite.IsChecked == true, Production = engineProduction.IsChecked == true
            };
            if (chosenEngine != "sqlite")
            {
                try { EngineConnections.SetSecret(saved.Id, policy == "system" ? parts.Password : null); }
                catch (Exception ex) { engineNameError("Could not keep the password: " + ex.Message); return null; }
                if (policy == "session" && parts.Password.Length > 0) engineSessionPasswords[saved.Id] = parts.Password; else engineSessionPasswords.Remove(saved.Id);
            }
            if (!WriteEngineConnections(EngineConnections.Upsert(engineConnections, saved))) return null;
            return (saved, full);
        }

        // ---- Switching engines -------------------------------------------------------------------------
        void ShowEngine(string next)
        {
            chosenEngine = next;
            bool postgres = next == "postgres";
            foreach (var (e, button, bar) in engineButtons)
            {
                bool on = e == next;
                bar.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
                AutomationProperties.SetName(button, EngineName(e) + (on ? ", selected" : ""));
                PaintEngineButton(button, on);
            }
            formHost.Content = postgres ? postgresForm : engineForm;
            saveButton.Visibility = postgres || prior != null ? Visibility.Visible : Visibility.Collapsed;
            fixes.Children.Clear(); headline.Visibility = advice.Visibility = Visibility.Collapsed;
            if (postgres) { dialogTitle.Text = isNew ? "New PostgreSQL connection" : "Edit " + p.Name; Changed(); return; }
            dialogTitle.Text = $"New {EngineName(next)} connection";
            bool sqlite = next == "sqlite";
            engineUrlRow.Visibility = sqlite ? Visibility.Collapsed : Visibility.Visible;
            sqliteRow.Visibility = sqlite ? Visibility.Visible : Visibility.Collapsed;
            foreach (var row in new FrameworkElement[] { engineHostRow, enginePortRow, engineUserRow, enginePasswordRow, engineDatabaseRow }) row.Visibility = sqlite ? Visibility.Collapsed : Visibility.Visible;
            engineStoreRow.Visibility = sqlite ? Visibility.Collapsed : Visibility.Visible;
            ((TextBlock)engineDatabaseRow.Children[0]).Text = next switch { "redis" => "Database number", "cql" => "Keyspace", _ => "Database" };
            engineFilling = true;
            try
            {
                engineScheme = ""; engineQuery = "";
                engineHost.Text = "localhost"; enginePort.Text = DefaultPort(next); engineUser.Text = ""; enginePassword.Password = "";
                engineDatabase.Text = next == "redis" ? "0" : ""; engineName.Text = ""; sqlitePath.Text = "";
                engineUrl.PlaceholderText = next switch
                {
                    "mongodb" => "mongodb://user@localhost:27017/warehouse", "redis" => "redis://localhost:6379/0", "mysql" => "mysql://user@localhost:3306/warehouse",
                    "arango" => "http://user@localhost:8529/warehouse", _ => "cassandra://user@localhost:9042/warehouse"
                };
            }
            finally { engineFilling = false; }
            FillEngineUrl();
            engineName.PlaceholderText = EngineDefaultName();
            openNote.Text = $"{EngineName(next)} opens read-only in DB Cowboy.";
            ShowEngineSteps(CheckState.Pending);
        }

        void PaintEngineButton(Button button, bool on)
        {
            if (HighContrast) return;
            // The dialog takes the window's theme only once it opens, so the theme is read from the dialog's request.
            bool dark = root.ActualTheme == ElementTheme.Dark;
            var tokens = Trail.Of(dark);
            BrandUi.SetBrush(button.Resources, "ButtonBackground", on ? tokens.Surface : Microsoft.UI.Colors.Transparent);
            BrandUi.SetBrush(button.Resources, "ButtonBackgroundPointerOver", on ? tokens.Surface : tokens.Track);
            BrandUi.SetBrush(button.Resources, "ButtonBackgroundPressed", tokens.Track);
            foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" }) BrandUi.SetBrush(button.Resources, key, tokens.Ink);
            button.Background = new SolidColorBrush(on ? tokens.Surface : Microsoft.UI.Colors.Transparent);
            button.Foreground = new SolidColorBrush(tokens.Ink);
        }

        // ---- Wiring ------------------------------------------------------------------------------------
        changedLater = Changed;
        copyUrl.Click += (_, _) => CopyUrl();
        saveButton = Button(isNew ? "Save" : "Save changes", (_, _) =>
        {
            if (chosenEngine != "postgres") { if (SaveEngine() is not null) { outcome = EditorOutcome.Save; dialog.Hide(); } return; }
            if (!Validate()) return; outcome = EditorOutcome.Save; dialog.Hide();
        });
        saveButton.Height = 40; saveButton.CornerRadius = new CornerRadius(10); saveButton.FontSize = 14; saveButton.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
        testButton = SecondaryButton("Test", async (_, _) => { connectAfterTrust = false; if (chosenEngine == "postgres") await RunCheck(); else await TestEngine(); });
        connectButton = PrimaryButton("Connect", async (_, _) =>
        {
            connectAfterTrust = true;
            if (chosenEngine != "postgres") { outcome = EditorOutcome.Connect; dialog.Hide(); return; }
            if (await RunCheck()) { outcome = EditorOutcome.Connect; dialog.Hide(); }
        });
        connectButton.Padding = new Thickness(20, 0, 20, 0);
        ToolTipService.SetToolTip(saveButton, "Save without connecting"); ToolTipService.SetToolTip(testButton, "Check the connection without saving"); ToolTipService.SetToolTip(connectButton, "Check, save and open this connection");

        for (int i = 0; i < artTiles.Length; i++)
        {
            int index = i; artTiles[i].IsChecked = i == art;
            artTiles[i].Click += (_, _) => { art = index; for (int t2 = 0; t2 < artTiles.Length; t2++) artTiles[t2].IsChecked = t2 == index; Changed(); };
        }
        foreach (var box in new[] { name, host, user, database, sshHost, sshUser }) box.TextChanged += (_, _) => Changed();
        foreach (var box in new[] { port, sshPort }) box.ValueChanged += (_, _) => Changed();
        tag.SelectionChanged += (_, _) => Changed();
        production.Click += (_, _) => Changed();
        password.PasswordChanged += (_, _) => { if (!filling) { passwordChanged = true; Changed(); } };
        sshPassword.PasswordChanged += (_, _) => { if (!filling) { sshSecretChanged = true; Changed(); } };
        tls.SelectionChanged += (_, _) => { if (!filling) tlsChosen = true; Changed(); RefreshDisclosure(tlsToggle); };
        // Until a TLS mode is chosen by hand, a new connection follows its host: off for this computer, verified elsewhere.
        host.TextChanged += (_, _) => { if (isNew && !tlsChosen && !filling) { filling = true; try { tls.SelectedIndex = Array.IndexOf(TlsModes, ConnectionProfiles.DefaultTls(host.Text)); } finally { filling = false; } Changed(); } };
        overSsh.Click += (_, _) => { Changed(); if (overSsh.IsChecked == true) sshHost.Focus(FocusState.Programmatic); };
        keyButton.Click += async (_, _) => { if (await PickFile(".key", ".pem") is { } path) { keyFile = path; RefreshCerts(); Changed(); } };
        certButton.Click += async (_, _) => { if (await PickFile(".crt", ".pem", ".cer") is { } path) { certFile = path; RefreshCerts(); Changed(); } };
        caButton.Click += async (_, _) => await ChooseCa();
        clearCerts.Click += (_, _) => { keyFile = certFile = caFile = ""; RefreshCerts(); Changed(); };
        sshKeyButton.Click += async (_, _) => { if (await PickFile(".pem", ".key") is { } path) { sshKeyFile = path; Changed(); } };
        sshKeyClear.Click += (_, _) => { sshKeyFile = ""; Changed(); };
        forgetHostKey.Click += (_, _) => { hostKey = ""; Changed(); };
        // A paste is read at once. Typed text is read when the box is left or Enter is pressed, so a half-typed
        // URL is never taken for a whole one.
        int urlLength = 0;
        void ReadUrl()
        {
            if (filling || url.Text.Trim().Length == 0) return;
            var parsed = ConnectionUrl.Parse(url.Text);
            urlNote.Visibility = Visibility.Visible;
            if (parsed == null) { urlNote.Text = "That doesn't read as a PostgreSQL URL or connection string."; return; }
            filling = true;
            try
            {
                if (parsed.Host != null) host.Text = parsed.Host;
                port.Value = parsed.Port ?? 5432;
                if (parsed.Database != null) database.Text = parsed.Database;
                if (parsed.Username != null) user.Text = parsed.Username;
                if (parsed.Ssl != null) { tls.SelectedIndex = Array.IndexOf(TlsModes, parsed.Ssl); tlsChosen = true; }
                else if (!tlsChosen) tls.SelectedIndex = Array.IndexOf(TlsModes, ConnectionProfiles.DefaultTls(host.Text));
                if (parsed.RootCertificate != null) caFile = parsed.RootCertificate;
                if (parsed.ClientCertificate != null) certFile = parsed.ClientCertificate;
                if (parsed.ClientKey != null) keyFile = parsed.ClientKey;
                // The pasted text can hold the password, so it does not stay on screen.
                url.Text = "";
            }
            finally { filling = false; }
            RebindCredentials();
            if (parsed.Password != null) { password.Password = parsed.Password; passwordChanged = true; }
            urlNote.Text = "Filled in " + string.Join(", ", parsed.Parts()) + (parsed.Ssl == null ? ". TLS mode was not in the text" + (tlsChosen ? "." : ", so it follows the host.") : ".");
            RefreshCerts(); Changed();
        }
        url.TextChanged += (_, _) => { bool wasPasted = url.Text.Length - urlLength > 1; urlLength = url.Text.Length; if (wasPasted) ReadUrl(); };
        url.LostFocus += (_, _) => ReadUrl();
        url.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; ReadUrl(); } };
        int engineUrlLength = 0;
        engineUrl.TextChanged += (_, _) => { bool wasPasted = engineUrl.Text.Length - engineUrlLength > 1; engineUrlLength = engineUrl.Text.Length; if (wasPasted && !engineFilling) ReadEngineUrl(); };
        engineUrl.LostFocus += (_, _) => ReadEngineUrl();
        engineUrl.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) { e.Handled = true; ReadEngineUrl(); } };
        foreach (var box in new[] { engineHost, enginePort, engineUser, engineDatabase }) box.TextChanged += (_, _) => { FillEngineUrl(); engineName.PlaceholderText = EngineDefaultName(); };
        sqlitePath.TextChanged += (_, _) => engineName.PlaceholderText = EngineDefaultName();
        chooseFile.Click += async (_, _) => { if (await PickFile(".db", ".sqlite", ".sqlite3") is { } path) sqlitePath.Text = path; };

        // ---- Layout ------------------------------------------------------------------------------------
        var engineList = new StackPanel { Spacing = 2 };
        var caption = Eyebrow("Engine"); caption.Margin = new Thickness(10, 4, 10, 10);
        engineList.Children.Add(caption);
        foreach (var (key, code, label) in HomeEngines)
        {
            var bar = Themed(new Border { Width = 3, CornerRadius = new CornerRadius(2), HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(-10, 4, 0, 4), Visibility = Visibility.Collapsed },
                (b, dark) => b.Background = HighContrast ? SystemAccent() : new SolidColorBrush(Trail.Of(dark).Accent));
            var row = new Grid { ColumnSpacing = 11 };
            row.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); row.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            row.Children.Add(EngineGlyph(key, code, 26, 7, 10.5));
            var text = new TextBlock { Text = label, FontSize = 13.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
            Grid.SetColumn(text, 1); row.Children.Add(text);
            var face = new Grid(); face.Children.Add(row); face.Children.Add(bar);
            var button = new Button { Content = face, HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Padding = new Thickness(10, 9, 10, 9), CornerRadius = new CornerRadius(9), BorderThickness = new Thickness(0), IsEnabled = prior == null };
            BrandUi.SetBrush(button.Resources, "ButtonBackgroundDisabled", Microsoft.UI.Colors.Transparent);
            string engineKey = key;
            button.Click += (_, _) => ShowEngine(engineKey);
            engineButtons.Add((key, button, bar));
            engineList.Children.Add(button);
        }
        var rowdy = Mascot("03-connect", 132);
        rowdy.HorizontalAlignment = HorizontalAlignment.Center; rowdy.VerticalAlignment = VerticalAlignment.Bottom;
        var left = new Grid { Width = 236, Padding = new Thickness(12, 20, 12, 20) };
        left.RowDefinitions.Add(new() { Height = GridLength.Auto }); left.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        left.Children.Add(engineList); Grid.SetRow(rowdy, 1); left.Children.Add(rowdy);
        var leftPane = Themed(new Border { Child = left, BorderThickness = new Thickness(0, 0, 1, 0) }, (b, dark) =>
        {
            if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderBrush = SystemText(); return; }
            b.Background = new SolidColorBrush(dark ? Trail.Dark.Sunk : Windows.UI.Color.FromArgb(255, 0xF3, 0xF0, 0xE8)); b.BorderBrush = BrandUi.LineBrush(dark);
        });

        var titles = new StackPanel { Spacing = 6 }; titles.Children.Add(dialogTitle); titles.Children.Add(subline);
        if (note.Length > 0) titles.Children.Add(Muted(note, 12));
        var head = new Grid { Padding = new Thickness(28, 24, 22, 4) };
        head.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); head.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        head.Children.Add(titles); Grid.SetColumn(close, 1); head.Children.Add(close);
        double height = Math.Clamp(root.ActualHeight - 360, 220, 560);
        var formScroll = new ScrollViewer { Content = formHost, Padding = new Thickness(28, 18, 28, 18), MaxHeight = height, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
        checkPanel.Margin = new Thickness(28, 0, 28, 0);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, HorizontalAlignment = HorizontalAlignment.Right, Padding = new Thickness(28, 18, 28, 22) };
        buttons.Children.Add(cancelButton); buttons.Children.Add(saveButton); buttons.Children.Add(testButton); buttons.Children.Add(connectButton);
        var right = new Grid();
        foreach (var h in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto }) right.RowDefinitions.Add(new() { Height = h });
        right.Children.Add(head);
        Grid.SetRow(formScroll, 1); right.Children.Add(formScroll);
        Grid.SetRow(checkPanel, 2); right.Children.Add(checkPanel);
        Grid.SetRow(buttons, 3); right.Children.Add(buttons);
        var layout = new Grid { Width = Math.Clamp(root.ActualWidth - 120, 620, 980) };
        layout.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); layout.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        layout.Children.Add(leftPane); Grid.SetColumn(right, 1); layout.Children.Add(right);
        if (layout.Width < 860) { leftPane.Visibility = prior == null ? Visibility.Visible : Visibility.Collapsed; rowdy.Visibility = Visibility.Collapsed; }

        RefreshCerts();
        dialog = StyleDialog(new ContentDialog { XamlRoot = root.XamlRoot, Content = layout, RequestedTheme = root.RequestedTheme });
        dialog.Resources["ContentDialogMaxWidth"] = 1000d; dialog.Resources["ContentDialogMaxHeight"] = 1000d;
        dialog.Resources["ContentDialogPadding"] = new Thickness(0);
        dialog.Resources["ContentDialogCommandSpaceMargin"] = new Thickness(0);
        dialog.CornerRadius = new CornerRadius(18);
        dialog.Padding = new Thickness(0);
        ShowEngine(chosenEngine);
        if (pasted is { Length: > 0 })
        {
            // Read at once, so the password in the pasted text never stays on screen.
            if (chosenEngine == "postgres") { url.Text = pasted; ReadUrl(); }
            else if (chosenEngine == "sqlite") sqlitePath.Text = pasted.StartsWith("sqlite://", StringComparison.OrdinalIgnoreCase) ? pasted[9..] : pasted;
            else { engineUrl.Text = pasted; ReadEngineUrl(); }
        }
        dialog.Opened += (_, _) => (chosenEngine == "postgres" ? isNew ? (Control)url : name : chosenEngine == "sqlite" ? chooseFile : engineUrl).Focus(FocusState.Programmatic);
        dialogOpen = true;
        try { await dialog.ShowAsync(); } finally { dialogOpen = false; checking?.Cancel(); }
        if (outcome == EditorOutcome.Cancel) return false;

        if (chosenEngine != "postgres")
        {
            if (outcome == EditorOutcome.Save) { status.Text = "Saved connection · " + (engineName.Text.Trim().Length > 0 ? engineName.Text.Trim() : EngineDefaultName()); return true; }
            if (SaveEngine() is not { } result) return false;
            Navigate(EngineRoute(chosenEngine));
            if (engineConnectors.TryGetValue(chosenEngine, out var connectEngine)) await connectEngine(result.Full);
            RefreshShell();
            return true;
        }

        Profile updated;
        try { updated = Value(); }
        catch (Exception e) { feedback.Title = "Could not save connection"; feedback.Message = e.Message; feedback.Severity = InfoBarSeverity.Error; feedback.IsOpen = true; return false; }
        if (!SaveProfile(updated)) return false;
        if (passwordChanged && password.Password.Length == 0) passwords.Remove(updated.Id);
        else if (password.Password.Length > 0) passwords[updated.Id] = password.Password;
        requestPassword.Remove(updated.Id); connectionErrors.Remove(updated.Id);
        bool changedActive = db?.Profile.Id == updated.Id && !SavedSettingsAreActive(updated);
        if (!changedActive && db?.Profile.Id == updated.Id) { db.Profile.Name = updated.Name; db.Profile.Identity = updated.Identity; db.Profile.Production = updated.Production; db.Profile.Tag = updated.Tag; }
        RefreshConnectionChrome();
        string savedText = Store.IsUnreadable(Store.ConnectionsFile) ? "Kept for this session only (connections.json is left unchanged)" : "Saved";
        status.Text = changedActive ? savedText + " · reconnect to apply; the current session is unchanged" : savedText + " · ready to reuse";
        if (outcome == EditorOutcome.Connect) await ConnectProfile(updated, knownPassword: password.Password);
        else if (isNew) Navigate("Connections");
        return true;
    }
}
