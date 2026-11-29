using System.Data;
using System.Globalization;
using System.Text.Json;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;
namespace DbCowboy;

public sealed partial class MainWindow
{
    readonly ComboBox colorBy = new() { PlaceholderText = "Color by metadata", MinWidth = 180 };
    readonly ScrollViewer mapViewport = new() { ZoomMode = ZoomMode.Enabled, MinZoomFactor = .5f, MaxZoomFactor = 6f, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    readonly TextBlock vectorHealth = Text("No sample loaded", 12), vectorLegend = Text("", 11);
    readonly HashSet<int> selectedPoints = []; readonly Dictionary<int, Point> pointPositions = [];
    readonly Windows.UI.Color[] pointColors = [Windows.UI.Color.FromArgb(255,233,180,105),Windows.UI.Color.FromArgb(255,111,194,200),Windows.UI.Color.FromArgb(255,185,151,233),Windows.UI.Color.FromArgb(255,131,196,145),Windows.UI.Color.FromArgb(255,238,146,130),Windows.UI.Color.FromArgb(255,120,169,226)];
    Point lassoStart;
    uint? lassoPointer;
    Rectangle? selectionRect;
    bool populatingColors;
    async void MapClick(object sender, RoutedEventArgs e) => await Work(LoadVectorInvestigation, vectorReadOnly: true);
    string PointGroup(PointData point)
    {
        if(colorBy.SelectedItem is not string property||property=="Single color")return "Embeddings";
        return pointMetadata.GetValueOrDefault(point)?.GetValueOrDefault(property,"NULL")??"NULL";
    }
    /// <summary>The point palette is tuned for the dark stage; on the light stage each colour is deepened so points stay visible.</summary>
    Windows.UI.Color MapInk(Windows.UI.Color color) => HighContrast || map.ActualTheme == ElementTheme.Dark
        ? color
        : Windows.UI.Color.FromArgb(color.A, (byte)(color.R * .62), (byte)(color.G * .62), (byte)(color.B * .62));
    void DrawMap()
    {
        CancelVectorRegion();
        RefreshAtlasTools();
        map.Children.Clear();pointPositions.Clear();if(projection==null||points.Count==0){DrawVectorEmpty();return;} if(vectorMode.SelectedIndex==0){DrawConstellation();return;} if(vectorMode.SelectedIndex==2){DrawSimilarityMatrix();return;} var projected=projection.Points;
        double minX=projected.Min(p=>p[0]),maxX=projected.Max(p=>p[0]),minY=projected.Min(p=>p[1]),maxY=projected.Max(p=>p[1]);double width=Math.Max(100,map.ActualWidth-80),height=Math.Max(100,map.ActualHeight-80);
        double rangeX=maxX-minX,rangeY=maxY-minY;double scale=rangeX<1e-12&&rangeY<1e-12?1:Math.Min(rangeX<1e-12?double.PositiveInfinity:width/rangeX,rangeY<1e-12?double.PositiveInfinity:height/rangeY);var groups=points.Select(PointGroup).Distinct().OrderBy(x=>x,StringComparer.Ordinal).ToList();var palette=groups.Select((g,i)=>(g,color:pointColors[i%pointColors.Length])).ToDictionary(x=>x.g,x=>x.color);
        vectorLegend.Text=groups.Count<=6?string.Join("   ·   ",groups.Select(g=>$"{g} ({points.Count(p=>PointGroup(p)==g)})")):$"{groups.Count} categories · colors repeat after {pointColors.Length} groups; inspect points for exact values";
        for(int i=0;i<points.Count;i++)
        {
            int index=i;var sample=points[i];double x=map.ActualWidth/2+(projected[i][0]-(minX+maxX)/2)*scale,y=map.ActualHeight/2-(projected[i][1]-(minY+maxY)/2)*scale;pointPositions[i]=new(x,y);
            var dot=new Ellipse{Width=selectedPoints.Contains(i)?14:9,Height=selectedPoints.Contains(i)?14:9,Fill=new SolidColorBrush(MapInk(palette[PointGroup(sample)])),Opacity=selectedPoints.Count==0||selectedPoints.Contains(i)?1:.45,Stroke=selectedPoints.Contains(i)?new SolidColorBrush(Microsoft.UI.Colors.White):null,StrokeThickness=2};
            Canvas.SetLeft(dot,x-dot.Width/2);Canvas.SetTop(dot,y-dot.Height/2);ToolTipService.SetToolTip(dot,vectorItems.Count>i?vectorItems[i].Label:"Embedding");
            dot.PointerPressed+=(_,args)=>{if(SelectingVectorRegion || args.GetCurrentPoint(map).Properties.IsRightButtonPressed)return;FocusVector(index);args.Handled=true;};map.Children.Add(dot);
        }
    }
    void InspectPoint(PointData point)
    {
        UpdateVectorLens(point); using var doc=JsonDocument.Parse(point.Metadata);var strongest=point.Values.Select((value,index)=>(value,index)).OrderByDescending(x=>Math.Abs(x.value)).Take(12);
        vectorDetails.Text=$"{point.Values.Length} dimensions\r\nNorm {Embeddings.Norm(point.Values):N5}\r\n\r\n{EmbeddingMetadata.Pretty(point.Metadata)}\r\n\r\nLargest components\r\n"+string.Join("\r\n",strongest.Select(x=>$"[{x.index}]  {x.value.ToString("0.00000",CultureInfo.InvariantCulture)}"))+"\r\n\r\nVector copied into the search field. Nearest-neighbor distances are computed by PostgreSQL.";
    }
    bool SelectingVectorRegion => atlasRegion.IsChecked == true ||
        Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(Windows.System.VirtualKey.Shift)
            .HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);

