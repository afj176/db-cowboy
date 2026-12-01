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

// AQL: writes are found in ArangoDB's syntax tree, at any depth.
static JsonElement Json(string text) { using var document = JsonDocument.Parse(text); return document.RootElement.Clone(); }
Require(!ArangoWorkspace.Modifies(Json("""[{"type":"root","subNodes":[{"type":"for","subNodes":[{"type":"collection","name":"shipments"}]},{"type":"return","subNodes":[]}]}]""")) &&
    ArangoWorkspace.Modifies(Json("""[{"type":"root","subNodes":[{"type":"let","subNodes":[{"type":"subquery","subNodes":[{"type":"remove","subNodes":[]}]}]}]}]""")) &&
    ArangoWorkspace.Modifies(Json("""[{"type":"root","subNodes":[{"type":"upsert"}]}]""")),
    "AQL writes were not found in the parsed query.");
Require(ArangoWorkspace.ParseBindParameters(" ").Count == 0 &&
    ArangoWorkspace.ParseBindParameters("""{"state":"received","@coll":"shipments"}""")["@coll"].GetString() == "shipments",
    "AQL bind parameters were not read.");
foreach (var text in new[] { "[1]", "\"text\"", "{" })
{
    try { ArangoWorkspace.ParseBindParameters(text); throw new InvalidOperationException("Invalid AQL bind parameters were accepted."); }
    catch (ArgumentException) { }
}
var (planSteps, planIndexes) = ArangoWorkspace.PlanSteps(Json("""
    [{"type":"SingletonNode","estimatedCost":1,"estimatedNrItems":1},
     {"type":"EnumerateCollectionNode","collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
     {"type":"SubqueryStartNode","estimatedCost":56,"estimatedNrItems":53},
     {"type":"IndexNode","collection":"routes","indexes":[{"name":"edge","type":"edge"}],"estimatedCost":90,"estimatedNrItems":60},
     {"type":"SubqueryEndNode","estimatedCost":91,"estimatedNrItems":53},
     {"type":"LimitNode","offset":0,"limit":20,"estimatedCost":92,"estimatedNrItems":20},
     {"type":"ReturnNode","estimatedCost":112,"estimatedNrItems":20}]
    """));
Require(planSteps.Count == 6 && planSteps[0] is { Label: "Full collection scan", FullScan: true, Detail: "shipments", Depth: 0 } &&
    planSteps[2] is { Label: "Index lookup", Depth: 1, Detail: "routes · edge (edge)" } && planSteps[3] is { Label: "End of subquery", Depth: 0 } &&
    planSteps[4].Detail == "offset 0, limit 20" && planIndexes is ["routes · edge (edge)"],
    "AQL plan steps were not read in order with subqueries indented.");
var aqlTokens = AqlLanguage.Tokens("FOR d IN @@coll /* x */ FILTER d.`a b` == 'it''s' // note\nRETURN d");
Require(aqlTokens.Count(token => token.Kind == SqlTokenKind.Keyword) == 4 && aqlTokens.Count(token => token.Kind == SqlTokenKind.Comment) == 2 &&
    aqlTokens.Any(token => token is { Kind: SqlTokenKind.Identifier, Value: "@@coll" }) &&
    aqlTokens.Any(token => token is { Kind: SqlTokenKind.Identifier, Value: "`a b`" }),
    "AQL tokens were not recognised.");
var catalog = new[] { new Completion("shipments", "shipments", "Collection") };
Require(AqlLanguage.CompleteAt("FOR d IN sh", 11, catalog) is { Items: [{ Label: "shipments" }, ..] } &&
    AqlLanguage.CompleteAt("FOR d IN x RETURN d.sh", 22, catalog) is { Items.Count: 0 } &&
    AqlLanguage.CompleteAt("RETURN 'sh", 10, catalog) is null &&
    AqlLanguage.CompleteAt("RETURN LENG", 11, catalog) is { Items: [{ Insert: "LENGTH(" }] },
    "AQL completion offered the wrong words.");

