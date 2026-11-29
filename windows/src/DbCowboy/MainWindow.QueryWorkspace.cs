using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

/// <summary>The SQL tab: the command bar (Run, Explain, Format, the read-only transaction state), the editor and the results.</summary>
public sealed partial class MainWindow
{
    Action? refreshSqlChrome;

    /// <summary>
    /// The editor view: one command bar over the query tabs. Running is the primary action; everything that is
    /// not part of the write-run-read loop sits in the More menu.
    /// </summary>
    FrameworkElement BuildSqlEditorView()
    {
        // run and cancel are created in the constructor because Work() toggles them; they get their look here.
        var runContent = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        runContent.Children.Add(new FontIcon { Glyph = "\uF5B0", FontSize = 11 });
        runContent.Children.Add(new TextBlock { Text = "Run", FontWeight = Microsoft.UI.Text.FontWeights.Bold, FontSize = 13.5 });
        runContent.Children.Add(new TextBlock { Text = "Ctrl ⏎", FontFamily = Trail.Mono, FontSize = 11, Opacity = .85, VerticalAlignment = VerticalAlignment.Center });
        run.Content = runContent; run.Height = 34; run.Padding = new Thickness(16, 0, 16, 0); run.CornerRadius = new CornerRadius(9);
        AutomationProperties.SetName(run, "Run statement");
        ToolTipService.SetToolTip(run, "Run the statement at the caret, or the selection (Ctrl+Enter)");

        Button runAll;
        Button Tool(string label, RoutedEventHandler click, string tip, string? name = null)
        {
            var button = new Button { Content = label, Height = 32, Padding = new Thickness(12, 0, 12, 0), FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
            button.Click += click; ToolTipService.SetToolTip(button, tip); AutomationProperties.SetName(button, name ?? label);
            return button;
        }
        var explain = Tool("Explain", ExplainClick, "Show the planner's estimate for the current statement. The query is not executed.", "Explain plan");
        var format = Tool("Format", (_, _) => editor.Format(), "Format the selection, or the whole tab (Ctrl+Shift+F)");
        var chart = Tool("Chart", (_, _) => ActiveQuery.ShowChart(), "Chart the visible rows of the current result");
        runAll = Tool("Run all", RunAllClick, "Run every statement in this tab (Ctrl+Shift+Enter)");

        // Cancel only exists while something is running.
        ToolTipService.SetToolTip(cancel, "Cancel the running statement (Esc)");
        void ShowCancel() => cancel.Visibility = cancel.IsEnabled ? Visibility.Visible : Visibility.Collapsed;
        cancel.RegisterPropertyChangedCallback(Control.IsEnabledProperty, (_, _) => ShowCancel());
        ShowCancel();

        ToolTipService.SetToolTip(sqlReadOnly, "Turn off to review and confirm each run that can write to PostgreSQL.");
        // The transaction state: read-only by default; opens the session's editing switches.
        var lockGlyph = new FontIcon { Glyph = "\uE72E", FontSize = 12 };
        var transaction = new TextBlock { FontSize = 12.5, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
        var transactionContent = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        transactionContent.Children.Add(lockGlyph); transactionContent.Children.Add(transaction);
        sqlTransaction = new Button { Content = transactionContent, BorderThickness = new Thickness(0), Padding = new Thickness(8, 4, 8, 4), Background = new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.Transparent) };
        BrandUi.SetBrush(sqlTransaction.Resources, "ButtonBackground", Microsoft.UI.Colors.Transparent);
        sqlTransaction.Click += (_, _) => { if (db is not null) EditingFlyout().ShowAt(sqlTransaction); };
        refreshSqlTransaction = () =>
        {
            bool reviewed = db is not null && sqlReadOnly.IsChecked == false;
            transaction.Text = db is null ? "Not connected" : reviewed ? "Writes reviewed before they run" : "Read-only transaction";
            lockGlyph.Glyph = reviewed ? "\uE785" : "\uE72E";
            AutomationProperties.SetName(sqlTransaction, transaction.Text + (db is null ? "" : ". Change editing for this session"));
            ToolTipService.SetToolTip(sqlTransaction, db is null ? "Connect to run statements" : "Editing switches for this session");
            if (HighContrast) { transaction.ClearValue(TextBlock.ForegroundProperty); lockGlyph.ClearValue(IconElement.ForegroundProperty); return; }
            var tokens = Trail.Of(sqlTransaction.ActualTheme == ElementTheme.Dark);
            var ink = new Microsoft.UI.Xaml.Media.SolidColorBrush(db is null ? tokens.Ink3 : reviewed ? tokens.Accent : tokens.OkText);
            transaction.Foreground = ink; lockGlyph.Foreground = ink;
        };
        sqlTransaction.Loaded += (_, _) => refreshSqlTransaction(); sqlTransaction.ActualThemeChanged += (_, _) => refreshSqlTransaction();
        readOnlyPills.Add(() => refreshSqlTransaction?.Invoke());

        var more = new DropDownButton { Content = "More", Height = 32, Padding = new Thickness(12, 0, 10, 0), FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
        AutomationProperties.SetName(more, "More SQL commands");
        var menu = Fluent.Acrylic(new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight });
        more.Flyout = menu;
        MenuFlyoutItem Item(string label, Symbol icon, RoutedEventHandler action, string shortcut = "")
        {
            var item = new MenuFlyoutItem { Text = label, Icon = new SymbolIcon(icon), KeyboardAcceleratorTextOverride = shortcut };
            item.Click += action;
            menu.Items.Add(item);
            return item;
        }
        Item("Complete SQL", Symbol.Find, (_, _) => editor.Complete(), "Ctrl+Space");
        Item("New query tab", Symbol.Add, (_, _) => AddQuery(), "Ctrl+T");
        Item("Rename or favorite this tab…", Symbol.Rename, RenameTabClick);
        menu.Items.Add(new MenuFlyoutSeparator());
        Item("Open SQL file…", Symbol.OpenFile, OpenSqlClick);
        Item("Save SQL file…", Symbol.Save, SaveSqlClick);
        Item("Save as snippet…", Symbol.Favorite, SaveSnippetClick);
        Item("Open query library…", Symbol.Library, SnippetsClick);
        var savedCharts = Item("Saved charts…", Symbol.ThreeBars, async (_, _) => await ShowSavedCharts());
        menu.Opening += (_, _) => savedCharts.IsEnabled = operation is null && ActiveQuery.SavedCharts.Count > 0;
        menu.Items.Add(new MenuFlyoutSeparator());
        Item("Export visible results…", Symbol.Download, (_, _) => Export(results.VisibleTable));
        Item("Copy selected row as JSON", Symbol.Copy, (_, _) => CopyRow(results.Selected));
        menu.Items.Add(new MenuFlyoutSeparator());
        Item("Browse tables", Symbol.List, (_, _) => Navigate("Table"));

        var bar = CommandRow([run, explain, format, runAll, chart, cancel], [sqlTransaction, more]);
        bar.Padding = new Thickness(16, 10, 16, 10);
        var barFrame = Themed(new Border { Child = bar, BorderThickness = new Thickness(0, 0, 0, 1) }, (b, dark) =>
        {
            if (HighContrast) { b.ClearValue(Border.BackgroundProperty); b.BorderBrush = SystemText(); return; }
            var t = Trail.Of(dark); b.Background = new Microsoft.UI.Xaml.Media.SolidColorBrush(t.Surface); b.BorderBrush = new Microsoft.UI.Xaml.Media.SolidColorBrush(t.Track);
        });
        var page = new Grid();
        page.RowDefinitions.Add(new() { Height = GridLength.Auto });
        page.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        page.Children.Add(barFrame);
        // TabView aligns to the top by default; the editor and results should use the whole page.
        queryTabs.VerticalAlignment = VerticalAlignment.Stretch;
        // The shell's tab strip shows the SQL tabs, so the TabView keeps only its content.
        queryTabs.Loaded += (_, _) => HideTabHeader(queryTabs);
        Grid.SetRow(queryTabs, 1); page.Children.Add(queryTabs);
        return page;
    }

    async Task ShowSavedCharts()
    {
        if (dialogOpen || operation is not null) return;
        var tab = ActiveQuery;
        var list = new ListView { MinWidth = 360, MaxHeight = 320, SelectionMode = ListViewSelectionMode.Single };
        AutomationProperties.SetName(list, "Saved charts");
        var empty = Muted("No saved charts for this query.", 13);
        var dialog = StyleDialog(new ContentDialog
        {
            XamlRoot = root.XamlRoot, Title = "Saved charts", Content = Stack(Muted(tab.Name, 13), empty, list),
            PrimaryButtonText = "Open", SecondaryButtonText = "Remove", CloseButtonText = "Close",
            DefaultButton = ContentDialogButton.Close, RequestedTheme = root.RequestedTheme
        });

        ChartDefinition? SelectedChart() => (list.SelectedItem as ListViewItem)?.Tag as ChartDefinition;

        void UpdateActions()
        {
            var selected = SelectedChart();
            dialog.IsPrimaryButtonEnabled = selected is not null && tab.HasChartResult(selected);
            dialog.IsSecondaryButtonEnabled = selected is not null;
        }

        void ShowDefinitions(int selection)
        {
            list.Items.Clear();
            foreach (var definition in tab.SavedCharts)
            {
                var title = string.IsNullOrWhiteSpace(definition.Title) ? "Chart" : definition.Title;
                long resultNumber = (long)definition.ResultSet + 1;
                var detail = tab.HasChartResult(definition) ? $"{definition.Kind} · Result {resultNumber}" :
                    $"Run the query to load result {resultNumber}";
                var item = new ListViewItem { Content = Stack(Text(title, 14), Muted(detail, 12)), Tag = definition };
                AutomationProperties.SetName(item, $"{title}, {detail}");
                list.Items.Add(item);
            }
            bool hasCharts = list.Items.Count > 0;
            empty.Visibility = hasCharts ? Visibility.Collapsed : Visibility.Visible;
            list.Visibility = hasCharts ? Visibility.Visible : Visibility.Collapsed;
            list.SelectedIndex = hasCharts ? Math.Clamp(selection, 0, list.Items.Count - 1) : -1;
            UpdateActions();
        }

        list.SelectionChanged += (_, _) => UpdateActions();
        dialog.SecondaryButtonClick += (_, args) =>
        {
            args.Cancel = true;
            if (SelectedChart() is not { } selected) return;
            int index = list.SelectedIndex;
            tab.RemoveSavedChart(selected.Id);
            ShowDefinitions(index);
        };
        ShowDefinitions(0);
        dialogOpen = true;
        try
        {
            if (await dialog.ShowAsync() == ContentDialogResult.Primary && SelectedChart() is { } selected)
                tab.OpenSavedChart(selected.Id);
        }
        finally { dialogOpen = false; }
    }

    Button sqlTransaction = null!;
    Action? refreshSqlTransaction;

    /// <summary>The SQL tab has no object header: the editor starts right under the tab strip.</summary>
    FrameworkElement BuildQueryWorkspace(FrameworkElement editorView)
    {
        // The command bar says where Run sends the statement; the connection header and status bar say which database.
        refreshSqlChrome = () =>
        {
            sqlReadOnly.IsEnabled = db is not null && operation is null;
            refreshSqlTransaction?.Invoke();
        };
        refreshSqlChrome();
        return editorView;
    }

    /// <summary>Collapses a TabView's own strip when the shell draws the tabs. The template may arrive after Loaded,
    /// so it keeps trying on layout until the strip is found.</summary>
    static void HideTabHeader(TabView tabs)
    {
        static Microsoft.UI.Xaml.Controls.Primitives.TabViewListView? FindList(DependencyObject parent)
        {
            for (int i = 0; i < Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChildrenCount(parent); i++)
            {
                var child = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChild(parent, i);
                if (child is Microsoft.UI.Xaml.Controls.Primitives.TabViewListView list) return list;
                if (FindList(child) is { } match) return match;
            }
            return null;
        }
        bool Hide()
        {
            if (FindList(tabs) is not { } list) return false;
            // The strip is the list's ancestor in the template's first row; collapse that whole row.
            FrameworkElement strip = list;
            while (Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(strip) is FrameworkElement parent && Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(parent) is not TabView)
                strip = parent;
            strip.Visibility = Visibility.Collapsed;
            return true;
        }
        if (Hide()) return;
        void Retry(object? sender, object e) { if (Hide()) tabs.LayoutUpdated -= Retry; }
        tabs.LayoutUpdated += Retry;
    }
}
