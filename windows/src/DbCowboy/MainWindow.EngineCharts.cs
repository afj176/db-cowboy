using System.Data;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>
    /// Puts an engine's result grid and a chart of the same rows in one place, with a Chart / Rows button to switch.
    /// The chart is the PostgreSQL chart builder: it suggests a chart for each new result and keeps the user's
    /// settings while the rows are filtered or sorted.
    /// </summary>
    (Grid View, Button Toggle) ChartableResults(ResultGrid output, string engineName)
    {
        var host = new Grid();
        host.Children.Add(output);
        var toggle = Button("Chart");
        AutomationProperties.SetName(toggle, $"Show the {engineName} results as a chart");
        ToolTipService.SetToolTip(toggle, "Chart the rows on this page: bar, line, area, scatter, donut or a single number");
        ChartView? chart = null;
        DataTable? chartedTable = null;
        bool showing = false;

        void Refresh()
        {
            toggle.IsEnabled = showing || output.Table is { Columns.Count: > 0, Rows.Count: > 0 };
            if (!showing) return;
            var rows = output.VisibleTable;
            if (chart is null || !ReferenceEquals(chartedTable, output.Table))
            {
                if (chart is not null) host.Children.Remove(chart);
                chart = new ChartView(ChartModel.Suggest(rows, 0)) { WindowHandle = WinRT.Interop.WindowNative.GetWindowHandle(this) };
                chart.ShowRows += () => { showing = false; Show(); };
                AutomationProperties.SetName(chart, $"{engineName} result chart");
                host.Children.Add(chart);
                chartedTable = output.Table;
            }
            chart.Bind(rows, false, output.Table?.Rows.Count ?? 0);
        }

        void Show()
        {
            toggle.Content = showing ? "Rows" : "Chart";
            AutomationProperties.SetName(toggle, showing ? $"Show the {engineName} result rows" : $"Show the {engineName} results as a chart");
            Refresh();
            output.Visibility = showing ? Visibility.Collapsed : Visibility.Visible;
            if (chart is not null) chart.Visibility = showing ? Visibility.Visible : Visibility.Collapsed;
        }

        toggle.Click += (_, _) => { showing = !showing; Show(); };
        output.ViewChanged += () =>
        {
            if (showing && output.Table is not { Rows.Count: > 0 }) showing = false;
            Show();
        };
        Show();
        return (host, toggle);
    }
}
