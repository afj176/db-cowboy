using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>
    /// The pane each engine's signature view uses (SQLite space, MongoDB schema, MySQL health, Redis memory,
    /// Cassandra data model and tracing, ArangoDB graph): facts, a drawn figure, and tables in sections. Like the
    /// Server pane it lies over the workspace's results until Back to results.
    /// </summary>
    internal sealed class InsightPane
    {
        readonly FrameworkElement results;
        readonly Grid facts = new() { ColumnSpacing = 24, RowSpacing = 6 };
        readonly Border factsCard;
        readonly TextBlock title = Eyebrow("");
        readonly TextBlock updated = Muted("", 12);
        readonly TextBlock caption = Muted("", 12.5);
        readonly TextBlock note = Muted("", 12.5);
        readonly ContentControl sectionSwitch = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch };
        readonly Border figureCard;
        IReadOnlyList<InsightSection> sections = [];
        int section;
        public Grid Root { get; } = new();
        public Button Open { get; }
        public Button Back { get; }
        public Button Refresh { get; }
        public FigureView Figure { get; } = new();
        public ResultGrid Table { get; } = new() { InitialTitle = "Nothing to show", InitialMessage = "" };
        public bool Showing => Root.Visibility == Visibility.Visible;
        public InsightReport? Current { get; private set; }
        public string SectionTitle => section < sections.Count ? sections[section].Title : "";

        public InsightPane(FrameworkElement results, string label, string name, string tip, FrameworkElement? tools = null, double figureHeight = 300)
        {
            this.results = results;
            Open = Button(label);
            Back = Button("Back to results");
            Refresh = Button("Refresh");
            title.Text = label.ToUpperInvariant();
            AutomationProperties.SetName(Open, name);
            AutomationProperties.SetName(Refresh, "Refresh " + label);
            ToolTipService.SetToolTip(Open, tip);
            Refresh.Click += (_, _) => RefreshRequested?.Invoke();
            Back.Click += (_, _) => Hide();
            note.TextWrapping = caption.TextWrapping = TextWrapping.Wrap;
            facts.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            facts.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            facts.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            facts.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            AutomationProperties.SetName(facts, label + " facts");
            AutomationProperties.SetName(Table, label + " details");
            factsCard = Surface(facts, 14);
            Figure.MaxHeight = figureHeight;
            figureCard = Surface(Stack(Figure, caption), 12);
            var header = CommandRow([title, updated], [Refresh, Back]);
            var rows = new List<FrameworkElement> { header };
            if (tools is not null) rows.Add(tools);
            rows.AddRange([factsCard, figureCard, Stack(sectionSwitch, note), Table]);
            Root.Children.Add(EnginePage([.. rows]));
            Root.Visibility = Visibility.Collapsed;
        }

        /// <summary>Raised by Refresh; the workspace reads again and calls <see cref="Show"/>.</summary>
        public event Action? RefreshRequested;

        public void Show(InsightReport report)
        {
            Current = report;
            facts.Children.Clear();
            facts.RowDefinitions.Clear();
            // Facts in two columns of name and value.
            for (int i = 0; i < report.Facts.Count; i++)
            {
                int row = i / 2, column = i % 2 * 2;
                if (column == 0) facts.RowDefinitions.Add(new() { Height = GridLength.Auto });
                var name = Muted(report.Facts[i].Name, 13);
                var value = Text(report.Facts[i].Value, 13);
                value.TextWrapping = TextWrapping.Wrap;
                value.IsTextSelectionEnabled = true;
                Grid.SetRow(name, row); Grid.SetColumn(name, column);
                Grid.SetRow(value, row); Grid.SetColumn(value, column + 1);
                facts.Children.Add(name); facts.Children.Add(value);
            }
            factsCard.Visibility = report.Facts.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
            Figure.Show(report.Figure, title.Text.ToLowerInvariant());
            caption.Text = report.FigureCaption;
            caption.Visibility = report.FigureCaption.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            figureCard.Visibility = report.Figure is null && report.FigureCaption.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            var keep = SectionTitle;
            sections = report.Sections;
            var buttons = sections.Select(s => Button(s.Title)).ToArray();
            section = Math.Max(0, sections.ToList().FindIndex(s => s.Title == keep));
            for (int i = 0; i < buttons.Length; i++)
            {
                int index = i;
                AutomationProperties.SetName(buttons[i], sections[i].Title);
                buttons[i].Click += (_, _) => ShowSection(index);
            }
            sectionSwitch.Content = buttons.Length > 1 ? SegmentedButtons(section, buttons) : buttons.Length == 1 ? Eyebrow(sections[0].Title) : null;
            ShowSection(section);
            updated.Text = $"Read at {DateTime.Now:T}";
            Root.Visibility = Visibility.Visible;
            results.Visibility = Visibility.Collapsed;
        }

        public void ShowSection(int index)
        {
            section = index;
            if (index >= sections.Count) { Table.Clear(); note.Text = ""; return; }
            note.Text = sections[index].Note;
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            Table.NoRowsMessage = sections[index].Note.Length > 0 ? sections[index].Note : "Nothing to list.";
            Table.Show(sections[index].Table);
        }

        /// <summary>Switches to the section with this title, if the report has one.</summary>
        public bool ShowSection(string name)
        {
            var index = sections.ToList().FindIndex(s => s.Title == name);
            if (index < 0) return false;
            if (sectionSwitch.Content is Border segmented) SelectSegment(segmented, index);
            ShowSection(index);
            return true;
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
