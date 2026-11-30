using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// The graph explorer for an ArangoDB named graph (README, ArangoDB graph): start from a document, draw its neighbours
/// to a chosen depth and direction, click a document to draw its neighbours too, or find the shortest path to another
/// document. Every read is one AQL traversal sent through the workspace's read-only AQL path.
/// </summary>
internal sealed class ArangoGraph
{
    public const int NodeLimit = 300;
    public static readonly string[] Directions = ["ANY", "OUTBOUND", "INBOUND"];

    public sealed record Node(string Id, string Label, string Collection, string Document);
    public sealed record Edge(string Id, string From, string To, string Collection);

    public string Graph { get; set; } = "";
    public string Start { get; set; } = "";
    public int Depth { get; set; } = 1;
    public string Direction { get; set; } = "ANY";
    public string Target { get; set; } = "";
    public string Selected { get; private set; } = "";
    public bool Capped { get; private set; }
    public List<string> Missing { get; } = [];
    readonly Dictionary<string, Node> nodes = new(StringComparer.Ordinal);
    readonly Dictionary<string, Edge> edges = new(StringComparer.Ordinal);
    public IReadOnlyCollection<Node> Nodes => nodes.Values;
    public IReadOnlyCollection<Edge> Edges => edges.Values;

    const string Vertex = """{ id: x._id, label: TO_STRING(x.name || x.title || x.label || x._key), doc: UNSET(x, "_rev") }""";

    static string Project(string name) => Vertex.Replace("x.", name + ".", StringComparison.Ordinal).Replace("(x,", $"({name},", StringComparison.Ordinal);

    /// <summary>The AQL for a traversal from <paramref name="from"/>, and its bind parameters as JSON.</summary>
    public static (string Query, string Parameters) Traversal(string graph, string from, int depth, string direction)
    {
        if (!Directions.Contains(direction)) throw new ArgumentException("Choose ANY, OUTBOUND or INBOUND.");
        var query = $$"""
            LET start = DOCUMENT(@start)
            RETURN {
              start: start == null ? null : {{Project("start")}},
              hops: (FOR v, e IN 1..@depth {{direction}} @start GRAPH @graph LIMIT {{NodeLimit}}
                     RETURN { v: v == null ? null : {{Project("v")}}, e: { id: e._id, from: e._from, to: e._to } })
            }
            """;
        return (query, JsonSerializer.Serialize(new { start = from, depth = Math.Clamp(depth, 1, 3), graph }));
    }

    /// <summary>The AQL for the shortest path between two documents, and its bind parameters as JSON.</summary>
    public static (string Query, string Parameters) ShortestPath(string graph, string from, string to)
    {
        var query = $$"""
            LET start = DOCUMENT(@start)
            RETURN {
              start: start == null ? null : {{Project("start")}},
              hops: (FOR v, e IN ANY SHORTEST_PATH @start TO @target GRAPH @graph
                     RETURN { v: v == null ? null : {{Project("v")}}, e: e == null ? null : { id: e._id, from: e._from, to: e._to } })
            }
            """;
        return (query, JsonSerializer.Serialize(new { start = from, target = to, graph }));
    }

    static string CollectionOf(string id) => id.Contains('/') ? id[..id.IndexOf('/')] : "";

    public void Clear()
    {
        nodes.Clear(); edges.Clear(); Missing.Clear(); Capped = false; Selected = "";
    }

    /// <summary>Adds the documents and edges of one traversal result; the start becomes selected.</summary>
    public void Merge(JsonElement row, bool select = true)
    {
        void AddNode(JsonElement vertex)
        {
            var id = vertex.GetProperty("id").GetString() ?? "";
            if (id.Length == 0 || nodes.ContainsKey(id)) return;
            if (nodes.Count >= NodeLimit) { Capped = true; return; }
            nodes[id] = new(id, vertex.GetProperty("label").GetString() ?? id, CollectionOf(id), vertex.GetProperty("doc").GetRawText());
        }
        var start = row.GetProperty("start");
        if (start.ValueKind == JsonValueKind.Object)
        {
            AddNode(start);
            if (select) Selected = start.GetProperty("id").GetString() ?? "";
        }
        foreach (var hop in row.GetProperty("hops").EnumerateArray())
        {
            var v = hop.GetProperty("v");
            if (v.ValueKind == JsonValueKind.Object) AddNode(v);
            var e = hop.GetProperty("e");
            if (e.ValueKind != JsonValueKind.Object) continue;
            var edge = new Edge(e.GetProperty("id").GetString() ?? "", e.GetProperty("from").GetString() ?? "", e.GetProperty("to").GetString() ?? "",
                CollectionOf(e.GetProperty("id").GetString() ?? ""));
            if (v.ValueKind != JsonValueKind.Object)
            {
                // A dangling edge: its far end is gone.
                var gone = nodes.ContainsKey(edge.From) ? edge.To : edge.From;
                if (!Missing.Contains(gone)) Missing.Add(gone);
                continue;
            }
            edges.TryAdd(edge.Id, edge);
        }
    }