// The other engines' dialects: MySQL backticks and # comments, SQLite brackets, CQL $$ strings and // comments.
static string Kinds(SqlDialect dialect, string text) =>
    string.Join(" ", dialect.Tokens(text).Where(t => t.Kind != SqlTokenKind.Symbol).Select(t => t.Kind.ToString()[0]));
Require(Kinds(SqlDialect.MySql, "SELECT `a b`, 'it\\'s' # note\nFROM t") == "K I S C K W" &&
    Kinds(SqlDialect.Sqlite, "SELECT [a b], \"c\" -- x\nFROM t") == "K I I C K W" &&
    Kinds(SqlDialect.Cql, "SELECT $$x$$ FROM t // y\nWHERE k = 1") == "K S K W C K W N",
    "Engine SQL dialects were not tokenized by their own rules.");
var tables = new List<Completion> { new("shipments", "shipments", "Table"), SqlDialect.Column("shipments", "state", "state") };
Require(SqlDialect.MySql.CompleteAt("SELECT * FROM sh", 16, tables) is { Items: [{ Label: "shipments" }, ..] } &&
    SqlDialect.MySql.CompleteAt("SELECT shipments.st", 19, tables) is { Items: [{ Label: "state" }] } &&
    SqlDialect.Cql.CompleteAt("SELECT * FROM t WHERE x = 'sh", 29, tables) is null,
    "Engine SQL completion offered the wrong words.");

// Indexes, schema rules, query lists and profiles read without a server (README, ArangoDB collections and queries).
Require(ArangoCollections.Options(Json("""{"type":"ttl","expireAfter":3600,"estimates":false}""")) == "expires after 3600 s" &&
    ArangoCollections.Options(Json("""{"type":"mdi-prefixed","fieldValueTypes":"double","prefixFields":["state"]}""")) == "double values, prefix fields state" &&
    ArangoCollections.Options(Json("""{"type":"vector","params":{"metric":"l2","dimension":3,"nLists":2,"defaultNProbe":1},"trainingState":"ready"}""")) == "metric l2, 3 dimensions, 2 lists, training ready" &&
    ArangoCollections.Options(Json("""{"type":"persistent","estimates":false,"storedValues":["code"],"cacheEnabled":true,"deduplicate":true}""")) == "stores code, cached, no estimates" &&
    ArangoCollections.Options(Json("""{"type":"inverted","analyzer":"text_en","storedValues":[],"primarySort":{"fields":[{"field":"created","direction":"asc"}]}}""")) == "analyzer text_en, sorted by created" &&
    ArangoCollections.Options(Json("""{"type":"geo","geoJson":true,"legacyPolygons":false}""")) == "GeoJSON" &&
    ArangoCollections.Options(Json("""{"type":"fulltext","minLength":3}""")) == "min length 3" &&
    ArangoCollections.ReadIndex("notes", Json("""{"name":"notes_inverted","type":"inverted","fields":[{"name":"title"},{"name":"body"}],"figures":{"indexSize":1171},"sparse":true}""")) is
        { Fields: ["title", "body"], Memory: 1171, Sparse: true, Unique: false, Selectivity: null },
    "ArangoDB index options were not written out.");
Require(ArangoCollections.Describe(Json("""{"type":"object","properties":{"weight":{"type":"number","minimum":0},"code":{"type":"string","pattern":"^M[0-9]+$"},"tags":{"type":"array","items":{"type":"string"}}},"required":["code","id"],"additionalProperties":false}"""))
        .SequenceEqual(["code (required): string matching ^M[0-9]+$", "tags: array of string", "weight: number, at least 0", "id (required): any value", "No other attributes allowed"]) &&
    ArangoCollections.Flatten(Json("""{"indexes":{"count":1,"size":2048},"cacheInUse":false,"engine":{"documents":53,"indexes":[{"type":"primary","id":0,"count":53}]}}""")) is
        [("Indexes", "1"), ("Index memory", "2.0 KB"), ("Cache in use", "No"), ("Documents (storage engine)", "53"), ("Index entries · primary 0", "53")],
    "ArangoDB schema rules or collection figures were not read.");
