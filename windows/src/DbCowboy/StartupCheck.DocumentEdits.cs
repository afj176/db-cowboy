using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DbCowboy;

public sealed partial class MainWindow
{
    /// <summary>
    /// Reviewed document edits in the MongoDB or ArangoDB workspace, read-only: off when the collection opened, turned
    /// on it checks the collection and enables staging, and off again it stages nothing. Nothing is staged or applied.
    /// </summary>
    async Task VerifyDocumentEditsToggle(string route, string collection, Func<bool> idle)
    {
        var toggle = RequireControl<CheckBox>(route, control => Equals(control.Content, "Enable document edits"), "Enable document edits");
        var insert = RequireControl<Button>(route, control => Equals(control.Content, "Insert document"), "Insert document");
        if (toggle.IsChecked != false || !toggle.IsEnabled || StagingShown(insert) || DocumentChangesPending)
            throw new InvalidOperationException($"{route} document edits were not off and read-only when {collection} opened.");
        toggle.IsChecked = true;
        var on = $"Document edits on for {collection}";
        await AwaitStartupFixture(() => idle() && StagingShown(insert) && insert.IsEnabled &&
            FindControl<TextBlock>(route, text => text.Text.StartsWith(on, StringComparison.Ordinal)) is not null, $"{route} document edits toggle");
        toggle.IsChecked = false;
        if (StagingShown(insert) || DocumentChangesPending)
            throw new InvalidOperationException($"{route} document edits did not turn off.");
    }
}
