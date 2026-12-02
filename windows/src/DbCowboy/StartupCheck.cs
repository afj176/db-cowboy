using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

internal sealed class StartupCheck
{
    internal const string DraftTitle = "Trail Map startup fixture";
    internal const string DraftSql = "SELECT 42 AS startup_probe;";

    readonly string directory = Path.Combine(Path.GetTempPath(), "dbcowboy-window-fixture-" + Guid.NewGuid().ToString("N"));
    readonly string? report;

    StartupCheck(string? report) => this.report = report;

    internal static StartupCheck? Prepare(string[] args)
    {
        if (args.Length < 2 || args[1] != "--startup-check") return null;
        if (args.Length > 3 || args.Contains("--integration-ui"))
            throw new ArgumentException("Use --startup-check with an optional report path.");
        var check = new StartupCheck(args.Length == 3 ? Path.GetFullPath(args[2]) : null);
        try
        {
            Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", check.directory);
            const string credential = "DB Cowboy startup fixture credential";
            if (Store.Unprotect(Store.Protect(credential)) != credential)
                throw new InvalidOperationException("Windows credential protection did not round-trip.");
            var draft = new QueryDocument(Guid.NewGuid(), DraftTitle, DraftSql);
            new WorkspaceState { Scratch = new([draft], draft.Id), Preferences = new(ReducedMotion: true) }.Save();
        }
        catch (Exception error) { check.Finish(error); }
        return check;
    }

    internal void Finish(Exception? failure = null)
    {
        try
        {
            if (Directory.Exists(directory)) Directory.Delete(directory, recursive: true);
        }
        catch (Exception error) { failure ??= error; }
        var message = failure is null
            ? "Windows startup check passed: Light and Dark appearances, restored SQL draft, scoped PostgreSQL history, and six engine workspaces in the shared shell." +
              (PostgresFixtureVerified ? " PostgreSQL workbench, read-only controls, and staged insert verified against the local fixture." : "") +
              (MongoFixtureVerified ? " MongoDB aggregation provenance verified against the local fixture." : "") +
              (RedisFixtureVerified ? " Redis paging and database switching verified against the local fixture." : "") +
              (SqliteFixtureVerified ? " SQLite paging, read-only behavior, and file integrity verified." : "") +
              (ArangoFixtureVerified ? " ArangoDB edge navigation and the AQL view verified against the local fixture." : "") +
              (MySqlFixtureVerified ? " MySQL paging, read-only behavior, and statement digest controls verified." : "") +
              (MariaDbFixtureVerified ? " MariaDB paging, read-only behavior, and version comparison verified." : "") +
              (CqlFixtureEngine is { } engine ? $" {engine} paging, read cancellation, and secondary indexes verified against the local fixture." : "")
            : $"Windows startup check failed: {failure}";
        if (report is not null)
        {
            try
            {
                using var writer = new StreamWriter(new FileStream(report, FileMode.CreateNew));
                writer.WriteLine(message);
            }
            catch (Exception error)
            {
                Console.Error.WriteLine(error);
                Environment.Exit(1);
            }
        }
        if (failure is null) Console.WriteLine(message);
        else Console.Error.WriteLine(message);
        Environment.Exit(failure is null ? 0 : 1);
    }

    internal bool ArangoFixtureVerified { get; set; }
    internal bool PostgresFixtureVerified { get; set; }
    internal bool MongoFixtureVerified { get; set; }
    internal bool RedisFixtureVerified { get; set; }
    internal bool SqliteFixtureVerified { get; set; }
    internal bool MySqlFixtureVerified { get; set; }
    internal bool MariaDbFixtureVerified { get; set; }
    internal string? CqlFixtureEngine { get; set; }
}

