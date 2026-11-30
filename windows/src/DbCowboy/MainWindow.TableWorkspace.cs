using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.System;

namespace DbCowboy;

/// <summary>
/// Tables: the open table's rows, structure, indexes, relations and overview. The table list is the sidebar;
/// the selected row is shown in the inspector.
/// </summary>
public sealed partial class MainWindow
{
    Action? tableOpened;
    Action<int>? selectTableView;
    Action<string>? restoreTableSection;
    string tableSection = "Data";

    FrameworkElement BuildTableWorkspace()
    {
        int selected = 0;
        string sizeNote = "";

        // ---- Object header ----
        var header = ObjectHeader("postgres");

        // ---- View switch and the tools that act on the loaded view ----
        var modes = new (string Label, string Name, string Description)[]
        {
            ("Data", "Rows", "View and edit loaded table rows"),
            ("Columns", "Structure", "Names, types, defaults and nullability"),
            ("Indexes", "Indexes", "Index definitions for this table"),
            ("Foreign keys", "Foreign keys", "Declared links to other tables"),
            ("Relationships", "Relations", "Follow linked tables in the diagram"),
            ("Overview", "Overview", "Storage, estimated rows and maintenance")
        };
        var views = new ViewSwitcher { UseSegments = true };
        foreach (var mode in modes) views.Items.Add(new ViewOption { Header = mode.Name });
        AutomationProperties.SetName(views, "Table views");
        ToolTipService.SetToolTip(views, "Alt+1 to Alt+6 switch views");
        var grids = new ResultGrid?[] { tableGrid, columnsGrid, indexesGrid, foreignKeysGrid, null, null };
        foreach (var grid in grids.OfType<ResultGrid>()) grid.NoRowsMessage = "No rows are available in this view.";

        var filterRows = ToolButton(Symbol.Filter, "Filter", (_, _) => grids[selected]?.FocusSearch(), "Find text in the loaded rows. Right-click a column header for a column filter.");
        AutomationProperties.SetName(filterRows, "Filter loaded rows");
        var sort = ToolButton(Symbol.Sort, "Sort", (sender, _) => grids[selected]?.ShowSortMenu((FrameworkElement)sender), "Sort the loaded rows. Database paging order is unchanged.");
        AutomationProperties.SetName(sort, "Sort loaded rows");
        var refresh = ToolButton(Symbol.Refresh, "Refresh", ReloadClick, "Read the current table view again");
        AutomationProperties.SetName(refresh, "Refresh table view");

        var more = new DropDownButton { Content = "More", Padding = new Thickness(12, 7, 10, 7), VerticalAlignment = VerticalAlignment.Center };
        AutomationProperties.SetName(more, "More table commands");
        var moreMenu = Fluent.Acrylic(new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight });
        more.Flyout = moreMenu;
        var export = new MenuFlyoutItem { Text = "Export this page…", Icon = new SymbolIcon(Symbol.Download) };
        export.Click += (_, _) => Export(tableGrid.VisibleTable);
        moreMenu.Items.Add(export);
        var openInSql = new MenuFlyoutItem { Text = "Query this table in SQL", Icon = new SymbolIcon(Symbol.Edit) };
        openInSql.Click += async (_, _) => await OpenTableDraft();
        moreMenu.Items.Add(openInSql);
        var followReference = new MenuFlyoutItem { Text = "Follow foreign key…", Icon = new SymbolIcon(Symbol.Link) };
        followReference.Click += async (_, _) =>
        {
            if (tableGrid.Selected is { } row) await OpenReferenceDrafts(row);
        };
        moreMenu.Opening += (_, _) => followReference.IsEnabled = selected == 0 && operation is null && tableGrid.Selected is not null;
        moreMenu.Items.Add(followReference);

        var viewBar = CommandRow([views], [filterRows, sort, refresh, more]);
        var viewNote = Muted("", 13);

