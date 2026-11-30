using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>
    /// The Server view every engine workspace shares: what the server says about itself, and what is running on it.
    /// It lies over the workspace's results until Back to results, or until the workspace shows another result.
    /// </summary>
    internal sealed class ServerPane
    {
        readonly FrameworkElement results;
        readonly Grid facts = new() { ColumnSpacing = 24, RowSpacing = 8 };
        readonly TextBlock note = Muted("", 12.5);
        readonly TextBlock updated = Muted("", 12);
        public Grid Root { get; } = new();
        public Button Open { get; }
        public Button Back { get; }
        public ResultGrid Activity { get; } = new() { InitialTitle = "Activity", InitialMessage = "Nothing is running right now." };
        public bool Showing => Root.Visibility == Visibility.Visible;
        public ServerOverview? Current { get; private set; }

        public ServerPane(FrameworkElement results, string engineName)
        {
            this.results = results;
            Open = Button("Server");
            Back = Button("Back to results");
            AutomationProperties.SetName(Open, $"Show the {engineName} server status and activity");
            ToolTipService.SetToolTip(Open, "Version, uptime, connections and what is running on the server now");
            var refresh = Button("Refresh");
            AutomationProperties.SetName(refresh, $"Refresh the {engineName} server status");
            refresh.Click += (_, _) => RefreshRequested?.Invoke();
            Back.Click += (_, _) => Hide();
            note.TextWrapping = TextWrapping.Wrap;
            facts.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            facts.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            AutomationProperties.SetName(facts, $"{engineName} server facts");
            AutomationProperties.SetName(Activity, $"{engineName} server activity");
            var header = CommandRow([Eyebrow("Server"), updated], [refresh, Back]);
            var page = EnginePage(header, Surface(facts, 16), Stack(Eyebrow("Activity"), note), Activity);
            Root.Children.Add(page);
            Root.Visibility = Visibility.Collapsed;
        }

        /// <summary>Raised by Refresh; the workspace reads the server again.</summary>
        public event Action? RefreshRequested;

        public void Show(ServerOverview overview)
        {
            Current = overview;
            facts.Children.Clear();
            facts.RowDefinitions.Clear();
            for (int i = 0; i < overview.Facts.Count; i++)
            {
                facts.RowDefinitions.Add(new() { Height = GridLength.Auto });
                var name = Muted(overview.Facts[i].Name, 13);
                var value = Text(overview.Facts[i].Value, 13);
                value.TextWrapping = TextWrapping.Wrap;
                value.IsTextSelectionEnabled = true;
                Grid.SetRow(name, i); Grid.SetRow(value, i); Grid.SetColumn(value, 1);
                facts.Children.Add(name); facts.Children.Add(value);
            }
            note.Text = overview.ActivityNote;
            updated.Text = $"Read at {DateTime.Now:T}";
            Activity.Show(overview.Activity);
            Root.Visibility = Visibility.Visible;
            results.Visibility = Visibility.Collapsed;
        }

        public void Hide()
        {
            Root.Visibility = Visibility.Collapsed;
            results.Visibility = Visibility.Visible;
        }

        /// <summary>The results area with this pane laid over it.</summary>
        public Grid Over()
        {
            var host = new Grid();
            host.Children.Add(results);
            host.Children.Add(Root);
            return host;
        }
    }
}
