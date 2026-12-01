using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;

namespace DbCowboy;

internal sealed partial class ArangoWorkspace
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
        var more = await CloseCursor(response).ConfigureAwait(false);
        var documents = response.GetProperty("result");
        if (documents.ValueKind != JsonValueKind.Array) throw new InvalidDataException("ArangoDB returned an unexpected document set.");
        return new Preview(documents.EnumerateArray().Take(pageSize).ToArray(), more || documents.GetArrayLength() > pageSize);
    }

    /// <summary>Closes a cursor the server is still holding open. Returns whether more results were left.</summary>
    async Task<bool> CloseCursor(JsonElement response)
    {
        var more = response.TryGetProperty("hasMore", out var hasMore) && hasMore.GetBoolean();
        if (more && response.TryGetProperty("id", out var identifier) && identifier.GetString() is { } cursor)
        {
            using var cleanup = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            try { await Request(HttpMethod.Delete, $"_api/cursor/{Uri.EscapeDataString(cursor)}", null, cleanup.Token).ConfigureAwait(false); }
            catch (Exception ex) when (ex is HttpRequestException or JsonException or OperationCanceledException or InvalidDataException) { }
        }
        return more;
    }

    // ---- AQL ----

    internal const int AqlRowLimit = 100;
    const int aqlTextLimit = 256 * 1024;
    /// <summary>What ArangoDB's parser reported: the collections a query names and the bind parameters it declares.</summary>
    internal sealed record AqlCheck(IReadOnlyList<string> Collections, IReadOnlyList<string> Parameters);
    internal sealed record AqlResult(IReadOnlyList<JsonElement> Rows, bool More, double Seconds, long ScannedFull,
        long ScannedIndex, long Filtered, IReadOnlyList<string> Warnings);
    /// <summary>One step of an execution plan, in the order the server runs it. Cost is the running total; Node is the plan node's id.</summary>
    internal sealed record AqlStep(int Depth, string Label, string Detail, double Items, double Cost, bool FullScan, int Node = 0);
    internal sealed record AqlPlan(IReadOnlyList<AqlStep> Steps, IReadOnlyList<string> Rules, double Cost,
        IReadOnlyList<string> Indexes, IReadOnlyList<string> Warnings);

    static readonly HashSet<string> modifyingNodes = new(["insert", "update", "replace", "remove", "upsert"], StringComparer.Ordinal);

    /// <summary>
    /// Whether ArangoDB's syntax tree contains an operation that writes. The server parses the query, so comments,
    /// strings and odd spacing can't hide a write the way they can from a text check.
    /// </summary>
    internal static bool Modifies(JsonElement nodes)
    {
        if (nodes.ValueKind != JsonValueKind.Array) return false;
        foreach (var node in nodes.EnumerateArray())
        {
            if (node.ValueKind != JsonValueKind.Object) continue;
            if (node.TryGetProperty("type", out var type) && type.ValueKind == JsonValueKind.String && modifyingNodes.Contains(type.GetString()!))
                return true;
            if (node.TryGetProperty("subNodes", out var children) && Modifies(children)) return true;
        }
        return false;
    }

    /// <summary>Reads the bind parameters box: empty, or one JSON object.</summary>
    internal static Dictionary<string, JsonElement> ParseBindParameters(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return [];
        if (Encoding.UTF8.GetByteCount(text) > aqlTextLimit) throw new ArgumentException("The bind parameters are too large to send.");
        try
        {
            using var json = JsonDocument.Parse(text);
            if (json.RootElement.ValueKind != JsonValueKind.Object) throw new JsonException();
            return json.RootElement.EnumerateObject().ToDictionary(item => item.Name, item => item.Value.Clone(), StringComparer.Ordinal);
        }
        catch (JsonException) { throw new ArgumentException("Enter bind parameters as one JSON object, like {\"state\": \"received\"}."); }
    }

    static string CheckText(string query)
    {
        if (string.IsNullOrWhiteSpace(query)) throw new ArgumentException("Enter an AQL query.");
        if (Encoding.UTF8.GetByteCount(query) > aqlTextLimit) throw new ArgumentException("The AQL query is too large to send.");
        return query;
    }

    /// <summary>Asks the server to parse the query and refuses one that would write.</summary>
    public async Task<AqlCheck> CheckAql(string query, CancellationToken token)
    {
        var parsed = await Request(HttpMethod.Post, "_api/query", new { query = CheckText(query) }, token).ConfigureAwait(false);
        if (!parsed.TryGetProperty("ast", out var tree) || tree.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("ArangoDB did not return a parsed query.");
        if (Modifies(tree))
            throw new ArgumentException("This query changes data. DB Cowboy runs AQL read-only, so INSERT, UPDATE, REPLACE, REMOVE and UPSERT are refused.");
        static string[] Names(JsonElement response, string member) => response.TryGetProperty(member, out var list) && list.ValueKind == JsonValueKind.Array
            ? list.EnumerateArray().Where(item => item.ValueKind == JsonValueKind.String).Select(item => item.GetString()!).ToArray() : [];
        return new AqlCheck(Names(parsed, "collections"), Names(parsed, "bindVars"));
    }

    /// <summary>The values for the parameters the query declares, in the form the server expects. Extra values are dropped.</summary>
    static Dictionary<string, JsonElement> Bind(AqlCheck check, Dictionary<string, JsonElement> values)
    {
        if (check.Parameters.FirstOrDefault(name => !values.ContainsKey(name)) is { } missing)
            throw new ArgumentException($"Add a value for @{missing} in the bind parameters.");
        return check.Parameters.ToDictionary(name => name, name => values[name], StringComparer.Ordinal);
    }

    public async Task<AqlResult> RunAql(string query, string parameters, CancellationToken token)
    {
        var values = ParseBindParameters(parameters);
        var check = await CheckAql(query, token).ConfigureAwait(false);
        var response = await Request(HttpMethod.Post, "_api/cursor", new
        {
            query, bindVars = Bind(check, values), batchSize = AqlRowLimit + 1, ttl = 10, memoryLimit = 64 * 1024 * 1024,
            options = new { maxRuntime = 12 }
        }, token).ConfigureAwait(false);
        var more = await CloseCursor(response).ConfigureAwait(false);
        var rows = response.GetProperty("result");
        if (rows.ValueKind != JsonValueKind.Array) throw new InvalidDataException("ArangoDB returned an unexpected result.");
        double seconds = 0; long full = 0, index = 0, filtered = 0;
        var warnings = new List<string>();
        if (response.TryGetProperty("extra", out var extra) && extra.ValueKind == JsonValueKind.Object)
        {
            if (extra.TryGetProperty("stats", out var stats) && stats.ValueKind == JsonValueKind.Object)
            {
                static long Count(JsonElement stats, string name) => stats.TryGetProperty(name, out var value) && value.TryGetInt64(out var number) ? number : 0;
                full = Count(stats, "scannedFull"); index = Count(stats, "scannedIndex"); filtered = Count(stats, "filtered");
                if (stats.TryGetProperty("executionTime", out var time) && time.TryGetDouble(out var elapsed)) seconds = elapsed;
            }
            warnings.AddRange(Warnings(extra));
        }
        return new AqlResult(rows.EnumerateArray().Take(AqlRowLimit).ToArray(), more || rows.GetArrayLength() > AqlRowLimit,
            seconds, full, index, filtered, warnings);
    }

    static IEnumerable<string> Warnings(JsonElement holder) =>
        holder.TryGetProperty("warnings", out var list) && list.ValueKind == JsonValueKind.Array
            ? list.EnumerateArray().Select(item => item.TryGetProperty("message", out var message) ? message.GetString() ?? "" : "").Where(text => text.Length > 0)
            : [];

    public async Task<AqlPlan> ExplainAql(string query, string parameters, CancellationToken token)
    {
        var values = ParseBindParameters(parameters);
        var check = await CheckAql(query, token).ConfigureAwait(false);
        var response = await Request(HttpMethod.Post, "_api/explain", new { query, bindVars = Bind(check, values) }, token).ConfigureAwait(false);
        if (!response.TryGetProperty("plan", out var plan) || !plan.TryGetProperty("nodes", out var nodes) || nodes.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("ArangoDB did not return an execution plan.");
        var rules = plan.TryGetProperty("rules", out var applied) && applied.ValueKind == JsonValueKind.Array
            ? applied.EnumerateArray().Select(rule => rule.GetString() ?? "").Where(rule => rule.Length > 0).ToArray() : [];
        double cost = plan.TryGetProperty("estimatedCost", out var total) && total.TryGetDouble(out var value) ? value : 0;
        var (steps, indexes) = PlanSteps(nodes);
        return new AqlPlan(steps, rules, cost, indexes, Warnings(response).ToArray());
    }

    /// <summary>
    /// Runs a read-only query with profiling (README, ArangoDB queries): the same server-side check as Run, then the
    /// cursor with options.profile = 2, which returns the plan with each node's calls, rows and run time.
    /// </summary>
    public async Task<ArangoQueries.Profile> ProfileAql(string query, string parameters, CancellationToken token)
    {
        var values = ParseBindParameters(parameters);
        var check = await CheckAql(query, token).ConfigureAwait(false);
        var response = await Request(HttpMethod.Post, "_api/cursor", new
        {
            query, bindVars = Bind(check, values), batchSize = AqlRowLimit + 1, ttl = 10, memoryLimit = 64 * 1024 * 1024,
            options = new { maxRuntime = 12, profile = 2 }
        }, token).ConfigureAwait(false);
        var more = await CloseCursor(response).ConfigureAwait(false);
        var rows = response.TryGetProperty("result", out var result) && result.ValueKind == JsonValueKind.Array ? result.GetArrayLength() : 0;
        if (!response.TryGetProperty("extra", out var extra) || !extra.TryGetProperty("plan", out var plan) ||
            !plan.TryGetProperty("nodes", out var nodes) || nodes.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("ArangoDB did not return a profiled plan.");
        var stats = extra.TryGetProperty("stats", out var s) ? s : default;
        static long Count(JsonElement holder, string name) =>
            holder.ValueKind == JsonValueKind.Object && holder.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number ? (long)value.GetDouble() : 0;
        var rules = plan.TryGetProperty("rules", out var applied) && applied.ValueKind == JsonValueKind.Array
            ? applied.EnumerateArray().Select(rule => rule.GetString() ?? "").Where(rule => rule.Length > 0).ToArray() : [];
        var (_, indexes) = PlanSteps(nodes);
        return new(ArangoQueries.Profiled(nodes, stats.ValueKind == JsonValueKind.Object && stats.TryGetProperty("nodes", out var n) ? n : default),
            ArangoQueries.Phases(extra.TryGetProperty("profile", out var phases) ? phases : default),
            stats.ValueKind == JsonValueKind.Object && stats.TryGetProperty("executionTime", out var time) && time.ValueKind == JsonValueKind.Number ? time.GetDouble() : 0,
            Math.Min(rows, AqlRowLimit), more || rows > AqlRowLimit, Count(stats, "scannedFull"), Count(stats, "scannedIndex"), Count(stats, "filtered"),
            Count(stats, "peakMemoryUsage"), rules, indexes, Warnings(extra).ToArray());
    }

    /// <summary>Turns ArangoDB's plan nodes into readable steps. Subqueries are indented between their start and end.</summary>
    internal static (IReadOnlyList<AqlStep> Steps, IReadOnlyList<string> Indexes) PlanSteps(JsonElement nodes)
    {
        static string Text(JsonElement node, string name) => node.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString()! : "";
        static double Number(JsonElement node, string name) => node.TryGetProperty(name, out var value) && value.TryGetDouble(out var number) ? number : 0;
        var steps = new List<AqlStep>();
        var indexes = new List<string>();
        int depth = 0;
        foreach (var node in nodes.EnumerateArray())
        {
            var type = Text(node, "type");
            if (type == "SubqueryEndNode") depth = Math.Max(0, depth - 1);
            var collection = Text(node, "collection");
            var detail = collection;
            var label = AqlStepLabel(type);
            if (label.Length == 0) continue;
            if (node.TryGetProperty("indexes", out var used) && used.ValueKind == JsonValueKind.Array)
            {
                var names = used.EnumerateArray().Select(index => $"{Text(index, "name")} ({Text(index, "type")})").ToArray();
                indexes.AddRange(names.Select(name => collection.Length > 0 ? $"{collection} · {name}" : name));
                detail = string.Join(" · ", new[] { collection, string.Join(", ", names) }.Where(part => part.Length > 0));
            }
            if (type == "EnumerateViewNode") detail = Text(node, "view");
            if (type == "TraversalNode" && node.TryGetProperty("graph", out var graph))
                detail = graph.ValueKind == JsonValueKind.String ? graph.GetString()! : graph.ValueKind == JsonValueKind.Array
                    ? string.Join(", ", graph.EnumerateArray().Select(edge => edge.GetString())) : "";
            if (type == "LimitNode") detail = $"offset {Number(node, "offset"):N0}, limit {Number(node, "limit"):N0}";
            steps.Add(new AqlStep(depth, label, detail, Number(node, "estimatedNrItems"), Number(node, "estimatedCost"),
                type == "EnumerateCollectionNode", (int)Number(node, "id")));
            if (type == "SubqueryStartNode") depth++;
        }
        return (steps, indexes.Distinct().ToArray());
    }

    /// <summary>A plain name for a plan node type. The empty name hides the node.</summary>
    internal static string AqlStepLabel(string type) => type switch
    {
        "SingletonNode" => "",
        "EnumerateCollectionNode" => "Full collection scan",
        "IndexNode" => "Index lookup",
        "FilterNode" => "Filter",
        "CalculationNode" => "Calculate",
        "SortNode" => "Sort",
        "LimitNode" => "Limit",
        "ReturnNode" => "Return",
        "CollectNode" => "Collect",
        "EnumerateListNode" => "Loop over a list",
        "TraversalNode" => "Graph traversal",
        "ShortestPathNode" => "Shortest path",
        "EnumeratePathsNode" => "Find paths",
        "EnumerateViewNode" => "Search a view",
        "SubqueryStartNode" => "Subquery",
        "SubqueryEndNode" => "End of subquery",
        "JoinNode" => "Join",
        "MaterializeNode" => "Fetch documents",
        "NoResultsNode" => "No results",
        "WindowNode" => "Window",
        _ => type.EndsWith("Node", StringComparison.Ordinal) ? type[..^4] : type
    };

    /// <summary>The server's version, license and mode, and the AQL queries running now and recently slow.</summary>
    public async Task<ServerOverview> ServerStatus(CancellationToken token)
    {
        var version = await Request(HttpMethod.Get, "_api/version?details=true", null, token).ConfigureAwait(false);
        static string Text(JsonElement value, string name) => value.ValueKind == JsonValueKind.Object && value.TryGetProperty(name, out var member)
            ? member.ValueKind == JsonValueKind.String ? member.GetString() ?? "" : member.ValueKind is JsonValueKind.Number ? member.GetRawText() : "" : "";
        var details = version.TryGetProperty("details", out var found) ? found : default;
        var facts = ServerFacts.Kept(
            ("Version", Text(version, "version")),
            ("License", Text(version, "license") switch { "enterprise" => "Enterprise", "community" => "Community", var other => other }),
            ("Deployment", Text(details, "mode")),
            ("Role", Text(details, "role")),
            ("Storage engine", Text(details, "engine")),
            ("Database", database));
        var activity = ServerFacts.Table("Query", "State", "Seconds", "User", "Started", "AQL");
        var notes = new List<string>();
        foreach (var (path, label) in new[] { ("_api/query/current", "running"), ("_api/query/slow", "slow") })
        {
            try
            {
                var list = await Request(HttpMethod.Get, path, null, token).ConfigureAwait(false);
                if (list.ValueKind != JsonValueKind.Array) continue;
                foreach (var query in list.EnumerateArray().Take(100))
                {
                    var aql = Text(query, "query");
                    activity.Rows.Add(Text(query, "id"), label == "slow" ? "Finished, slow" : Text(query, "state").OrIfEmpty("Running"),
                        double.TryParse(Text(query, "runTime"), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var time)
                            ? time.ToString("N2", System.Globalization.CultureInfo.InvariantCulture) : "",
                        Text(query, "user"), Text(query, "started"), aql.Length > 300 ? aql[..300] + "…" : aql);
                }
            }
            catch (HttpRequestException error) { notes.Add($"The {label} query list is unavailable: {error.Message}"); }
        }
        notes.Insert(0, "AQL queries running now and recent slow queries in this database.");
        return new ServerOverview(facts, activity, string.Join(" ", notes));
    }

    static string DisplayError(HttpStatusCode status) => status switch
    {
        HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden => "ArangoDB denied access. Check the account and database permissions.",
        HttpStatusCode.NotFound => "The ArangoDB database or collection could not be found.",
        _ => $"ArangoDB declined the request (HTTP {(int)status})."
    };

    /// <summary>
    /// The server's own message for a query error (AQL syntax, a missing collection or bind parameter), which says
    /// what is wrong and where. Other failures keep the generic message.
    /// </summary>
    static async Task<string?> QueryError(HttpResponseMessage response, CancellationToken token)
    {
        if (response.StatusCode is not (HttpStatusCode.BadRequest or HttpStatusCode.NotFound)) return null;
        try
        {
            var body = await response.Content.ReadAsByteArrayAsync(token).ConfigureAwait(false);
            if (body.Length > 64 * 1024) return null;
            using var json = JsonDocument.Parse(body);
            var root = json.RootElement;
            if (!root.TryGetProperty("errorNum", out var code) || !code.TryGetInt32(out var number) ||
                !root.TryGetProperty("errorMessage", out var message) || message.GetString() is not { Length: > 0 } text) return null;
            return number is 1203 or (>= 1500 and < 1600) ? $"ArangoDB: {text}" : null;
        }
        catch (Exception ex) when (ex is JsonException or IOException or InvalidOperationException) { return null; }
    }

    /// <summary>The database's Foxx services (system services aside) and user-defined AQL functions (README, ArangoDB services).</summary>
    public async Task<ArangoServices.Reading> Services(CancellationToken token)
    {
        var services = new List<ArangoServices.Service>();
        var functions = new List<ArangoServices.Function>();
        string serviceNote = "", functionNote = "";
        try
        {
            var list = await Request(HttpMethod.Get, "_api/foxx?excludeSystem=true", null, token).ConfigureAwait(false);
            foreach (var item in list.EnumerateArray().Take(100))
            {
                JsonElement? details = null;
                var mount = item.TryGetProperty("mount", out var m) ? m.GetString() ?? "" : "";
                try { details = await Request(HttpMethod.Get, "_api/foxx/service?mount=" + Uri.EscapeDataString(mount), null, token).ConfigureAwait(false); }
                catch (HttpRequestException) { }
                services.Add(ArangoServices.ReadService(item, details));
            }
        }
        catch (HttpRequestException error) { serviceNote = $"The Foxx service list is unavailable: {error.Message}"; }
        try
        {
            var reply = await Request(HttpMethod.Get, "_api/aqlfunction", null, token).ConfigureAwait(false);
            foreach (var item in reply.GetProperty("result").EnumerateArray().Take(500)) functions.Add(ArangoServices.ReadFunction(item));
        }
        catch (HttpRequestException error) { functionNote = $"The AQL function list is unavailable: {error.Message}"; }
        return new(services, serviceNote, functions, functionNote);
    }

    /// <summary>
    /// Views with the fields and analyzers they index, the analyzers, and every collection's vector indexes (README,
    /// ArangoDB search). A link that indexes all fields is described by the string fields of a sample of 20 documents.
    /// </summary>
    public async Task<ArangoSearch.Reading> SearchTargets(CancellationToken token)
    {
        var reading = new ArangoSearch.Reading();
        var views = await Request(HttpMethod.Get, "_api/view", null, token).ConfigureAwait(false);
        foreach (var view in views.GetProperty("result").EnumerateArray().Take(100))
        {
            var name = view.GetProperty("name").GetString() ?? "";
            var type = view.TryGetProperty("type", out var t) ? t.GetString() ?? "" : "";
            var properties = await Request(HttpMethod.Get, $"_api/view/{Uri.EscapeDataString(name)}/properties", null, token).ConfigureAwait(false);
            var fields = new List<ArangoSearch.Field>();
            var collections = new List<string>();
            if (type == "arangosearch" && properties.TryGetProperty("links", out var links) && links.ValueKind == JsonValueKind.Object)
            {
                foreach (var link in links.EnumerateObject())
                {
                    collections.Add(link.Name);
                    var linked = ArangoSearch.LinkFields(link.Name, link.Value);
                    if (linked.Count == 0 && link.Value.TryGetProperty("includeAllFields", out var all) && all.ValueKind == JsonValueKind.True)
                    {
                        var analyzer = link.Value.TryGetProperty("analyzers", out var a) && a.ValueKind == JsonValueKind.Array && a.GetArrayLength() > 0
                            ? a.EnumerateArray().Select(x => x.GetString() ?? "").FirstOrDefault(x => x != "identity") ?? "identity" : "identity";
                        var sampled = await RunAql("FOR d IN @@c LIMIT 20 FOR a IN ATTRIBUTES(d, true) FILTER IS_STRING(d[a]) RETURN DISTINCT a",
                            JsonSerializer.Serialize(new Dictionary<string, object> { ["@c"] = link.Name }), token).ConfigureAwait(false);
                        linked.AddRange(sampled.Rows.Select(r => new ArangoSearch.Field(link.Name, r.GetString() ?? "", analyzer)).Where(f => f.Path.Length > 0).Take(20));
                    }
                    fields.AddRange(linked);
                }
            }
            else if (type == "search-alias" && properties.TryGetProperty("indexes", out var indexes) && indexes.ValueKind == JsonValueKind.Array)
            {
                foreach (var entry in indexes.EnumerateArray())
                {
                    var collection = entry.TryGetProperty("collection", out var c) ? c.GetString() ?? "" : "";
                    var indexName = entry.TryGetProperty("index", out var i) ? i.GetString() ?? "" : "";
                    collections.Add(collection);
                    var listed = await Request(HttpMethod.Get, "_api/index?collection=" + Uri.EscapeDataString(collection), null, token).ConfigureAwait(false);
                    foreach (var index in listed.GetProperty("indexes").EnumerateArray())
                        if (index.TryGetProperty("name", out var n) && n.GetString() == indexName) fields.AddRange(ArangoSearch.InvertedFields(collection, index));
                }
            }
            reading.Views.Add(new(name, type, fields, collections));
        }
        var analyzers = await Request(HttpMethod.Get, "_api/analyzer", null, token).ConfigureAwait(false);
        reading.Analyzers.AddRange(analyzers.GetProperty("result").EnumerateArray().Take(500).Select(ArangoSearch.ReadAnalyzer));
        foreach (var collection in (await Collections(token).ConfigureAwait(false)).Take(200))
        {
            var listed = await Request(HttpMethod.Get, "_api/index?collection=" + Uri.EscapeDataString(collection.Name), null, token).ConfigureAwait(false);
            foreach (var index in listed.GetProperty("indexes").EnumerateArray())
                if (ArangoSearch.ReadVector(collection.Name, index) is { } vector) reading.Vectors.Add(vector);
        }
        if (reading.Vectors.Count == 0) reading.VectorNote = ArangoSearch.VectorFlag;
        reading.Views.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
        return reading;
    }

    /// <summary>
    /// Every collection's indexes (with their memory), figures, count and schema rule (README, ArangoDB collections):
    /// two reads per collection, for at most 200 collections.
    /// </summary>
    public async Task<ArangoCollections.Reading> CollectionDetails(CancellationToken token)
    {
        var reading = new ArangoCollections.Reading();
        var known = await Collections(token).ConfigureAwait(false);
        if (known.Count > 200) reading.Notes.Add($"Showing the first 200 of {known.Count:N0} collections.");
        foreach (var collection in known.Take(200))
        {
            var name = Uri.EscapeDataString(collection.Name);
            var figures = await Request(HttpMethod.Get, $"_api/collection/{name}/figures?details=true", null, token).ConfigureAwait(false);
            reading.Collections.Add(ArangoCollections.ReadDetail(collection.Name, collection.Edge, figures));
            var listed = await Request(HttpMethod.Get, $"_api/index?collection={name}&withStats=true", null, token).ConfigureAwait(false);
            foreach (var index in listed.GetProperty("indexes").EnumerateArray()) reading.Indexes.Add(ArangoCollections.ReadIndex(collection.Name, index));
        }
        return reading;
    }

    /// <summary>
    /// The query tracking settings and the queries running now and recently slow (README, ArangoDB queries). A list
    /// the account may not read is noted rather than failing the rest.
    /// </summary>
    public async Task<ArangoQueries.Reading> Queries(CancellationToken token)
    {
        var reading = new ArangoQueries.Reading();
        try { reading.Tracking = ArangoQueries.ReadTracking(await Request(HttpMethod.Get, "_api/query/properties", null, token).ConfigureAwait(false)); }
        catch (HttpRequestException error) { reading.Notes.Add($"The tracking settings are unavailable: {error.Message}"); }
        foreach (var (path, slow) in new[] { ("_api/query/current", false), ("_api/query/slow", true) })
        {
            try
            {
                var list = await Request(HttpMethod.Get, path, null, token).ConfigureAwait(false);
                if (list.ValueKind != JsonValueKind.Array) continue;
                foreach (var item in list.EnumerateArray().Take(200).Where(item => item.ValueKind == JsonValueKind.Object))
                    (slow ? reading.Slow : reading.Running).Add(ArangoQueries.ReadQuery(item, slow));
            }
            catch (HttpRequestException error) { reading.Notes.Add($"The {(slow ? "slow" : "running")} query list is unavailable: {error.Message}"); }
        }
        return reading;
    }

    /// <summary>A view searched for words, best BM25 first (README, ArangoDB search).</summary>
    public async Task<SearchHits.Search> SearchView(ArangoSearch.View view, string words, int limit, CancellationToken token)
    {
        if (string.IsNullOrWhiteSpace(words)) throw new ArgumentException("Enter words to search for.");
        var (query, parameters) = ArangoSearch.TextQuery(view, words.Trim(), Math.Clamp(limit, 1, 100));
        var watch = System.Diagnostics.Stopwatch.StartNew();
        var result = await RunAql(query, parameters, token).ConfigureAwait(false);
        return new("Text", view.Name, words.Trim(), "BM25", false, result.Rows.Select(ArangoSearch.Hit).ToList(), watch.Elapsed.TotalMilliseconds);
    }

    /// <summary>The documents nearest a vector by a vector index, by its metric (README, ArangoDB search).</summary>
    public async Task<SearchHits.Search> SearchVector(ArangoSearch.VectorIndex index, string text, int limit, CancellationToken token)
    {
        var (query, parameters) = ArangoSearch.VectorQuery(index, SearchHits.ParseVector(text), Math.Clamp(limit, 1, 100));
        var (_, lower, measure) = ArangoSearch.Metric(index.Metric);
        var watch = System.Diagnostics.Stopwatch.StartNew();
        var result = await RunAql(query, parameters, token).ConfigureAwait(false);
        return new("Vector", $"{index.Collection}.{index.Field}", text.Trim(), measure, lower, result.Rows.Select(ArangoSearch.Hit).ToList(), watch.Elapsed.TotalMilliseconds);
    }

    /// <summary>How an analyzer splits a text, from TOKENS() (README, ArangoDB search).</summary>
    public async Task<IReadOnlyList<string>> Tokens(string analyzer, string text, CancellationToken token)
    {
        if (text.Length == 0) throw new ArgumentException("Enter some text to split.");
        if (text.Length > 10_000) throw new ArgumentException("Try an analyzer on at most 10,000 characters.");
        var result = await RunAql("RETURN TOKENS(@text, @analyzer)", JsonSerializer.Serialize(new { text, analyzer }), token).ConfigureAwait(false);
        return result.Rows.FirstOrDefault() is { ValueKind: JsonValueKind.Array } tokens
            ? tokens.EnumerateArray().Take(500).Select(t => t.ValueKind == JsonValueKind.String ? t.GetString() ?? "" : t.GetRawText()).ToList()
            : [];
    }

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
        if (!response.IsSuccessStatusCode)
            throw new HttpRequestException(await QueryError(response, timeout.Token).ConfigureAwait(false) ?? DisplayError(response.StatusCode), null, response.StatusCode);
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
