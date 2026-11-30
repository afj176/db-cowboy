using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
namespace DbCowboy;

public sealed partial class MainWindow
{
    RowEditAccess rowEditAccess;
    bool tablePartialProjection;
    bool tableHasNextPage;
    ContentDialog? activeConfirmation;
    Db Connected() => db ?? throw new InvalidOperationException("Connect to a PostgreSQL database first.");
    /// <summary>The line every write confirmation carries for a connection marked as production.</summary>
    static string ProductionNote(Db active) => active.Profile.Production ? "\n\nThis connection is marked as PRODUCTION." : "";
    async Task Notice(string title, string message)
    {
        if (dialogOpen) { status.Text = message; return; } dialogOpen = true;
        try { await StyleDialog(new ContentDialog { XamlRoot = root.XamlRoot, Title = title, Content = new ScrollViewer { Content = new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true }, MaxHeight = 500 }, CloseButtonText = "Close", RequestedTheme = root.RequestedTheme }).ShowAsync(); } finally { dialogOpen = false; }
    }
    Task<bool> Confirm(string title, string message, string action = "Execute") => Confirm(title,
        new ScrollViewer
        {
            Content = new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap, MaxWidth = 600 },
            MaxHeight = 500
        }, action);

    async Task<bool> Confirm(string title, FrameworkElement content, string action)
    {
        if (dialogOpen) return false; dialogOpen = true;
        try
        {
            activeConfirmation = StyleDialog(new ContentDialog
            {
                XamlRoot = root.XamlRoot, Title = title, Content = content,
                PrimaryButtonText = action, CloseButtonText = "Cancel",
                DefaultButton = ContentDialogButton.Close, RequestedTheme = root.RequestedTheme
            });
            return await activeConfirmation.ShowAsync() == ContentDialogResult.Primary;
        }
        finally { activeConfirmation = null; dialogOpen = false; }
    }
    /// <summary>Asks before trusting an SSH server's key for the first time. Nothing has been sent to it yet.</summary>
    Task<bool> TrustHostKey(SshHostKeyUnknownException unknown)
    {
        var fingerprint = Text(unknown.KeyType + " " + unknown.Fingerprint, 13);
        fingerprint.FontFamily = new Microsoft.UI.Xaml.Media.FontFamily("Cascadia Mono, Consolas"); fingerprint.IsTextSelectionEnabled = true; fingerprint.TextWrapping = TextWrapping.Wrap;
        var body = Muted($"DB Cowboy has not connected to {unknown.Target} before. Check that this fingerprint matches the server's before you trust it.", 13);
        body.TextWrapping = TextWrapping.Wrap; body.MaxWidth = 520;
        return Confirm("Verify the SSH server", Stack(body, Surface(fingerprint, 12, 8)), "Trust and connect");
    }
    async Task Work(Func<CancellationToken, Task> action, bool vectorReadOnly = false, string? cancelledMessage = null)
    {
        if (operation != null) { status.Text = "An operation is running. Cancel it before starting another."; return; }
        vectorColumn.IsEnabled=vectorModel.IsEnabled=false;operation = new(); RefreshVectorExperimentActions(); RefreshConnectionChrome(); run.IsEnabled = connect.IsEnabled = false; cancel.IsEnabled = true; if(vectorCancel!=null)vectorCancel.IsEnabled=true; progress.Visibility = Visibility.Visible; feedback.IsOpen = false; status.Text = "Working…";
        try { await action(operation.Token); }
        catch (OperationCanceledException) { status.Text = cancelledMessage ?? (connectingProfile!=null?"Connection cancelled · current workspace retained":vectorReadOnly ? "Cancelled · Vector Lab is read-only; no changes were issued" : "Cancelled · refresh affected data before retrying writes"); }
        catch (Exception e)
        {
            string message = e is Npgsql.PostgresException pg ? $"{pg.MessageText}\nSQLSTATE {pg.SqlState}" + (pg.Position > 0 ? $" · character {pg.Position}" : "") + (pg.Hint == null ? "" : "\n" + pg.Hint) : e.Message;
            status.Text = connectingProfile!=null?(db==null?"Connection failed":"Connection failed · "+db.Profile.Name+" is still active"):"Operation failed"; feedback.Title = connectingProfile!=null?"Could not connect to "+profiles.FirstOrDefault(p=>p.Id==connectingProfile)?.Name:"Could not complete operation"; feedback.Message = message; feedback.Severity = InfoBarSeverity.Error; feedback.IsOpen = true;
            var copy = new Button { Content = "Copy details" }; copy.Click += (_, _) => { var data = new Windows.ApplicationModel.DataTransfer.DataPackage(); data.SetText(message); SafeClipboard.Set(data); }; feedback.ActionButton = copy;
        }
        finally { vectorColumn.IsEnabled=vectorModel.IsEnabled=true;operation.Dispose(); operation = null; RefreshVectorExperimentActions(); RefreshConnectionChrome(); run.IsEnabled = connect.IsEnabled = true; cancel.IsEnabled = false; if(vectorCancel!=null)vectorCancel.IsEnabled=false; progress.Visibility = Visibility.Collapsed; }
    }
    void RefreshProfiles(Profile? selected = null)
    {
        Guid? id=selected?.Id??(connections.SelectedItem as Profile)?.Id??workspace.LastSelectedConnection??db?.Profile.Id;
        refreshingProfiles=true;try{connections.ItemsSource=null;connections.ItemsSource=ConnectionProfiles.Ordered(profiles).ToList();connections.SelectedItem=profiles.FirstOrDefault(p=>p.Id==id)??ConnectionProfiles.Ordered(profiles).FirstOrDefault();}finally{refreshingProfiles=false;}
        workspace.LastSelectedConnection=(connections.SelectedItem as Profile)?.Id;RefreshConnectionChrome();SaveWorkspaceSoon();
    }
    async void NewConnectionClick(object sender, RoutedEventArgs e) => await EditConnection(null);
    void ConnectionsClick(object sender,RoutedEventArgs e){Navigate("Connections");RenderConnectionLibrary();}
    async void ConnectClick(object sender, RoutedEventArgs e)
    {
        if(operation!=null||connectingProfile!=null||dialogOpen)return;
        if(connections.SelectedItem is not Profile profile){Navigate("Connections");await EditConnection(null);return;}
        await ConnectProfile(profile);
    }
    bool SavedSettingsAreActive(Profile profile)=>db?.Profile.Id==profile.Id&&passwords.TryGetValue(profile.Id,out var password)&&activeSessionKey==ConnectionProfiles.SessionKey(profile,password);
    async Task ConnectProfile(Profile requested,bool reconnect=false,string? knownPassword=null)
    {
        if(operation!=null||connectingProfile!=null||dialogOpen)return;
        var p=profiles.FirstOrDefault(p=>p.Id==requested.Id)??requested;
        if(!reconnect&&SavedSettingsAreActive(p)){Navigate(lastWorkspacePage);status.Text="Using active session · "+db!.Profile.Name;return;}
        if(pendingChanges.Count>0){await Notice("Pending changes","Apply or discard staged changes before switching or reconnecting.");return;}
        connections.SelectedItem=p;
        (string Password,bool? Remember)? credential=knownPassword!=null?(knownPassword,null):await ConnectionPassword(p);if(credential==null){status.Text=db==null?"Connection cancelled":"Connection cancelled · "+db.Profile.Name+" remains active";return;}
        string password=credential.Value.Password;connectingProfile=p.Id;RefreshConnectionChrome();
        try{await Work(async ct=>
        {
            PreparedConnection? opened=null;
            // A bastion new to this connection stops before sign-in; once the user trusts its key, connect again requiring it.
            while(opened==null)try{opened=await PreparedConnection.Open(p,password,ct);}
            catch(SshHostKeyUnknownException unknown){if(!await TrustHostKey(unknown)){connectionErrors.Remove(p.Id);throw new OperationCanceledException("The SSH server's host key was not trusted.");}p=p with{SshHostKey=unknown.Fingerprint};}
            catch(OperationCanceledException){connectionErrors.Remove(p.Id);throw;}
            catch(Npgsql.PostgresException ex)when(ex.SqlState is "28P01" or "28000"){passwords.Remove(p.Id);requestPassword.Add(p.Id);connectionErrors[p.Id]="Authentication failed · try again to enter a new password";throw;}
            catch(SshHostKeyChangedException){connectionErrors[p.Id]="The SSH server's host key changed · edit the connection to review it";throw;}
            catch{connectionErrors[p.Id]=db==null?"Could not connect · check saved details":"Could not connect · "+db.Profile.Name+" remains active";throw;}
            var prepared=opened;
            string version="";try{version=await prepared.Database.Test(ct);}catch(Exception)when(!ct.IsCancellationRequested){}
            SaveWorkspace();var previous=db;db=prepared.Database;pgVersion=ShortVersion(version);openTables.Clear();openPages.RemoveAll(route=>route!="Activity"&&route!="Extensions"&&route!="Overview");activeSessionKey=ConnectionProfiles.SessionKey(p,password);passwords[p.Id]=password;requestPassword.Remove(p.Id);connectionErrors.Remove(p.Id);
            relations=prepared.Relations;completionCatalog=prepared.Completions;foreignKeys=prepared.ForeignKeys;current=null;keys=[];currentColumns=[];rowEditAccess=default;filter.Text="";
            tableGrid.Clear();columnsGrid.Clear();indexesGrid.Clear();foreignKeysGrid.Clear();ResetVectorExploration();vectorColumn.ItemsSource=prepared.Vectors;vectorColumn.SelectedIndex=prepared.Vectors.Count>0?0:-1;
            sqlReadOnly.IsChecked = p.ReadOnly;
            enableRowEdits.IsChecked = !p.ReadOnly;
            LoadWorkspace(p.Id);RenderVectorSources(prepared.Vectors,prepared.Sources);RenderObjects();
            SaveProfile(ConnectionProfiles.WithCredentials(p,password,credential.Value.Remember) with{LastConnected=DateTimeOffset.Now,SshHostKey=prepared.Database.TunnelHostKey??p.SshHostKey});
            if(previous!=null)await previous.DisposeAsync();
            string restoreNote="";
            string? restoredSection = null;
            if (lastTable is { } previousTable)
            {
                try
                {
                    var restored = relations.FirstOrDefault(r => r.Schema == previousTable.Schema && r.Name == previousTable.Name)
                        ?? await Connected().FindReadableRelation(previousTable.Schema, previousTable.Name, ct);
                    if (restored is null) restoreNote = " · previous table unavailable; choose another";
                    else { await LoadTable(restored, 0, ct); restoredSection = previousTable.Section; }
                }
                catch (OperationCanceledException) { restoreNote = " · previous table restore cancelled"; }
                catch { restoreNote = " · previous table unavailable; choose another"; }
            }
            tableOpened?.Invoke();
            if (restoredSection is not null) restoreTableSection?.Invoke(restoredSection);
            Navigate(lastWorkspacePage);SaveWorkspaceSoon();status.Text=$"Connected · {p.Name} · {RelationCount()} · TLS {p.Ssl}"+(p.Ssh?" · over SSH":"")+restoreNote;
        },vectorReadOnly:true);}
        finally{connectingProfile=null;RefreshConnectionChrome();}
    }
    async void DisconnectClick(object sender, RoutedEventArgs e)
    {
        if (operation != null) { operation.Cancel(); return; } if(connectingProfile!=null)return;if (pendingChanges.Count > 0) { await Notice("Pending changes", "Apply or discard staged changes before disconnecting."); return; }
        SaveWorkspace(); if (db != null) { await db.DisposeAsync(); db = null; }
        sqlReadOnly.IsChecked = true;
        enableRowEdits.IsChecked = false;
        activeSessionKey=null;relations = []; current = null; tableOpened?.Invoke(); foreignKeys = []; completionCatalog = []; RenderObjects(); LoadWorkspace(null); tableGrid.Clear(); columnsGrid.Clear(); indexesGrid.Clear(); foreignKeysGrid.Clear();ResetVectorExploration(); vectorColumn.ItemsSource = null; vectorSources.Clear();vectorCards.Children.Clear();AddVectorDisconnectedState();ShowVectorSurface("sources"); status.Text = "Disconnected · saved connections are ready to reopen"; pgVersion=""; openTables.Clear(); RefreshConnectionChrome();
    }
    /// <summary>Redraws the sidebar's object list after the catalog or the Find text changed.</summary>
    void RenderObjects() => RenderPostgresSidebar();

    /// <summary>"PostgreSQL 17.2 on x86_64…" or "17.2 (Debian…)" → "17.2".</summary>
    static string ShortVersion(string version)
    {
        var match = System.Text.RegularExpressions.Regex.Match(version, @"\d+(\.\d+)?");
        return match.Success ? match.Value : "";
    }
    const string TableReadCancelled = "Table read cancelled · previously loaded results kept";
    const string SchemaReadCancelled = "Schema refresh cancelled · previously loaded results kept";

    async void RefreshClick(object sender, RoutedEventArgs e) => await Work(async ct =>
    {
        await ReloadSchema(ct, refreshVectorSources: true);
        status.Text = $"Schema refreshed · {RelationCount()}";
    }, cancelledMessage: SchemaReadCancelled);
    string RelationCount() => $"{relations.Count:N0} {(relations.Count == 1 ? "relation" : "relations")}";
    /// <summary>
    /// Refreshes the PostgreSQL catalog and dependent workspaces after reviewed SQL or an explicit refresh.
    /// </summary>
    async Task ReloadSchema(CancellationToken ct, bool refreshVectorSources = false)
    {
        var active = Connected();
        var (latestRelations, latestCompletions, latestKeys, latestVectors, latestExtensions) = await active.ReadWorkspaceSchema(ct);
        var previousVectors = vectorColumn.ItemsSource as IEnumerable<VectorColumn> ?? [];
        var sources = refreshVectorSources || !latestVectors.SequenceEqual(previousVectors)
            ? await PreparedConnection.LoadVectorSources(active, latestVectors, ct)
            : null;
        ct.ThrowIfCancellationRequested();
        bool tableChanged = false;
        if (current is { } opened)
        {
            var updated = latestRelations.FirstOrDefault(relation => SameRelationIdentity(opened, relation));
            if (updated is null)
            {
                current = null;
                rowEditAccess = default;
                tableGrid.Clear(); columnsGrid.Clear(); indexesGrid.Clear(); foreignKeysGrid.Clear();
                tableChanged = true;
            }
            else if (pendingChanges.Count == 0)
            {
                await LoadTable(updated, page, ct, latestKeys);
                tableChanged = true;
            }
        }
        relations = latestRelations;
        completionCatalog = latestCompletions;
        foreignKeys = latestKeys;
        foreach (var query in queries) query.Editor.Catalog = completionCatalog;
        RenderObjects();
        if (sources is not null)
        {
            vectorColumn.ItemsSource = latestVectors;
            vectorColumn.SelectedIndex = latestVectors.Count > 0 ? 0 : -1;
            RenderVectorSources(latestVectors, sources);
        }
        InstallExtensionInventory(active, latestExtensions, refreshNavigation: sources is not null);
        if (tableChanged) tableOpened?.Invoke();
    }
    async Task ResumeLastTable()
    {
        if (db is not { } active || operation is not null || dialogOpen) return;
        if (current is not null)
        {
            Navigate("Table");
            restoreTableSection?.Invoke(tableSection);
            SaveWorkspaceSoon();
            return;
        }
        if (lastTable is not { } previous) return;

        await Work(async ct =>
        {
            var relation = await active.FindReadableRelation(previous.Schema, previous.Name, ct);
            if (relation is null)
            {
                Navigate("Table");
                status.Text = "Previous table unavailable. Choose a relation or run SQL.";
                return;
            }
            await ShowOpenedTable(relation, ct, previous.Section);
        }, cancelledMessage: TableReadCancelled);
    }

    async Task ShowOpenedTable(Relation relation, CancellationToken ct, string? section)
    {
        await LoadTable(relation, 0, ct);
        if (current is { } opened) NoteOpenTable(opened);
        Navigate("Table");
        tableOpened?.Invoke();
        if (section is not null) restoreTableSection?.Invoke(section);
        SaveWorkspaceSoon();
    }

    async Task OpenRelation(Relation relation, bool showRows = false)
    {
        if (operation is not null || dialogOpen) return;
        bool gone = false;
        await Work(async ct =>
        {
            try
            {
                await ShowOpenedTable(relation, ct, showRows ? "Data" : null);
            }
            catch (Npgsql.PostgresException ex) when (ex.SqlState == "42P01") { gone = true; }
        }, cancelledMessage: TableReadCancelled);
        // The table was dropped since the list was read: reload the list rather than show a raw error.
        if (gone) await Work(async ct => { await ReloadSchema(ct); status.Text = $"{relation.Schema}.{relation.Name} no longer exists · list refreshed · {RelationCount()}"; }, cancelledMessage: SchemaReadCancelled);
    }
    async Task LoadTable(Relation relation, int? targetPage, CancellationToken ct, IReadOnlyList<ForeignKeyInfo>? refreshedKeys = null)
    {
        var active = Connected();
        var columns = await active.Columns(relation, ct);
        var indexes = await active.IndexUsage(relation, ct);
        var links = refreshedKeys ?? (targetPage is null ? await active.ForeignKeys(ct) : foreignKeys);

        var columnTable = new DataTable();
        foreach (string name in new[] { "Column", "Type", "Nullable", "Generated", "Default" }) columnTable.Columns.Add(name);
        foreach (var col in columns.Where(column => column.Readable))
            columnTable.Rows.Add(col.Name, col.Type, col.Nullable ? "yes" : "no", col.Generated ? "yes" : "no", (object?)col.Default ?? DBNull.Value);
        var fkTable = new DataTable();
        foreach (string name in new[] { "Constraint", "From", "Columns", "To", "Referenced columns" }) fkTable.Columns.Add(name);
        foreach (var fk in links.Where(k => k.SourceSchema == relation.Schema && k.SourceTable == relation.Name ||
                                             k.TargetSchema == relation.Schema && k.TargetTable == relation.Name))
            fkTable.Rows.Add(fk.Name, fk.SourceSchema + "." + fk.SourceTable, string.Join(", ", fk.SourceColumns),
                fk.TargetSchema + "." + fk.TargetTable, string.Join(", ", fk.TargetColumns));

        ct.ThrowIfCancellationRequested();
        if (targetPage is int rowPage)
        {
            var primaryKey = await active.PrimaryKey(relation, ct);
            var access = await active.EditAccess(relation, columns, primaryKey, ct);
            var rows = await active.BrowseRows(relation, primaryKey, rowPage, ct);
            ct.ThrowIfCancellationRequested();
            current = relation;
            currentColumns = columns;
            keys = primaryKey;
            rowEditAccess = access;
            ShowRows(rows, rowPage);
        }
        columnsGrid.Show(columnTable);
        indexesGrid.Show(indexes.Table);
        foreignKeysGrid.Show(fkTable);
    }

    void ShowRows(Db.TablePage result, int targetPage)
    {
        tablePartialProjection = result.PartialProjection;
        if (tablePartialProjection) rowEditAccess = default;
        tableHasNextPage = result.HasNext;
        page = targetPage;
        tableGrid.Show(result.Rows);
        pageSummary.Text = $"Page {page + 1} · {result.Rows.Rows.Count:N0} rows loaded · " +
            (result.Ordered ? "primary-key order" : "no readable primary key, so page order can vary");
        status.Text = "Table loaded · right-click a cell for inspection, filtering and foreign-key navigation";
    }

    async Task Browse(int targetPage, CancellationToken ct, bool returnToFirstPageIfEmpty = false)
    {
        var relation = current ?? throw new InvalidOperationException("Open a table from the explorer.");
        var active = Connected();
        var rows = await active.BrowseRows(relation, keys, targetPage, ct);
        if (returnToFirstPageIfEmpty && targetPage > 0 && rows.Rows.Rows.Count == 0)
        {
            targetPage = 0;
            rows = await active.BrowseRows(relation, keys, targetPage, ct);
        }
        ct.ThrowIfCancellationRequested();
        ShowRows(rows, targetPage);
    }
    async void PreviousClick(object sender, RoutedEventArgs e)
    {
        if (operation is not null || current is null || pendingChanges.Count > 0 || page == 0) return;
        await Work(ct => Browse(page - 1, ct), cancelledMessage: TableReadCancelled);
    }
    async void NextClick(object sender, RoutedEventArgs e)
    {
        if (operation is not null || current is null || pendingChanges.Count > 0 || !tableHasNextPage) return;
        await Work(ct => Browse(page + 1, ct), cancelledMessage: TableReadCancelled);
    }
    bool CanRefreshTableView => db is not null && current is not null && operation is null && !dialogOpen &&
        (tableSection != "Data" || pendingChanges.Count == 0);

    async void ReloadClick(object sender, RoutedEventArgs e)
    {
        if (!CanRefreshTableView || current is not { } relation) return;
        int? targetPage = pendingChanges.Count == 0 ? page : null;
        await Work(async ct =>
        {
            var updated = await Connected().FindReadableRelation(relation.Schema, relation.Name, ct);
            if (updated is null || !SameRelationIdentity(relation, updated))
            {
                await ReloadSchema(ct);
                status.Text = "The table changed or is no longer visible · schema refreshed";
                return;
            }
            await LoadTable(updated, targetPage, ct);
            tableOpened?.Invoke();
            if (targetPage is null) status.Text = $"{relation.Schema}.{relation.Name} metadata refreshed";
        }, cancelledMessage: TableReadCancelled);
    }
    async Task OpenTableDraft()
    {
        if (current is not { } relation) return;
        await Work(async ct => OpenSqlDraft(relation.Name, await Connected().TableDraft(relation, ct)));
    }
    async void FollowForeignKey(DataRow row, int column) =>
        await OpenReferenceDrafts(row, row.Table.Columns[column].ColumnName);

    async Task OpenReferenceDrafts(DataRow row, string? column = null)
    {
        if (operation is not null || dialogOpen || current is not { } relation || db is not { } active) return;
        if (queries.Count >= 30) { status.Text = "Close a SQL tab before opening another draft."; return; }
        var values = PendingChange.Snapshot(row);
        ReferenceDraftPage? page = null;
        await Work(async ct =>
        {
            var choices = await active.ReferenceDrafts(relation, values, column, ct);
            ct.ThrowIfCancellationRequested();
            page = choices;
        }, cancelledMessage: TableReadCancelled);
        if (page is null || !ReferenceEquals(db, active) || current != relation || dialogOpen) return;
        if (page.Choices.Count == 0)
        {
            status.Text = column is null ? "No readable outgoing foreign keys on this table." : "No readable foreign keys use this column.";
            return;
        }
        if (!page.Limited && page.Choices.All(choice => choice.Sql is null))
        {
            status.Text = "This row has a SQL NULL in each matching foreign key.";
            return;
        }

        var list = new ListView { SelectionMode = ListViewSelectionMode.Single, MinWidth = 360, MaxHeight = 320 };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(list, "Foreign-key lookups");
        foreach (var choice in page.Choices)
        {
            string target = choice.Sql is null ? $"{choice.Target} · NULL key" : choice.Target;
            var item = new ListViewItem { Content = Stack(Text(choice.Constraint, 14), Muted(target, 12)), Tag = choice, IsEnabled = choice.Sql is not null };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(item, $"{choice.Constraint}, {target}");
            list.Items.Add(item);
        }
        var panel = Stack(Muted("Choose a foreign key to open its SELECT statement for review.", 13));
        if (page.Limited) panel.Children.Add(Muted("Showing the first 100 foreign keys.", 12));
        panel.Children.Add(list);
        var dialog = StyleDialog(new ContentDialog
        {
            XamlRoot = root.XamlRoot, Title = "Follow foreign key", Content = panel,
            PrimaryButtonText = "Open SQL draft", CloseButtonText = "Cancel",
            IsPrimaryButtonEnabled = false, DefaultButton = ContentDialogButton.Close, RequestedTheme = root.RequestedTheme
        });
        list.SelectionChanged += (_, _) =>
            dialog.IsPrimaryButtonEnabled = list.SelectedItem is ListViewItem { Tag: ReferenceDraft { Sql: not null } };
        dialogOpen = true;
        ContentDialogResult answer;
        try { answer = await dialog.ShowAsync(); }
        finally { dialogOpen = false; }
        if (answer != ContentDialogResult.Primary || list.SelectedItem is not ListViewItem { Tag: ReferenceDraft { Sql: { } sql } choiceToOpen })
        {
            status.Text = "Foreign-key lookup dismissed.";
            return;
        }
        OpenSqlDraft("Reference / " + choiceToOpen.Target, sql);
        status.Text = "Foreign-key lookup opened in a new tab. Run when ready.";
    }
}







