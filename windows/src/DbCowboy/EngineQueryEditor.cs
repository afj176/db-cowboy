using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Windows.System;

namespace DbCowboy;

/// <summary>
/// The query editor every engine workspace shares: the coloring, completing editor in the engine's own language,
/// recent queries for the connection, and queries saved by name for the engine. Ctrl+Enter asks the workspace to run.
/// </summary>
internal sealed class EngineQueryEditor
{
    readonly string engine;
    readonly ComboBox recent = new() { PlaceholderText = "Recent queries", MinWidth = 220, VerticalAlignment = VerticalAlignment.Center };
    readonly ComboBox saved = new() { PlaceholderText = "Saved queries", MinWidth = 180, VerticalAlignment = VerticalAlignment.Center };
    readonly Button save = new() { Content = "Save query", VerticalAlignment = VerticalAlignment.Center, Padding = new Thickness(13, 7, 13, 7) };
    readonly Button forget = new() { Content = "Delete saved", VerticalAlignment = VerticalAlignment.Center, Padding = new Thickness(13, 7, 13, 7) };
    readonly TextBox name = new() { Header = "Name", PlaceholderText = "Late shipments", Width = 240 };
    readonly TextBlock problem = new() { FontSize = 12, Opacity = .8, TextWrapping = TextWrapping.Wrap };
    readonly Flyout naming = new();
    string? identity;
    bool loading;

    public SqlEditor Editor { get; }
    /// <summary>The library row: recent and saved queries. The workspace places it beside its Run buttons.</summary>
    public StackPanel Library { get; }
    /// <summary>Raised by Ctrl+Enter.</summary>
    public event Action? RunRequested;
    /// <summary>Raised when a recent or saved query is opened, with its parameters (bind values for AQL).</summary>
    public event Action<string>? Opened;
    public event Action? Changed;
    public Action<string>? Report { get; set; }

