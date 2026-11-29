using System.Security.Cryptography;
using System.Text;
using Renci.SshNet;
using Renci.SshNet.Common;

namespace DbCowboy;

/// <summary>The SSH server presented a different host key from the one recorded for this connection.</summary>
public sealed class SshHostKeyChangedException(string host, string expected, string seen)
    : Exception($"The SSH server {host} presented a different host key than the one recorded for this connection.\nRecorded: {expected}\nPresented: {seen}")
{
    public string Seen { get; } = seen;
}

/// <summary>
/// The SSH server is new to this connection and not in the user's known_hosts. Nothing was sent: the handshake stopped
/// before authentication so the user can check <see cref="Fingerprint"/> and connect again with it recorded.
/// </summary>
public sealed class SshHostKeyUnknownException(string user, string host, int port, string keyType, string fingerprint)
    : Exception($"DB Cowboy has not connected to {user}@{host}:{port} before. Check that this fingerprint matches the server's before you trust it.\n{keyType} {fingerprint}")
{
    /// <summary>user@host:port, as the prompt shows it.</summary>
    public string Target { get; } = $"{user}@{host}:{port}";
    public string KeyType { get; } = keyType;
    /// <summary>"SHA256:…", the form recorded with the connection.</summary>
    public string Fingerprint { get; } = fingerprint;
}

/// <summary>The SSH private key file could not be used: wrong or missing passphrase, or not a key SSH.NET reads.</summary>
public sealed class SshKeyException(string path, bool needsPassphrase, Exception inner) : Exception(inner.Message, inner)
{
    public string Path { get; } = path;
    /// <summary>The key is encrypted and no passphrase was given.</summary>
    public bool NeedsPassphrase { get; } = needsPassphrase;
}

/// <summary>
/// A local port forwarded through an SSH server to the database, for servers that are only reachable from
/// inside their own network. The port listens on 127.0.0.1 only and lives as long as the session.
/// </summary>
public sealed class SshTunnel : IDisposable
{
    readonly SshClient client; readonly ForwardedPortLocal forward;
    public int LocalPort => (int)forward.BoundPort;
    /// <summary>The server's host key fingerprint as seen on this connection, as "SHA256:…".</summary>
    public string HostKey { get; }
    SshTunnel(SshClient client, ForwardedPortLocal forward, string hostKey) { this.client = client; this.forward = forward; HostKey = hostKey; }

    public static async Task<SshTunnel> Open(Profile profile, CancellationToken ct)
    {
        string secret = Store.Unprotect(profile.SshSecret);
        var methods = new List<AuthenticationMethod>();
        if (profile.SshKeyFile.Trim().Length > 0)
        {
            PrivateKeyFile key;
            try { key = secret.Length > 0 ? new PrivateKeyFile(profile.SshKeyFile, secret) : new PrivateKeyFile(profile.SshKeyFile); }
            catch (Exception e) when (e is not (FileNotFoundException or DirectoryNotFoundException or UnauthorizedAccessException)) { throw new SshKeyException(profile.SshKeyFile, e is SshPassPhraseNullOrEmptyException, e); }
            methods.Add(new PrivateKeyAuthenticationMethod(profile.SshUser, key));
        }
        else
        {
            methods.Add(new PasswordAuthenticationMethod(profile.SshUser, secret));
            // Many servers ask for the password through keyboard-interactive instead of the password method.
            var interactive = new KeyboardInteractiveAuthenticationMethod(profile.SshUser);
            interactive.AuthenticationPrompt += (_, e) => { foreach (var prompt in e.Prompts) prompt.Response = secret; };
            methods.Add(interactive);
        }
        var client = new SshClient(new ConnectionInfo(profile.SshHost, profile.SshPort, profile.SshUser, methods.ToArray()) { Timeout = TimeSpan.FromSeconds(10) }) { KeepAliveInterval = TimeSpan.FromSeconds(30) };
        string expected = profile.SshHostKey, seen = "", keyName = ""; bool unknown = false;
        // A recorded key must match exactly. Without one, a key the user's own known_hosts lists is trusted; any other
        // key stops the handshake here, before a password or key is sent, so the user can confirm it first.
        client.HostKeyReceived += (_, e) =>
        {
            seen = Fingerprint(e.HostKey); keyName = e.HostKeyName;
            if (expected.Length > 0) { e.CanTrust = expected == seen; return; }
            e.CanTrust = KnownHost(ReadKnownHosts(), profile.SshHost, profile.SshPort, e.HostKey);
            unknown = !e.CanTrust;
        };
        try
        {
            await client.ConnectAsync(ct);
            var forward = new ForwardedPortLocal("127.0.0.1", profile.Host, (uint)profile.Port);
            client.AddForwardedPort(forward); forward.Start();
            return new(client, forward, seen);
        }
        catch (Exception) when (expected.Length > 0 && seen.Length > 0 && seen != expected) { client.Dispose(); throw new SshHostKeyChangedException(profile.SshHost, expected, seen); }
        catch (Exception) when (unknown && seen.Length > 0) { client.Dispose(); throw new SshHostKeyUnknownException(profile.SshUser, profile.SshHost, profile.SshPort, KeyType(keyName), seen); }
        catch { client.Dispose(); throw; }
    }