public sealed partial class MainWindow
{
    internal void CheckStartup(StartupCheck check)
    {
        root.Loaded += VerifyStartup;

        async void VerifyStartup(object sender, RoutedEventArgs args)
        {
            root.Loaded -= VerifyStartup;
            try
            {
                await RequirePage("Home");
                if (db is not null || profiles.Count != 0 || queries.Count != 1 ||
                    ActiveQuery.Editor.Text != StartupCheck.DraftSql || !Equals(ActiveQuery.Item.Header, StartupCheck.DraftTitle))
                    throw new InvalidOperationException("The isolated startup draft was not restored.");
                foreach (var route in new[] { "Query", "Activity", MongoRoute, RedisRoute, SqliteRoute, MySqlRoute, ArangoRoute, CqlRoute, "Home" })
                {
                    Navigate(route);
                    await RequirePage(route);
                    if (route == "Query") await VerifySurveyAppearances();
                    if (route == "Activity") await VerifyHistoryScope();
                    if (route == MongoRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_MONGO_URI") is { } mongoFixture)
                    {
                        await VerifyMongoAggregation(mongoFixture);
                        check.MongoFixtureVerified = true;
                    }
                    if (route == RedisRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_REDIS_URI") is { } redisFixture)
                    {
                        await VerifyRedisPatterns(redisFixture);
                        check.RedisFixtureVerified = true;
                    }
                    if (route == SqliteRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_SQLITE_FILE") is { } sqliteFixture)
                    {
                        await VerifySqliteWorkspace(sqliteFixture, Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE"));
                        check.SqliteFixtureVerified = true;
                    }
                    if (route == ArangoRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_ARANGO_URI") is { } fixture)
                    {
                        await VerifyArangoEdgeNavigation(fixture);
                        check.ArangoFixtureVerified = true;
                    }
                    if (route == MySqlRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_MYSQL_URI") is { } mysqlFixture)
                    {
                        bool mariaDB = await VerifyMySqlWorkspace(mysqlFixture);
                        check.MySqlFixtureVerified = !mariaDB;
                        check.MariaDbFixtureVerified = mariaDB;
                    }
                    if (route == MySqlRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_MARIADB_URI") is { } mariaFixture)
                    {
                        if (!await VerifyMySqlWorkspace(mariaFixture))
                            throw new InvalidOperationException("The MariaDB startup variable must use a mariadb:// URI.");
                        check.MariaDbFixtureVerified = true;
                    }
                    if (route == CqlRoute && Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_CQL_URI") is { } cqlFixture)
                    {
                        check.CqlFixtureEngine = await VerifyCqlPaging(cqlFixture);
                    }
                }
                ShowPage("Vector lab");
                await RequirePage("Vector lab");
                await VerifyPcaAtlasControls();
                Navigate("Home");
                await RequirePage("Home");
                await VerifyOpenWorkspaceWithStagedChanges();
                await VerifyConnectionCredentialScope();
                if (Environment.GetEnvironmentVariable("DBCOWBOY_STARTUP_POSTGRES_URI") is { } postgresFixture)
                {
                    await VerifyPostgresWorkbench(postgresFixture);
                    check.PostgresFixtureVerified = true;
                }
                VerifySqlEditor();
                VerifySqlFileImport();
                VerifySavedChartOutputs();
                VerifyNamedVectorInvestigations();
                VerifyClosedDraftRecovery();
                check.Finish();
            }
            catch (Exception error) { check.Finish(error); }
        }

        async Task RequirePage(string route)
        {
            for (var attempt = 0; attempt < 100; attempt++)
            {
                if (currentRoute == route && root.XamlRoot is not null && pages[route].Visibility == Visibility.Visible &&
                    pages[route].ActualWidth > 0 && pages[route].ActualHeight > 0) return;
                await Task.Delay(50);
            }
            throw new InvalidOperationException($"The {route} page did not lay out in the workspace window.");
        }
    }

    async Task VerifySurveyAppearances()
    {
        if (appearanceSwitch is not ThemeSwitch picker || picker.XamlRoot is null)
            throw new InvalidOperationException("The appearance button was not mounted on the connection rail.");
        // Light and Dark keep their mode; the retired palettes and anything unknown follow the system.
        if (SurveyPalette.ParsePreference("Light") != SurveyAppearance.Light ||
            SurveyPalette.ParsePreference("SurveyPaper") != SurveyAppearance.Light ||
            SurveyPalette.ParsePreference("Dark") != SurveyAppearance.Dark ||
            SurveyPalette.ParsePreference("PineNight") != SurveyAppearance.Dark ||
            SurveyPalette.ParsePreference("Blueprint") != SurveyAppearance.System ||
            SurveyPalette.ParsePreference("CanyonClay") != SurveyAppearance.System ||
            SurveyPalette.ParsePreference("MidnightTransit") != SurveyAppearance.System ||
            SurveyPalette.ParsePreference("Default") != SurveyAppearance.System ||
            SurveyPalette.ParsePreference("3") != SurveyAppearance.System)
            throw new InvalidOperationException("Older appearance preferences no longer map to the expected mode.");

        var original = appearance;
        try
        {
            foreach (var choice in Enum.GetValues<SurveyAppearance>().Where(choice => choice != SurveyAppearance.System))
            {
                picker.Choose(choice);
                var tokens = Trail.Of(choice == SurveyAppearance.Dark);
                var theme = SurveyPalette.RequestedTheme(choice);
                bool Applied() => root.RequestedTheme == theme &&
                    (HighContrast ||
                    (railPane?.Background is SolidColorBrush railBrush && railBrush.Color == tokens.Rail &&
                     run.Background is SolidColorBrush runBrush && runBrush.Color == tokens.Accent &&
                     shellMain.Background is SolidColorBrush pageBrush && pageBrush.Color == tokens.Paper));
                for (int attempt = 0; attempt < 25 && !Applied(); attempt++) await Task.Delay(20);

                var saved = Store.Load<WorkspaceState>(WorkspaceState.File, []);
                if (!Applied() || saved?.Preferences.Theme != choice.ToString() || ActiveQuery.Editor.Text != StartupCheck.DraftSql)
                    throw new InvalidOperationException($"The {choice} palette, saved preference, or existing SQL draft did not survive the switch.");
            }
        }
        finally { picker.Choose(original); }
    }

    async Task VerifyConnectionCredentialScope()
    {
        var profile = new Profile
        {
            Name = "Credential scope fixture", Host = "original.example.invalid", Username = "cowboy", Database = "yard",
            Secret = Store.Protect("original-postgres-fixture"), Ssh = true, SshHost = "bastion.example.invalid",
            SshUser = "cowboy", SshSecret = Store.Protect("original-ssh-fixture"), SshHostKey = "SHA256:fixture",
            Favorite = true, LastConnected = DateTimeOffset.UtcNow
        };
        var duplicate = ConnectionProfiles.Duplicate(profile);
        if (duplicate.Id == profile.Id || duplicate.Secret != "" || duplicate.SshSecret != "" || !duplicate.AskPassword ||
            duplicate.SshHostKey != profile.SshHostKey || duplicate.Favorite || duplicate.LastConnected is not null)
            throw new InvalidOperationException("Duplicating a profile did not separate its credentials and history from its transport settings.");
        Navigate("Connections");
        if (!SaveProfile(profile)) throw new InvalidOperationException("The isolated connection fixture could not be saved.");

        T? Find<T>(Predicate<T> matches) where T : FrameworkElement =>
            VisualTreeHelper.GetOpenPopupsForXamlRoot(root.XamlRoot)
                .Select(popup => FindVisualControl<T>(popup.Child, matches))
                .FirstOrDefault(control => control is not null);
        T? Named<T>(string name) where T : FrameworkElement => Find<T>(control => AutomationProperties.GetName(control) == name);
        Button? SaveButton() => Find<Button>(control => Equals(control.Content, "Save changes"));

        var edit = EditConnection(profile);
        await AwaitStartupFixture(() => Named<PasswordBox>("Password") is not null && SaveButton() is not null, "connection editor credential controls");
        var postgres = Named<PasswordBox>("Password")!;
        var ssh = Named<PasswordBox>("SSH credential")!;
        if (postgres.Password != "original-postgres-fixture" || !ssh.PlaceholderText.StartsWith("Saved", StringComparison.Ordinal))
            throw new InvalidOperationException("The connection editor lost the original fixture credentials before any edit.");
        Named<TextBox>("Host")!.Text = "changed.example.invalid";
        await AwaitStartupFixture(() => postgres.Password.Length == 0 && postgres.PlaceholderText.StartsWith("Re-enter", StringComparison.Ordinal),
            "PostgreSQL endpoint edit clears the old password");
        if (!ssh.PlaceholderText.StartsWith("Saved", StringComparison.Ordinal))
            throw new InvalidOperationException("Changing only the PostgreSQL host cleared the credential for the same SSH route.");

        Named<TextBox>("PostgreSQL URL")!.Text = "postgresql://cowboy:entered-fixture@imported.example.invalid:5442/yard?sslmode=require";
        await AwaitStartupFixture(() => postgres.Password == "entered-fixture" && Named<TextBox>("Host")?.Text == "imported.example.invalid",
            "pasted URL retains only its explicitly entered password");
        ssh.Password = "replacement-ssh-fixture";
        Named<TextBox>("SSH host")!.Text = "other-bastion.example.invalid";
        await AwaitStartupFixture(() => postgres.Password.Length == 0 && ssh.Password.Length == 0 &&
            ssh.PlaceholderText == "Enter the credential for this SSH route", "changing SSH routes discards both credentials");
        InvokeStartupButton(SaveButton()!, "Connections");
        await AwaitStartupFixture(() => edit.IsCompleted, "credential-free offline save");
        if (!await edit) throw new InvalidOperationException("The connection editor did not save the edited route offline.");
        var saved = Store.Profiles().Single(item => item.Id == profile.Id);
        if (saved.Host != "imported.example.invalid" || saved.SshHost != "other-bastion.example.invalid" ||
            saved.Secret.Length != 0 || saved.SshSecret.Length != 0 || saved.SshHostKey.Length != 0 || passwords.ContainsKey(profile.Id))
            throw new InvalidOperationException("The edited route persisted credentials or a host key from the original connection.");
    }

    async Task VerifyPostgresWorkbench(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var uri) || uri.Scheme != "postgresql" ||
            uri.Host != "127.0.0.1" || uri.Port <= 0 || uri.UserInfo != "cowboy" ||
            uri.AbsolutePath != "/postgres" || uri.Query != "?sslmode=disable" || uri.Fragment.Length != 0)
            throw new InvalidOperationException("Use the dedicated loopback PostgreSQL fixture URI.");
        var profile = new Profile
        {
            Name = "PostgreSQL startup fixture", Host = uri.Host, Port = uri.Port,
            Database = "postgres", Username = "cowboy", Ssl = "Disable", ReadOnly = true
        };
        await ConnectProfile(profile, knownPassword: "");
        if (db?.Profile.Id != profile.Id || sqlReadOnly.IsChecked != true || enableRowEdits.IsChecked != false)
            throw new InvalidOperationException($"PostgreSQL did not connect with SQL and row edits locked. {status.Text}");
        var relation = relations.Single(item => item.Schema == "public" && item.Name == "shipments");
        Navigate("Query");
        AddQuery(new QueryDocument(Guid.NewGuid(), "PostgreSQL workbench fixture",
            "SELECT marker FROM public.dbcowboy_ci_fixture;\rSELECT current_setting('transaction_read_only') AS read_only;"));
        var tab = ActiveQuery;
        await Execute(all: true);
        var grids = tab.Outputs.TabItems.OfType<TabViewItem>().Select(item => item.Content).OfType<ResultGrid>().ToArray();
        if (grids.Length != 2 || grids[0].Table is not { Rows.Count: 1 } marker ||
            marker.Rows[0][0].ToString() != "71d11840-fd52-460a-871b-e4134b17c232" ||
            grids[1].Table is not { Rows.Count: 1 } flag || !flag.Columns.Contains("read_only") || !Equals(flag.Rows[0][0], "on"))
            throw new InvalidOperationException("Run all did not retain both fixture result sets from a read-only transaction.");
        tab.Outputs.SelectedIndex = 1;
        // The result tab switches through the selection-changed handler, which a busy machine can run a moment later.
        for (int attempt = 0; attempt < 100 && !ReferenceEquals(tab.Results, grids[1]); attempt++) await Task.Delay(20);
        if (!ReferenceEquals(tab.Results, grids[1]))
            throw new InvalidOperationException("Selecting the second result did not display that grid.");

        const string sql = "SELECT destination FROM public.shipments WHERE id = 101;";
        tab.Editor.Text = sql;
        tab.Editor.Input.Document.Selection.SetRange(0, sql.Length);
        ExplainClick(this, new());
        await AwaitStartupFixture(() => operation is null &&
            tab.Outputs.SelectedItem is TabViewItem { Content: QueryPlanView } &&
            history.FirstOrDefault() is { Explained: true }, "PostgreSQL plan and history");

        sqlReadOnly.IsChecked = false;
        var reviewTask = Execute(all: false);
        try
        {
            await AwaitStartupFixture(() => activeConfirmation is { Title: TextBlock { Text: "Execute with writes enabled?" } } &&
                !reviewTask.IsCompleted, "PostgreSQL SQL review");
            var preview = FindVisualControl<TextBox>(activeConfirmation?.Content as DependencyObject,
                field => Equals(field.Header, "SQL to execute"));
            if (preview is null || !preview.IsReadOnly || preview.Text.Trim() != sql)
                throw new InvalidOperationException("The PostgreSQL review did not display the exact statement.");
            if (enableRowEdits.IsChecked != false)
                throw new InvalidOperationException("Turning off read-only SQL also unlocked row edits.");
        }
        finally
        {
            activeConfirmation?.Hide();
            sqlReadOnly.IsChecked = true;
        }
        await AwaitStartupFixture(() => reviewTask.IsCompleted && status.Text == "Execution dismissed.", "PostgreSQL SQL review dismissal");
        await reviewTask;

        await OpenRelation(relation, showRows: true);
        if (currentRoute != "Table" || tableGrid.Table is not { Rows.Count: 3 } rows ||
            rows.Rows[0][0].ToString() != "101" || !Equals(rows.Rows[0]["destination"], "Durango"))
            throw new InvalidOperationException("The shipments table did not open in primary-key order.");
        selectTableView?.Invoke(2);
        await AwaitStartupFixture(() => tableSection == "Indexes" && indexesGrid.Table is { } indexes &&
            indexes.Rows.Cast<DataRow>().Any(row => Equals(row[0], "shipment_destination_idx")), "PostgreSQL index metadata");
        await VerifyPostgresStagedInsert();
        DisconnectClick(this, new());
        await AwaitStartupFixture(() => db is null, "PostgreSQL disconnect");
    }

    async Task VerifyPostgresStagedInsert()
    {
        var server = db ?? throw new InvalidOperationException("The loopback PostgreSQL fixture is not connected.");
        var relation = relations.Single(item => item.Schema == "public" && item.Name == "row_editor_fixture");
        await OpenRelation(relation, showRows: true);
        var insert = RequireControl<Button>("Table", control => AutomationProperties.GetName(control) == "Insert row");
        var review = applyChangesButton ?? throw new InvalidOperationException("The staged change review control is missing.");
        if (insert.IsEnabled || sqlReadOnly.IsChecked != true || enableRowEdits.IsChecked != false || pendingChanges.Count != 0)
            throw new InvalidOperationException("The PostgreSQL row editor was available before enabling row edits.");

        T? InDialog<T>(Predicate<T> matches) where T : FrameworkElement =>
            VisualTreeHelper.GetOpenPopupsForXamlRoot(root.XamlRoot)
                .Select(popup => FindVisualControl<T>(popup.Child, matches)).FirstOrDefault(control => control is not null);
        T? Named<T>(string name) where T : FrameworkElement => InDialog<T>(control => AutomationProperties.GetName(control) == name);
        Button? DialogButton(string text) => InDialog<Button>(button => Equals(button.Content, text) && button.IsEnabled);

        var label = "startup-" + Guid.NewGuid().ToString("N");
        var temporaryTable = "startup_batch_" + Guid.NewGuid().ToString("N");
        var temporaryTarget = "public." + Db.Q(temporaryTable);
        var createTable = $"CREATE TABLE {temporaryTarget} (label text PRIMARY KEY)";
        async Task FixtureWrite(string sql)
        {
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(8));
            await server.Query(sql, deadline.Token, false);
        }
        async Task<DataTable> ReadInsertedRow()
        {
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(8));
            return (await server.Query("SELECT label, payload, display_label FROM public.row_editor_fixture WHERE label = @label",
                deadline.Token, true, ("label", label))).Table;
        }

        async Task StageInsert(int expectedCount)
        {
            await AwaitStartupFixture(() => insert.IsEnabled && sqlReadOnly.IsChecked == true, "PostgreSQL independent row editing controls");
            InvokeStartupButton(insert, "Table");
            await AwaitStartupFixture(() => Named<ComboBox>("label · how to fill") is not null && DialogButton("Stage insert") is not null,
                "PostgreSQL staging form");
            var assignment = Named<ComboBox>("label · how to fill")!;
            assignment.SelectedItem = assignment.Items.OfType<ComboBoxItem>().Single(item => Equals(item.Content, "Set value"));
            await AwaitStartupFixture(() => Named<TextBox>("label · value") is { IsEnabled: true }, "PostgreSQL staged label value");
            Named<TextBox>("label · value")!.Text = label;
            InvokeStartupButton(DialogButton("Stage insert")!, "Table");
            await AwaitStartupFixture(() => !dialogOpen && pendingChanges.Count == expectedCount && review.IsEnabled, "PostgreSQL staged insert");
        }

        bool submitted = false;
        bool temporaryTableCreated = false;
        try
        {
            enableRowEdits.IsChecked = true;
            await StageInsert(1);
            if ((await ReadInsertedRow()).Rows.Count != 0)
                throw new InvalidOperationException("Staging the PostgreSQL row wrote it before review.");

            enableRowEdits.IsChecked = false;
            await AwaitStartupFixture(() => review.IsEnabled && Equals(review.Content, "Review changes"), "PostgreSQL locked review button");
            InvokeStartupButton(review, "Table");
            await AwaitStartupFixture(() => Named<ListView>("Staged changes")?.Items.Count == 1 && DialogButton("Close") is not null,
                "PostgreSQL read-only review");
            if (DialogButton("Apply 1 change") is not null || (await ReadInsertedRow()).Rows.Count != 0)
                throw new InvalidOperationException("The locked review allowed a PostgreSQL write.");
            InvokeStartupButton(DialogButton("Close")!, "Table");
            await AwaitStartupFixture(() => !dialogOpen && pendingChanges.Count == 1, "PostgreSQL review preserves the staged row");

            enableRowEdits.IsChecked = true;
            await FixtureWrite(createTable);
            temporaryTableCreated = true;
            await Work(ct => ReloadSchema(ct));
            var second = relations.Single(item => item.Schema == "public" && item.Name == temporaryTable);
            PaletteCommands()[$"Browse / public.{temporaryTable}"]();
            await AwaitStartupFixture(() => operation is null && current == second, "PostgreSQL browse with a staged insert");
            if (pendingChanges.Single().Relation != relation)
                throw new InvalidOperationException("Browsing a second PostgreSQL table changed the pending insert target.");
            await StageInsert(2);
            if (pendingChanges[1].Relation != second)
                throw new InvalidOperationException("The second PostgreSQL insert was staged against the wrong table.");
            var refresh = RequireControl<Button>("Table", control => AutomationProperties.GetName(control) == "Refresh table view");
            if (refresh.IsEnabled || PaletteCommands().ContainsKey("Refresh table view"))
                throw new InvalidOperationException("The PostgreSQL data page allowed a row refresh during a staged batch.");
            var keptRows = tableGrid.Table;
            var index = temporaryTable + "_idx";
            await FixtureWrite($"CREATE INDEX {Db.Q(index)} ON {temporaryTarget} (label)");
            selectTableView?.Invoke(2);
            await AwaitStartupFixture(() => tableSection == "Indexes" && refresh.IsEnabled && PaletteCommands().ContainsKey("Refresh table view"),
                "PostgreSQL metadata refresh with a staged batch");
            InvokeStartupButton(refresh, "Table");
            await AwaitStartupFixture(() => operation is null && indexesGrid.Table is { } indexRows &&
                indexRows.Rows.Cast<DataRow>().Any(row => Equals(row[0], index)), "PostgreSQL fresh index metadata");
            if (pendingChanges.Count != 2 || pendingChanges[1].Relation != second || !ReferenceEquals(tableGrid.Table, keptRows))
                throw new InvalidOperationException("Refreshing PostgreSQL metadata modified the staged batch or reloaded its row page.");
            await OpenRelation(relation, showRows: true);
            if (current != relation || pendingChanges.Count != 2 || !Equals(review.Content, "Review & apply"))
                throw new InvalidOperationException("The staged batch did not follow the open PostgreSQL workspace.");

            await FixtureWrite($"DROP TABLE {temporaryTarget}; {createTable}");
            await Work(ct => ReloadSchema(ct));
            var replacement = relations.Single(item => item.Schema == "public" && item.Name == temporaryTable);
            if (second.ObjectId == replacement.ObjectId || current != relation || pendingChanges.Count != 2 || !Equals(review.Content, "Review changes"))
                throw new InvalidOperationException("Refreshing the catalog did not lock the batch after a background table was replaced.");
            InvokeStartupButton(review, "Table");
            await AwaitStartupFixture(() => Named<ListView>("Staged changes")?.Items.Count == 2 && DialogButton("Remove selected change") is not null,
                "PostgreSQL stale table review");
            if (DialogButton("Apply 2 changes") is not null)
                throw new InvalidOperationException("The PostgreSQL review allowed writing to a replacement table.");
            Named<ListView>("Staged changes")!.SelectedIndex = 1;
            InvokeStartupButton(DialogButton("Remove selected change")!, "Table");
            await AwaitStartupFixture(() => pendingChanges.Count == 1 && DialogButton("Apply 1 change") is not null,
                "PostgreSQL commit confirmation after removing the stale target");
            submitted = true;
            InvokeStartupButton(DialogButton("Apply 1 change")!, "Table");
            await AwaitStartupFixture(() => !dialogOpen && operation is null && pendingChanges.Count == 0 &&
                tableGrid.Table is { } rows && rows.Rows.Cast<DataRow>().Any(row => Equals(row["label"], label)), "PostgreSQL committed row and reloaded page");
            var committed = (await ReadInsertedRow()).Rows;
            if (sqlReadOnly.IsChecked != true || committed.Count != 1 || committed[0].IsNull("display_label") ||
                !Equals(committed[0]["display_label"], label.ToUpperInvariant()) || !committed[0].IsNull("payload"))
                throw new InvalidOperationException("The staged insert lost a database-generated value, SQL NULL, or the independent SQL read-only setting.");
        }
        finally
        {
            enableRowEdits.IsChecked = false;
            if (temporaryTableCreated) await FixtureWrite($"DROP TABLE IF EXISTS {temporaryTarget}");
            if (submitted)
            {
                using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(8));
                await server.Query("DELETE FROM public.row_editor_fixture WHERE label = @label", deadline.Token, false, ("label", label));
            }
        }
    }

    void VerifySqlEditor()
    {
        Navigate("Query");
        var tab = ActiveQuery;
        var previous = tab.Editor.Text;
        try
        {
            tab.Editor.Text = "SELECT 1;\nSELECT '雪🙂', missing_editor_column;";
            var document = tab.Editor.Text;
            var span = SqlLanguage.StatementSpans(document).Last();
            MarkSqlError(tab, document, span, 14);
            var missing = document.IndexOf("missing_editor_column", StringComparison.Ordinal);
            if (tab.Editor.SelectedSpan != new SqlSpan(missing, missing + 1) || tab.Editor.SelectedText != "m")
                throw new InvalidOperationException("The SQL editor highlight missed the server position in a later statement.");

            tab.Editor.Text = "-- prior\nselect 'a'\n'b'  from (select 1) x  ;\n-- next";
            document = tab.Editor.Text;
            tab.Editor.Input.Document.Selection.SetRange(
                document.IndexOf("select", StringComparison.Ordinal),
                document.IndexOf(';'));
            tab.Editor.Format();
            if (tab.Editor.Text != "-- prior\rSELECT 'a'\r'b'\rFROM (SELECT 1) x  ;\r-- next")
                throw new InvalidOperationException("Formatting the SQL selection changed its surrounding text or removed the literal's line break.");
        }
        finally
        {
            tab.Editor.Text = previous;
            Navigate("Home");
        }
    }

    void VerifySqlFileImport()
    {
        var previous = ActiveQuery.Item;
        var count = queries.Count;
        QueryTab? imported = null;
        try
        {
            var utf16 = new System.Text.UnicodeEncoding(bigEndian: true, byteOrderMark: true);
            OpenSqlDraft("Import fixture", [.. utf16.GetPreamble(), .. utf16.GetBytes("SELECT '雪🙂';\n-- Review first")]);
            imported = ActiveQuery;
            if (queries.Count != count + 1 || currentRoute != "Query" || imported.Name != "Import fixture" ||
                imported.Editor.Text != "SELECT '雪🙂';\r-- Review first")
                throw new InvalidOperationException("The SQL file did not open as a Unicode draft.");
            try
            {
                OpenSqlDraft("Invalid fixture", [0x41, 0x00, 0x42]);
                throw new InvalidOperationException("The SQL editor opened a file containing NUL.");
            }
            catch (InvalidDataException) when (queries.Count == count + 1 && ReferenceEquals(ActiveQuery, imported)) {}
        }
        finally
        {
            if (imported != null)
            {
                queryTabs.TabItems.Remove(imported.Item);
                queries.Remove(imported);
            }
            queryTabs.SelectedItem = previous;
            Navigate("Home");
        }
    }

    async Task VerifyOpenWorkspaceWithStagedChanges()
    {
        var profile = new Profile { Name = "Active workspace fixture" };
        await using var session = new Db(profile, "");
        var originalView = lastWorkspacePage;
        var originalTable = lastTable;
        var originalRelation = current;
        var originalSection = tableSection;
        int originalPage = page;
        var originalRows = tableGrid.Table;
        var originalEditMode = enableRowEdits.IsChecked;
        var tab = ActiveQuery.Id;
        var change = new PendingChange(ChangeKind.Insert, new Relation("public", "fixture", "r", 1), new() { ["id"] = "7" }, []);
        db = session;
        passwords[profile.Id] = "";
        activeSessionKey = ConnectionProfiles.SessionKey(profile, "");
        pendingChanges.Add(change);
        try
        {
            lastWorkspacePage = "Query";
            Navigate("Connections");
            await ConnectProfile(profile);
            if (currentRoute != "Query" || !ReferenceEquals(db, session) || ActiveQuery.Id != tab ||
                !pendingChanges.SequenceEqual([change]) || operation is not null)
                throw new InvalidOperationException("Opening the active workspace did not preserve its session, SQL tab, and staged changes.");

            current = change.Relation;
            page = 2;
            restoreTableSection?.Invoke("Columns");
            if (!PaletteCommands().ContainsKey("Resume last table"))
                throw new InvalidOperationException("Commands did not offer to resume the open table with staged changes.");
            await ResumeLastTable();
            if (currentRoute != "Table" || current != change.Relation || tableSection != "Columns" || page != 2 ||
                !pendingChanges.SequenceEqual([change]) || operation is not null)
                throw new InvalidOperationException("Resuming the table did not preserve its view, loaded page, and staged changes.");

            selectTableView?.Invoke(0);
            var fixtureRows = new DataTable();
            fixtureRows.Columns.Add("id");
            fixtureRows.Rows.Add("1");
            fixtureRows.Rows.Add("2");
            tableGrid.Show(fixtureRows);
            var list = tableGrid.Children.OfType<ScrollViewer>()
                .Select(viewer => viewer.Content).OfType<ListView>().Single();
            foreach (bool enabled in new[] { false, true })
            {
                enableRowEdits.IsChecked = !enabled;
                list.SelectedItems.Add(list.Items[0]);
                list.SelectedItems.Add(list.Items[1]);
                if (tableGrid.SelectedRows.Count != 2)
                    throw new InvalidOperationException("The table fixture could not select two rows.");
                enableRowEdits.IsChecked = enabled;
                if (tableGrid.SelectedRows.Count != 0 || !pendingChanges.SequenceEqual([change]))
                    throw new InvalidOperationException("Changing row edit mode kept a prior selection or discarded a staged change.");
            }
        }
        finally
        {
            pendingChanges.Clear();
            activeSessionKey = null;
            passwords.Remove(profile.Id);
            db = null;
            current = originalRelation;
            enableRowEdits.IsChecked = originalEditMode;
            if (originalRows is null) tableGrid.Clear(); else tableGrid.Show(originalRows);
            restoreTableSection?.Invoke(originalSection);
            lastTable = originalTable;
            page = originalPage;
            lastWorkspacePage = originalView;
            Navigate("Home");
        }
    }

    async Task VerifyPcaAtlasControls()
    {
        ShowVectorSurface("explore");
        vectorMode.SelectedIndex = 1;
        if (atlasRegion.IsEnabled || atlasZoomIn is not { IsEnabled: false } || atlasZoomReset is not { IsEnabled: false })
            throw new InvalidOperationException("An empty PCA atlas offered enabled sample controls.");
        List<VectorItem> sample = [
            new("North", """{"pipeline":"clean"}""", [1, 0, 0]),
            new("East", """{"pipeline":"raw"}""", [0, 1, 0]),
            new("Up", """{"pipeline":"clean"}""", [0, 0, 1])
        ];
        await PresentVectors(sample, CancellationToken.None, "Startup fixture");
        try
        {
            await AwaitStartupFixture(() => pointPositions.Count == 3 && mapViewport.ViewportWidth > 0 &&
                mapViewport.ViewportHeight > 0 && atlasTools?.Visibility == Visibility.Visible, "laid out PCA atlas");
            var zoomIn = atlasZoomIn ?? throw new InvalidOperationException("The PCA zoom in button is missing.");
            var reset = atlasZoomReset ?? throw new InvalidOperationException("The PCA reset button is missing.");
            InvokeStartupButton(zoomIn, "Vector lab");
            await AwaitStartupFixture(() => mapViewport.ZoomFactor > 1 && reset.IsEnabled, "PCA zoom in");
            InvokeStartupButton(reset, "Vector lab");
            await AwaitStartupFixture(() => mapViewport.ZoomFactor == 1 && !reset.IsEnabled, "PCA reset zoom");

            atlasRegion.IsChecked = true;
            if (!atlasRegion.IsEnabled || !SelectingVectorRegion)
                throw new InvalidOperationException("The PCA region toggle did not activate selection.");
            var target = pointPositions[1];
            SelectAtlasRegion(new(target.X + 1, target.Y + 1), new(target.X - 1, target.Y - 1));
            if (focusedVector != 1 || !selectedPoints.SetEquals([1]) || vectorBack is not { IsEnabled: true })
                throw new InvalidOperationException("A region selection did not enter the PCA focus history.");
            InvokeStartupButton(vectorBack, "Vector lab");
            await AwaitStartupFixture(() => focusedVector == 0 && selectedPoints.SetEquals([0]), "PCA previous focus");

            colorBy.SelectedItem = "pipeline";
            if (vectorRankingButton.Visibility != Visibility.Collapsed)
                throw new InvalidOperationException("A regular PCA sample displayed PostgreSQL ranks.");
            await PresentVectors([sample[1] with { Distance = 0 }, sample[2] with { Distance = 0.125 }, sample[0] with { Distance = 1 }],
                CancellationToken.None, "Ranked fixture");
            if (!Equals(colorBy.SelectedItem, "pipeline")) throw new InvalidOperationException("The atlas lost a valid grouping after loading ranked rows.");
            var ranked = vectorRankingRows.Children.OfType<Button>().ToArray();
            if (vectorRankingButton.Visibility != Visibility.Visible || ranked.Length != 3 ||
                !ranked.Select(AutomationProperties.GetName).SequenceEqual(new[]
                {
                    "1. East. PostgreSQL distance 0", $"2. Up. PostgreSQL distance {0.125:G}", "3. North. PostgreSQL distance 1"
                }))
                throw new InvalidOperationException("The ranking did not expose all PostgreSQL rows with their original order and distances.");
            await AwaitStartupFixture(() => vectorRankingButton.ActualWidth > 0, "laid out vector ranking button");
            vectorRankingFlyout!.ShowAt(vectorRankingButton);
            await AwaitStartupFixture(() => ranked[1].ActualWidth > 0, "laid out vector ranking");
            InvokeStartupButton(ranked[1], "Vector lab");
            await AwaitStartupFixture(() => focusedVector == 1 && selectedPoints.SetEquals([1]), "focus from PostgreSQL ranking");
            await PresentVectors(sample, CancellationToken.None, "Regular fixture");
            if (vectorRankingButton.Visibility != Visibility.Collapsed || vectorRankingRows.Children.Count != 0)
                throw new InvalidOperationException("Returning to the regular sample retained the previous PostgreSQL ranking.");

            vectorMode.SelectedIndex = 0;
            if (atlasRegion.IsChecked == true || atlasTools?.Visibility != Visibility.Collapsed)
                throw new InvalidOperationException("PCA region tools stayed active after changing the view.");
        }
        finally
        {
            ResetVectorExploration();
            ShowVectorSurface("sources");
        }
    }

    async Task VerifyHistoryScope()
    {
        var scope = RequireControl<ComboBox>("Activity", control => AutomationProperties.GetName(control) == "Query history scope");
        var original = new Profile { Name = "Previous name" };
        var renamed = original with { Name = "Same name" };
        var other = new Profile { Name = "Same name" };
        var now = DateTime.Now;
        var recorded = new QueryLog(now, original.Name, "SELECT 1", 1, 8, original.Id);
        var plan = new QueryLog(now, renamed.Name, "SELECT 2", 0, 4, renamed.Id, Explained: true);
        var unrelated = new QueryLog(now, other.Name, "SELECT 3", 1, 4, other.Id);
        var legacy = System.Text.Json.JsonSerializer.Deserialize<QueryLog>("""
            {"At":"2026-01-01T00:00:00","Connection":"Same name","Sql":"SELECT 4","Rows":1,"Milliseconds":5}
            """) ?? throw new InvalidOperationException("The legacy query history record did not load.");
        history = [recorded, plan, unrelated, legacy];
        FilterHistory();
        if (scope.IsEnabled || !historyList.Items.OfType<QueryLog>().SequenceEqual(history))
            throw new InvalidOperationException("Disconnected history did not show every connection.");

        await using var session = new Db(renamed, "");
        db = session;
        try
        {
            refreshActivityChrome?.Invoke();
            if (!scope.IsEnabled || scope.SelectedIndex != 0 ||
                !historyList.Items.OfType<QueryLog>().SequenceEqual([recorded, plan]))
                throw new InvalidOperationException("Current history did not follow the renamed profile identity.");
            scope.SelectedIndex = 1;
            if (!historyList.Items.OfType<QueryLog>().SequenceEqual(history))
                throw new InvalidOperationException("All connections did not expose older history records.");
            scope.SelectedIndex = 0;
            historySearch.Text = "SELECT 1";
            await AwaitStartupFixture(() => historyList.Items.OfType<QueryLog>().SequenceEqual([recorded]),
                "filtered history for the selected connection");
            if (!RemoveHistoryEntries(history.Where(entry => entry.MatchesScope(HistoryScope))) ||
                !history.SequenceEqual([unrelated, legacy]) || historyList.Items.Count != 0 ||
                Store.Read<List<QueryLog>>(Store.HistoryFile)?.SequenceEqual([unrelated, legacy]) != true)
                throw new InvalidOperationException("Clearing scoped history did not preserve the other connection and legacy entry.");
        }
        finally
        {
            db = null;
            historySearch.Text = "";
            refreshActivityChrome?.Invoke();
        }
    }

    async Task VerifyMongoAggregation(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var address) || !address.IsLoopback || address.Scheme != "mongodb" ||
            address.AbsolutePath != "/cowboy_mongo_fixture" || !address.UserInfo.StartsWith("cowboy_reader:", StringComparison.Ordinal))
            throw new InvalidOperationException("The MongoDB startup fixture must use its dedicated loopback reader.");

        var endpoint = RequireControl<PasswordBox>(MongoRoute, control => Equals(control.Header, "Connection URI"));
        var collections = RequireControl<ListView>(MongoRoute, control => AutomationProperties.GetName(control) == "MongoDB collections and views");
        var documents = RequireControl<ListView>(MongoRoute, control => AutomationProperties.GetName(control) == "MongoDB preview documents");
        var inspector = RequireControl<TreeView>(MongoRoute, control => AutomationProperties.GetName(control) == "MongoDB BSON inspector");
        var heading = RequireControl<TextBlock>(MongoRoute, control => control.Name == "MongoResultHeading");
        var notice = RequireControl<TextBlock>(MongoRoute, control => control.Name == "MongoPreviewNotice");
        var mode = RequireControl<ComboBox>(MongoRoute, control => Equals(control.Header, "Operation"));
        var order = RequireControl<ComboBox>(MongoRoute, control => Equals(control.Header, "Document order"));
        var preview = RequireControl<ComboBox>(MongoRoute, control => Equals(control.Header, "Preview"));
        var query = RequireControl<TextBox>(MongoRoute, control => Equals(control.Header, "Extended JSON filter"));
        var stage = RequireControl<TextBox>(MongoRoute, control => Equals(control.Header, "Stage number"));
        var connect = RequireControl<Button>(MongoRoute, control => control.Name == "MongoConnect");
        var run = RequireControl<Button>(MongoRoute, control => control.Name == "MongoExecute");

        const string initialFilter = """{"state":"received"}""";
        query.Text = initialFilter;
        endpoint.Password = fixture;
        await AwaitStartupFixture(() => connect.IsEnabled, "MongoDB connect controls");
        InvokeStartupButton(connect, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && collections.Items.OfType<MongoWorkspace.Source>().Any(), "MongoDB catalog");
        if (query.Text != initialFilter) throw new InvalidOperationException("The initial MongoDB connection cleared the prewritten filter.");
        collections.SelectedItem = collections.Items.OfType<MongoWorkspace.Source>().Single(source => source.Name == "shipments");
        await AwaitStartupFixture(() => mongoOperation is null && documents.Items.Count > 0, "MongoDB initial document preview");
        await VerifyDocumentEditsToggle(MongoRoute, "shipments", () => mongoOperation is null);
        mode.SelectedIndex = 1;
        order.SelectedIndex = 1;
        preview.SelectedIndex = 2;
        query.Text = """[{"$match":{"state":"received"}}]""";
        InvokeStartupButton(run, MongoRoute);
        const string result = "Aggregation · Stage 1 output";
        await AwaitStartupFixture(() => mongoOperation is null && documents.Items.Count == 1 && heading.Text == result, "MongoDB stage output");
        var document = inspector.RootNodes.Single();
        if (!document.Children.Any(node => node.Content is string text && text.StartsWith("cost · Decimal128", StringComparison.Ordinal)) ||
            !document.Children.Any(node => node.Content is string text && text.StartsWith("received · DateTime", StringComparison.Ordinal)) ||
            !document.Children.Single(node => Equals(node.Content, "details · Document")).Children
                .Single(node => Equals(node.Content, "notes · Array")).Children
                .Any(node => Equals(node.Content, "[1] · Null · null")))
            throw new InvalidOperationException("The BSON inspector lost a fixture type or nested null.");

        stage.Text = "2";
        await AwaitStartupFixture(() => heading.Text == result + " · Previous read", "MongoDB edited stage heading");
        InvokeStartupButton(run, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && documents.Items.Count == 1 && heading.Text == result + " · Previous read" &&
            notice.Text == "Choose a stage number in the current pipeline.", "MongoDB failed stage retains output");

        preview.SelectedIndex = 0;
        InvokeStartupButton(run, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && documents.Items.Count == 1 && heading.Text == "Aggregation · Full pipeline", "MongoDB full pipeline replaces previous output");
        query.Text = """[{"$out":"must_not_be_written"}]""";
        InvokeStartupButton(run, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && documents.Items.Count == 1 &&
            heading.Text == "Aggregation · Full pipeline · Previous read" &&
            notice.Text.Contains("Write stages are disabled.", StringComparison.Ordinal), "MongoDB rejected write stage retained BSON output");

        var current = mongoSession;
        const string draft = """[{"$out":"must_not_be_written"}]""";
        endpoint.Password = "https://127.0.0.1/";
        await AwaitStartupFixture(() => connect.IsEnabled, "MongoDB invalid switch controls");
        InvokeStartupButton(connect, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && notice.Text.StartsWith("Enter a mongodb://", StringComparison.Ordinal),
            "MongoDB rejected connection switch");
        if (mongoSession != current || documents.Items.Count != 1 || mode.SelectedIndex != 1 || query.Text != draft || stage.Text != "2")
            throw new InvalidOperationException("A failed MongoDB switch discarded the current workspace or its drafts.");

        endpoint.Password = fixture;
        await AwaitStartupFixture(() => connect.IsEnabled, "MongoDB valid switch controls");
        InvokeStartupButton(connect, MongoRoute);
        await AwaitStartupFixture(() => mongoOperation is null && mongoSession is not null && mongoSession != current,
            "MongoDB successful connection switch");
        if (collections.SelectedItem is not null || documents.Items.Count != 0 || inspector.RootNodes.Count != 0 ||
            mode.SelectedIndex != 0 || order.SelectedIndex != 0 || query.Text != "{}" || preview.SelectedIndex != 0 || stage.Text != "1")
            throw new InvalidOperationException("A successful MongoDB switch retained the previous workspace state.");
        mode.SelectedIndex = 1;
        if (query.Text != "[]") throw new InvalidOperationException("A successful MongoDB switch retained the previous pipeline draft.");
    }

    async Task VerifyRedisPatterns(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var address) || !address.IsLoopback || address.Scheme != "redis" ||
            address.AbsolutePath != "/3" || !address.UserInfo.StartsWith("cowboy_reader:", StringComparison.Ordinal))
            throw new InvalidOperationException("The Redis startup fixture must use its dedicated loopback reader and database.");