    void RefreshAtlasTools()
    {
        if (atlasTools is null) return;
        atlasTools.Visibility = vectorMode.SelectedIndex == 1 ? Visibility.Visible : Visibility.Collapsed;
        bool ready = atlasTools.Visibility == Visibility.Visible && points.Count > 0;
        atlasRegion.IsEnabled = ready;
        if (!ready) atlasRegion.IsChecked = false;
        atlasZoomIn!.IsEnabled = ready && mapViewport.ZoomFactor < mapViewport.MaxZoomFactor;
        atlasZoomOut!.IsEnabled = ready && mapViewport.ZoomFactor > mapViewport.MinZoomFactor;
        atlasZoomReset!.IsEnabled = ready && (mapViewport.ZoomFactor != 1 || mapViewport.HorizontalOffset != 0 || mapViewport.VerticalOffset != 0);
    }

    void ZoomVectorAtlas(float scale)
    {
        if (vectorMode.SelectedIndex != 1 || points.Count == 0) return;
        CancelVectorRegion();
        float zoom = Math.Clamp(mapViewport.ZoomFactor * scale, mapViewport.MinZoomFactor, mapViewport.MaxZoomFactor);
        double ratio = zoom / mapViewport.ZoomFactor;
        double left = (mapViewport.HorizontalOffset + mapViewport.ViewportWidth / 2) * ratio - mapViewport.ViewportWidth / 2;
        double top = (mapViewport.VerticalOffset + mapViewport.ViewportHeight / 2) * ratio - mapViewport.ViewportHeight / 2;
        mapViewport.ChangeView(Math.Max(0, left), Math.Max(0, top), zoom, disableAnimation: true);
    }

    void CancelVectorRegion()
    {
        if (lassoPointer is null) return;
        lassoPointer = null;
        if (selectionRect is not null) map.Children.Remove(selectionRect);
        selectionRect = null;
        map.ReleasePointerCaptures();
    }