    public void Select(string id) { if (nodes.ContainsKey(id)) Selected = id; }

    public InsightReport Report()
    {
        var collections = nodes.Values.Select(n => n.Collection).Distinct().OrderBy(c => c, StringComparer.Ordinal).ToList();
        var shown = nodes.Values.Where(n => edges.Values.Any(e => e.From == n.Id || e.To == n.Id) || n.Id == Start || n.Id == Selected).ToList();
        if (shown.Count == 0) shown = [.. nodes.Values];
        var figureNodes = shown.OrderBy(n => n.Id, StringComparer.Ordinal)
            .Select(n => new Figures.GraphNode(n.Id, n.Label, collections.IndexOf(n.Collection), n.Id == Start)).ToList();
        var figureEdges = edges.Values.OrderBy(e => e.Id, StringComparer.Ordinal).Select(e => new Figures.GraphEdge(e.From, e.To, $"{e.Id}: {e.From} → {e.To}")).ToList();
        var facts = ServerFacts.Kept(
            ("Graph", Graph),
            ("Started from", Start),
            ("Reach", Target.Length > 0 ? $"Shortest path to {Target}" : $"{Depth} {(Depth == 1 ? "step" : "steps")} · {Direction.ToLowerInvariant()}"),
            ("Documents", nodes.Count.ToString("N0", CultureInfo.InvariantCulture) + (Capped ? $" (stopped at {NodeLimit})" : "")),
            ("Edges", edges.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Collections", string.Join(", ", collections.Select(c => $"{c} {nodes.Values.Count(n => n.Collection == c)}"))),
            ("Selected", Selected),
            ("Missing documents", string.Join(", ", Missing)));
        var caption = nodes.Count == 0 ? $"{Start} wasn't found. Enter a document id such as collection/key."
            : "The copper dot is where you started; other colours are collections. Click a document to select it and draw its neighbours." +
              (Missing.Count > 0 ? $" {Missing.Count:N0} edge{(Missing.Count == 1 ? " points" : "s point")} to a document that no longer exists." : "");
        var selected = ServerFacts.Table("Field", "Value");
        if (nodes.TryGetValue(Selected, out var chosen))
        {
            using var document = JsonDocument.Parse(chosen.Document);
            foreach (var member in document.RootElement.EnumerateObject().Take(200))
            {
                var text = member.Value.ValueKind == JsonValueKind.String ? member.Value.GetString() ?? "" : member.Value.GetRawText();
                selected.Rows.Add(member.Name, text.Length > 400 ? text[..400] + "…" : text);
            }
        }
        var documents = ServerFacts.Table("Document", "Label", "Collection", "Edges");
        foreach (var n in nodes.Values.OrderBy(n => n.Id, StringComparer.Ordinal))
            documents.Rows.Add(n.Id, n.Label, n.Collection, edges.Values.Count(e => e.From == n.Id || e.To == n.Id).ToString(CultureInfo.InvariantCulture));
        var edgeTable = ServerFacts.Table("Edge", "From", "To");
        foreach (var e in edges.Values.OrderBy(e => e.Id, StringComparer.Ordinal)) edgeTable.Rows.Add(e.Id, e.From, e.To);
        return new InsightReport(facts, figureNodes.Count == 0 ? null : Figures.Graph(figureNodes, figureEdges, 860, 440, Selected), caption,
        [
            new("Selected document", nodes.ContainsKey(Selected) ? Selected : "Click a document to see its fields.", selected),
            new("Documents", "Every document drawn so far.", documents),
            new("Edges", "", edgeTable)
        ]);
    }
}