        // ---- Data view: paging and staging over the grid, inside one card ----
        var previous = IconButton(Symbol.Back, "Previous page", PreviousClick);
        var next = IconButton(Symbol.Forward, "Next page", NextClick);
        pageSummary.VerticalAlignment = VerticalAlignment.Center; pageSummary.TextWrapping = TextWrapping.NoWrap;
        var insert = ToolButton(Symbol.Add, "Insert row", InsertRowClick, "Stage a new row. Nothing is written until you review and apply.");
        var edit = ToolButton(Symbol.Edit, "Edit row", EditRowClick, "Stage changes to the selected row");
        AutomationProperties.SetName(edit, "Stage edit");
        var delete = ToolButton(Symbol.Delete, "Delete rows", DeleteRowsClick, "Stage deletion of the selected rows");
        AutomationProperties.SetName(delete, "Stage delete");
        ToolTipService.SetToolTip(enableRowEdits, "Stage inserts, edits and deletes. Review and apply the batch to write to PostgreSQL.");
        var editBar = new Grid { ColumnSpacing = 12, Padding = new Thickness(10, 8, 12, 8) };
        editBar.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        editBar.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        var paging = Row(previous, next, pageSummary);
        var staging = Row(insert, edit, delete);
        editBar.Children.Add(paging); Grid.SetColumn(staging, 1); editBar.Children.Add(staging);

        // Keep the batch controls outside the row view so a catalog refresh cannot hide them.
        var editNote = Muted("", 13);
        editNote.VerticalAlignment = VerticalAlignment.Center;
        editNote.Margin = new Thickness(14, 4, 14, 8);
        changeSummary.VerticalAlignment = VerticalAlignment.Center; changeSummary.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
        var stagingStrip = CommandRow([changeSummary], [applyChangesButton!, discardChangesButton!]);
        stagingStrip.Padding = new Thickness(14, 8, 12, 8);
        var stagingBand = Themed(new Border { Child = stagingStrip, BorderThickness = new Thickness(0, 1, 0, 1) }, (band, dark) =>
        {
            if (HighContrast) { band.ClearValue(Border.BackgroundProperty); return; }
            band.BorderBrush = BrandUi.LineBrush(dark);
            band.Background = new SolidColorBrush(Brand.Fade(ToneColor(Tone.Accent, dark), 22));
        });

