using Microsoft.UI.Xaml.Automation;
using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace DbCowboy;

public sealed class QueryTab
{
    public Guid Id { get; }
    public string Name { get; set; }
    public bool Favorite { get; set; }
    public TabViewItem Item { get; }
    public SqlEditor Editor { get; } = new();
    public TabView Outputs { get; } = InterfaceTabs.Apply(new TabView { IsAddTabButtonVisible = false, TabWidthMode = TabViewWidthMode.SizeToContent },TabPresentation.Result);
    public TextBlock Summary { get; } = new() { Text = "Ready · run a statement or selection", FontSize = 12, Opacity = .7, Margin = new Thickness(4, 2, 4, 2) };
    readonly ResultGrid initial = new();
    readonly List<ChartDefinition> charts;
    readonly HashSet<Guid> dismissedCharts = [];
    readonly List<ResultGrid> resultGrids = [];
    int nextPlanNumber = 1;
    TabViewItem? lastResultTab;
    bool truncated;
    public IntPtr WindowHandle { get; set; }
    public event Action? Changed;
    /// <summary>Shows the name, with a star for favorites; screen readers hear "favorite" instead of the glyph.</summary>
    public void RefreshHeader() { Item.Header = (Favorite ? "★ " : "") + Name; AutomationProperties.SetName(Item, Favorite ? Name + ", favorite" : Name); AutomationProperties.SetName(Outputs, "Results of " + Name); }
    public ResultGrid Results => Outputs.SelectedItem is TabViewItem { Content: ResultGrid grid } ? grid :
        Outputs.SelectedItem is TabViewItem { Content: ChartView chart } && chart.Definition.ResultSet >= 0 && chart.Definition.ResultSet < resultGrids.Count ? resultGrids[chart.Definition.ResultSet] :
        lastResultTab?.Content as ResultGrid ?? initial;