        var endpoint = RequireControl<PasswordBox>(RedisRoute, control => Equals(control.Header, "Connection URI"));
        var keyPattern = RequireControl<TextBox>(RedisRoute, control => Equals(control.Header, "Key pattern"));
        var keys = RequireControl<TreeView>(RedisRoute, control => AutomationProperties.GetName(control) == "Redis keys");
        var previousKeys = RequireControl<TextBlock>(RedisRoute, control => control.Name == "RedisPreviousKeys");
        var connect = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Connect"));
        var nextKeys = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Next keys"));
        var backKeys = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Previous keys"));
        // Refresh key sits in the inspector column and joins the window once a key is selected.
        Button Refresh() => RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Refresh key"));
        var scan = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Scan"));
        var notice = RequireControl<TextBlock>(RedisRoute, control => control.Name == "RedisWorkspaceNotice");

        keyPattern.Text = "shipment:2048";
        endpoint.Password = fixture;
        await AwaitStartupFixture(() => connect.IsEnabled, "Redis connect controls");
        InvokeStartupButton(connect, RedisRoute);
        await AwaitStartupFixture(() => redisSession is not null && redisOperation is null, "Redis initial scan");
        TreeViewNode? selected = null;
        for (var page = 0; page < 10; page++)
        {
            selected = keys.RootNodes.SelectMany(branch => branch.Children)
                .FirstOrDefault(node => node.Content is RedisKeyItem item && item.ToString() == "shipment:2048");
            if (selected is not null || !nextKeys.IsEnabled) break;
            InvokeStartupButton(nextKeys, RedisRoute);
            // The automation event is dispatched on the UI queue.
            await Task.Delay(50);
            await AwaitStartupFixture(() => redisOperation is null, "Redis next scan page");
        }
        if (selected is null) throw new InvalidOperationException("The Redis fixture hash was not found.");
        keys.SelectedNode = selected;
        await AwaitStartupFixture(() => redisOperation is null &&
            FindControl<ListView>(RedisRoute, control => AutomationProperties.GetName(control) == "Key entries")?.Items.Count == 4, "Redis hash preview");
        await VerifyRedisEditsToggle(notice);
        var fieldPattern = RequireControl<TextBox>(RedisRoute, control => Equals(control.Header, "Hash field pattern"));
        var entries = RequireControl<ListView>(RedisRoute, control => AutomationProperties.GetName(control) == "Key entries");
        var previousFields = RequireControl<TextBlock>(RedisRoute, control => control.Name == "RedisPreviousFields");
        var value = RequireControl<TextBox>(RedisRoute, control => Equals(control.Header, "Selected value preview"));
        entries.SelectedItem = entries.Items.OfType<string>().Single(item => item == "binary    0xFF0009");
        if (!value.IsReadOnly || value.Text != "0xFF0009")
            throw new InvalidOperationException("The Redis hash inspector lost the binary value or made its preview editable.");
        fieldPattern.Text = "dest*";
        await AwaitStartupFixture(() => previousFields.Visibility == Visibility.Visible, "Redis edited hash pattern");
        fieldPattern.Text = "";
        await AwaitStartupFixture(() => previousFields.Visibility == Visibility.Collapsed, "Redis blank pattern matches wildcard read");
        fieldPattern.Text = "dest*";
        keyPattern.Text = "missing:*";
        await AwaitStartupFixture(() => previousKeys.Visibility == Visibility.Visible && previousFields.Visibility == Visibility.Visible &&
            entries.Items.Count == 4 && !nextKeys.IsEnabled, "Redis edited patterns retain prior results");
        InvokeStartupButton(Refresh(), RedisRoute);
        await AwaitStartupFixture(() => redisOperation is null && previousFields.Visibility == Visibility.Collapsed && entries.Items.Count == 1 &&
            entries.Items[0]?.ToString()?.Contains("Salt Lake City", StringComparison.Ordinal) == true, "Redis fresh filtered hash");
        InvokeStartupButton(scan, RedisRoute);
        await AwaitStartupFixture(() => redisOperation is null && previousKeys.Visibility == Visibility.Collapsed && keys.RootNodes.Count == 0,
            "Redis fresh key scan replaces prior listing");