        var dataLayout = new Grid();
        foreach (var height in new[] { GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star) }) dataLayout.RowDefinitions.Add(new() { Height = height });
        dataLayout.Children.Add(editBar);
        Grid.SetRow(editNote, 1); dataLayout.Children.Add(editNote);
        Grid.SetRow(tableGrid, 2); dataLayout.Children.Add(tableGrid);

        var overviewContent = new ContentControl
        {
            HorizontalContentAlignment = HorizontalAlignment.Stretch,
            VerticalContentAlignment = VerticalAlignment.Top
        };
        var overview = Surface(new ScrollViewer
        {
            Content = overviewContent,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto
        }, 0);
        CancellationTokenSource? factsLoad = null;
        var surfaces = new FrameworkElement[] { Surface(dataLayout, 0), Surface(columnsGrid, 0), Surface(indexesGrid, 0),
            Surface(foreignKeysGrid, 0), Surface(relationships, 0), overview };
        var host = new Grid();
        foreach (var surface in surfaces) host.Children.Add(surface);

        // ---- Nothing open: one message and the next step, no toolbars ----
        var emptyHost = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Stretch };
        var emptyCard = Surface(emptyHost, 0);

        var workLayout = new Grid { RowSpacing = 12 };
        foreach (var height in new[] { GridLength.Auto, GridLength.Auto, new GridLength(1, GridUnitType.Star) }) workLayout.RowDefinitions.Add(new() { Height = height });
        workLayout.Children.Add(viewBar);
        Grid.SetRow(viewNote, 1); workLayout.Children.Add(viewNote);
        Grid.SetRow(host, 2); workLayout.Children.Add(host);
        var work = new Grid();
        work.Children.Add(workLayout); work.Children.Add(emptyCard);

        // Enables the staging buttons only when staging can succeed, and says why when it cannot.
        void RenderStaging()
        {
            bool isView = current?.Kind is "v" or "m";
            bool locked = enableRowEdits.IsChecked != true;
            enableRowEdits.IsEnabled = db is not null && operation is null;
            refresh.IsEnabled = CanRefreshTableView;
            bool canStage = operation is null && current != null && !isView && !locked;
            insert.IsEnabled = canStage && rowEditAccess.Insert;
            edit.IsEnabled = canStage && rowEditAccess.Update && tableGrid.Selected is not null;
            delete.IsEnabled = canStage && rowEditAccess.Delete && tableGrid.SelectedRows.Count > 0;
            bool canPage = current is not null && operation is null && pendingChanges.Count == 0;
            previous.IsEnabled = canPage && page > 0;
            next.IsEnabled = canPage && tableHasNextPage;
            editNote.Text = current == null ? ""
                : tablePartialProjection ? "Showing columns readable by this role. Staging row changes requires table-wide SELECT."
                : isView ? "Views are browsed here. Write to them with an explicit statement in SQL."
                : locked ? ""
                : rowEditAccess == default ? "The current connection cannot stage row changes for this table."
                : keys.Count == 0 ? "No primary key. You can stage inserts."
                : "";
            bool pending = pendingChanges.Count > 0;
            bool unavailable = StagedTargetUnavailable;
            applyChangesButton!.IsEnabled = discardChangesButton!.IsEnabled = pending && operation is null;
            applyChangesButton.Content = unavailable || locked ? "Review changes" : "Review & apply";
            ToolTipService.SetToolTip(applyChangesButton, unavailable ? "At least one staged table changed or is no longer visible." : null);
            editNote.Visibility = editNote.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            // While row edits are off the Read-only pill says so; the staging buttons appear once editing is on.
            staging.Visibility = locked ? Visibility.Collapsed : Visibility.Visible;
            stagingBand.Visibility = pending ? Visibility.Visible : Visibility.Collapsed;
        }

        void RenderView()
        {
            for (int i = 0; i < surfaces.Length; i++) surfaces[i].Visibility = i == selected ? Visibility.Visible : Visibility.Collapsed;
            relationships.Show(db, current, selected == 4);
            filterRows.IsEnabled = sort.IsEnabled = current != null && grids[selected] != null;
            // Filter and sort act on a grid; the relationship diagram has none, so they leave the bar.
            filterRows.Visibility = sort.Visibility = grids[selected] != null ? Visibility.Visible : Visibility.Collapsed;
            export.IsEnabled = openInSql.IsEnabled = current != null;
            viewNote.Text = selected switch
            {
                1 => $"{columnsGrid.Table?.Rows.Count ?? 0} columns · read-only catalog details",
                2 => $"{indexesGrid.Table?.Rows.Count ?? 0} indexes · scans and entries read are counted since statistics were last reset",
                3 => $"{foreignKeysGrid.Table?.Rows.Count ?? 0} foreign keys · incoming and outgoing links",
                4 => "Choose the selected table or its schema. Open a linked table to browse its rows.",
                _ => ""
            };
            viewNote.Visibility = viewNote.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            RenderStaging();
        }

        void Select(int index)
        {
            selected = Math.Clamp(index, 0, modes.Length - 1);
            var nextSection = modes[selected].Label;
            bool changed = tableSection != nextSection;
            tableSection = nextSection;
            if (current is { } relation) lastTable = (relation.Schema, relation.Name, nextSection);
            if (views.SelectedIndex != selected) views.SelectedIndex = selected;
            RenderView();
            ShowFacts();
            if (changed && current is not null) SaveWorkspaceSoon();
        }
        views.SelectionChanged += (_, _) => { if (views.SelectedIndex >= 0 && views.SelectedIndex != selected) Select(views.SelectedIndex); };

        void RenderHeader()
        {
            bool open = current != null;
            workLayout.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
            emptyCard.Visibility = open ? Visibility.Collapsed : Visibility.Visible;
            if (current is { } relation)
            {
                string kind = relation.Kind switch { "v" => "View", "m" => "Materialized view", "p" => "Partitioned table", "f" => "Foreign table", _ => "Table" };
                var facts = new List<string>();
                if (tableGrid.Table is { } loaded && page == 0 && !tableHasNextPage) facts.Add($"{loaded.Rows.Count:N0} {(loaded.Rows.Count == 1 ? "row" : "rows")}");
                else if (relation.Estimate >= 0) facts.Add($"about {relation.Estimate:N0} rows");
                if (sizeNote.Length > 0) facts.Add(sizeNote);
                if (!tablePartialProjection && relation.Kind is not ("v" or "m") && keys.Count == 0) facts.Add("no primary key");
                header.Set($"{db?.Profile.Database} / {relation.Schema}", relation.Name, kind, string.Join(" · ", facts), tone: relation.Kind is "v" or "m" ? Tone.Accent : Tone.Neutral);
                return;
            }
            if (db == null)
            {
                header.Set("", "Tables", null, "Not connected");
                emptyHost.Content = EmptyState("10-offline", "No database connected", "Connect to PostgreSQL and its tables will be listed in the sidebar.", PrimaryButton("New connection", NewConnectionClick));
            }
            else if (relations.Count == 0)
            {
                header.Set(db.Profile.Database, "Tables", null, "No tables or views visible to this role");
                emptyHost.Content = EmptyState("07-empty-search", "Nothing to browse yet", "This role cannot see any tables or views in this database. Create one in SQL, then refresh the schema.", Button("Open SQL", (_, _) => Navigate("Query"), true), Button("Refresh schema", RefreshClick));
            }
            else
            {
                header.Set(db.Profile.Database, "Tables", null, $"{relations.Count:N0} tables and views");
                emptyHost.Content = EmptyState("07-empty-search", "Nothing selected", "Choose a table in the sidebar to browse its rows, structure, indexes and relations.");
            }
        }

        // ---- Inspector: the selected row, one fact per column ----
        var rowInspector = new StackPanel();
        void RenderRowInspector()
        {
            rowInspector.Children.Clear();
            if (current is not { } relation)
            {
                rowInspector.Children.Add(InspectorHeading("Row", "Nothing selected", "Open a table, then select a row to see each value here."));
                return;
            }
            if (selected != 0 || tableGrid.Selected is not { } row)
            {
                rowInspector.Children.Add(InspectorHeading(relation.Kind is "v" or "m" ? "View" : "Table", relation.Name, $"{relation.Schema} · {currentColumns.Count(c => c.Readable)} columns"));
                var columnsShown = currentColumns.Where(c => c.Readable).Take(24).ToList();
                for (int i = 0; i < columnsShown.Count; i++)
                    rowInspector.Children.Add(Fact(columnsShown[i].Name, columnsShown[i].Type + (keys.Contains(columnsShown[i].Name) ? " · primary key" : "") + (columnsShown[i].Nullable ? "" : " · not null"), mono: true, last: i == columnsShown.Count - 1));
                return;
            }
            string id = keys.Count > 0 && row.Table.Columns.Contains(keys[0]) ? Convert.ToString(row[keys[0]]) ?? "" : "";
            rowInspector.Children.Add(InspectorHeading("Row", id.Length > 0 ? $"{relation.Name} {id}" : relation.Name, $"Selected from {tableGrid.Table?.Rows.Count ?? 0:N0} rows"));
            var columns = row.Table.Columns.Cast<System.Data.DataColumn>().Take(40).ToList();
            for (int i = 0; i < columns.Count; i++)
            {
                var info = currentColumns.FirstOrDefault(c => c.Name == columns[i].ColumnName);
                string type = info?.Type ?? "";
                var link = foreignKeys.FirstOrDefault(k => k.SourceSchema == relation.Schema && k.SourceTable == relation.Name && k.SourceColumns.Contains(columns[i].ColumnName));
                if (link is not null) type = "→ " + link.TargetTable + "." + string.Join(", ", link.TargetColumns);
                var value = row[columns[i]] == DBNull.Value ? "NULL" : Convert.ToString(row[columns[i]]) ?? "";
                bool mono = info?.Type is { } t && (t.Contains("int") || t.Contains("numeric") || t.Contains("date") || t.Contains("time") || t.Contains("uuid") || t is "real" or "double precision");
                rowInspector.Children.Add(Fact(columns[i].ColumnName + (type.Length > 0 ? " · " + type : ""), value, mono, i == columns.Count - 1));
            }
            var actions = new WrapRow([
                Button("Copy as JSON", (_, _) => CopyRow(row)),
                Button("Follow foreign key", async (_, _) => await OpenReferenceDrafts(row))
            ]) { Margin = new Thickness(0, 10, 0, 0) };
            rowInspector.Children.Add(actions);
        }
        inspectors["Table"] = rowInspector;

        // ---- Size and maintenance facts for the open table, straight from the catalog ----
        void ShowFacts() { }
        void SetOverviewMessage(string message) => overviewContent.Content = new Border
        {
            Padding = new Thickness(16),
            Child = Muted(message, 13)
        };
        async Task LoadFacts()
        {
            factsLoad?.Cancel(); factsLoad?.Dispose(); factsLoad = new();
            var ct = factsLoad.Token;
            var relation = current; var active = db;
            sizeNote = "";
            if (relation is null || active is null) { SetOverviewMessage("Open a relation to see its overview."); return; }
            if (relation.Kind is "v" or "f")
            {
                SetOverviewMessage(relation.Kind == "v" ? "Views have no local storage or maintenance statistics."
                    : "This foreign table stores its data on another server.");
                return;
            }
            SetOverviewMessage("Loading storage and maintenance statistics…");
            try
            {
                using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
                timeout.CancelAfter(TimeSpan.FromSeconds(15));
                var facts = await active.TableFacts(relation, timeout.Token);
                if (ct.IsCancellationRequested || !ReferenceEquals(active, db) || current?.Qualified != relation.Qualified) return;
                if (facts is null) { SetOverviewMessage("This relation is no longer available."); return; }
                var scope = relation.Kind == "p"
                    ? $"Statistics cover {facts.StorageRelations:N0} leaf {(facts.StorageRelations == 1 ? "partition" : "partitions")}."
                    : "Row estimates and maintenance times are reported by PostgreSQL.";
                string LiveRows() => facts.LiveRows?.ToString("N0") ?? "Unavailable";
                string DeadRows() => facts.DeadRows?.ToString("N0") ?? "Unavailable";
                (string Label, string Value, string Tip)[] storage =
                [
                    ("Total size", facts.TotalSize, "Table data, TOAST and every index."),
                    ("Table data", facts.TableSize, "The table itself with its TOAST data, without indexes."),
                    ("Indexes", $"{facts.Indexes:N0} · {facts.IndexSize}", "Index count and combined size for the storage relations.")
                ];
                (string Label, string Value, string Tip)[] maintenance =
                [
                    ("Estimated live rows", LiveRows(), "The estimated live row count reported by PostgreSQL."),
                    ("Estimated dead rows", DeadRows(), "The estimated dead row count reported by PostgreSQL."),
                    ("Last analyzed", facts.LastAnalyzed ?? "Unavailable", "Latest recorded manual or automatic analyze."),
                    ("Last vacuumed", facts.LastVacuumed ?? "Unavailable", "Latest recorded manual or automatic vacuum.")
                ];
                var details = Stack(Muted(scope, 13), Eyebrow("Storage"), StatStrip(storage),
                    Eyebrow("Rows and maintenance"), StatStrip(maintenance));
                details.Padding = new Thickness(16);
                overviewContent.Content = details;
                sizeNote = facts.TotalSize;
                RenderHeader();
            }
            // The strip is supplementary: a role that may not read the statistics still browses the table.
            catch
            {
                if (!ct.IsCancellationRequested && ReferenceEquals(active, db) && current?.Qualified == relation.Qualified)
                    SetOverviewMessage("Storage and maintenance statistics are unavailable for this relation.");
            }
        }

        var layout = new Grid { RowSpacing = 16 };
        layout.RowDefinitions.Add(new() { Height = GridLength.Auto });
        layout.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        layout.RowDefinitions.Add(new() { Height = GridLength.Auto });
        layout.Children.Add(header.Root);
        Grid.SetRow(work, 1); layout.Children.Add(work);
        Grid.SetRow(stagingBand, 2); layout.Children.Add(stagingBand);

        for (int i = 0; i < modes.Length; i++)
        {
            int index = i;
            var shortcut = new KeyboardAccelerator { Key = (VirtualKey)((int)VirtualKey.Number1 + i), Modifiers = VirtualKeyModifiers.Menu, ScopeOwner = layout };
            shortcut.Invoked += (_, e) => { if (current == null) return; Select(index); views.FocusSelector(); e.Handled = true; };
            layout.KeyboardAccelerators.Add(shortcut);
        }

        string? opened = null;
        tableOpened = () =>
        {
            relationships.Invalidate();
            string? key = current?.Qualified;
            if (key != opened) selected = 0;
            opened = key;
            tableGrid.ColumnTypes = name => currentColumns.FirstOrDefault(c => c.Name == name) is { } column
                ? column.Type + (keys.Contains(name) ? " · PK" : foreignKeys.Any(k => k.SourceSchema == current?.Schema && k.SourceTable == current?.Name && k.SourceColumns.Contains(name)) ? " · FK" : "")
                : null;
            RenderHeader(); Select(selected); _ = LoadFacts(); RenderRowInspector(); RenderPostgresSidebar(); RenderTabs();
        };
        selectTableView = index => { Select(index); };
        restoreTableSection = saved =>
        {
            int index = Array.FindIndex(modes, mode => mode.Label == saved);
            selectTableView?.Invoke(Math.Max(0, index));
        };
        refreshTableChrome = () => { RenderHeader(); RenderStaging(); RenderRowInspector(); };
        tableGrid.SelectionChanged += RenderStaging;
        tableGrid.SelectionChanged += RenderRowInspector;
        views.SelectionChanged += (_, _) => RenderRowInspector();
        void OnEditModeChanged(object sender, RoutedEventArgs args)
        {
            tableGrid.ClearSelection();
            RenderStaging();
        }
        enableRowEdits.Checked += OnEditModeChanged;
        enableRowEdits.Unchecked += OnEditModeChanged;
        tableGrid.ViewChanged += RenderStaging;
        RenderHeader(); Select(0); RenderRowInspector();
        return layout;
    }
}
