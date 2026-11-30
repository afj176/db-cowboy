using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;

namespace DbCowboy;

internal sealed class ArangoWorkspace
{
    const int pageSize = 50;
    const int responseLimit = 16 * 1024 * 1024;
    internal sealed record Collection(string Name, bool Edge)
    {
        public override string ToString() => $"{Name} · {(Edge ? "Edges" : "Documents")}";
    }
    internal sealed record EdgeDefinition(string Collection, IReadOnlyList<string> From, IReadOnlyList<string> To);
    internal sealed record Graph(string Name, IReadOnlyList<EdgeDefinition> Edges, IReadOnlyList<string> OrphanCollections)
    {
        public override string ToString() => Name;
    }
    internal sealed record Preview(IReadOnlyList<JsonElement> Documents, bool More);
    internal sealed record Filter(string Field, JsonElement Value);

    static readonly HttpClient client = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false,
        ConnectTimeout = TimeSpan.FromSeconds(6),
        AutomaticDecompression = DecompressionMethods.All
    }) { Timeout = TimeSpan.FromSeconds(14) };

    readonly Uri root;
    readonly AuthenticationHeaderValue authorization;
    readonly string database;
    public string Identity => $"{root.Authority}/{database}";

    public ArangoWorkspace(string address)
    {
        if (!Uri.TryCreate(address, UriKind.Absolute, out var uri) || uri.Scheme is not ("http" or "https") ||
            uri.HostNameType == UriHostNameType.Unknown || uri.Port == 0 || uri.Query.Length != 0 || uri.Fragment.Length != 0 ||
            (uri.Scheme == "http" && !uri.IsLoopback))
            throw new ArgumentException("Use HTTPS for a remote ArangoDB server. HTTP is available on loopback.");
        var userInfo = uri.UserInfo.Split(':', 2);
        var user = Uri.UnescapeDataString(userInfo[0]);
        var secret = userInfo.Length == 2 ? Uri.UnescapeDataString(userInfo[1]) : "";
        database = Uri.UnescapeDataString(uri.AbsolutePath[1..]);
        if (user.Length == 0 || user.Contains(':') || user.Any(char.IsControl) ||
            database.Length == 0 || database is "." or ".." || database.Contains('/') || database.Any(char.IsControl))
            throw new ArgumentException("Include a username and one ArangoDB database name in the connection URI.");
        authorization = new AuthenticationHeaderValue("Basic", Convert.ToBase64String(Encoding.UTF8.GetBytes($"{user}:{secret}")));
        root = new UriBuilder(uri.Scheme, uri.IdnHost.Trim('[', ']'), uri.Port,
            $"/_db/{Uri.EscapeDataString(database)}/").Uri;
    }

    /// <summary>The address to save, checked by the workspace's own URI rules, and the password it carried.</summary>
    internal static (string Address, string Password) SplitPassword(string address)
    {
        address = address.Trim();
        _ = new ArangoWorkspace(address);
        var userInfo = new Uri(address).UserInfo.Split(':', 2);
        return (EngineAddress.WithoutPassword(address), userInfo.Length == 2 ? Uri.UnescapeDataString(userInfo[1]) : "");
    }

    public async Task<IReadOnlyList<Collection>> Collections(CancellationToken token)
    {
        var result = await Request(HttpMethod.Get, "_api/collection?excludeSystem=true", null, token).ConfigureAwait(false);
        return result.GetProperty("result").EnumerateArray()
            .Where(item => item.TryGetProperty("type", out var type) && type.GetInt32() is 2 or 3)
            .Select(item => new Collection(item.GetProperty("name").GetString()!, item.GetProperty("type").GetInt32() == 3))
            .OrderBy(item => item.Name, StringComparer.Ordinal).ToArray();
    }

    public async Task<IReadOnlyList<Graph>> Graphs(CancellationToken token)
    {
        static string[] CollectionNames(JsonElement array) => array.EnumerateArray().Select(value => value.GetString()!).ToArray();
        var result = await Request(HttpMethod.Get, "_api/gharial", null, token).ConfigureAwait(false);
        return result.GetProperty("graphs").EnumerateArray()
            .Select(graph => new Graph(graph.GetProperty("_key").GetString()!, graph.GetProperty("edgeDefinitions").EnumerateArray()
                .Select(edge => new EdgeDefinition(edge.GetProperty("collection").GetString()!,
                    CollectionNames(edge.GetProperty("from")), CollectionNames(edge.GetProperty("to")))).ToArray(),
                graph.TryGetProperty("orphanCollections", out var orphans) ? CollectionNames(orphans) : []))
            .OrderBy(graph => graph.Name, StringComparer.Ordinal).ToArray();
    }

    public static Filter? ParseFilter(string field, string value)
    {
        if (field.Length == 0 && value.Length == 0) return null;
        if (field.Length == 0 || System.Text.Encoding.UTF8.GetByteCount(field) > 256 || field.Contains('\0') ||
            System.Text.Encoding.UTF8.GetByteCount(value) > 128 * 1024)
            throw new ArgumentException("Enter a field name and a JSON value for the filter.");
        using var json = JsonDocument.Parse(value);
        return new Filter(field, json.RootElement.Clone());
    }

    internal sealed record EdgeEndpoint(string Collection, string Identifier)
    {
        public string FilterValue => JsonSerializer.Serialize(Identifier);
    }

    internal static EdgeEndpoint? ReadEdgeEndpoint(JsonElement document, string member)
    {
        if (document.ValueKind != JsonValueKind.Object || !document.TryGetProperty(member, out var value) ||
            value.ValueKind != JsonValueKind.String || value.GetString() is not { } identifier ||
            System.Text.Encoding.UTF8.GetByteCount(identifier) > 1024 || identifier.Contains('\0')) return null;
        var separator = identifier.IndexOf('/');
        if (separator <= 0 || separator == identifier.Length - 1 || separator != identifier.LastIndexOf('/')) return null;
        return new EdgeEndpoint(identifier[..separator], identifier);
    }

    public async Task<Preview> Browse(Collection collection, int page, Filter? filter, CancellationToken token)
    {
        if (page < 0) throw new ArgumentOutOfRangeException(nameof(page));
        var variables = new Dictionary<string, object?>
        {
            ["@collection"] = collection.Name, ["offset"] = (long)page * pageSize, ["limit"] = pageSize + 1
        };
        var clause = "";
        if (filter is not null)
        {
            variables["field"] = filter.Field;
            variables["value"] = filter.Value;
            clause = " FILTER HAS(doc,@field) AND doc[@field] == @value";
        }
        var query = $"FOR doc IN @@collection{clause} SORT doc._key LIMIT @offset,@limit RETURN doc";
        var response = await Request(HttpMethod.Post, "_api/cursor", new
        {
            query, bindVars = variables, batchSize = pageSize + 1, ttl = 10, memoryLimit = 32 * 1024 * 1024,
            options = new { maxRuntime = 8 }
        }, token).ConfigureAwait(false);
        var more = response.TryGetProperty("hasMore", out var hasMore) && hasMore.GetBoolean();
        if (more && response.TryGetProperty("id", out var identifier) && identifier.GetString() is { } cursor)
        {
            using var cleanup = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            try { await Request(HttpMethod.Delete, $"_api/cursor/{Uri.EscapeDataString(cursor)}", null, cleanup.Token).ConfigureAwait(false); }
            catch (Exception ex) when (ex is HttpRequestException or JsonException or OperationCanceledException or InvalidDataException) { }
        }
        var documents = response.GetProperty("result");
        if (documents.ValueKind != JsonValueKind.Array) throw new InvalidDataException("ArangoDB returned an unexpected document set.");
        return new Preview(documents.EnumerateArray().Take(pageSize).ToArray(), more || documents.GetArrayLength() > pageSize);
    }

    static string DisplayError(HttpStatusCode status) => status switch
    {
        HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden => "ArangoDB denied access. Check the account and database permissions.",
        HttpStatusCode.NotFound => "The ArangoDB database or collection could not be found.",
        _ => $"ArangoDB declined the request (HTTP {(int)status})."
    };

    async Task<JsonElement> Request(HttpMethod method, string path, object? body, CancellationToken token)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(TimeSpan.FromSeconds(14));
        using var request = new HttpRequestMessage(method, new Uri(root, path));
        request.Headers.Authorization = authorization;
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        if (body is not null)
        {
            request.Content = new ByteArrayContent(JsonSerializer.SerializeToUtf8Bytes(body));
            request.Content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
        }
        using var response = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, timeout.Token).ConfigureAwait(false);
        if (!response.IsSuccessStatusCode) throw new HttpRequestException(DisplayError(response.StatusCode), null, response.StatusCode);
        if (response.Content.Headers.ContentLength > responseLimit) throw new InvalidDataException("The ArangoDB response exceeded the preview limit.");
        await using var stream = await response.Content.ReadAsStreamAsync(timeout.Token).ConfigureAwait(false);
        using var buffer = new MemoryStream();
        var chunk = new byte[8192];
        int count;
        while ((count = await stream.ReadAsync(chunk, timeout.Token).ConfigureAwait(false)) > 0)
        {
            if (buffer.Length + count > responseLimit) throw new InvalidDataException("The ArangoDB response exceeded the preview limit.");
            buffer.Write(chunk, 0, count);
        }
        buffer.Position = 0;
        using var parsed = await JsonDocument.ParseAsync(buffer, cancellationToken: timeout.Token).ConfigureAwait(false);
        return parsed.RootElement.Clone();
    }
}