        string[] KeyNames() => keys.RootNodes.SelectMany(branch => branch.Children).Select(node => node.Content.ToString()!).ToArray();
        keyPattern.Text = "scan:*";
        InvokeStartupButton(scan, RedisRoute);
        await AwaitStartupFixture(() => nextKeys.IsEnabled && !backKeys.IsEnabled && KeyNames().Length > 0, "Redis first scan page");
        var firstKeys = KeyNames();
        InvokeStartupButton(nextKeys, RedisRoute);
        await AwaitStartupFixture(() => backKeys.IsEnabled, "Redis next scan page");
        keyPattern.Text = "different:*";
        await AwaitStartupFixture(() => !backKeys.IsEnabled && !nextKeys.IsEnabled, "Redis edited pattern blocks both scan directions");
        keyPattern.Text = "scan:*";
        await AwaitStartupFixture(() => backKeys.IsEnabled, "Redis restored pattern enables back navigation");
        InvokeStartupButton(backKeys, RedisRoute);
        await AwaitStartupFixture(() => nextKeys.IsEnabled && !backKeys.IsEnabled && KeyNames().SequenceEqual(firstKeys), "Redis previous scan page");

        keyPattern.Text = "page:list";
        InvokeStartupButton(scan, RedisRoute);
        await AwaitStartupFixture(() => scan.IsEnabled && previousKeys.Visibility == Visibility.Collapsed, "Redis scan for paged list");
        for (var page = 0; KeyNames().Length == 0 && page < 20 && nextKeys.IsEnabled; page++)
        {
            InvokeStartupButton(nextKeys, RedisRoute);
            await Task.Delay(50);
            await AwaitStartupFixture(() => scan.IsEnabled, "Redis list key scan continuation");
        }
        keys.SelectedNode = keys.RootNodes.SelectMany(branch => branch.Children).Single(node => node.Content.ToString() == "page:list");
        var backEntries = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Previous entries"));
        var nextEntries = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Next entries"));
        await AwaitStartupFixture(() => nextEntries.IsEnabled && !backEntries.IsEnabled && Equals(entries.Items.FirstOrDefault(), "1    cargo-1"),
            "Redis first list page");
        InvokeStartupButton(nextEntries, RedisRoute);
        await AwaitStartupFixture(() => backEntries.IsEnabled && Equals(entries.Items.FirstOrDefault(), "101    cargo-101"), "Redis second list page");
        var currentSession = redisSession;
        var currentNode = keys.SelectedNode;
        var switchConnection = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Switch connection"));
        endpoint.Password = new UriBuilder(address) { Password = "incorrect-fixture-password" }.Uri.AbsoluteUri;
        await AwaitStartupFixture(() => switchConnection.IsEnabled, "Redis rejected switch controls");
        InvokeStartupButton(switchConnection, RedisRoute);
        await AwaitStartupFixture(() => redisOperation is null && switchConnection.IsEnabled &&
            (notice.Text.StartsWith("Could not connect to Redis", StringComparison.Ordinal) ||
             notice.Text.StartsWith("Redis declined the read", StringComparison.Ordinal)), "Redis rejected switch");
        if (redisSession != currentSession || keys.SelectedNode != currentNode || !backEntries.IsEnabled ||
            !Equals(entries.Items.FirstOrDefault(), "101    cargo-101"))
            throw new InvalidOperationException("The rejected Redis switch lost the current key or its page.");
        InvokeStartupButton(backEntries, RedisRoute);
        await AwaitStartupFixture(() => nextEntries.IsEnabled && !backEntries.IsEnabled && Equals(entries.Items.FirstOrDefault(), "1    cargo-1"),
            "Redis previous list page");