var profiledSample = ArangoQueries.Profiled(Json("""
    [{"type":"SingletonNode","id":1,"dependencies":[],"estimatedCost":1,"estimatedNrItems":1},
     {"type":"EnumerateCollectionNode","id":2,"dependencies":[1],"collection":"shipments","estimatedCost":55,"estimatedNrItems":53},
     {"type":"ReturnNode","id":3,"dependencies":[2],"estimatedCost":108,"estimatedNrItems":53}]
    """), Json("""[{"id":1,"calls":1,"items":1,"runtime":0.001},{"id":2,"calls":1,"items":1,"filtered":52,"runtime":0.004},{"id":3,"calls":1,"items":1,"runtime":0.005}]"""));
Require(profiledSample is [{ Step.FullScan: true, Items: 1, Filtered: 52 } scanStep, { Step.Label: "Return" }] &&
    ArangoQueries.StepNote(scanStep) == "3.00 ms here (60% of the run) · 1 out, estimated 53 · 1 call · 52 filtered" &&
    ArangoQueries.StepNote(profiledSample[1]) == "1.00 ms here (20% of the run) · 1 out, estimated 53 · 1 call",
    "A profiled AQL plan lost its own times or row counts.");
var listedQueries = new ArangoQueries.Reading { Tracking = ArangoQueries.ReadTracking(Json("""{"enabled":true,"trackSlowQueries":true,"trackBindVars":true,"slowQueryThreshold":1,"slowStreamingQueryThreshold":10,"maxSlowQueries":64,"maxQueryStringLength":4096}""")) };
listedQueries.Running.Add(ArangoQueries.ReadQuery(Json("""{"id":"9","query":"RETURN SLEEP(@n)","bindVars":{"n":2},"runTime":1.5,"state":"executing","user":"cowboy_reader","started":"2026-01-01T00:00:00Z","stream":false}"""), false));
var listedReport = ArangoQueries.Report(listedQueries);
Require(listedReport.Sections[0].Table.Rows[0]["Bind variables"] as string == """{"n":2}""" && listedReport.Sections[0].Table.Rows[0]["Run time"] as string == "1.5 s" &&
    listedReport.Facts.Any(f => f is { Name: "Slow query threshold", Value: "1 s" }) && listedReport.Figure is not null && listedReport.Sections[1].Note.Contains("superuser"),
    "ArangoDB running and slow queries were not listed.");

