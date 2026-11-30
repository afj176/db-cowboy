using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace DbCowboy;

/// <summary>
/// A development hook for screenshots and UI checks. When DBCOWBOY_SCREEN_TOUR names a file, the window reads
/// commands from it (one per line, appended over time) and drives the UI: open pages, connections, tables and
/// queries. Nothing is shown to the user and the hook is inert without the variable.
/// </summary>
static class ScreenTour
{
    public static void Attach(MainWindow window)
    {
        if (Environment.GetEnvironmentVariable("DBCOWBOY_SCREEN_TOUR") is { Length: > 0 } path) window.StartScreenTour(path);
    }
}

public sealed partial class MainWindow
{
    internal void StartScreenTour(string path)
    {
        int done = 0; bool busy = false;
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(300) };
        timer.Tick += async (_, _) =>
        {
            if (busy) return;
            string[] lines;
            try { lines = File.Exists(path) ? File.ReadAllLines(path) : []; } catch (IOException) { return; }
            if (lines.Length <= done) return;
            busy = true;
            try
            {
                while (done < lines.Length)
                {
                    var line = lines[done++].Trim();
                    if (line.Length == 0 || line.StartsWith('#')) continue;
                    try { await TourStep(line); }
                    catch (Exception error) { File.AppendAllText(path + ".log", $"{line}: {error.Message}{Environment.NewLine}"); }
                    File.AppendAllText(path + ".log", $"done {line.Split(' ')[0]}{Environment.NewLine}");
                }
            }
            finally { busy = false; }
        };
        root.Loaded += (_, _) => timer.Start();
    }

    T? InOpenDialog<T>(Predicate<T> matches) where T : FrameworkElement =>
        VisualTreeHelper.GetOpenPopupsForXamlRoot(root.XamlRoot).Select(popup => FindVisualControl(popup.Child, matches)).FirstOrDefault(found => found is not null);

    async Task TourStep(string line)
    {
        var parts = line.Split(' ', 2);
        string command = parts[0], rest = parts.Length > 1 ? parts[1] : "";
        switch (command)
        {
            case "home": Navigate("Home"); break;
            case "route": Navigate(rest); break;
            case "theme": appearanceSwitch.Choose(SurveyPalette.ParsePreference(rest)); break;
            case "newconn": _ = ShowConnectionDialog(rest.Length > 0 ? rest : null); break;
            case "closedialog":
                foreach (var popup in VisualTreeHelper.GetOpenPopupsForXamlRoot(root.XamlRoot))
                    if (popup.Child is ContentDialog dialog) dialog.Hide();
                    else if (popup.Child is not null && FindVisualControl<ContentDialog>(popup.Child, _ => true) is { } inner) inner.Hide();
                await Task.Delay(400);
                break;
            case "pg":
            {
                // pg Name|host|port|database|user|password
                var f = rest.Split('|');
                var profile = profiles.FirstOrDefault(p => p.Name == f[0]) ?? new Profile
                {
                    Name = f[0], Host = f[1], Port = int.Parse(f[2]), Database = f[3], Username = f[4], Ssl = "Disable", ReadOnly = true, AskPassword = false,
                    Secret = Store.Protect(f[5])
                };
                SaveProfile(profile);
                await ConnectProfile(profile, knownPassword: f[5]);
                break;
            }
            case "table":
            {
                var relation = relations.First(r => r.Name == rest);
                await OpenRelation(relation, showRows: true);
                break;
            }
            case "row":
                if (tableGrid.Children.OfType<ScrollViewer>().Select(v => v.Content).OfType<ListView>().FirstOrDefault() is { } list && list.Items.Count > int.Parse(rest))
                    list.SelectedIndex = int.Parse(rest);
                break;
            case "sql":
            {
                // sql Title|statement
                var f = rest.Split('|', 2);
                Navigate("Query");
                AddQuery(new QueryDocument(Guid.NewGuid(), f[0], f[1].Replace("\\n", "\r")));
                await Execute(all: false);
                break;
            }
            case "chart":
                // chart [kind|x|measure|split]
                if (rest.Length == 0) ActiveQuery.ShowChart();
                else
                {
                    var c = rest.Split('|');
                    ActiveQuery.ShowChart(new ChartDefinition(Guid.NewGuid(), Kind: c[0], X: c[1], Values: [c[2]], Split: c.Length > 3 ? c[3] : ""));
                }
                break;
            case "engine":
            {
                // engine kind|Name|address-with-password
                var f = rest.Split('|', 3);
                (string Address, string Password) split = f[0] switch
                {
                    "mongodb" => MongoWorkspace.SplitPassword(f[2]), "redis" => RedisWorkspace.SplitPassword(f[2]), "mysql" => MySqlWorkspace.SplitPassword(f[2]),
                    "arango" => ArangoWorkspace.SplitPassword(f[2]), "cql" => CqlWorkspace.SplitPassword(f[2]), _ => (f[2], "")
                };
                var saved = engineConnections.FirstOrDefault(c => c.Engine == f[0] && c.Name == f[1]) ?? new EngineConnection { Engine = f[0], Name = f[1], Address = split.Address, PasswordPolicy = split.Password.Length > 0 ? "session" : "system" };
                if (split.Password.Length > 0) engineSessionPasswords[saved.Id] = split.Password;
                WriteEngineConnections(EngineConnections.Upsert(engineConnections, saved));
                await OpenSavedEngine(saved);
                break;
            }
            case "open":
                if (engineObjects.TryGetValue(currentRoute, out var objects)) await objects.Open(rest);
                break;
            case "production":
            {
                // production Name: marks a saved connection as production
                if (profiles.FirstOrDefault(p => p.Name == rest) is { } p) SaveProfile(p with { Production = true, Tag = "Production" });
                if (engineConnections.FirstOrDefault(c => c.Name == rest) is { } c) WriteEngineConnections(EngineConnections.Upsert(engineConnections, c with { Production = true }));
                if (db?.Profile.Name == rest) db.Profile.Production = true;
                foreach (var key in activeEngineConnections.Keys.ToList()) if (activeEngineConnections[key].Name == rest) activeEngineConnections[key] = activeEngineConnections[key] with { Production = true };
                RefreshShell();
                break;
            }
            case "connfill":
            {
                // connfill Name|postgresql://… : opens New connection filled from the URL, with this name
                var f = rest.Split('|', 2);
                var opening = ShowConnectionDialog(EngineForConnectionString(f[1]), f[1]);
                await Task.Delay(900);
                if (InOpenDialog<TextBox>(box => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(box) == "Name") is { } name) name.Text = f[0];
                break;
            }
            case "conntest":
                if (InOpenDialog<Button>(button => Equals(button.Content, "Test")) is { } test) InvokeButton(test);
                for (int i = 0; i < 40; i++)
                {
                    await Task.Delay(250);
                    if (InOpenDialog<TextBlock>(t => t.Visibility == Visibility.Visible && (t.Text.StartsWith("Connected") || t.Text.StartsWith("Could") || t.Text.StartsWith("Ready"))) is not null) break;
                }
                break;
            case "wait": await Task.Delay(int.Parse(rest)); break;
        }
        RefreshShell();
    }
}
