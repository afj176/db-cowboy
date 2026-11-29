namespace DbCowboy;

/// <summary>
/// Takes the password out of a connection URI and puts it back, as text, so a saved address is exactly what the
/// workspace connects to minus the secret. Each engine checks the URI with its own parser first (SplitPassword in
/// its workspace); this only edits the user-info part of the authority.
/// </summary>
public static class EngineAddress
{
    /// <summary>The user-info span ("user:secret") of <paramref name="address"/>, or null when it has none.</summary>
    static (int Start, int At)? UserInfo(string address)
    {
        int scheme = address.IndexOf("://", StringComparison.Ordinal);
        if (scheme < 0) return null;
        int start = scheme + 3, end = address.IndexOfAny(['/', '?', '#'], start);
        if (end < 0) end = address.Length;
        int at = address.LastIndexOf('@', end - 1, end - start);
        return at < 0 ? null : (start, at);
    }

    /// <summary>The address without its password: "scheme://user:secret@host" becomes "scheme://user@host", and "scheme://:secret@host" becomes "scheme://host".</summary>
    public static string WithoutPassword(string address)
    {
        if (UserInfo(address) is not { } info) return address;
        var (start, at) = info;
        int colon = address.IndexOf(':', start, at - start);
        if (colon < 0) return address;
        return colon == start ? address[..start] + address[(at + 1)..] : address[..colon] + address[at..];
    }

    /// <summary>Puts <paramref name="password"/> back into an address made by <see cref="WithoutPassword"/>. An empty password leaves the address as it is.</summary>
    public static string WithPassword(string address, string password)
    {
        if (password.Length == 0) return address;
        string secret = ":" + Uri.EscapeDataString(password);
        if (UserInfo(address) is { } info)
            return address.IndexOf(':', info.Start, info.At - info.Start) >= 0 ? address : address[..info.At] + secret + address[info.At..];
        int scheme = address.IndexOf("://", StringComparison.Ordinal);
        if (scheme < 0) throw new ArgumentException("The saved address is not a connection URI.");
        return address[..(scheme + 3)] + secret + "@" + address[(scheme + 3)..];
    }
}