if (uri is null)
{
    Require(args.Contains("--parser-only"), "Set DBCOWBOY_TEST_ARANGO_URI or pass --parser-only.");
    // The graph explorer: merging traversal results, dangling edges, and a layout that is the same every time and stays in bounds.
    var sample = new ArangoGraph { Graph = "g", Start = "a/1" };
    using (var hops = System.Text.Json.JsonDocument.Parse("""
        {"start":{"id":"a/1","label":"one","doc":{"_id":"a/1","name":"one","n":1}},
         "hops":[{"v":{"id":"b/2","label":"two","doc":{"_id":"b/2"}},"e":{"id":"e/1","from":"a/1","to":"b/2"}},
                 {"v":null,"e":{"id":"e/2","from":"a/1","to":"b/gone"}},
                 {"v":{"id":"b/3","label":"three","doc":{"_id":"b/3"}},"e":{"id":"e/3","from":"b/3","to":"a/1"}}]}
        """)) sample.Merge(hops.RootElement);
    var sampleReport = sample.Report();
    var placed = Figures.GraphLayout([new("a/1", "one", 0, true), new("b/2", "two", 1), new("b/3", "three", 1)], [new("a/1", "b/2", ""), new("b/3", "a/1", "")]);
    var placedAgain = Figures.GraphLayout([new("a/1", "one", 0, true), new("b/2", "two", 1), new("b/3", "three", 1)], [new("a/1", "b/2", ""), new("b/3", "a/1", "")]);
    if (sample.Nodes.Count != 3 || sample.Edges.Count != 2 || sample.Selected != "a/1" || !sample.Missing.SequenceEqual(["b/gone"]) ||
        sampleReport.Sections[0].Table.Rows.Count != 3 || !sampleReport.Figure!.Marks.Any(mark => mark.Role == "ring" && mark.Key == "a/1") ||
        placed["a/1"] != (.5, .5) || !placed.All(pair => placedAgain[pair.Key] == pair.Value && pair.Value.X is >= 0 and <= 1 && pair.Value.Y is >= 0 and <= 1) ||
        placed["b/2"] == placed["b/3"])
        throw new InvalidOperationException("The ArangoDB graph explorer merged or placed documents wrongly.");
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

// AQL against the server: its parser decides what writes, and nothing that writes is sent to run.
var parsedQuery = await session.CheckAql("FOR s IN shipments FILTER s.state == @state RETURN s", cancellation.Token);
Require(parsedQuery.Collections is ["shipments"] && parsedQuery.Parameters is ["state"], "ArangoDB did not report the query's collections and parameters.");
foreach (var write in new[] { "FOR s IN shipments UPDATE s WITH { seen: true } IN shipments",
    "LET gone = (FOR s IN shipments REMOVE s IN shipments RETURN 1) RETURN gone",
    "/* RETURN 1 */ INSERT { _key: 'x' } INTO shipments",
    "UPSERT { _key: '001' } INSERT { _key: '001' } UPDATE {} IN shipments" })
{
    try { await session.RunAql(write, "", cancellation.Token); throw new InvalidOperationException($"A writing AQL query was sent: {write}"); }
    catch (ArgumentException error) when (error.Message.Contains("changes data")) { }
}
try { await session.RunAql("FOR s IN shipments RETRN s", "", cancellation.Token); throw new InvalidOperationException("An AQL syntax error was accepted."); }
catch (HttpRequestException error) when (error.Message.Contains("RETRN") && error.Message.Contains("1:")) { }
try { await session.RunAql("FOR s IN shipments FILTER s.state == @state RETURN s", "", cancellation.Token); throw new InvalidOperationException("A missing bind parameter was sent."); }
catch (ArgumentException error) when (error.Message.Contains("@state")) { }
var received = await session.RunAql("FOR s IN shipments FILTER s.state == @state RETURN s._key",
    """{"state":"received","unused":1}""", cancellation.Token);
Require(received.Rows is [{ ValueKind: JsonValueKind.String } only] && only.GetString() == "001" && !received.More && received.ScannedFull == 53,
    "An AQL query with a bind parameter returned the wrong rows or statistics.");
var bounded = await session.RunAql("FOR i IN 1..250 RETURN { i }", "", cancellation.Token);
Require(bounded.Rows.Count == ArangoWorkspace.AqlRowLimit && bounded.More && bounded.Rows[0].GetProperty("i").GetInt32() == 1,
    "AQL results were not limited to the first page.");
var collectionParameter = await session.RunAql("FOR d IN @@c RETURN d.city", """{"@c":"warehouses"}""", cancellation.Token);
Require(collectionParameter.Rows is [{ } city] && city.GetString() == "Durango", "An AQL collection bind parameter was not sent.");
var scan = await session.ExplainAql("FOR s IN shipments FILTER s.state == 'received' RETURN s", "", cancellation.Token);
Require(scan.Steps.Any(step => step.FullScan && step.Detail == "shipments") && scan.Steps[^1].Label == "Return" && scan.Cost > 0,
    "The AQL plan did not show the full collection scan.");
var lookup = await session.ExplainAql("FOR s IN shipments FILTER s._key == @key RETURN s", """{"key":"001"}""", cancellation.Token);
Require(!lookup.Steps.Any(step => step.FullScan) && lookup.Steps.Any(step => step.Label == "Index lookup") &&
    lookup.Indexes.Any(index => index.Contains("primary")) && lookup.Rules.Count > 0,
    "The AQL plan did not show the primary index.");
var traversal = await session.ExplainAql("FOR v, e IN 1..1 OUTBOUND 'shipments/001' GRAPH 'registry' RETURN v._id", "", cancellation.Token);
Require(traversal.Steps.Any(step => step.Label == "Graph traversal" && step.Detail == "registry"), "The AQL plan did not show the graph traversal.");
Console.WriteLine("AQL parsing, read-only refusal, bind parameters, bounded results and execution plans passed.");
var serverStatus = await session.ServerStatus(cancellation.Token);
Require(serverStatus.Facts.Any(fact => fact.Name == "Version" && fact.Value.Length > 0) &&
    serverStatus.Facts.Any(fact => fact.Name == "Database" && fact.Value == "cowboy_arango_fixture") &&
    serverStatus.Activity.Columns.Contains("AQL") && serverStatus.ActivityNote.Length > 0, "ArangoDB server status failed.");
Console.WriteLine("ArangoDB server status passed.");
// The graph explorer against the fixture's registry graph: one hop from a shipment, the dangling edge, then the shortest path.
var explored = new ArangoGraph { Graph = "registry", Start = "shipments/001" };
var (walk, walkParameters) = ArangoGraph.Traversal("registry", "shipments/001", 1, "ANY");
foreach (var row in (await session.RunAql(walk, walkParameters, cancellation.Token)).Rows) explored.Merge(row);
var (back, backParameters) = ArangoGraph.Traversal("registry", "warehouses/western", 1, "ANY");
foreach (var row in (await session.RunAql(back, backParameters, cancellation.Token)).Rows) explored.Merge(row, false);
var path = new ArangoGraph { Graph = "registry", Start = "shipments/001", Target = "warehouses/western" };
var (shortest, shortestParameters) = ArangoGraph.ShortestPath("registry", "shipments/001", "warehouses/western");
foreach (var row in (await session.RunAql(shortest, shortestParameters, cancellation.Token)).Rows) path.Merge(row);
if (explored.Nodes.Select(n => n.Id).Order(StringComparer.Ordinal).SequenceEqual(["shipments/001", "warehouses/western"]) is false ||
    explored.Edges.Single().Id != "routes/audit" || !explored.Missing.SequenceEqual(["warehouses/missing"]) || explored.Selected != "shipments/001" ||
    explored.Nodes.Single(n => n.Id == "warehouses/western").Label != "western" || path.Nodes.Count != 2 || path.Edges.Count != 1 ||
    explored.Report().Figure is null)
    throw new InvalidOperationException("The ArangoDB graph explorer did not draw the fixture graph.");
Console.WriteLine("ArangoDB graph explorer passed.");
// Services: no Foxx services beyond the system ones, and the fixture's AQL function.
var services = await session.Services(cancellation.Token);
var servicesReport = ArangoServices.Report(services);
if (services.ServiceNote.Length > 0 || services.Services.Count != 0 || services.FunctionNote.Length > 0 ||
    services.Functions is not [{ Name: "COWBOY::DOUBLE", Deterministic: true } function] || !function.Code.Contains("value * 2") ||
    servicesReport.Sections[1].Table.Rows.Count != 1 || !servicesReport.Facts.Any(f => f is { Name: "Function namespaces", Value: "COWBOY" }))
    throw new InvalidOperationException($"ArangoDB services were read wrongly: {services.ServiceNote} {services.FunctionNote} {services.Functions.Count}");
Console.WriteLine("ArangoDB services passed.");
// Search: the cowboy_search database (arango-search.js) with an ArangoSearch view on a custom analyzer, a
// search-alias view on an inverted index, and a cosine vector index when the server runs with --vector-index.
var searching = new ArangoWorkspace(uri.Replace("/cowboy_arango_fixture", "/cowboy_search", StringComparison.Ordinal));
var targets = await searching.SearchTargets(cancellation.Token);
if (targets.Views is not [{ Name: "notes_alias", Type: "search-alias" } alias, { Name: "notes_view", Type: "arangosearch" } view] ||
    !view.Fields.Select(f => $"{f.Path}:{f.Analyzer}").Order().SequenceEqual(["body:cargo_words", "title:cargo_words"]) ||
    !alias.Fields.Select(f => $"{f.Path}:{f.Analyzer}").Order().SequenceEqual(["body:text_en", "title:text_en"]) ||
    !targets.Analyzers.Any(a => a is { Name: "cowboy_search::cargo_words", Type: "text" }) || !targets.Analyzers.Any(a => a.Name == "text_en"))
    throw new InvalidOperationException($"ArangoDB search views were read wrongly: {string.Join(" / ", targets.Views.Select(v => $"{v.Name}:{v.Type}:{string.Join(",", v.Fields.Select(f => f.Path + ":" + f.Analyzer))}"))}");
var stemmed = await searching.SearchView(view, "parcel shipment", 10, cancellation.Token);
var aliased = await searching.SearchView(alias, "customs", 10, cancellation.Token);
var tokens = await searching.Tokens("text_en", "Parcels Shipped", cancellation.Token);
var tokensReport = ArangoSearch.Report(targets, null, "", targets.Analyzers.First(a => a.Name == "text_en"), tokens);
if (stemmed is not { Kind: "Text", Measure: "BM25" } || stemmed.Hits.Count != 3 || stemmed.Hits[0].Label != "notes/customs" ||
    stemmed.Hits.Any(h => h.Score <= 0) || !stemmed.Hits.Zip(stemmed.Hits.Skip(1)).All(p => p.First.Score >= p.Second.Score) ||
    !stemmed.Hits[0].Fields.Any(f => f is ("title", "Customs")) || aliased.Hits.Select(h => h.Label).Order().SequenceEqual(["notes/customs", "notes/harbour"]) is false ||
    !tokens.SequenceEqual(["parcel", "ship"]) || tokensReport.Sections[0].Title != "Tokens" || tokensReport.Sections[0].Table.Rows.Count != 2)
    throw new InvalidOperationException($"ArangoDB view search was wrong: {string.Join(", ", stemmed.Hits.Select(h => $"{h.Label}={h.Score}"))} / {string.Join(", ", aliased.Hits.Select(h => h.Label))} / {string.Join(",", tokens)}");
if (targets.Vectors.Count > 0)
{
    var near = await searching.SearchVector(targets.Vectors.Single(), "[0, 1, 0]", 3, cancellation.Token);
    if (targets.Vectors.Single() is not { Collection: "cargo", Field: "embedding", Metric: "cosine", Dimensions: 3 } ||
        near is not { Kind: "Vector", Measure: "cosine similarity", LowerIsCloser: false } || !near.Hits.Select(h => h.Label).SequenceEqual(["cargo/east", "cargo/northeast", "cargo/north"]) ||
        near.Hits.Any(h => h.Fields.Any(f => f.Name == "embedding")) || Math.Abs(near.Hits[0].Score - 1) > 1e-3)
        throw new InvalidOperationException($"ArangoDB vector search was wrong: {string.Join(", ", near.Hits.Select(h => $"{h.Label}={h.Score}"))}");
    try { await searching.SearchVector(targets.Vectors.Single(), "[1, 0]", 3, cancellation.Token); throw new InvalidOperationException("A 2-number vector searched a 3-dimensional index."); }
    catch (ArgumentException error) when (error.Message.Contains("3 numbers")) { }
    Console.WriteLine("ArangoDB vector search passed.");
}
else if (targets.VectorNote != ArangoSearch.VectorFlag) throw new InvalidOperationException("ArangoDB without vector indexes wasn't explained.");
if (ArangoSearch.Access("d", "a.b") != "d.`a`.`b`" || ArangoSearch.Metric("l2") != ("APPROX_NEAR_L2", true, "L2 distance"))
    throw new InvalidOperationException("ArangoDB search helpers were wrong.");
try { ArangoSearch.Access("d", "a`b"); throw new InvalidOperationException("A backtick in a field name was accepted."); }
catch (ArgumentException) { }
Console.WriteLine("ArangoDB search passed.");

// Indexes, figures and schema rules: the cowboy_extras database (arango-extras.js) with one index of each kind on
// parcels (the vector index only with --vector-index) and a JSON Schema rule on manifests.
var extrasUri = uri.Replace("/cowboy_arango_fixture", "/cowboy_extras", StringComparison.Ordinal);
var extras = new ArangoWorkspace(extrasUri);
var details = await extras.CollectionDetails(cancellation.Token);
var vectors = targets.Vectors.Count > 0;
var parcelIndexes = details.Indexes.Where(i => i.Collection == "parcels").ToDictionary(i => i.Name);
string[] kinds = ["fulltext", "geo", "inverted", "mdi", "mdi-prefixed", "persistent", "primary", "ttl", .. (vectors ? new[] { "vector" } : Array.Empty<string>())];
if (details.Collections.Select(c => c.Name).SequenceEqual(["manifests", "parcels"]) is false ||
    details.Collections[1] is not { Documents: 12, Edge: false } parcelDetail || parcelDetail.Indexes != (vectors ? 10 : 9) || parcelDetail.IndexMemory <= 0 ||
    !parcelIndexes.Values.Select(i => i.Type).Distinct().Order(StringComparer.Ordinal).SequenceEqual(kinds.Order(StringComparer.Ordinal)) ||
    parcelIndexes["expiry"].Options != "expires after 3600 s" || parcelIndexes["by_code"] is not { Unique: true, Sparse: true, Fields: ["code"] } ||
    parcelIndexes["by_state_created"] is not { Options: "stores code", Fields: ["state", "created"], Selectivity: > 0 } ||
    parcelIndexes["grid_by_state"].Options != "double values, prefix fields state" || parcelIndexes["grid"].Options != "double values" ||
    parcelIndexes["where"].Options != "GeoJSON" || parcelIndexes["note_words"].Options != "min length 3" ||
    parcelIndexes["note_search"] is not { Options: "analyzer text_en", Fields: ["note"], Memory: > 0 } || parcelIndexes["primary"] is not { Selectivity: 1 } ||
    (vectors && parcelIndexes["parcel_embedding"].Options != "metric l2, 3 dimensions, 2 lists, training ready") ||
    !parcelDetail.Figures.Contains(("Documents (storage engine)", "12")) || parcelDetail.Schema is not null)
    throw new InvalidOperationException($"ArangoDB indexes were read wrongly: {string.Join(" / ", details.Indexes.Select(i => $"{i.Name}:{i.Type}:{i.Options}"))}");
var manifestSchema = details.Collections[0].Schema;
var collectionsReport = ArangoCollections.Report(details);
if (manifestSchema is not { Level: "moderate", Message: "A manifest needs a code like M1 and a weight of at least 0." } ||
    !manifestSchema.Summary.SequenceEqual(["code (required): string matching ^M[0-9]+$", "tags: array of string", "weight: number, at least 0", "No other attributes allowed"]) ||
    !manifestSchema.Rule.Contains("\"pattern\"") || collectionsReport.Sections.Select(s => s.Title).SequenceEqual(["Indexes", "Collections", "Figures", "Schema rules"]) is false ||
    collectionsReport.Sections[3].Table.Rows.Count != 1 || collectionsReport.Figure is null || !collectionsReport.Facts.Any(f => f is { Name: "Schema rules", Value: "1" }))
    throw new InvalidOperationException($"ArangoDB schema rules were read wrongly: {string.Join("; ", manifestSchema?.Summary ?? [])}");
Console.WriteLine("ArangoDB indexes, collection figures and schema rules passed.");

// Running and slow queries: a sleeping read on a second connection shows while it runs, then in the slow list
// (arango-extras.js lowers the slow threshold to 1 second). The app only reads these lists.
const string sleepy = "FOR p IN parcels FILTER p.state == @state LIMIT 1 RETURN SLEEP(1.5)";
var sleeping = new ArangoWorkspace(extrasUri).RunAql(sleepy, """{"state":"held"}""", cancellation.Token);
var during = new ArangoQueries.Reading();
for (int attempt = 0; attempt < 12 && !during.Running.Any(q => q.Aql == sleepy); attempt++)
{
    await Task.Delay(100, cancellation.Token);
    during = await extras.Queries(cancellation.Token);
}
await sleeping;
var after = await extras.Queries(cancellation.Token);
if (during.Tracking is not { Enabled: true, SlowThreshold: 1, TrackBindVars: true } || during.Notes.Count > 0 ||
    !during.Running.Any(q => q is { Aql: sleepy, User: "cowboy_reader", State: "executing", Slow: false } && q.BindVars.Contains("\"held\"")) ||
    !after.Slow.Any(q => q is { Aql: sleepy, State: "finished", Slow: true, Seconds: >= 1.4 } && q.BindVars.Contains("\"held\"")) ||
    after.Running.Any(q => q.Aql == sleepy) || ArangoQueries.Report(after).Sections[1].Table.Rows.Count < 1)
    throw new InvalidOperationException($"ArangoDB running or slow queries were missed: {during.Running.Count} running, {after.Slow.Count} slow, {string.Join(" ", during.Notes)}");
Console.WriteLine("ArangoDB running and slow queries passed.");

// Profile: the same read-only check as Run, then each step's rows, calls and own time on the drawn plan.
var profile = await session.ProfileAql("FOR s IN shipments FILTER s.state == @state RETURN s._key", """{"state":"received"}""", cancellation.Token);
if (profile is not { Rows: 1, More: false, ScannedFull: 53 } || profile.Seconds <= 0 || !profile.Phases.Any(p => p.Phase == "executing") ||
    !profile.Steps.Any(p => p is { Step.FullScan: true, Step.Detail: "shipments", Items: 1, Filtered: 52, Calls: >= 1 }) ||
    profile.Steps[^1] is not { Step.Label: "Return", Items: 1 } || profile.Steps.Any(p => p.Seconds < 0 || p.Share is < 0 or > 1) ||
    profile.Steps.Sum(p => p.Share) is < 0.5 or > 1.0001 || !ArangoQueries.Summary(profile)[0].StartsWith("Ran in ", StringComparison.Ordinal))
    throw new InvalidOperationException($"The ArangoDB profile was read wrongly: {string.Join(" / ", profile.Steps.Select(ArangoQueries.StepNote))}");
try { await session.ProfileAql("FOR s IN shipments REMOVE s IN shipments", "", cancellation.Token); throw new InvalidOperationException("A writing AQL query was profiled."); }
catch (ArgumentException error) when (error.Message.Contains("changes data")) { }
Console.WriteLine("ArangoDB profile passed.");
// Reviewed document edits (DBCOWBOY_TEST_EDITS=1) on cowboy_edits, through the writer and the read-only reader.
if (uri is { Length: > 0 } && Environment.GetEnvironmentVariable("DBCOWBOY_TEST_EDITS") == "1")
    Console.WriteLine(await ArangoEditChecks.RunAll(uri));
