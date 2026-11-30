using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// An EXPLAIN plan as a tree of nodes beside the detail of the selected node. The plan comes from
/// EXPLAIN without ANALYZE, so the operator costs and row counts are estimates.
/// </summary>
public sealed class QueryPlanView : Grid
{
    readonly TreeView tree = new();
    readonly TextBox detail = new() { IsReadOnly = true, AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, FontFamily = new FontFamily("Cascadia Mono, Consolas"), FontSize = 12, BorderThickness = new Thickness(0) };
    readonly TextBlock detailTitle = new() { Text = "Whole plan", FontSize = 15, FontWeight = Microsoft.UI.Text.FontWeights.Bold, FontFamily = new FontFamily("ms-appx:///Assets/Manrope.ttf#Manrope") };
    readonly TextBlock note = BrandUi.MutedText("", 12);
    readonly Border detailCard;
    readonly Button showAll = new() { Content = "Show whole plan" };
    readonly Button copy = new() { Content = "Copy JSON" };
    string wholePlan = "";
    string shownJson = "";

    sealed record PlanLabel(PlanNode Plan, double? RootCost)
    {
        public string Title => Plan.Relation is null ? Plan.Label : $"{Plan.Label} · {Plan.Relation}";

        public override string ToString()
        {
            var estimates = new List<string>(3);
            if (Plan.Rows is { } rows) estimates.Add($"{rows:N0} estimated rows");
            if (Plan.Cost is { } cost)
            {
                estimates.Add($"{cost:N2} cost");
                if (RootCost is > 0) estimates.Add($"{cost / RootCost.Value:P0} of root cost");
            }
            return estimates.Count == 0 ? Title : Title + "\n" + string.Join(" · ", estimates);
        }
    }

    public QueryPlanView()
    {
        Padding = new Thickness(12, 4, 12, 12);
        ColumnSpacing = 12;
        RowSpacing = 6;
        RowDefinitions.Add(new() { Height = GridLength.Auto });
        RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(tree, "Plan nodes");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(detail, "Plan node detail");

        SetColumnSpan(note, 2); Children.Add(note);
        SetRow(tree, 1); Children.Add(tree);

        showAll.Click += (_, _) => tree.SelectedNode = null;
        copy.Click += (_, _) =>
        {
            var data = new Windows.ApplicationModel.DataTransfer.DataPackage();
            data.SetText(shownJson);
            SafeClipboard.Set(data);
        };
        var detailHeader = new StackPanel { Margin = new Thickness(14, 10, 10, 6), Spacing = 6 };
        detailTitle.VerticalAlignment = VerticalAlignment.Center;
        detailHeader.Children.Add(detailTitle);
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        actions.Children.Add(showAll); actions.Children.Add(copy);
        detailHeader.Children.Add(actions);
        var detailLayout = new Grid();
        detailLayout.RowDefinitions.Add(new() { Height = GridLength.Auto });
        detailLayout.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        detailLayout.Children.Add(detailHeader);
        SetRow(detail, 1); detailLayout.Children.Add(detail);
        detailCard = BrandUi.Card(detailLayout, 0, 10);
        // The detail sits one step back from the results card it lives in.
        BrandUi.Themed(detailCard, (card, dark) => { if (!BrandUi.HighContrast) card.Background = BrandUi.HeaderBrush(dark); });
        SetRow(detailCard, 1); Children.Add(detailCard);

        tree.SelectionChanged += (_, _) => ShowDetail(tree.SelectedNode?.Content as PlanLabel);
    }

    void ShowDetail(PlanLabel? selected)
    {
        detailTitle.Text = selected?.Title ?? "Whole plan";
        shownJson = selected?.Plan.Detail ?? wholePlan;
        detail.Text = shownJson;
        showAll.Visibility = selected is null ? Visibility.Collapsed : Visibility.Visible;
        copy.IsEnabled = shownJson.Length > 0;
    }

    public void Show(string json)
    {
        var plan = QueryPlans.Parse(json);
        wholePlan = plan.Raw;
        tree.SelectedNode = null;
        tree.RootNodes.Clear();
        static TreeViewNode Node(PlanNode node, double? rootCost, int depth)
        {
            var item = new TreeViewNode { Content = new PlanLabel(node, rootCost), IsExpanded = depth == 0 };
            foreach (var child in node.Children) item.Children.Add(Node(child, rootCost, depth + 1));
            return item;
        }
        foreach (var root in plan.Roots) tree.RootNodes.Add(Node(root, root.Cost, 0));
        bool hasOutline = plan.Roots.Count > 0;
        tree.Visibility = hasOutline ? Visibility.Visible : Visibility.Collapsed;
        SetColumn(detailCard, hasOutline ? 1 : 0);
        SetColumnSpan(detailCard, hasOutline ? 1 : 2);
        note.Text = hasOutline ? "Planner estimates · cost includes child nodes · statement execution was skipped"
            : "Plan outline unavailable · PostgreSQL JSON shown below";
        ShowDetail(null);
    }
}
