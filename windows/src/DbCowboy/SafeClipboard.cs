using System.Runtime.InteropServices;
using Windows.ApplicationModel.DataTransfer;

namespace DbCowboy;

/// <summary>
/// The Windows clipboard is a shared resource: another process holding it open makes SetContent throw
/// (CLIPBRD_E_CANT_OPEN). A copy that fails should never take the workspace down with it.
/// </summary>
static class SafeClipboard
{
    public static bool Set(DataPackage data)
    {
        for (int attempt = 0; attempt < 3; attempt++)
        {
            try { Clipboard.SetContent(data); return true; }
            catch (COMException) { Thread.Sleep(25); }
        }
        return false;
    }

    public static bool SetText(string text)
    {
        var data = new DataPackage();
        data.SetText(text);
        return Set(data);
    }
}
