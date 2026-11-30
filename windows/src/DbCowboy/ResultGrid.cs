using System.Data;
using System.Globalization;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Windows.ApplicationModel.DataTransfer;
namespace DbCowboy;

public sealed class ResultGrid : Grid
{
    readonly ListView list = new() { SelectionMode = ListViewSelectionMode.Extended };
    readonly StackPanel headers = new() { Orientation = Orientation.Horizontal };
    readonly TextBox search = new() { PlaceholderText = "Find in loaded rows…", Width = 230 };
    readonly TextBlock summary = BrandUi.MutedText("", 12);
    readonly TextBlock hints = BrandUi.MutedText("∅ is SQL NULL  ·  click a header to sort, right-click it to filter  ·  Ctrl+C copies selected rows", 12);
    // The empty state: optional Rowdy art, a heading, and one line saying what to do next.
    readonly Image emptyArt = new() { Width = 116, Height = 116, Stretch = Stretch.Uniform, Visibility = Visibility.Collapsed };
    readonly TextBlock emptyTitle = new() { FontSize = 20, FontWeight = Microsoft.UI.Text.FontWeights.Bold, FontFamily = new FontFamily("ms-appx:///Assets/Manrope.ttf#Manrope"), TextAlignment = TextAlignment.Center, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
    readonly TextBlock empty = BrandUi.MutedText("Run a query to see your data here.", 14);
    readonly StackPanel emptyPanel = new() { Spacing = 8, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(24), MaxWidth = 460 };
    readonly FrameworkElement toolsRow, footerRow;
    string initialMessage = "Run a query to see your data here.";
    string initialTitle = "";
    string? initialArt;
    public string InitialMessage { get => initialMessage; set { initialMessage = value; if (Table == null) ShowEmpty(true, value); } }
    /// <summary>Heading shown above <see cref="InitialMessage"/> before any data has been loaded.</summary>
    public string InitialTitle { get => initialTitle; set { initialTitle = value; if (Table == null) ShowEmpty(true, initialMessage); } }
    /// <summary>Name of a Rowdy pose shown before any data has been loaded.</summary>
    public string? InitialArt { get => initialArt; set { initialArt = value; if (Table == null) ShowEmpty(true, initialMessage); } }
    public string NoRowsMessage { get; set; } = "No rows returned. Your query completed successfully.";
    /// <summary>The type line under a column name in the header (for example "int4 · PK"), or null for none.</summary>
    public Func<string, string?>? ColumnTypes { get; set; }
    readonly Dictionary<int, double> widths = [];
    readonly Dictionary<int, string> columnFilters = [];
    int sortColumn = -1; bool descending;
    public DataTable? Table { get; private set; }
    public DataRow? Selected => list.SelectedItem is RowModel r ? r.Row : null;
    public IReadOnlyList<DataRow> SelectedRows => list.SelectedItems.OfType<RowModel>().Select(x => x.Row).ToList();
    internal void ClearSelection() => list.SelectedItems.Clear();
    public event Action<DataRow, int>? Inspect;
    public event Action<DataRow, int>? FollowReference;
    public event Action? SelectionChanged;
    public event Action? ViewChanged;
    internal void InspectValue(DataRow row, int column) => Inspect?.Invoke(row, column);
    public DataTable VisibleTable { get { var table = Table?.Clone() ?? new(); foreach (var model in list.Items.OfType<RowModel>()) table.ImportRow(model.Row); return table; } }
    [Microsoft.UI.Xaml.Data.Bindable]
    public sealed class RowModel(DataRow row)
    {
        public DataRow Row { get; } = row; public string[] Values { get; } = row.ItemArray.Select(v => v == DBNull.Value ? "∅" : Convert.ToString(v) ?? "").ToArray();
        /// <summary>The list item's accessible name: the first columns as "name: value", not the type name.</summary>
        public override string ToString() => string.Join(", ", Values.Take(6).Select((v, i) => $"{Row.Table.Columns[i].ColumnName}: {(v == "∅" ? "NULL" : v.Length > 80 ? v[..80] + "…" : v)}")) + (Values.Length > 6 ? $", and {Values.Length - 6} more columns" : "");
    }
    public ResultGrid()
    {
        RowSpacing = 0;
        RowDefinitions.Add(new() { Height = GridLength.Auto }); RowDefinitions.Add(new() { Height = GridLength.Auto }); RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) }); RowDefinitions.Add(new() { Height = GridLength.Auto });
        list.ItemContainerStyle = new Style(typeof(ListViewItem)) { Setters = { new Setter(Control.MinHeightProperty, 40d), new Setter(Control.PaddingProperty, new Thickness(0)), new Setter(FrameworkElement.MarginProperty, new Thickness(0)), new Setter(Control.CornerRadiusProperty, new CornerRadius(0)), new Setter(Control.HorizontalContentAlignmentProperty, HorizontalAlignment.Stretch) } };
        // The Trail Map grid: white rows on hairlines, the selected row tinted with a teal bar on its left edge.
        BrandUi.Themed(this, (grid, dark) =>
        {
            string[] keys = ["ListViewItemBackgroundSelected", "ListViewItemBackgroundSelectedPointerOver", "ListViewItemBackgroundSelectedPressed", "ListViewItemBackgroundPointerOver", "ListViewItemSelectionIndicatorBrush", "ListViewItemSelectionIndicatorPointerOverBrush", "ListViewItemSelectionIndicatorPressedBrush"];
            if (BrandUi.HighContrast) { foreach (var key in keys) list.Resources.Remove(key); grid.ClearValue(Panel.BackgroundProperty); return; }
            var t = Trail.Of(dark);
            BrandUi.SetBrush(list.Resources, "ListViewItemBackgroundSelected", t.Selected);
            BrandUi.SetBrush(list.Resources, "ListViewItemBackgroundSelectedPointerOver", t.Selected);
            BrandUi.SetBrush(list.Resources, "ListViewItemBackgroundSelectedPressed", t.Selected);
            BrandUi.SetBrush(list.Resources, "ListViewItemBackgroundPointerOver", dark ? t.Hover : Windows.UI.Color.FromArgb(255, 0xFA, 0xF8, 0xF3));
            foreach (var key in keys.Where(k => k.Contains("Indicator"))) BrandUi.SetBrush(list.Resources, key, t.Ok);
            grid.Background = new SolidColorBrush(t.Surface);
            BrandUi.PaintListItems(list, t.Selected, dark ? t.Hover : Windows.UI.Color.FromArgb(255, 0xFA, 0xF8, 0xF3));
            if (Table is not null) BuildColumns();
        });
        var tools = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Margin = new Thickness(12, 10, 12, 10) };
        var clear = new Button { Content = "Clear filters", Padding = new Thickness(10, 6, 10, 6) }; ToolTipService.SetToolTip(clear, "Remove the search text and every column filter"); clear.Click += (_, _) => { columnFilters.Clear(); search.Text = ""; Apply(); };
        var copy = new Button { Content = "Copy selection", Padding = new Thickness(10, 6, 10, 6) }; ToolTipService.SetToolTip(copy, "Copy the selected rows with their column names (Ctrl+C)"); copy.Click += (_, _) => CopySelection();
        tools.Children.Add(search); tools.Children.Add(clear); tools.Children.Add(copy);
        toolsRow = new ScrollViewer { Content=tools,HorizontalScrollBarVisibility=ScrollBarVisibility.Auto,VerticalScrollBarVisibility=ScrollBarVisibility.Disabled };
        Children.Add(toolsRow);
        AutomationProperties.SetName(search, "Search loaded result rows");
        AutomationProperties.SetName(list, "Result rows");
        var head = new ScrollViewer { Content = headers, HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled };
        var headFrame = BrandUi.Themed(new Border { Child = head, BorderThickness = new Thickness(0, 0, 0, 1) }, (b, dark) => { b.BorderBrush = BrandUi.HighContrast ? null : BrandUi.LineBrush(dark); b.Background = BrandUi.HighContrast ? null : BrandUi.HeaderBrush(dark); });
        SetRow(headFrame, 1); Children.Add(headFrame);
        var body = new ScrollViewer { Content = list, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Disabled }; SetRow(body, 2); Children.Add(body);
        empty.TextAlignment = TextAlignment.Center; empty.HorizontalAlignment = HorizontalAlignment.Center;
        emptyPanel.Children.Add(emptyArt); emptyPanel.Children.Add(emptyTitle); emptyPanel.Children.Add(empty);
        AutomationProperties.SetAccessibilityView(emptyArt, Microsoft.UI.Xaml.Automation.Peers.AccessibilityView.Raw);
        SetRow(emptyPanel, 2); Children.Add(emptyPanel);
        // A short results pane keeps the message and lets the art step aside instead of clipping it to a pair of boots.
        SizeChanged += (_, _) => FitEmptyArt();
        body.ViewChanged += (_, _) => head.ChangeView(body.HorizontalOffset, null, null, true); 
        // Footer: the row count on the left, the standing hints on the right, under a hairline.
        var footer = new Grid { ColumnSpacing = 16, Padding = new Thickness(14, 7, 14, 8) };
        footer.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); footer.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        summary.TextWrapping = hints.TextWrapping = TextWrapping.NoWrap; hints.TextTrimming = TextTrimming.CharacterEllipsis; hints.HorizontalAlignment = HorizontalAlignment.Right;
        footer.Children.Add(summary); SetColumn(hints, 1); footer.Children.Add(hints);
        footerRow = BrandUi.Themed(new Border { Child = footer, BorderThickness = new Thickness(0, 1, 0, 0) }, (rule, dark) => rule.BorderBrush = BrandUi.HighContrast ? null : BrandUi.LineBrush(dark));
        SetRow(footerRow, 3); Children.Add(footerRow);
        ShowEmpty(true, initialMessage);
        search.TextChanged += (_, _) => Apply();
        list.SelectionChanged += (_, e) =>
        {
            foreach (var item in e.AddedItems.Concat(e.RemovedItems))
                if (list.ContainerFromItem(item) is ListViewItem container) PaintRow(container);
            SelectionChanged?.Invoke();
        };
        list.ContainerContentChanging += (_, e) => { if (!e.InRecycleQueue && e.ItemContainer is ListViewItem container) e.RegisterUpdateCallback((_, args) => PaintRow((ListViewItem)args.ItemContainer)); };
        list.DoubleTapped += (_, e) => { if (CellAt(e.OriginalSource as DependencyObject) is { } cell) InspectValue(cell.Row, cell.Column); };
        list.RightTapped += (_, e) =>
        {
            if (CellAt(e.OriginalSource as DependencyObject) is not { } cell) return;
            var menu = Fluent.Acrylic(new MenuFlyout());
            void Item(string label, Action action) { var item = new MenuFlyoutItem { Text = label }; item.Click += (_, _) => action(); menu.Items.Add(item); }
            if (Inspect is not null) Item("Inspect cell", () => InspectValue(cell.Row, cell.Column));
            Item("Copy cell", () => ClipboardText(cell.Row[cell.Column] == DBNull.Value ? "NULL" : (string)cell.Row[cell.Column]));
            Item("Filter to this value", () => { columnFilters[cell.Column] = cell.Row[cell.Column] == DBNull.Value ? "@NULL" : "=" + (string)cell.Row[cell.Column]; Apply(); });
            if (FollowReference is not null) Item("Follow foreign key", () => FollowReference?.Invoke(cell.Row, cell.Column));
            menu.ShowAt(list, e.GetPosition(list)); e.Handled = true;
        };
        var copyKey = new Microsoft.UI.Xaml.Input.KeyboardAccelerator { Key = Windows.System.VirtualKey.C, Modifiers = Windows.System.VirtualKeyModifiers.Control }; copyKey.Invoked += (_, e) => { CopySelection(); e.Handled = true; }; list.KeyboardAccelerators.Add(copyKey);
    }
    (DataRow Row, int Column)? CellAt(DependencyObject? element)
    {
        int? column = null;
        while (element != null)
        {
            if (element is TextBlock { Tag: string tag } && int.TryParse(tag, out int index)) column = index;
            if (element is ListViewItem { Content: RowModel row } && column.HasValue) return (row.Row, column.Value);
            element = VisualTreeHelper.GetParent(element);
        }
        return null;
    }
    public void Show(DataTable data)
    {
        bool sameColumns = Table != null && Table.Columns.Cast<DataColumn>().Select(c => c.ColumnName).SequenceEqual(data.Columns.Cast<DataColumn>().Select(c => c.ColumnName));
        if (!sameColumns) { widths.Clear(); columnFilters.Clear(); sortColumn = -1; search.Text = ""; }
        Table = data; BuildColumns(); Apply();
    }
    public void FocusSearch() => search.Focus(FocusState.Keyboard);
    public void ShowSortMenu(FrameworkElement anchor)
    {
        if(Table==null)return;
        var menu=Fluent.Acrylic(new MenuFlyout());
        var reset=new MenuFlyoutItem {Text="Original loaded order"};
        reset.Click+=(_,_)=>{sortColumn=-1;BuildColumns();Apply();};menu.Items.Add(reset);
        menu.Items.Add(new MenuFlyoutSeparator());
        for(int i=0;i<Table.Columns.Count;i++)
        {
            int column=i;
            var options=new MenuFlyoutSubItem {Text=Table.Columns[i].ColumnName};
            foreach(bool reverse in new[]{false,true})
            {
                var item=new ToggleMenuFlyoutItem {Text=reverse?"Descending":"Ascending",IsChecked=sortColumn==column&&descending==reverse};
                item.Click+=(_,_)=>{sortColumn=column;descending=reverse;BuildColumns();Apply();};options.Items.Add(item);
            }
            menu.Items.Add(options);
        }
        menu.ShowAt(anchor);
    }
    void BuildColumns()
    {
        if (Table == null) return; headers.Children.Clear();
        for (int i = 0; i < Table.Columns.Count; i++)
        {
            int col = i; double width = widths.GetValueOrDefault(i, Math.Clamp(Table.Columns[i].ColumnName.Length * 8 + 70, 140, 260)); widths[i] = width;
            var header = BrandUi.Themed(new Grid { Width = width, Height = 44 }, (cell, dark) => cell.Background = BrandUi.HighContrast ? null : BrandUi.HeaderBrush(dark));
            var columnName = new TextBlock { Text = Table.Columns[i].ColumnName + (sortColumn == i ? descending ? " ↓" : " ↑" : ""), FontWeight = Microsoft.UI.Text.FontWeights.Bold, FontSize = 13, TextTrimming = TextTrimming.CharacterEllipsis };
            var headerText = new StackPanel { Spacing = 1, VerticalAlignment = VerticalAlignment.Center };
            headerText.Children.Add(columnName);
            if (ColumnTypes?.Invoke(Table.Columns[i].ColumnName) is { Length: > 0 } typeText)
                headerText.Children.Add(BrandUi.Themed(new TextBlock { Text = typeText, FontFamily = Trail.Mono, FontSize = 11, TextTrimming = TextTrimming.CharacterEllipsis },
                    (label, dark) => { if (BrandUi.HighContrast) label.ClearValue(TextBlock.ForegroundProperty); else label.Foreground = new SolidColorBrush(Trail.Of(dark).Ink3); }));
            var button = new Button { Content = headerText, HorizontalAlignment = HorizontalAlignment.Stretch, VerticalAlignment = VerticalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Left, Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent), BorderThickness = new Thickness(0), Padding = new Thickness(14, 0, 14, 0), CornerRadius = new CornerRadius(0) };
            BrandUi.SetBrush(button.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
            ToolTipService.SetToolTip(button, "Click to sort · right-click (or Shift+F10) to filter · drag the right edge to resize");
            // Spoken without the arrow glyph; ContextRequested below also opens the filter from the keyboard.
            AutomationProperties.SetName(button, Table.Columns[i].ColumnName + (sortColumn == i ? descending ? ", sorted descending" : ", sorted ascending" : "") + (columnFilters.ContainsKey(i) ? ", filtered" : ""));
            button.Click += (_, _) => { descending = sortColumn == col && !descending; sortColumn = col; BuildColumns(); Apply(); };
            button.ContextRequested += (_, e) => { var input = new TextBox { Header = "Contains (or =exact / @NULL)", Text = columnFilters.GetValueOrDefault(col, ""), MinWidth = 240 }; var apply = new Button { Content = "Apply column filter", Margin = new Thickness(0, 10, 0, 0) }; var panel = new StackPanel(); panel.Children.Add(input); panel.Children.Add(apply); var flyout = Fluent.Acrylic(new Flyout { Content = panel }); apply.Click += (_, _) => { if (input.Text.Length == 0) columnFilters.Remove(col); else columnFilters[col] = input.Text; Apply(); flyout.Hide(); }; flyout.ShowAt(button); e.Handled = true; };
            header.Children.Add(button); var grip = new Thumb { Width = 7, HorizontalAlignment = HorizontalAlignment.Right, Opacity = .2 }; AutomationProperties.SetName(grip, "Resize column " + Table!.Columns[col].ColumnName); ToolTipService.SetToolTip(grip, "Drag to resize"); grip.DragDelta += (_, e) => { widths[col] = Math.Clamp(widths[col] + e.HorizontalChange, 70, 800); header.Width = widths[col]; }; grip.DragCompleted += (_, _) => BuildColumns(); header.Children.Add(grip); headers.Children.Add(header);
        }
        bool dark = ActualTheme == ElementTheme.Dark;
        var rule = Trail.Of(dark).RowLine;
        string ruleHex = $"#{rule.R:X2}{rule.G:X2}{rule.B:X2}";
        monoColumns = Enumerable.Range(0, Table.Columns.Count).Select(MonoColumn).ToArray();
        pillColumns = Enumerable.Range(0, Table.Columns.Count).Select(c => !monoColumns[c] && Table.Columns[c].ColumnName.ToLowerInvariant() is "status" or "state").ToArray();
        string Cell(int i)
        {
            string width = widths[i].ToString(CultureInfo.InvariantCulture);
            string font = monoColumns[i] ? "FontFamily=\"Cascadia Mono, Consolas\" FontSize=\"12.5\"" : "FontFamily=\"ms-appx:///Assets/Manrope.ttf#Manrope\" FontSize=\"13.5\"";
            if (pillColumns[i])
                return $"<Border Width=\"{width}\" Padding=\"14,0\"><Border Tag=\"pill\" HorizontalAlignment=\"Left\" VerticalAlignment=\"Center\" CornerRadius=\"11\" Padding=\"9,3,9,4\"><TextBlock Tag=\"{i}\" Text=\"{{Binding Values[{i}]}}\" FontFamily=\"ms-appx:///Assets/Manrope.ttf#Manrope\" FontSize=\"12\" FontWeight=\"SemiBold\" TextTrimming=\"CharacterEllipsis\" MaxLines=\"1\"/></Border></Border>";
            return $"<TextBlock Tag=\"{i}\" Text=\"{{Binding Values[{i}]}}\" Width=\"{width}\" Padding=\"14,0\" VerticalAlignment=\"Center\" {font} TextTrimming=\"CharacterEllipsis\" MaxLines=\"1\"/>";
        }
        string cells = string.Join("", Enumerable.Range(0, Table.Columns.Count).Select(Cell));
        // Each row: a 3px bar on the left edge (teal while selected), then the cells, over a hairline.
        list.ItemTemplate = (DataTemplate)Microsoft.UI.Xaml.Markup.XamlReader.Load("<DataTemplate xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\"><Grid Height=\"40\" BorderThickness=\"0,0,0,1\" BorderBrush=\"" + ruleHex + "\"><StackPanel Orientation=\"Horizontal\">" + cells + "</StackPanel><Border Tag=\"bar\" Width=\"3\" HorizontalAlignment=\"Left\"/></Grid></DataTemplate>"); list.MinWidth = widths.Values.Sum();
    }
    void Apply()
    {
        if (Table == null) return; IEnumerable<DataRow> rows = Table.Rows.Cast<DataRow>(); string find = search.Text.Trim();
        if (find.Length > 0) rows = rows.Where(r => r.ItemArray.Any(v => v != DBNull.Value && Convert.ToString(v)!.Contains(find, StringComparison.OrdinalIgnoreCase)));
        foreach (var (col, filter) in columnFilters) rows = rows.Where(r => filter == "@NULL" ? r[col] == DBNull.Value : r[col] != DBNull.Value && (filter.StartsWith('=') ? (string)r[col] == filter[1..] : ((string)r[col]).Contains(filter, StringComparison.OrdinalIgnoreCase)));
        if (sortColumn >= 0)
            rows = descending ? rows.OrderByDescending(r => ResultValueOrder.From(r[sortColumn])) : rows.OrderBy(r => ResultValueOrder.From(r[sortColumn]));
        var materialized = rows.Select(r => new RowModel(r)).ToList(); list.ItemsSource = materialized;
        ShowEmpty(materialized.Count == 0, Table.Rows.Count == 0 ? NoRowsMessage : "No loaded rows match these filters.");
        summary.Text = $"{materialized.Count:N0} of {Table.Rows.Count:N0} loaded rows  ·  {Table.Columns.Count} columns"; ViewChanged?.Invoke();
    }
    bool[] monoColumns = [], pillColumns = [];

    /// <summary>Numbers, dates and times, uuids and keys are set in mono; ordinary text in Manrope.</summary>
    bool MonoColumn(int column)
    {
        if (Table is null) return true;
        string name = Table.Columns[column].ColumnName.ToLowerInvariant();
        string hint = (ColumnTypes?.Invoke(Table.Columns[column].ColumnName) ?? "").ToLowerInvariant();
        if (name is "id" or "uuid" or "oid" || name.EndsWith("_id") || hint.Contains("pk") || hint.Contains("fk")) return true;
        string[] mono = ["int", "numeric", "decimal", "real", "double", "float", "serial", "money", "date", "time", "uuid", "oid", "interval", "bit", "inet", "bytea"];
        if (hint.Length > 0) return mono.Any(hint.Contains);
        var values = Table.Rows.Cast<DataRow>().Select(r => r[column]).Where(v => v != DBNull.Value).Select(v => Convert.ToString(v, CultureInfo.InvariantCulture) ?? "").Take(50).ToList();
        if (values.Count == 0) return false;
        return values.All(v => double.TryParse(v, NumberStyles.Float, CultureInfo.InvariantCulture, out _) || Guid.TryParse(v, out _) ||
            System.Text.RegularExpressions.Regex.IsMatch(v, @"^\d{4}-\d{2}-\d{2}([ T]\d{2}:\d{2}(:\d{2})?.*)?$"));
    }

    /// <summary>Paints the selection bar and the status pills of one realized row.</summary>
    void PaintRow(ListViewItem container)
    {
        if (container.ContentTemplateRoot is not Grid root || container.Content is not RowModel model) return;
        bool dark = ActualTheme == ElementTheme.Dark;
        foreach (var child in root.Children.OfType<Border>().Where(b => Equals(b.Tag, "bar")))
            child.Background = BrandUi.HighContrast || !container.IsSelected ? null : new SolidColorBrush(Trail.Of(dark).Ok);
        if (!pillColumns.Any(p => p) || root.Children.OfType<StackPanel>().FirstOrDefault() is not { } cells) return;
        foreach (var outer in cells.Children.OfType<Border>())
            if (outer.Child is Border { Tag: "pill", Child: TextBlock { Tag: string tag } text } pill && int.TryParse(tag, out int column) && column < model.Values.Length)
            {
                string value = model.Values[column];
                pill.Visibility = value is "" or "∅" ? Visibility.Collapsed : Visibility.Visible;
                if (BrandUi.HighContrast) { pill.BorderThickness = new Thickness(1); pill.BorderBrush = text.Foreground; continue; }
                var (back, ink) = StatusColors(value, dark);
                pill.Background = new SolidColorBrush(back); text.Foreground = new SolidColorBrush(ink);
            }
    }

    static (Windows.UI.Color Back, Windows.UI.Color Ink) StatusColors(string value, bool dark)
    {
        static Windows.UI.Color C(int rgb) => SurveyPalette.Color(rgb);
        var t = Trail.Of(dark);
        return value.Trim().ToLowerInvariant() switch
        {
            "ready" => dark ? (C(0x3A2418), C(0xF3C2A6)) : (C(0xFBEBDD), C(0x8A3A12)),
            "in transit" => dark ? (C(0x1C2A38), C(0xA9C2DB)) : (C(0xE6ECF2), C(0x2F4A63)),
            "delivered" => dark ? (C(0x142E25), C(0x8FDCC0)) : (C(0xE3F0EA), C(0x17604F)),
            _ => (t.Track, t.Ink2)
        };
    }

    public static int Compare(object left, object right) => ResultValueOrder.From(left).CompareTo(ResultValueOrder.From(right));
    static void ClipboardText(string text) { var data = new DataPackage(); data.SetText(text); SafeClipboard.Set(data); }
    void CopySelection() { if (Table == null || SelectedRows.Count == 0) return; ClipboardText(string.Join('\t', Table.Columns.Cast<DataColumn>().Select(c => c.ColumnName)) + "\r\n" + string.Join("\r\n", SelectedRows.Select(r => string.Join('\t', r.ItemArray.Select(v => v == DBNull.Value ? "NULL" : Convert.ToString(v)))))); }
    public void Clear() { Table = null; headers.Children.Clear(); list.ItemsSource = null; summary.Text = ""; ShowEmpty(true, initialMessage); }

    bool artWanted;
    void FitEmptyArt() => emptyArt.Visibility = artWanted && ActualHeight is 0 or > 250 ? Visibility.Visible : Visibility.Collapsed;

    /// <summary>Shows or hides the empty state. Art and heading belong only to the "nothing loaded yet" state.</summary>
    void ShowEmpty(bool show, string message)
    {
        bool initial = Table == null;
        empty.Text = message;
        emptyPanel.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        emptyTitle.Text = initialTitle; emptyTitle.Visibility = initial && initialTitle.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        artWanted = initial && initialArt != null; FitEmptyArt();
        if (initial && initialArt != null && emptyArt.Source == null)
            emptyArt.Source = new Microsoft.UI.Xaml.Media.Imaging.BitmapImage(new Uri(System.IO.Path.Combine(AppContext.BaseDirectory, "Assets", "Rowdy", initialArt + ".png")));
        // With nothing loaded there is nothing to search, copy or count, so the toolbar and footer stay out of the way.
        if (toolsRow != null && footerRow != null) toolsRow.Visibility = footerRow.Visibility = initial ? Visibility.Collapsed : Visibility.Visible;
    }
}


