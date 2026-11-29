using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// A bounded diagram of visible foreign keys around the selected table or across its schema.
/// </summary>
public sealed class RelationshipView : Grid
{
    const double CardWidth = 320, CardHeight = 164, ColumnStep = 410, RowStep = 235;

    readonly Canvas canvas = new();
    readonly TextBlock caption = BrandUi.MutedText("", 12);
    readonly ComboBox scope = new() { ItemsSource = new[] { "Selected table", "Schema" }, SelectedIndex = 0 };
    readonly ListView links = new() { Height = 132, SelectionMode = ListViewSelectionMode.None };
    readonly ScrollViewer viewer;
    Db? shownDatabase;
    Relation? shownFocus;
    RelationshipGraph? graph;
    CancellationTokenSource? load;
    bool showing, changingContext;

    public event Action<Relation>? OpenRelation;

    public RelationshipView()
    {
        RowDefinitions.Add(new() { Height = GridLength.Auto });
        RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        RowDefinitions.Add(new() { Height = GridLength.Auto });
        AutomationProperties.SetName(scope, "Relationship scope");
        AutomationProperties.SetName(links, "Foreign-key constraints in the diagram");
        var resetZoom = new Button { Content = "Reset zoom" };
        resetZoom.Click += (_, _) => viewer?.ChangeView(0, 0, 1f);
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        actions.Children.Add(scope);
        actions.Children.Add(resetZoom);
        var header = new StackPanel { Margin = new Thickness(16, 12, 16, 6), Spacing = 6 };
        header.Children.Add(actions);
        header.Children.Add(caption);
        Children.Add(header);
        viewer = new ScrollViewer { Content = canvas, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, ZoomMode = ZoomMode.Enabled, MinZoomFactor = .25f, MaxZoomFactor = 2f };
        SetRow(viewer, 1); Children.Add(viewer);
        SetRow(links, 2); Children.Add(links);
        links.Visibility = Visibility.Collapsed;
        scope.SelectionChanged += (_, _) =>
        {
            if (!changingContext && showing) { Invalidate(); _ = Load(); }
        };
        ActualThemeChanged += (_, _) => { if (graph is not null) Render(); };
    }

    public void Show(Db? database, Relation? focus, bool visible)
    {
        if (!ReferenceEquals(shownDatabase, database) || shownFocus?.Qualified != focus?.Qualified)
        {
            Invalidate();
            changingContext = true;
            try { scope.SelectedIndex = 0; }
            finally { changingContext = false; }
        }
        shownDatabase = database;
        shownFocus = focus;
        showing = visible;
        scope.IsEnabled = visible && database is not null && focus is not null;
        if (!visible) { CancelLoad(); return; }
        if (graph is null && load is null) _ = Load();
    }

    public void Invalidate()
    {
        CancelLoad();
        graph = null;
        canvas.Children.Clear();
        links.Items.Clear();
        links.Visibility = Visibility.Collapsed;
    }

    void CancelLoad()
    {
        var current = load;
        load = null;
        current?.Cancel();
    }

    async Task Load()
    {
        if (shownDatabase is not { } database || shownFocus is not { } focus) return;
        bool wholeSchema = scope.SelectedIndex == 1;
        using var request = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        load = request;
        caption.Text = "Reading visible foreign keys…";
        try
        {
            var result = await database.Relationships(focus, wholeSchema, request.Token);
            if (!ReferenceEquals(load, request)) return;
            graph = result;
            Render();
        }
        catch (Exception)
        {
            if (ReferenceEquals(load, request)) caption.Text = request.IsCancellationRequested
                ? "Relationship lookup timed out. Refresh to try again." : "Could not read relationships for this scope.";
        }
        finally { if (ReferenceEquals(load, request)) load = null; }
    }

