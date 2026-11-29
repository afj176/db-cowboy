using Microsoft.UI.Xaml;
namespace DbCowboy;

public partial class App : Application
{
    // Kept alive for the full process lifetime; Setup checks this before replacing files.
    readonly System.Threading.Mutex installerMutex=new(false,@"Local\DbCowboy.Postgres.App");
    Window? window;
    readonly StartupCheck? startupCheck;
    public App()
    {
        var args = Environment.GetCommandLineArgs();
        startupCheck = StartupCheck.Prepare(args);
        ShellIdentity.Initialize();
        if (args.Contains("--integration-ui") && string.IsNullOrEmpty(Environment.GetEnvironmentVariable("DBCOWBOY_DATA_HOME")))
            Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", Path.Combine(AppContext.BaseDirectory, "ui-qa-data"));
        InitializeComponent();
        UnhandledException += (_, e) =>
        {
            WriteCrash(e.Exception);
            // A stray exception from an async event handler should not close every open session and staged edit.
            // Startup checks still fail hard so packaging catches the problem.
            if (startupCheck is null && e.Exception is not (OutOfMemoryException or StackOverflowException or AccessViolationException))
                e.Handled = true;
        };
        TaskScheduler.UnobservedTaskException += (_, e) => { WriteCrash(e.Exception); e.SetObserved(); };
    }

    void WriteCrash(Exception error)
    {
        if (startupCheck is not null) startupCheck.Finish(error);
        try
        {
            Directory.CreateDirectory(Store.Root);
            File.AppendAllText(Path.Combine(Store.Root, "crash.txt"), $"[{DateTimeOffset.Now:O}]{Environment.NewLine}{error}{Environment.NewLine}{Environment.NewLine}");
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        try
        {
            var workspace = new MainWindow();
            if (startupCheck is not null) workspace.CheckStartup(startupCheck);
            window = workspace;
            window.Activate();
        }
        catch (Exception error) { WriteCrash(error); throw; }
    }
}