    public EngineQueryEditor(string engine, EditorLanguage language, string accessibleName, double height = 150)
    {
        this.engine = engine;
        Editor = new SqlEditor { Language = language, Height = height };
        Editor.Frameless();
        AutomationProperties.SetName(Editor.Input, accessibleName);
        AutomationProperties.SetName(recent, $"Recent {language.Name} queries");
        AutomationProperties.SetName(saved, $"Saved {language.Name} queries");
        AutomationProperties.SetName(save, $"Save this {language.Name} query");
        AutomationProperties.SetName(forget, $"Delete the selected saved {language.Name} query");
        Library = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        foreach (var item in new FrameworkElement[] { recent, saved, save, forget }) Library.Children.Add(item);

        var runKey = new Microsoft.UI.Xaml.Input.KeyboardAccelerator { Key = VirtualKey.Enter, Modifiers = VirtualKeyModifiers.Control };
        runKey.Invoked += (_, e) => { e.Handled = true; RunRequested?.Invoke(); };
        Editor.Input.KeyboardAccelerators.Add(runKey);
        Editor.Input.KeyboardAcceleratorPlacementMode = Microsoft.UI.Xaml.Input.KeyboardAcceleratorPlacementMode.Hidden;
        Editor.Changed += () => { Refresh(); Changed?.Invoke(); };

        recent.SelectionChanged += (_, _) =>
        {
            if (loading || recent.SelectedItem is not EngineQuery entry) return;
            Open(entry.Text, entry.Parameters);
            Reset(recent);
        };
        saved.SelectionChanged += (_, _) =>
        {
            if (loading || saved.SelectedItem is not EngineSavedQuery entry) return;
            Open(entry.Text, entry.Parameters);
            Refresh();
        };

        var confirm = new Button { Content = "Save", Style = (Style)Application.Current.Resources["AccentButtonStyle"] };
        AutomationProperties.SetName(confirm, "Save the query under this name");
        var form = new StackPanel { Spacing = 8, Width = 260 };
        form.Children.Add(name);
        form.Children.Add(problem);
        form.Children.Add(confirm);
        naming.Content = form;
        save.Flyout = naming;
        naming.Opening += (_, _) =>
        {
            name.Text = (saved.SelectedItem as EngineSavedQuery)?.Name ?? "";
            problem.Text = "";
        };
        void Confirm()
        {
            var title = name.Text.Trim();
            if (title.Length == 0) { problem.Text = "Enter a name for the query."; return; }
            try
            {
                EngineHistory.Save(new EngineSavedQuery(engine, title, Editor.Text, CurrentParameters?.Invoke() ?? "", DateTime.UtcNow));
                naming.Hide();
                LoadSaved(title);
                Report?.Invoke($"Saved \"{title}\".");
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
            { problem.Text = $"The query could not be saved. {ex.Message}"; }
        }
        confirm.Click += (_, _) => Confirm();
        name.KeyDown += (_, e) => { if (e.Key == VirtualKey.Enter) { e.Handled = true; Confirm(); } };
        forget.Click += (_, _) =>
        {
            if (saved.SelectedItem is not EngineSavedQuery entry) return;
            try
            {
                EngineHistory.Delete(engine, entry.Name);
                LoadSaved(null);
                Report?.Invoke($"Deleted the saved query \"{entry.Name}\".");
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
            { Report?.Invoke($"The saved query could not be deleted. {ex.Message}"); }
        };
        LoadSaved(null);
        Refresh();
    }

    /// <summary>The current parameters (AQL bind values) to keep with a saved query or history entry.</summary>
    public Func<string>? CurrentParameters { get; set; }

    public string Text { get => Editor.Text; set => Editor.Text = value; }
    public List<Completion> Catalog { get => Editor.Catalog; set => Editor.Catalog = value; }

    public bool IsEnabled
    {
        set
        {
            Editor.Input.IsEnabled = value;
            recent.IsEnabled = value && recent.Items.Count > 0;
            saved.IsEnabled = value && saved.Items.Count > 0;
            save.IsEnabled = value && !string.IsNullOrWhiteSpace(Editor.Text);
            forget.IsEnabled = value && saved.SelectedItem is not null;
        }
    }

    /// <summary>Shows the recent queries of this connection, or none while disconnected.</summary>
    public void Connect(string? connection)
    {
        identity = connection;
        loading = true;
        recent.ItemsSource = connection is null ? null : EngineHistory.For(engine, connection);
        recent.SelectedIndex = -1;
        loading = false;
        Refresh();
    }

    /// <summary>Records a query that ran on the current connection.</summary>
    public void Record(string text, string parameters, int rows, long milliseconds)
    {
        if (identity is null) return;
        EngineHistory.Add(new EngineQuery(engine, identity, text, parameters.Trim(), DateTime.UtcNow, rows, milliseconds));
        Connect(identity);
    }

    public IReadOnlyList<EngineQuery> Recent => recent.ItemsSource as IReadOnlyList<EngineQuery> ?? [];

    void Open(string text, string parameters)
    {
        Editor.Text = text;
        Opened?.Invoke(parameters);
        Changed?.Invoke();
    }

    void LoadSaved(string? select)
    {
        loading = true;
        var items = EngineHistory.Saved(engine);
        saved.ItemsSource = items;
        saved.SelectedItem = items.FirstOrDefault(item => item.Name == select);
        loading = false;
        Refresh();
    }

    void Reset(ComboBox box)
    {
        loading = true;
        box.SelectedIndex = -1;
        loading = false;
    }

    void Refresh()
    {
        bool enabled = Editor.Input.IsEnabled;
        recent.IsEnabled = enabled && recent.Items.Count > 0;
        saved.IsEnabled = enabled && saved.Items.Count > 0;
        save.IsEnabled = enabled && !string.IsNullOrWhiteSpace(Editor.Text);
        forget.IsEnabled = enabled && saved.SelectedItem is not null;
    }
}