        // The Redis views beyond keys open and read (README, Redis views): the selected list's shape, the live server,
        // slow log, streams, Pub/Sub and cluster, and the console runs a read and refuses a write.
        foreach (var (label, expected) in new[] { ("Key shape", "page:list · other"), ("Live", "Live server"), ("Slow log", "slow log entries"),
            ("Streams", "consumer groups"), ("Pub/Sub", "active channels"), ("Cluster", "Not a cluster"), ("Console", "Console · read-only") })
        {
            InvokeStartupButton(RequireControl<Button>(RedisRoute, control => Equals(control.Content, label)), RedisRoute);
            await Task.Delay(50);
            await AwaitStartupFixture(() => redisOperation is null && notice.Text.Contains(expected, StringComparison.Ordinal), $"Redis {label} view");
        }
        var command = RequireControl<AutoSuggestBox>(RedisRoute, control => Equals(control.Header, "Command"));
        var runCommand = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Run"));
        command.Text = "SET shipment:summary changed";
        InvokeStartupButton(runCommand, RedisRoute);
        await Task.Delay(50);
        await AwaitStartupFixture(() => redisOperation is null && notice.Text.StartsWith("Refused: SET writes data", StringComparison.Ordinal), "Redis console refusal");
        command.Text = "GET shipment:summary";
        InvokeStartupButton(runCommand, RedisRoute);
        await Task.Delay(50);
        await AwaitStartupFixture(() => redisOperation is null && notice.Text.StartsWith("GET took", StringComparison.Ordinal), "Redis console read");