    void MapPointerPressed(object sender, PointerRoutedEventArgs e)
    {
        if (vectorMode.SelectedIndex != 1 || pointPositions.Count == 0 || lassoPointer is not null || !SelectingVectorRegion) return;
        var point = e.GetCurrentPoint(map);
        if (point.Properties.IsRightButtonPressed) return;
        map.CancelDirectManipulations();
        if (!map.CapturePointer(e.Pointer)) return;
        lassoPointer = e.Pointer.PointerId;
        lassoStart = point.Position;
        selectionRect = new Rectangle
        {
            Stroke = new SolidColorBrush(pointColors[0]), StrokeThickness = 1,
            Fill = new SolidColorBrush(Windows.UI.Color.FromArgb(35, 233, 180, 105)), IsHitTestVisible = false
        };
        Canvas.SetLeft(selectionRect, lassoStart.X);
        Canvas.SetTop(selectionRect, lassoStart.Y);
        map.Children.Add(selectionRect);
        e.Handled = true;
    }

    void MapPointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (lassoPointer != e.Pointer.PointerId || selectionRect is null) return;
        var point = e.GetCurrentPoint(map).Position;
        Canvas.SetLeft(selectionRect, Math.Min(lassoStart.X, point.X));
        Canvas.SetTop(selectionRect, Math.Min(lassoStart.Y, point.Y));
        selectionRect.Width = Math.Abs(lassoStart.X - point.X);
        selectionRect.Height = Math.Abs(lassoStart.Y - point.Y);
        e.Handled = true;
    }

    void MapPointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (lassoPointer != e.Pointer.PointerId) return;
        var end = e.GetCurrentPoint(map).Position;
        CancelVectorRegion();
        SelectAtlasRegion(lassoStart, end);
        e.Handled = true;
    }

    void SelectAtlasRegion(Point start, Point end)
    {
        selectedPoints.Clear();
        foreach (var (index, point) in pointPositions)
            if (point.X >= Math.Min(start.X, end.X) && point.X <= Math.Max(start.X, end.X) &&
                point.Y >= Math.Min(start.Y, end.Y) && point.Y <= Math.Max(start.Y, end.Y)) selectedPoints.Add(index);
        if (selectedPoints.Count == 1)
        {
            FocusVector(selectedPoints.First());
            return;
        }
        DrawMap();
        vectorInput.Text = "";
        vectorDetails.Text = $"{selectedPoints.Count} selected embeddings\r\n\r\n" +
            string.Join("\r\n\r\n", selectedPoints.Take(15).Select(index => points[index].Metadata)) +
            "\r\n\r\nSelect a single point to seed nearest-neighbor search.";
    }
    async void NeighborsClick(object sender,RoutedEventArgs e)=>await Work(async ct=>
    {
        if(vectorSource == null || vectorSource.Vector != vectorColumn.SelectedItem as VectorColumn) throw new InvalidOperationException("Explore a vector column first.");
        var scope=vectorModel.SelectedItem as VectorScope ?? throw new InvalidOperationException("Explore the column first.");
        var embedding=Embeddings.Parse(vectorInput.Text);
        var seed = selectedPoints.Count == 1 && focusedVector < vectorItems.Count && Embeddings.Serialize(vectorItems[focusedVector].Values) == vectorInput.Text
            ? vectorItems[focusedVector] : null;
        var anchorBookmark = VectorInvestigationState.Bookmark(vectorSource, seed);
        int searchMetric = metric.SelectedIndex;
        string search = seed is null ? "" : vectorSearch.Text.Trim();
        var source=vectorSource;var rows=await Connected().VectorRows(source,scope,search,embedding,searchMetric,ct);
        if(vectorSource!=source || vectorColumn.SelectedItem as VectorColumn!=source.Vector || vectorModel.SelectedItem as VectorScope!=scope)throw new OperationCanceledException();
        await PresentVectors(rows,ct,RankedVectorCaption(seed?.Label ?? "custom vector",searchMetric,search));
        vectorAnchor=anchorBookmark;vectorAnchorMetric=searchMetric;vectorAnchorSearch=search;
        ShowVectorSurface("explore");SaveWorkspaceSoon();status.Text="Read-only PostgreSQL neighbors loaded in Vector Lab";
    }, vectorReadOnly: true);

    string RankedVectorCaption(string seed, int distance, string search) =>
        $"Exact PostgreSQL top 25 for {seed} · {metric.Items[distance]}" +
        (search.Length > 0 ? $" · Label contains {search}" : "");
}