    void Render()
    {
        if (graph is not { } current || shownFocus is not { } focus) return;
        canvas.Children.Clear();
        links.Items.Clear();
        bool dark = ActualTheme == ElementTheme.Dark, contrast = BrandUi.HighContrast;
        var chosenKeys = current.Links.Select(link => link.Key).ToList();
        var nodes = new[] { focus }.Concat(current.Links.SelectMany(link => new[] { link.Source, link.Target }))
            .DistinctBy(relation => (relation.Schema, relation.Name)).ToArray();

        // Three cards per row.
        var positions = nodes.Select((r, i) => (Id: (r.Schema, r.Name), X: 40d + i % 3 * ColumnStep, Y: 40d + i / 3 * RowStep)).ToDictionary(x => x.Id);
        canvas.Width = 1260; canvas.Height = Math.Max(380, Math.Ceiling(nodes.Length / 3d) * RowStep + 60);

        var link = contrast ? null : BrandUi.AccentBrush(dark);
        foreach (var key in chosenKeys)
        {
            var a = positions[(key.SourceSchema, key.SourceTable)];
            var b = positions[(key.TargetSchema, key.TargetTable)];
            bool sameColumn = a.X == b.X, self = sameColumn && a.Y == b.Y, left = b.X < a.X;
            double startX = left ? a.X : a.X + CardWidth, endX = left || sameColumn ? b.X + CardWidth : b.X;
            double startY = a.Y + (self ? 68 : 90), endY = b.Y + (self ? 124 : 90);
            var figure = new PathFigure { StartPoint = new Windows.Foundation.Point(startX, startY) };
            figure.Segments.Add(new BezierSegment
            {
                Point1 = new Windows.Foundation.Point(startX + (left ? -60 : 60), startY),
                Point2 = new Windows.Foundation.Point(endX + (left || sameColumn ? 60 : -60), endY),
                Point3 = new Windows.Foundation.Point(endX, endY)
            });
            var geometry = new PathGeometry(); geometry.Figures.Add(figure);
            var path = new Microsoft.UI.Xaml.Shapes.Path { StrokeThickness = 2, Data = geometry };
            var arrow = new TextBlock { Text = left || sameColumn ? "‹" : "›", FontSize = 28 };
            if (link != null) { path.Stroke = link; arrow.Foreground = link; }
            else path.Stroke = arrow.Foreground;
            ToolTipService.SetToolTip(path, $"{key.Name}\n{string.Join(", ", key.SourceColumns)} → {string.Join(", ", key.TargetColumns)}");
            canvas.Children.Add(path);
            Canvas.SetLeft(arrow, endX - (left || sameColumn ? 2 : 12)); Canvas.SetTop(arrow, endY - 21);
            canvas.Children.Add(arrow);
            links.Items.Add(new TextBlock
            {
                Text = $"{key.Name} · {Db.Q(key.SourceSchema)}.{Db.Q(key.SourceTable)} ({string.Join(", ", key.SourceColumns)}) → {Db.Q(key.TargetSchema)}.{Db.Q(key.TargetTable)} ({string.Join(", ", key.TargetColumns)})",
                TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true
            });
        }

        foreach (var relation in nodes)
        {
            var position = positions[(relation.Schema, relation.Name)];
            bool isFocus = focus != null && relation.Schema == focus.Schema && relation.Name == focus.Name;
            // Outgoing key columns first, then the columns other tables point at.
            var columnNames = chosenKeys.Where(k => k.SourceSchema == relation.Schema && k.SourceTable == relation.Name).SelectMany(k => k.SourceColumns.Select(c => "↗  " + c))
                .Concat(chosenKeys.Where(k => k.TargetSchema == relation.Schema && k.TargetTable == relation.Name).SelectMany(k => k.TargetColumns.Select(c => "◆  " + c))).Distinct().Take(5).ToList();

            var schema = BrandUi.MutedText(relation.Schema, 11);
            var name = new TextBlock { Text = relation.Name, FontSize = 18, FontWeight = Microsoft.UI.Text.FontWeights.Bold, FontFamily = new FontFamily("ms-appx:///Assets/Manrope.ttf#Manrope"), TextTrimming = TextTrimming.CharacterEllipsis };
            var columns = new TextBlock { Text = columnNames.Count == 0 ? "No declared foreign keys" : string.Join("\n", columnNames), FontFamily = new FontFamily("Cascadia Mono, Consolas"), FontSize = 12, MaxLines = 5 };
            var panel = new StackPanel { Spacing = 8 };
            panel.Children.Add(schema); panel.Children.Add(name); panel.Children.Add(columns);

            var card = new Button { Content = panel, Width = CardWidth, MinHeight = CardHeight, Padding = new Thickness(18),
                HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Top };
            if (isFocus && !contrast) { card.BorderThickness = new Thickness(2); card.BorderBrush = BrandUi.AccentBrush(dark); }
            card.Click += (_, _) => OpenRelation?.Invoke(relation);
            AutomationProperties.SetName(card, "Browse " + relation.Qualified);
            Canvas.SetLeft(card, position.X); Canvas.SetTop(card, position.Y);
            canvas.Children.Add(card);
        }
        links.Visibility = chosenKeys.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        caption.Text = current.Limited ? "Showing the first 40 visible foreign keys."
            : chosenKeys.Count == 0 ? "No visible declared foreign keys in this scope."
            : $"{chosenKeys.Count:N0} foreign {(chosenKeys.Count == 1 ? "key" : "keys")} · arrows point to referenced tables · choose a card to browse";
    }
}