        keyPattern.Text = "unrelated";
        endpoint.Password = new UriBuilder(address) { Path = "/0" }.Uri.AbsoluteUri;
        await AwaitStartupFixture(() => switchConnection.IsEnabled, "Redis database-zero switch controls");
        InvokeStartupButton(switchConnection, RedisRoute);
        await AwaitStartupFixture(() => redisOperation is null && redisSession?.Target.Database == 0 &&
            KeyNames().SequenceEqual(["unrelated"]), "Redis switch to database zero");
        if (redisSession == currentSession || endpoint.Password.Length != 0 || keys.SelectedNode is not null || entries.Items.Count != 0 ||
            backKeys.IsEnabled || nextKeys.IsEnabled || backEntries.IsEnabled || nextEntries.IsEnabled)
            throw new InvalidOperationException("The successful Redis switch carried over credentials, selection or paging state.");
    }

    async Task VerifySqliteWorkspace(string fixture, string? faultyFixture)
    {
        if (!Path.IsPathFullyQualified(fixture) || faultyFixture is null || !Path.IsPathFullyQualified(faultyFixture))
            throw new InvalidOperationException("SQLite startup requires absolute paths to both disposable fixture files.");
        var open = openSqlitePath ?? throw new InvalidOperationException("The SQLite file action is unavailable.");
        var schema = RequireControl<ListView>(SqliteRoute, control => AutomationProperties.GetName(control) == "SQLite tables and views");
        var editor = RequireControl<SqlEditor>(SqliteRoute, control => control.Language.Name == "SQLite");
        var notice = RequireControl<TextBlock>(SqliteRoute, control => control.Name == "SqliteWorkspaceNotice");
        var output = RequireControl<ResultGrid>(SqliteRoute, control => control.InitialTitle == "SQLite workspace");
        var previous = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Previous page"));
        var next = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Next page"));
        var run = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Run"));
        var integrity = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Check file integrity"));
        var close = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Close file"));
        var export = RequireControl<Button>(SqliteRoute, control => Equals(control.Content, "Export visible rows"));
        await open(fixture);
        var healthy = sqliteSession ?? throw new InvalidOperationException($"The SQLite fixture did not open. {notice.Text}");
        if (schema.Items.Count != 4 || !integrity.IsEnabled)
            throw new InvalidOperationException("The SQLite fixture schema or integrity control did not load.");
        // The JSON, R*Tree, traits and triggers-and-views panes read the fixture; the file is remembered as recent.
        foreach (var (label, expected) in new[] { ("JSON", "0 JSON columns"), ("R*Tree", "No R*Tree tables in this file."),
            ("Traits", "ANALYZE hasn't run on this file"), ("Triggers and views", "0 triggers · 1 views") })
        {
            InvokeStartupButton(RequireControl<Button>(SqliteRoute, control => Equals(control.Content, label), label), SqliteRoute);
            await AwaitStartupFixture(() => sqliteOperation is null && notice.Text.Contains(expected, StringComparison.Ordinal), $"SQLite {label} pane");
        }
        if (Store.Read<List<SqliteRecentFile>>(SqliteRecent.File) is not [{ } recentFile, ..] || recentFile.Path != Path.GetFullPath(fixture) || recentFile.Bytes <= 0)
            throw new InvalidOperationException("The opened SQLite file was not remembered as recent.");
        schema.SelectedItem = schema.Items.OfType<SqliteWorkspace.Relation>().Single(relation => relation.Name == "ship\"ments");
        await AwaitStartupFixture(() => next.IsEnabled && !previous.IsEnabled &&
            output.Table is { Rows.Count: 100 } first && first.Rows[0].IsNull("note"), "SQLite first page");
        InvokeStartupButton(next, SqliteRoute);
        await AwaitStartupFixture(() => previous.IsEnabled && !next.IsEnabled &&
            output.Table is { Rows.Count: 21 } last && Equals(last.Rows[0][0], "101") && Equals(last.Rows[20][0], "121"), "SQLite final page");
        await VerifyEngineRowEditsToggle(SqliteRoute, "ship\"ments", () => sqliteOperation is null, notice);
        var result = output.Table;
        var previousNotice = notice.Text;
        runSqliteQuery?.Invoke();
        if (run.IsEnabled || sqliteOperation is not null || notice.Text != previousNotice || !ReferenceEquals(output.Table, result))
            throw new InvalidOperationException("An empty SQLite shortcut changed the active page.");
        editor.Text = "DELETE FROM \"ship\"\"ments\"";
        await AwaitStartupFixture(() => run.IsEnabled, "SQLite query control");
        var runShortcut = runSqliteQuery ?? throw new InvalidOperationException("The SQLite run shortcut is unavailable.");
        runShortcut();
        await AwaitStartupFixture(() => previous.IsEnabled && ReferenceEquals(output.Table, result) &&
            notice.Text.Contains("read-only", StringComparison.Ordinal), "SQLite rejected write retained the final page");
        const string json = """{"n":9007199254740993,"n":1.00e+999}""";
        editor.Text = $"SELECT '{json}' AS payload, NULL AS absent";
        runShortcut();
        await AwaitStartupFixture(() => sqliteOperation is null && output.Table is { Rows.Count: 1 } loaded &&
            Equals(loaded.Rows[0][0], json), "SQLite cell inspection fixture");
        T? FindInspectorControl<T>(Predicate<T> matches) where T : FrameworkElement =>
            VisualTreeHelper.GetOpenPopupsForXamlRoot(root.XamlRoot)
                .Select(popup => FindVisualControl<T>(popup.Child, matches)).FirstOrDefault(control => control is not null);
        TextBox? ValueBox() => FindInspectorControl<TextBox>(box => AutomationProperties.GetName(box) == "Cell value");
        Button? CloseInspector() => FindInspectorControl<Button>(button => Equals(button.Content, "Close"));
        var inspected = output.Table!.Rows[0];
        output.InspectValue(inspected, 0);
        await AwaitStartupFixture(() => ValueBox() is { IsReadOnly: true } box && box.Text == json && CloseInspector() is not null,
            "SQLite raw value inspector");
        var format = FindInspectorControl<CheckBox>(box => Equals(box.Content, "Formatted JSON")) ??
            throw new InvalidOperationException("The SQLite cell inspector did not offer formatted JSON.");
        format.IsChecked = true;
        await AwaitStartupFixture(() => ValueBox()?.Text.Replace("\r\n", "\n").Replace('\r', '\n') ==
            "{\n  \"n\": 9007199254740993,\n  \"n\": 1.00e+999\n}", "SQLite formatted value inspector");
        InvokeStartupButton(CloseInspector()!, SqliteRoute);
        await AwaitStartupFixture(() => !dialogOpen, "close SQLite value inspector");
        output.InspectValue(inspected, 1);
        await AwaitStartupFixture(() => ValueBox()?.Text == "SQL NULL" && CloseInspector() is not null, "SQLite NULL inspector");
        InvokeStartupButton(CloseInspector()!, SqliteRoute);
        await AwaitStartupFixture(() => !dialogOpen, "close SQLite NULL inspector");
        editor.Text = "SELECT 1 AS marker WHERE 0";
        runShortcut();
        await AwaitStartupFixture(() => sqliteOperation is null && export.IsEnabled && output.Table is { Rows.Count: 0 } empty &&
            empty.Columns.Contains("marker"), "SQLite export of an empty result with columns");
        // Recent and saved queries: the query that ran is listed first; a refused write is not; a saved one reopens.
        ComboBox Library(string name) => RequireControl<ComboBox>(SqliteRoute, box => AutomationProperties.GetName(box) == name, name);
        var recentQueries = Library("Recent SQLite queries").Items.OfType<EngineQuery>().ToArray();
        if (recentQueries.FirstOrDefault()?.Text != "SELECT 1 AS marker WHERE 0" || recentQueries.Any(entry => entry.Text.StartsWith("DELETE", StringComparison.Ordinal)))
            throw new InvalidOperationException("SQLite recent queries did not record the query that ran, or recorded a refused write.");
        EngineHistory.Save(new EngineSavedQuery("sqlite", "Startup marker", "SELECT 2 AS saved_marker", "", DateTime.UtcNow));
        if (EngineHistory.Saved("sqlite") is not [{ Name: "Startup marker", Text: "SELECT 2 AS saved_marker" }])
            throw new InvalidOperationException("The SQLite saved query was not kept.");
        EngineHistory.Delete("sqlite", "Startup marker");
        if (EngineHistory.Saved("sqlite").Count != 0) throw new InvalidOperationException("The SQLite saved query was not deleted.");
        InvokeStartupButton(integrity, SqliteRoute);
        await AwaitStartupFixture(() => integrity.IsEnabled && !previous.IsEnabled && !next.IsEnabled &&
            output.Table is { Rows.Count: 1 } clean && Equals(clean.Rows[0][0], "ok"), "SQLite clean integrity check");
        await open(faultyFixture);
        if (sqliteSession is null || ReferenceEquals(sqliteSession, healthy) || schema.SelectedItem is not null || editor.Text.Length != 0)
            throw new InvalidOperationException($"The faulty SQLite file did not replace the previous file. {notice.Text}");
        InvokeStartupButton(integrity, SqliteRoute);
        await AwaitStartupFixture(() => integrity.IsEnabled && !previous.IsEnabled && !next.IsEnabled &&
            output.Table?.Rows.Count == 20 && notice.Text.Contains("report limit", StringComparison.Ordinal), "SQLite bounded integrity report");
        InvokeStartupButton(close, SqliteRoute);
        await AwaitStartupFixture(() => sqliteSession is null && schema.Items.Count == 0 && !integrity.IsEnabled &&
            output.Table?.Rows.Count == 0, "SQLite close cleared the workspace");
    }

    /// <summary>
    /// Reviewed row edits in an engine workspace, read-only: off when the table opened, turned on it checks what can
    /// be edited and enables staging, and off again it stages nothing. Nothing is staged or applied.
    /// </summary>
    async Task VerifyEngineRowEditsToggle(string route, string table, Func<bool> idle, TextBlock notice)
    {
        var toggle = RequireControl<CheckBox>(route, control => Equals(control.Content, "Enable row edits"), "Enable row edits");
        var insert = RequireControl<Button>(route, control => Equals(control.Content, "Insert row"), "Insert row");
        if (toggle.IsChecked != false || !toggle.IsEnabled || StagingShown(insert) || EngineChangesPending)
            throw new InvalidOperationException($"{route} row edits were not off and read-only when {table} opened.");
        toggle.IsChecked = true;
        await AwaitStartupFixture(() => idle() && StagingShown(insert) && insert.IsEnabled &&
            notice.Text.StartsWith($"Row edits on for {table}", StringComparison.Ordinal), $"{route} row edits toggle");
        toggle.IsChecked = false;
        if (StagingShown(insert) || EngineChangesPending)
            throw new InvalidOperationException($"{route} row edits did not turn off.");
    }

    /// <summary>
    /// Reviewed Redis edits, read-only: off when the fixture hash opened, turned on it shows the hash's edit buttons, and
    /// off again it hides them having staged nothing.
    /// </summary>
    async Task VerifyRedisEditsToggle(TextBlock notice)
    {
        var toggle = RequireControl<CheckBox>(RedisRoute, control => Equals(control.Content, "Enable edits"), "Enable edits");
        var setField = RequireControl<Button>(RedisRoute, control => Equals(control.Content, "Set field…"), "Set field…");
        if (toggle.IsChecked != false || !toggle.IsEnabled || setField.Visibility == Visibility.Visible || RedisEditsPending)
            throw new InvalidOperationException("Redis edits were not off and read-only when shipment:2048 opened.");
        toggle.IsChecked = true;
        await AwaitStartupFixture(() => redisOperation is null && setField.Visibility == Visibility.Visible && setField.IsEnabled &&
            notice.Text.StartsWith("Edits on for shipment:2048", StringComparison.Ordinal), "Redis edits toggle");
        toggle.IsChecked = false;
        if (setField.Visibility == Visibility.Visible || RedisEditsPending)
            throw new InvalidOperationException("Redis edits did not turn off.");
    }

    /// <summary>Whether the staging buttons' row is shown (it is collapsed while row edits are off).</summary>
    static bool StagingShown(Button insert) => insert.Parent is FrameworkElement row && row.Visibility == Visibility.Visible;

    async Task<bool> VerifyMySqlWorkspace(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var address) || !address.IsLoopback ||
            address.Scheme is not ("mysql" or "mariadb") || address.AbsolutePath != "/cowboy_fixture" ||
            !(address.UserInfo.StartsWith("cowboy_reader:", StringComparison.Ordinal) ||
              address.Scheme == "mysql" && address.UserInfo.StartsWith("cowboy_digest_reader:", StringComparison.Ordinal)))
            throw new InvalidOperationException("The MySQL startup fixture must use its dedicated loopback database.");

        bool mariaDB = address.Scheme == "mariadb";
        var endpoint = RequireControl<PasswordBox>(MySqlRoute, control => Equals(control.Header, "Connection URI"));
        var editor = RequireControl<SqlEditor>(MySqlRoute, control => control.Language.Name == "MySQL");
        var notice = RequireControl<TextBlock>(MySqlRoute, control => control.Name == "MySqlWorkspaceNotice");
        var schema = RequireControl<ListView>(MySqlRoute, control => AutomationProperties.GetName(control) == "MySQL and MariaDB tables and views");
        var connect = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Connect"));
        var copy = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Copy CSV"));
        var export = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Export visible rows"));
        var next = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Next page"));
        var output = RequireControl<ResultGrid>(MySqlRoute, control => control.InitialTitle == "SQL workspace");
        if (copy.IsEnabled || export.IsEnabled) throw new InvalidOperationException("MySQL export controls were enabled with no result.");
        endpoint.Password = fixture;
        await AwaitStartupFixture(() => connect.IsEnabled, "MySQL connection controls");
        InvokeStartupButton(connect, MySqlRoute);
        await AwaitStartupFixture(() => schema.IsEnabled && schema.Items.OfType<MySqlWorkspace.Relation>().Any(), "MySQL schema");
        schema.SelectedItem = schema.Items.OfType<MySqlWorkspace.Relation>().Single(relation => relation.Name == "shipments");
        await AwaitStartupFixture(() => copy.IsEnabled && next.IsEnabled && output.Table?.Rows.Count == 100, "MySQL first page");
        InvokeStartupButton(next, MySqlRoute);
        await AwaitStartupFixture(() => copy.IsEnabled && !next.IsEnabled && output.Table?.Rows.Count == 21, "MySQL second page");
        var data = Db.CsvText(output.VisibleTable);
        if (!data.StartsWith("\"id\",\"note\",\"packet\",\"note_copy\"" + Environment.NewLine + "\"101\",", StringComparison.Ordinal) ||
            !data.Contains(Environment.NewLine + "\"121\",", StringComparison.Ordinal))
            throw new InvalidOperationException("MySQL Copy CSV did not project the visible second page in order.");
        await VerifyEngineRowEditsToggle(MySqlRoute, "shipments", () => mySqlOperation is null, notice);
        var run = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Run"));
        editor.Text = "UPDATE shipments SET note = 'blocked'";
        await AwaitStartupFixture(() => run.IsEnabled, "MySQL query control after editing SQL");
        InvokeStartupButton(run, MySqlRoute);
        await AwaitStartupFixture(() => mySqlOperation is null &&
            notice.Text.StartsWith("Run one read-only", StringComparison.Ordinal) && Db.CsvText(output.VisibleTable) == data,
            "MySQL rejected write retained the second page");
        editor.Text = "SELECT note FROM shipments WHERE id = 0";
        InvokeStartupButton(run, MySqlRoute);
        await AwaitStartupFixture(() => mySqlOperation is null && copy.IsEnabled && export.IsEnabled &&
            output.Table is { Rows.Count: 0 } && Db.CsvText(output.VisibleTable) == "\"note\"" + Environment.NewLine,
            "MySQL copy and export of an empty result with columns");
        var indexes = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Indexes"));
        var foreignKeys = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Foreign keys"));
        InvokeStartupButton(indexes, MySqlRoute);
        await AwaitStartupFixture(() => copy.IsEnabled && output.Table is { } indexData && indexData.Columns.Contains("Key_name") &&
            indexData.Rows.Cast<DataRow>().Count(row => Equals(row["Key_name"], "shipment_prefix")) == 2, "MySQL index terms");
        schema.SelectedItem = schema.Items.OfType<MySqlWorkspace.Relation>().Single(relation => relation.Name == "lane`notes");
        await AwaitStartupFixture(() => foreignKeys.IsEnabled, "MySQL foreign-key controls");
        InvokeStartupButton(foreignKeys, MySqlRoute);
        await AwaitStartupFixture(() => copy.IsEnabled && output.Table is { Rows.Count: 2 } keys && keys.Columns.Contains("Target table") &&
            Equals(keys.Rows[0]["Column"], "zone") && Equals(keys.Rows[1]["Column"], "code"), "MySQL foreign-key mappings");
        schema.SelectedItem = schema.Items.OfType<MySqlWorkspace.Relation>().Single(relation => relation.Name == "outbound");
        await AwaitStartupFixture(() => copy.IsEnabled && !indexes.IsEnabled && !foreignKeys.IsEnabled, "MySQL view metadata controls");

        if (mariaDB)
        {
            schema.SelectedItem = schema.Items.OfType<MySqlWorkspace.Relation>().Single(relation => relation.Name == "temporal`orders");
            var history = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Version history"));
            await AwaitStartupFixture(() => history.IsEnabled && history.Visibility == Visibility.Visible, "MariaDB version history control");
            InvokeStartupButton(history, MySqlRoute);
            await AwaitStartupFixture(() => mySqlOperation is null && output.Table is { Rows.Count: 3 } versions &&
                versions.Columns.Contains("Valid from") && versions.Columns.Contains("Valid until"), "MariaDB version history");
            var pair = RequireControl<ComboBox>(MySqlRoute, control => Equals(control.Header, "Row comparison"));
            var comparison = RequireControl<ResultGrid>(MySqlRoute, control => control.InitialTitle == "Changed columns");
            await AwaitStartupFixture(() => mySqlOperation is null && pair.IsEnabled && pair.SelectedIndex == 0 &&
                output.Table is { Rows.Count: 3 } && comparison.Table is { Rows.Count: 3 } differences &&
                Equals(differences.Rows[0]["Older value"], "Before update") && Equals(differences.Rows[0]["Newer value"], "After update") &&
                Equals(differences.Rows[1]["Preview"], "Changed beyond this preview") &&
                differences.Rows[2].IsNull("Older value") && Equals(differences.Rows[2]["Newer value"], "NULL"),
                "MariaDB history and row comparison");
            var rows = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Rows"));
            InvokeStartupButton(rows, MySqlRoute);
            await AwaitStartupFixture(() => mySqlOperation is null && !pair.IsEnabled &&
                output.Table is { Rows.Count: 1 } current && Equals(current.Rows[0]["note"], "After update"),
                "MariaDB current rows after history");
        }
        else
        {
            var digest = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Statement digests"));
            var previousResult = output.Table;
            InvokeStartupButton(digest, MySqlRoute);
            if (address.UserInfo.StartsWith("cowboy_digest_reader:", StringComparison.Ordinal))
                await AwaitStartupFixture(() => mySqlOperation is null && output.Table is { } digests &&
                    digests.Columns.Contains("Normalized statement") && digests.Rows.Cast<DataRow>()
                        .Any(row => row["Normalized statement"] is string sql && sql.Contains("shipments", StringComparison.Ordinal) && sql.Contains('?')),
                    "MySQL normalized statement digests");
            else
                await AwaitStartupFixture(() => mySqlOperation is null && ReferenceEquals(output.Table, previousResult) &&
                    notice.Text.Contains("cannot read statement digests", StringComparison.Ordinal),
                    "MySQL digest permission retained the previous result");
        }
        var disconnect = RequireControl<Button>(MySqlRoute, control => Equals(control.Content, "Disconnect"));
        InvokeStartupButton(disconnect, MySqlRoute);
        await AwaitStartupFixture(() => mySqlSession is null, "MySQL or MariaDB disconnect");
        return mariaDB;
    }

    static void VerifySavedChartOutputs()
    {
        var chart = new ChartDefinition(Guid.NewGuid(), ResultSet: 1, X: "region", Values: ["amount"], Title: "Revenue");
        var tab = new QueryTab(new QueryDocument(Guid.NewGuid(), "Chart fixture", "SELECT 1;", Charts: [chart]));
        var first = new DataTable();
        first.Columns.Add("unrelated");
        first.Rows.Add("first");
        var second = new DataTable();
        second.Columns.Add("region");
        second.Columns.Add("amount");
        second.Rows.Add("western", "17");
        int savedChanges = 0;
        tab.Changed += () => savedChanges++;

        tab.DismissChart(chart.Id);
        tab.Show(new QueryResult(first, 0, false), 0);
        if (tab.HasChartResult(chart) || tab.OpenSavedChart(chart.Id) || tab.SavedCharts.Count != 1 || savedChanges != 0)
            throw new InvalidOperationException("Dismissing a chart discarded it or rebound it to a different result.");
        tab.Show(new QueryResult(first, 0, false, [first, second]), 0);
        if (tab.Outputs.TabItems.OfType<TabViewItem>().Any(item => item.Content is ChartView) ||
            !tab.OpenSavedChart(chart.Id) || tab.Results.Table?.Columns.Contains("amount") != true ||
            tab.Outputs.SelectedItem is not TabViewItem { Content: ChartView active } || active.Definition.ResultSet != 1)
            throw new InvalidOperationException("The saved chart did not reopen on its original result.");
        tab.RemoveSavedChart(chart.Id);
        if (tab.SavedCharts.Count != 0 || tab.OpenSavedChart(chart.Id) || savedChanges != 1)
            throw new InvalidOperationException("Explicit chart removal did not update the saved definitions.");
    }

    void VerifyClosedDraftRecovery()
    {
        var closed = new QueryDocument(Guid.NewGuid(), "Closed draft fixture", "SELECT 43;", Favorite: true);
        workspace.ClosedDocuments.Insert(0, closed);
        ReopenQuery();
        var saved = Store.Read<WorkspaceState>(WorkspaceState.File);
        if (queries.Count != 2 || ActiveQuery.Id != closed.Id || saved is null ||
            !saved.Scratch.Documents.Any(document => document.Id == closed.Id && document.Sql == closed.Sql && document.Favorite) ||
            saved.ClosedDocuments.Any(document => document.Id == closed.Id))
            throw new InvalidOperationException("A reopened draft was not persisted in the active workspace.");

        for (var index = queries.Count; index < MaxQueryTabs; index++) AddQuery();
        var overflow = new QueryDocument(Guid.NewGuid(), "Recovery at the tab limit", "SELECT 44;");
        workspace.ClosedDocuments.Insert(0, overflow);
        ReopenQuery();
        if (queries.Count != MaxQueryTabs || workspace.ClosedDocuments.FirstOrDefault()?.Id != overflow.Id)
            throw new InvalidOperationException("Reopening at the tab limit discarded a closed draft.");
    }

    void VerifyNamedVectorInvestigations()
    {
        var profile = Guid.NewGuid();
        var otherProfile = Guid.NewGuid();
        var saved = new VectorInvestigation("public", "fixture", "embedding", Search: "Before", Name: "Review 雪");
        var sameNameOtherColumn = saved with { Column = "other_embedding" };
        workspace.VectorSaved[profile] = [saved, sameNameOtherColumn, .. Enumerable.Range(1, 12).Select(index => saved with { Name = $"Prior {index}" })];
        workspace.VectorSaved[otherProfile] = [saved];
        var updated = saved with { Search = "After", Metric = 2, Mode = 1, Color = "pipeline", AnchorMetric = 1, AnchorSearch = "Prior filter" };
        if (!PersistVectorInvestigation(profile, updated)) throw new InvalidOperationException("The named investigation could not be saved.");
        var reopened = Store.Read<WorkspaceState>(WorkspaceState.File);
        if (reopened is null || reopened.VectorSaved[profile].Count != 14 || reopened.VectorSaved[profile][0] != updated ||
            !reopened.VectorSaved[profile].Contains(sameNameOtherColumn) || reopened.VectorSaved[profile].Contains(saved) ||
            !reopened.VectorSaved[otherProfile].SequenceEqual([saved]))
            throw new InvalidOperationException("Named investigation persistence lost views or changed a different profile or column.");

        var fixture = Environment.GetEnvironmentVariable("DBCOWBOY_DATA_HOME") ??
            throw new InvalidOperationException("Named investigation checks require isolated workspace storage.");
        try
        {
            Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", Path.Combine(fixture, WorkspaceState.File, "blocked"));
            if (PersistVectorInvestigation(profile, updated with { Search = "Unsaved" }) || workspace.VectorSaved[profile][0] != updated)
                throw new InvalidOperationException("A failed investigation save replaced a saved view in memory.");
        }
        finally { Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", fixture); }
    }

    async Task<string> VerifyCqlPaging(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var address) || !address.IsLoopback ||
            address.Scheme is not ("cassandra" or "scylla") || address.AbsolutePath != "/cowboy_cql_fixture" ||
            !address.UserInfo.StartsWith("cowboy_reader:", StringComparison.Ordinal))
            throw new InvalidOperationException("The CQL startup fixture must use its dedicated loopback keyspace.");

        var endpoint = RequireControl<PasswordBox>(CqlRoute, control => Equals(control.Header, "Connection URI"));
        var editor = RequireControl<SqlEditor>(CqlRoute, control => control.Language.Name == "CQL");
        var notice = RequireControl<TextBlock>(CqlRoute, control => control.Name == "CqlWorkspaceNotice");
        var connect = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Connect"));
        var run = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Run"));
        var next = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Next page"));
        var previous = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Previous page"));
        var copy = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Copy CSV"));
        var export = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Export visible rows"));
        // The insight panes over the results have grids of their own, so pick the workspace's result grid by its title.
        var output = RequireControl<ResultGrid>(CqlRoute, control => control.InitialTitle == "CQL workspace");
        void Invoke(Button button) => InvokeStartupButton(button, CqlRoute);
        async Task RequireSequence(string sequence, int count) =>
            await AwaitStartupFixture(() => editor.Input.IsEnabled && copy.IsEnabled && output.Table is { } table && table.Rows.Count == count &&
                Equals(table.Rows[0]["sequence"], sequence), $"CQL page starting at sequence {sequence}");

        const string sql = "SELECT sequence FROM shipments WHERE depot = 'western'";
        endpoint.Password = fixture;
        await AwaitStartupFixture(() => connect.IsEnabled, "CQL connection controls");
        Invoke(connect);
        await AwaitStartupFixture(() => editor.Input.IsEnabled && cqlSession is not null, "CQL connect");
        var engine = address.Scheme == "scylla" ? "ScyllaDB" : "Cassandra";
        if (cqlSession!.Engine != engine) throw new InvalidOperationException($"The CQL workspace did not identify {engine}.");
        editor.Text = sql;
        await AwaitStartupFixture(() => run.IsEnabled, "CQL Run");
        Invoke(run);
        await RequireSequence("1", 100);
        if (previous.IsEnabled) throw new InvalidOperationException("CQL Previous page was available on the first page.");
        Invoke(next);
        await RequireSequence("101", 5);
        if (next.IsEnabled) throw new InvalidOperationException("CQL Next page was available on the last page.");
        var lastPage = output.Table;
        editor.Text = "SELECT unknown_column FROM shipments WHERE depot = 'western'";
        await AwaitStartupFixture(() => run.IsEnabled && !previous.IsEnabled, "CQL paging after editing the query");
        Invoke(run);
        await AwaitStartupFixture(() => cqlOperation is null && notice.Text.Contains("unknown_column", StringComparison.Ordinal), "CQL invalid statement");
        if (!ReferenceEquals(output.Table, lastPage) || previous.IsEnabled || !copy.IsEnabled)
            throw new InvalidOperationException("A failed CQL read changed the previous result or cleared its availability.");
        editor.Text = sql;
        await AwaitStartupFixture(() => previous.IsEnabled, "CQL Previous page");
        var runShortcut = runCqlQuery ?? throw new InvalidOperationException("The CQL run shortcut is unavailable.");
        runShortcut();
        (cqlOperation ?? throw new InvalidOperationException("The CQL read did not start.")).Cancel();
        await AwaitStartupFixture(() => cqlOperation is null && notice.Text == "CQL operation stopped.", "CQL cancelled read");
        if (!ReferenceEquals(output.Table, lastPage) || !previous.IsEnabled || next.IsEnabled || !copy.IsEnabled)
            throw new InvalidOperationException("A cancelled CQL read changed the previous result or its paging controls.");
        Invoke(previous);
        await RequireSequence("1", 100);
        Invoke(next);
        await RequireSequence("101", 5);
        var tables = RequireControl<ListView>(CqlRoute, control => AutomationProperties.GetName(control) == "CQL tables");
        var indexes = RequireControl<Button>(CqlRoute, control => Equals(control.Content, "Indexes"));
        tables.SelectedItem = tables.Items.OfType<CqlWorkspace.Table>().Single(table => table.Name == "shipments");
        await AwaitStartupFixture(() => indexes.IsEnabled && output.Table?.Rows.Count == 100, "CQL browse before index inspection");
        await VerifyEngineRowEditsToggle(CqlRoute, "shipments", () => cqlOperation is null, notice);
        Invoke(indexes);
        await AwaitStartupFixture(() => copy.IsEnabled && !next.IsEnabled && !previous.IsEnabled && output.Table is { Rows.Count: 1 } result &&
            result.Columns.Contains("Index") && Equals(result.Rows[0]["Index"], "shipment_note_idx") &&
            ((string)result.Rows[0]["Target and options"]).Contains("target: note"), "CQL secondary index metadata");
        editor.Text = sql + " AND sequence = 0";
        Invoke(run);
        await AwaitStartupFixture(() => cqlOperation is null && copy.IsEnabled && export.IsEnabled &&
            output.Table is { Rows.Count: 0 } && Db.CsvText(output.VisibleTable) == "\"sequence\"" + Environment.NewLine,
            "CQL copy and export of an empty result with columns");
        return engine;
    }

    async Task VerifyArangoEdgeNavigation(string fixture)
    {
        if (!Uri.TryCreate(fixture, UriKind.Absolute, out var address) || !address.IsLoopback ||
            address.Scheme != Uri.UriSchemeHttp || address.AbsolutePath != "/cowboy_arango_fixture")
            throw new InvalidOperationException("The ArangoDB startup fixture must use its dedicated loopback database.");

        T? Find<T>(Predicate<T> matches) where T : FrameworkElement => FindControl(ArangoRoute, matches);
        Task Until(Func<bool> condition, string checkpoint) => AwaitStartupFixture(condition, $"ArangoDB {checkpoint}");
        T Named<T>(string name) where T : FrameworkElement =>
            RequireControl<T>(ArangoRoute, control => AutomationProperties.GetName(control) == name, name);
        void Invoke(Button button) => InvokeStartupButton(button, ArangoRoute);

        Named<PasswordBox>("ArangoDB connection URI").Password = fixture;
        var connect = Named<Button>("Connect to ArangoDB");
        await Until(() => connect.IsEnabled, "connection controls");
        Invoke(connect);
        var collections = Named<ListView>("ArangoDB document and edge collections");
        var documents = Named<ListView>("ArangoDB documents");
        await Until(() => collections.IsEnabled && collections.Items.OfType<ArangoWorkspace.Collection>().Any(item => item.Edge), "connect");
        var routes = collections.Items.OfType<ArangoWorkspace.Collection>().Single(item => item.Name == "routes" && item.Edge);
        var field = Find<TextBox>(control => Equals(control.Header, "Filter field")) ?? throw new InvalidOperationException("Missing ArangoDB filter field.");
        var filter = Find<TextBox>(control => Equals(control.Header, "JSON value")) ?? throw new InvalidOperationException("Missing ArangoDB filter value.");

        foreach (var (role, id, key) in new[] { ("From", "shipments/001", "001"), ("To", "warehouses/western", "western") })
        {
            collections.SelectedItem = routes;
            var label = $"{role}, {id}";
            await Until(() => Find<Button>(control => AutomationProperties.GetName(control) == label && control.IsEnabled) is not null, "edge preview");
            Invoke(Named<Button>(label));
            await Until(() => collections.IsEnabled && documents.Items.Count == 1 && Equals(documents.Items[0], key), role);
            if (field.Text != "_id" || !Equals(ArangoWorkspace.ParseFilter(field.Text, filter.Text)?.Value.GetString(), id))
                throw new InvalidOperationException($"The {role} link did not use an exact document filter.");
        }
        collections.SelectedItem = routes;
        await Until(() => collections.IsEnabled && documents.Items.Count == 2, "dangling edge collection");
        documents.SelectedItem = documents.Items.OfType<string>().Single(title => title.Contains("warehouses/missing", StringComparison.Ordinal));
        const string missingLink = "To, warehouses/missing";
        await Until(() => Find<Button>(control => AutomationProperties.GetName(control) == missingLink && control.IsEnabled) is not null,
            "missing vertex link");
        Invoke(Named<Button>(missingLink));
        await Until(() => collections.IsEnabled &&
            Find<TextBlock>(control => control.Text == "Document warehouses/missing is unavailable. The edge is still open.") is not null,
            "missing vertex read");
        if (!Equals(collections.SelectedItem, routes) || !field.Text.Equals("") || !filter.Text.Equals("") ||
            documents.SelectedItem is not string selected || !selected.Contains("warehouses/missing", StringComparison.Ordinal) ||
            !Named<Button>(missingLink).IsEnabled)
            throw new InvalidOperationException("Following a missing vertex cleared the source edge or changed its filter.");

        Button Control(string name) => RequireControl<Button>(ArangoRoute, button => Equals(button.Content, name));
        var previous = Control("Previous page");
        var next = Control("Next page");
        var browse = Control("Browse");
        var previousRead = RequireControl<TextBlock>(ArangoRoute, control => control.Name == "ArangoPreviousRead");
        collections.SelectedItem = collections.Items.OfType<ArangoWorkspace.Collection>().Single(item => item.Name == "shipments");
        await Until(() => next.IsEnabled && documents.Items.Count == 50, "first shipments page");
        await VerifyDocumentEditsToggle(ArangoRoute, "shipments", () => arangoOperation is null);
        Invoke(next);
        await Until(() => previous.IsEnabled && documents.Items.OfType<string>().SequenceEqual(["051", "052", "053"]), "second shipments page");
        field.Text = "state";
        filter.Text = "[";
        await Until(() => previousRead.Visibility == Visibility.Visible && !previous.IsEnabled && !next.IsEnabled, "edited filter provenance");
        Invoke(browse);
        await Until(() => Find<TextBlock>(control => control.Text == "Check the JSON value and the ArangoDB response.") is not null &&
            previousRead.Visibility == Visibility.Visible && documents.Items.OfType<string>().SequenceEqual(["051", "052", "053"]), "invalid filter retains the previous page");
        filter.Text = "\"received\"";
        Invoke(browse);
        await Until(() => arangoOperation is null && previousRead.Visibility == Visibility.Collapsed &&
            documents.Items.OfType<string>().SequenceEqual(["001"]) && !previous.IsEnabled && !next.IsEnabled, "successful filter resets to the first page");
        filter.Text = "\"unknown\"";
        Invoke(browse);
        await Until(() => browse.IsEnabled && documents.Items.Count == 0 && previousRead.Visibility == Visibility.Collapsed, "empty filter result");
        filter.Text = "\"received\"";
        await Until(() => previousRead.Visibility == Visibility.Visible, "editing a successful empty preview marks it as a previous read");

        // AQL view: a query with a bind parameter, a refused write, and the plan.
        Invoke(Named<Button>("AQL view"));
        var editor = Find<SqlEditor>(control => control.Language == EditorLanguage.Aql) ?? throw new InvalidOperationException("Missing AQL editor.");
        var parameters = Named<TextBox>("AQL bind parameters");
        var results = Named<ListView>("AQL results");
        var run = Named<Button>("Run AQL query");
        var explain = Named<Button>("Explain AQL query");
        editor.Text = "FOR s IN shipments FILTER s.state == @state RETURN s._key";
        parameters.Text = "{\"state\": \"received\"}";
        await Until(() => run.IsEnabled, "AQL controls");
        Invoke(run);
        await Until(() => run.IsEnabled && results.Items.OfType<string>().SequenceEqual(["001"]) &&
            Named<ComboBox>("Recent AQL queries").Items.OfType<EngineQuery>().Any(entry => entry.Text == editor.Text), "AQL query with a bind parameter");
        editor.Text = "FOR s IN shipments REMOVE s IN shipments";
        await Until(() => run.IsEnabled, "AQL write controls");
        Invoke(run);
        await Until(() => run.IsEnabled && Find<TextBlock>(control => control.Text.StartsWith("This query changes data.", StringComparison.Ordinal)) is not null &&
            results.Items.OfType<string>().SequenceEqual(["001"]), "refused AQL write");
        editor.Text = "FOR s IN shipments FILTER s.state == 'received' RETURN s";
        await Until(() => explain.IsEnabled, "AQL explain controls");
        Invoke(explain);
        await Until(() => explain.IsEnabled && Find<TextBlock>(control => control.Text == "Full collection scan") is not null, "AQL plan");
        Invoke(Named<Button>("Documents view"));
        await Until(() => browse.IsEnabled, "back to documents");
    }

    T RequireControl<T>(string route, Predicate<T> matches, string? name = null) where T : FrameworkElement =>
        FindControl(route, matches) ?? throw new InvalidOperationException($"The {route} control {name ?? typeof(T).Name} is unavailable.");

    /// <summary>Finds a control on a route's page or, for the engines, in its object explorer in the sidebar.</summary>
    T? FindControl<T>(string route, Predicate<T> matches) where T : FrameworkElement =>
        FindVisualControl(pages[route], matches) ??
        (engineExplorers.TryGetValue(route, out var explorer) ? FindVisualControl(explorer, matches) : null) ??
        (inspectors.TryGetValue(route, out var inspector) ? FindVisualControl(inspector, matches) : null);

    static T? FindVisualControl<T>(DependencyObject? rootElement, Predicate<T> matches) where T : FrameworkElement
    {
        if (rootElement is null) return null;
        var pending = new Stack<DependencyObject>();
        pending.Push(rootElement);
        while (pending.TryPop(out var element))
        {
            if (element is T control && matches(control)) return control;
            for (int index = 0; index < VisualTreeHelper.GetChildrenCount(element); index++)
                pending.Push(VisualTreeHelper.GetChild(element, index));
        }
        return null;
    }

    static async Task AwaitStartupFixture(Func<bool> condition, string checkpoint)
    {
        for (var attempt = 0; attempt < 100; attempt++)
        {
            if (condition()) return;
            await Task.Delay(50);
        }
        throw new InvalidOperationException($"The startup fixture stopped at {checkpoint}.");
    }

    static void InvokeStartupButton(Button button, string route)
    {
        var name = AutomationProperties.GetName(button);
        if (string.IsNullOrEmpty(name)) name = button.Content?.ToString();
        var peer = FrameworkElementAutomationPeer.CreatePeerForElement(button);
        if (peer?.GetPattern(PatternInterface.Invoke) is not IInvokeProvider action)
            throw new InvalidOperationException($"The {route} button {name} is unavailable to UI Automation.");
        try { action.Invoke(); }
        catch (Exception error) { throw new InvalidOperationException($"Could not invoke the {route} button {name}.", error); }
    }
}
