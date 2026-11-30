using DbCowboy;
using System.Text.Json;

static void Require(bool condition, string description)
{
    if (!condition) throw new InvalidOperationException(description);
}

var endpoint = new ArangoWorkspace("https://cowboy:p%40ss@db.example.org:443/warehouse");
Require(endpoint.Identity.Contains("/warehouse") && !endpoint.Identity.Contains("p@ss"),
    "ArangoDB endpoint identity exposed credentials or lost the database.");
foreach (var address in new[] { "http://cowboy@remote.example/warehouse", "https://remote.example/warehouse",
    "https://cowboy@remote.example/", "https://cowboy@remote.example/warehouse/extra", "https://cowboy@remote.example/warehouse?t=1" })
{
    try { _ = new ArangoWorkspace(address); throw new InvalidOperationException("An invalid ArangoDB URI was accepted."); }
    catch (ArgumentException) { }
}
Require(ArangoWorkspace.ParseFilter("", "") is null &&
    ArangoWorkspace.ParseFilter("state", "null")?.Value.ValueKind == JsonValueKind.Null &&
    ArangoWorkspace.ParseFilter(" ", "true")?.Value.ValueKind == JsonValueKind.True,
    "ArangoDB typed filter parsing failed.");
foreach (var (field, value) in new[] { ("", " "), (new string('雪', 86), "null"),
    ("state", "\"" + new string('雪', 44_000) + "\"") })
{
    try { ArangoWorkspace.ParseFilter(field, value); throw new InvalidOperationException("An invalid ArangoDB filter was accepted."); }
    catch (ArgumentException) { }
}

var uri = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_ARANGO_URI");
// Saved connections: the address keeps everything but the password, and the password goes back in unchanged.
foreach (var (full, saved, secret) in new[]
{
    ("https://root:p%40ss%3Aw%2Frd@arango.example.org:8529/warehouse", "https://root@arango.example.org:8529/warehouse", "p@ss:w/rd"),
    ("http://reader@localhost:8529/warehouse", "http://reader@localhost:8529/warehouse", "")
})
{
    var (address, password) = ArangoWorkspace.SplitPassword(full);
    Require(address == saved && password == secret && ArangoWorkspace.SplitPassword(address).Password == "" &&
        ArangoWorkspace.SplitPassword(EngineAddress.WithPassword(address, password)) == (saved, secret),
        $"A saved ArangoDB address must drop only the password: {address}");
}

if (uri is null)
{
    Require(args.Contains("--parser-only"), "Set DBCOWBOY_TEST_ARANGO_URI or pass --parser-only.");
    Console.WriteLine("ArangoDB URI, transport and filter checks passed.");
    return;
}
using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(30));
var session = new ArangoWorkspace(uri);
var collections = await session.Collections(cancellation.Token);
Require(collections.Count == 4 && collections.Single(collection => collection.Name == "routes").Edge,
    "ArangoDB did not distinguish document and edge collections.");
var graphs = await session.Graphs(cancellation.Token);
Require(graphs is [{ Name: "registry", Edges: [{ Collection: "routes", From: ["shipments"], To: ["warehouses"] }], OrphanCollections: ["depots"] }],
    "ArangoDB graph definitions were lost.");
var orphan = await session.Browse(collections.Single(item => item.Name == "depots" && !item.Edge), 0, null, cancellation.Token);
Require(orphan.Documents.Count == 1 && orphan.Documents[0].GetProperty("_key").GetString() == "overflow",
    "ArangoDB orphan collection browse failed.");
var collection = collections.Single(collection => collection.Name == "shipments");
var first = await session.Browse(collection, 0, null, cancellation.Token);
var second = await session.Browse(collection, 1, null, cancellation.Token);
Require(first.More && first.Documents.Count == 50 && second.Documents.Count == 3 &&
    !second.More && second.Documents[0].GetProperty("_key").GetString() == "051", "ArangoDB bounded paging failed.");
var selected = await session.Browse(collection, 0, ArangoWorkspace.ParseFilter("state", "\"received\""), cancellation.Token);
Require(selected.Documents.Count == 1 && selected.Documents[0].GetProperty("detail").GetProperty("stops")[1].ValueKind == JsonValueKind.Null,
    "ArangoDB JSON selection or typed filtering failed.");
var edgeCollection = collections.Single(item => item.Edge);
var edges = await session.Browse(edgeCollection, 0, ArangoWorkspace.ParseFilter("_key", "\"audit\""), cancellation.Token);
Require(edges.Documents.Count == 1 && edges.Documents[0].GetProperty("_from").GetString() == "shipments/001" &&
    edges.Documents[0].GetProperty("_to").GetString() == "warehouses/western", "ArangoDB edge endpoints were lost.");
var destination = ArangoWorkspace.ReadEdgeEndpoint(edges.Documents[0], "_to") ?? throw new InvalidDataException("Missing edge link.");
var followed = await session.Browse(collections.Single(item => item.Name == destination.Collection), 0,
    ArangoWorkspace.ParseFilter("_id", destination.FilterValue), cancellation.Token);
Require(followed.Documents.Count == 1 && followed.Documents[0].GetProperty("_key").GetString() == "western" && !followed.More,
    "Following the edge did not open the exact destination document.");
var dangling = await session.Browse(edgeCollection, 0, ArangoWorkspace.ParseFilter("_key", "\"dangling\""), cancellation.Token);
var missing = ArangoWorkspace.ReadEdgeEndpoint(dangling.Documents.Single(), "_to") ?? throw new InvalidDataException("Missing edge link.");
var unavailable = await session.Browse(collections.Single(item => item.Name == missing.Collection), 0,
    ArangoWorkspace.ParseFilter("_id", missing.FilterValue), cancellation.Token);
Require(unavailable.Documents.Count == 0 && !unavailable.More, "A missing vertex matched another document.");
Console.WriteLine("ArangoDB discovery, bounded documents, typed filters, named graphs and edge previews passed.");