    /// <summary>The OpenSSH form of a host key's fingerprint: "SHA256:" and the unpadded base64 of the key blob's SHA-256.</summary>
    public static string Fingerprint(byte[] hostKey) => "SHA256:" + Convert.ToBase64String(SHA256.HashData(hostKey)).TrimEnd('=');

    /// <summary>The key type as ssh-keygen prints it: ED25519, RSA, ECDSA or DSA.</summary>
    public static string KeyType(string hostKeyName) => hostKeyName switch
    {
        "ssh-ed25519" => "ED25519", "ssh-ed448" => "ED448", "ssh-dss" => "DSA",
        _ when hostKeyName.StartsWith("ecdsa-", StringComparison.Ordinal) => "ECDSA",
        _ when hostKeyName is "ssh-rsa" || hostKeyName.StartsWith("rsa-sha2-", StringComparison.Ordinal) => "RSA",
        _ => hostKeyName.ToUpperInvariant()
    };

    static string[] ReadKnownHosts()
    {
        try { return File.ReadAllLines(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".ssh", "known_hosts")); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException) { return []; }
    }

    /// <summary>
    /// Whether OpenSSH known_hosts lines list <paramref name="hostKey"/> for this host: plain or hashed (|1|) names,
    /// "[host]:port" for a port other than 22, comma lists and !negation. Wildcards and @cert-authority lines are not
    /// used; a key marked @revoked is never trusted.
    /// </summary>
    public static bool KnownHost(IEnumerable<string> lines, string host, int port, byte[] hostKey)
    {
        string name = port == 22 ? host : $"[{host}]:{port}", key = Convert.ToBase64String(hostKey); bool listed = false;
        foreach (var raw in lines)
        {
            var parts = raw.Trim().Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length == 0 || parts[0].StartsWith('#')) continue;
            string marker = parts[0].StartsWith('@') ? parts[0] : "";
            int at = marker.Length > 0 ? 1 : 0;
            if (parts.Length < at + 3 || parts[at + 2] != key || !HostMatches(parts[at], name)) continue;
            if (marker == "@revoked") return false;
            if (marker.Length == 0) listed = true;
        }
        return listed;
    }

    static bool HostMatches(string field, string name)
    {
        if (field.StartsWith("|1|", StringComparison.Ordinal))
        {
            var hashed = field.Split('|');
            if (hashed.Length != 4) return false;
            try { return Convert.ToBase64String(HMACSHA1.HashData(Convert.FromBase64String(hashed[2]), Encoding.UTF8.GetBytes(name))) == hashed[3]; }
            catch (FormatException) { return false; }
        }
        bool match = false;
        foreach (var pattern in field.Split(','))
        {
            bool negated = pattern.StartsWith('!');
            if (!string.Equals(negated ? pattern[1..] : pattern, name, StringComparison.OrdinalIgnoreCase)) continue;
            if (negated) return false;
            match = true;
        }
        return match;
    }

    public void Dispose()
    {
        try { if (forward.IsStarted) forward.Stop(); } catch { }
        client.Dispose();
    }
}