    /// <summary>A result grid draws itself as a white card with a hairline border and rounded corners.</summary>
    static ResultGrid Framed(ResultGrid grid)
    {
        if (grid.Tag is "framed") return grid;
        grid.Tag = "framed";
        grid.Margin = new Thickness(0, 10, 0, 0);
        grid.CornerRadius = new CornerRadius(12);
        grid.BorderThickness = new Thickness(1);
        BrandUi.Themed(grid, (g, dark) => g.BorderBrush = BrandUi.HighContrast ? null : BrandUi.LineBrush(dark));
        return grid;
    }
    public event Action<DataRow, int>? Inspect;
    public QueryTab(QueryDocument doc)
    {
        Id = doc.Id; Name = doc.Title; Favorite = doc.Favorite; Editor.Text = doc.Sql;
        charts = doc.Charts?.ToList() ?? [];
        Item = new TabViewItem { IsClosable = true }; RefreshHeader();
        // The editor on white across the page, a drag handle, then the results on the paper. Row 0 is the editor; its height is what the handle changes.
        var split = new Grid();
        split.RowDefinitions.Add(new() { Height = new GridLength(190), MinHeight = 112 });
        split.RowDefinitions.Add(new() { Height = new GridLength(12) });
        split.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star), MinHeight = 180 });

        Editor.Frameless();
        var editorCard = BrandUi.Themed(new Border { Child = Editor, BorderThickness = new Thickness(0, 0, 0, 1) }, (card, dark) =>
        {
            if (BrandUi.HighContrast) { card.ClearValue(Border.BackgroundProperty); card.BorderBrush = null; return; }
            card.Background = new Microsoft.UI.Xaml.Media.SolidColorBrush(Trail.Of(dark).Surface); card.BorderBrush = BrandUi.LineBrush(dark);
        });
        // The bottom rule turns copper while the editor has focus, the cue the borderless text box no longer draws.
        void EditorBorder(bool focused) { if (!BrandUi.HighContrast) editorCard.BorderBrush = focused ? BrandUi.AccentBrush(editorCard.ActualTheme == ElementTheme.Dark) : BrandUi.LineBrush(editorCard.ActualTheme == ElementTheme.Dark); }
        Editor.Input.GotFocus += (_, _) => EditorBorder(true);
        Editor.Input.LostFocus += (_, _) => EditorBorder(false);
        split.Children.Add(editorCard);

        var resize = new Thumb { HorizontalAlignment = HorizontalAlignment.Stretch, Opacity = 0 };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(resize, "Resize editor");
        ToolTipService.SetToolTip(resize, "Drag to resize the editor");
        var grip = BrandUi.Themed(new Border { Width = 44, Height = 4, CornerRadius = new CornerRadius(2), HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, IsHitTestVisible = false },
            (bar, dark) => bar.Background = BrandUi.HighContrast ? null : BrandUi.LineBrush(dark));
        Grid.SetRow(grip, 1); split.Children.Add(grip);
        Grid.SetRow(resize, 1); split.Children.Add(resize);
        double EditorMaximum() => Math.Max(112, split.ActualHeight - 220);
        resize.DragDelta += (_, e) => split.RowDefinitions[0].Height = new GridLength(Math.Clamp(split.RowDefinitions[0].ActualHeight + e.VerticalChange, 112, EditorMaximum()));
        split.SizeChanged += (_, _) => { if (split.RowDefinitions[0].Height.Value > EditorMaximum()) split.RowDefinitions[0].Height = new GridLength(EditorMaximum()); };

        // Results: the Chart / Table segments with the row count beside them, then the result itself.
        Summary.Margin = new Thickness(12, 0, 0, 0); Summary.FontSize = 13; Summary.VerticalAlignment = VerticalAlignment.Center;
        BrandUi.Themed(Summary, (label, dark) => { label.Opacity = 1; if (!BrandUi.HighContrast) label.Foreground = new Microsoft.UI.Xaml.Media.SolidColorBrush(Trail.Of(dark).Ink2); });
        Outputs.TabStripFooter = Summary;
        // TabView aligns to the top by default, which left the area half empty under short results.
        Outputs.VerticalAlignment = VerticalAlignment.Stretch;
        var resultsArea = new Grid { Padding = new Thickness(20, 4, 20, 16) };
        resultsArea.Children.Add(Outputs);
        Grid.SetRow(resultsArea, 2); split.Children.Add(resultsArea);

        initial.InitialArt = "01-welcome"; initial.InitialTitle = "Ready when you are";
        initial.InitialMessage = "Ctrl+Enter runs the statement at the caret, or your selection.";
        initial.Inspect += (row, col) => Inspect?.Invoke(row, col);
        Outputs.SelectionChanged += (_, _) =>
        {
            if (Outputs.SelectedItem is TabViewItem { Content: ResultGrid } result) lastResultTab = result;
        };
        lastResultTab = new TabViewItem { Header = "Table", Content = Framed(initial), IsClosable = false };
        Outputs.TabItems.Add(lastResultTab);
        Item.Content = split;
        Outputs.TabCloseRequested += (_, e) =>
        {
            if (!e.Tab.IsClosable) return;
            if (e.Tab.Content is ChartView chart)
            {
                DismissChart(chart.Definition.Id);
                return;
            }
            if (e.Tab.Content is QueryPlanView && ReferenceEquals(Outputs.SelectedItem, e.Tab) && lastResultTab is not null)
                Outputs.SelectedItem = lastResultTab;
            Outputs.TabItems.Remove(e.Tab);
        };
        foreach (var chart in charts) AddChart(chart);
    }
    public QueryDocument Document => new(Id, Name, Editor.Text, Favorite, charts.ToList());
    internal IReadOnlyList<ChartDefinition> SavedCharts => charts;
    internal bool HasChartResult(ChartDefinition definition) =>
        ChartGrid(definition.ResultSet)?.Table is { Columns.Count: > 0 };

    ResultGrid? ChartGrid(int index) => index >= 0 && index < resultGrids.Count ? resultGrids[index] : null;

    TabViewItem? ChartTab(Guid id) => Outputs.TabItems.OfType<TabViewItem>()
        .FirstOrDefault(item => item.Content is ChartView view && view.Definition.Id == id);

    internal bool OpenSavedChart(Guid id)
    {
        var definition = charts.FirstOrDefault(chart => chart.Id == id);
        if (definition is null || !HasChartResult(definition)) return false;
        dismissedCharts.Remove(id);
        Outputs.SelectedItem = ChartTab(id) ?? AddChart(definition);
        return true;
    }

    internal void DismissChart(Guid id)
    {
        if (ChartTab(id) is not { } item) return;
        dismissedCharts.Add(id);
        if (ReferenceEquals(Outputs.SelectedItem, item) && lastResultTab is not null)
            Outputs.SelectedItem = lastResultTab;
        Outputs.TabItems.Remove(item);
    }

    internal void RemoveSavedChart(Guid id)
    {
        if (charts.RemoveAll(chart => chart.Id == id) == 0) return;
        DismissChart(id);
        dismissedCharts.Remove(id);
        Changed?.Invoke();
    }

    public void Show(QueryResult result, long milliseconds)
    {
        var selectedChart = (Outputs.SelectedItem as TabViewItem)?.Content as ChartView;
        truncated = result.Truncated; Outputs.TabItems.Clear(); resultGrids.Clear(); nextPlanNumber = 1; int index = 0;
        foreach (var table in result.Results)
        {
            var grid = new ResultGrid(); grid.Inspect += (row, col) => Inspect?.Invoke(row, col); grid.Show(table);
            resultGrids.Add(grid);
            grid.ViewChanged += () => { foreach (var view in Outputs.TabItems.OfType<TabViewItem>().Select(t => t.Content).OfType<ChartView>().Where(c => c.Definition.ResultSet == resultGrids.IndexOf(grid))) BindChart(view); };
            Outputs.TabItems.Add(new TabViewItem { Header = result.Results.Count == 1 ? "Table" : $"Table {++index}", Content = Framed(grid), IsClosable = false });
        }
        if (Outputs.TabItems.Count == 0) { initial.Show(result.Table); Outputs.TabItems.Add(new TabViewItem { Header = "Command", Content = Framed(initial), IsClosable = false }); }
        lastResultTab = (TabViewItem)Outputs.TabItems[0];
        Outputs.SelectedIndex = 0;
        foreach (var chart in charts.Where(chart => !dismissedCharts.Contains(chart.Id)).ToList()) AddChart(chart);
        if (selectedChart != null) Outputs.SelectedItem = Outputs.TabItems.OfType<TabViewItem>().FirstOrDefault(t => t.Content is ChartView c && c.Definition.Id == selectedChart.Definition.Id) ?? Outputs.TabItems[0];
        long rows = result.Results.Sum(table => (long)table.Rows.Count);
        Summary.Text = (result.Results.Count > 1 ? $"{result.Results.Count} result sets · " : "") + $"{rows:N0} {(rows == 1 ? "row" : "rows")} · {milliseconds:N0} ms" +
            (result.Affected > 0 ? $" · {result.Affected:N0} {(result.Affected == 1 ? "affected row" : "affected rows")}" : "") + (result.Truncated ? " · 2,000-row display cap per set" : "");
    }
    public void ShowChart(ChartDefinition? chosen = null)
    {
        if (Results.Table == null) return;
        if (charts.Count >= 12) { Summary.Text = "Keep up to 12 saved charts per query."; return; }
        int result = Math.Max(0, resultGrids.IndexOf(Results));
        var definition = chosen is null ? ChartModel.Suggest(Results.VisibleTable, result) : chosen with { ResultSet = result }; charts.Add(definition);
        Outputs.SelectedItem = AddChart(definition); Changed?.Invoke();
    }
    TabViewItem AddChart(ChartDefinition definition)
    {
        var chart = new ChartView(definition) { WindowHandle = WindowHandle };
        chart.Loaded += (_, _) => chart.WindowHandle = WindowHandle;
        chart.Margin = new Thickness(0, 10, 0, 0);
        var item = new TabViewItem { Header = "Chart" + (charts.Count > 1 ? " · " + definition.Title : ""), Content = chart, IsClosable = true };
        chart.Changed += () => { int index = charts.FindIndex(c => c.Id == definition.Id); if (index >= 0) charts[index] = chart.Definition; item.Header = "Chart" + (charts.Count > 1 ? " · " + chart.Definition.Title : ""); Changed?.Invoke(); };
        chart.ShowRows += () => { if (chart.Definition.ResultSet >= 0 && chart.Definition.ResultSet < resultGrids.Count) Outputs.SelectedItem = Outputs.TabItems.OfType<TabViewItem>().FirstOrDefault(t => ReferenceEquals(t.Content, resultGrids[chart.Definition.ResultSet])); };
        BindChart(chart); Outputs.TabItems.Add(item); return item;
    }
    void BindChart(ChartView chart)
    {
        var grid = ChartGrid(chart.Definition.ResultSet);
        chart.Bind(grid?.VisibleTable, truncated, grid?.Table?.Rows.Count ?? 0);
    }
    public void ShowPlan(string json)
    {
        var plan = new QueryPlanView { Margin = new Thickness(0, 10, 0, 0) };
        plan.Show(json);
        var item = new TabViewItem { Header = $"Query plan {nextPlanNumber++}", Content = plan, IsClosable = true };
        Outputs.TabItems.Add(item);
        Outputs.SelectedItem = item;
    }
}

