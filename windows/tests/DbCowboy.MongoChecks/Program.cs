using DbCowboy;
using MongoDB.Bson;

static void Require(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

static void Reject(Action parse)
{
    try { parse(); }
    catch (ArgumentException) { return; }
    throw new InvalidOperationException("The read-only MongoDB workspace accepted an unsupported operation.");
}

Reject(() => MongoWorkspace.ParseFilter("""{"$where":"return true"}"""));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$out":"replacement"}]"""));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$facet":{"nested":[{"$merge":"target"}]}}]"""));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$project":{"value":{"$function":{"body":"function () {}","args":[],"lang":"js"}}}}]"""));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$match":{},"$limit":1}]"""));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$match":{}},{"$out":"target"}]""", new(1, true)));
Reject(() => MongoWorkspace.ParsePipeline("""[{"$match":{}}]""", new(2, false)));
Require(MongoWorkspace.ParsePipeline("""[{"$match":{}}]""", new(1, false)).Count == 0,
    "Stage one input must use the collection before applying the first stage.");
Reject(() => MongoWorkspace.ParseFilter("[]"));
Require(MongoWorkspace.ParseFilter("""{"_id":{"$oid":"64f000000000000000000001"}}""")["_id"].IsObjectId,
    "Extended JSON must preserve the ObjectId type.");

// Saved connections: the address keeps everything but the password, and the password goes back in unchanged.
foreach (var (full, saved, secret) in new[]
{
    ("mongodb://cowboy:p%40ss%3Aw%2Frd@db1.example.org:27017,db2.example.org/warehouse?replicaSet=rs0&authSource=admin",
        "mongodb://cowboy@db1.example.org:27017,db2.example.org/warehouse?replicaSet=rs0&authSource=admin", "p@ss:w/rd"),
    ("mongodb+srv://reader:s3cret@cluster0.example.net/warehouse", "mongodb+srv://reader@cluster0.example.net/warehouse", "s3cret"),
    ("mongodb://localhost:27017/warehouse", "mongodb://localhost:27017/warehouse", "")
})
{
    var (address, password) = MongoWorkspace.SplitPassword(full);
    Require(address == saved && password == secret && MongoWorkspace.SplitPassword(address).Password == "" &&
        MongoWorkspace.SplitPassword(EngineAddress.WithPassword(address, password)) == (saved, secret),
        $"A saved MongoDB address must drop only the password: {address}");
}

if (args.Contains("--parser-only"))
{
    Console.WriteLine("MongoDB Extended JSON and read-only query checks passed.");
    return;
}

var uri = Environment.GetEnvironmentVariable("DBCOWBOY_MONGO_TEST_URI")
    ?? throw new InvalidOperationException("Set DBCOWBOY_MONGO_TEST_URI to the disposable MongoDB fixture.");
using var token = new CancellationTokenSource(TimeSpan.FromSeconds(30));
using var session = new MongoWorkspace(uri, "cowboy_mongo_fixture");
var collections = await session.RefreshCollections(token.Token);
Require(collections.Where(source => !source.Name.StartsWith("system.", StringComparison.Ordinal)).SequenceEqual([
    new("archive", false), new("shipment_summary", true), new("shipments", false)
]), "Collection and view discovery must preserve object kind.");
var scope = uri.Replace("cowboy_reader:cowboy-mongo-fixture@", "cowboy_view_only:cowboy-view-fixture@", StringComparison.Ordinal);
using var viewReader = new MongoWorkspace(scope, "cowboy_mongo_fixture");
Require((await viewReader.RefreshCollections(token.Token)).SequenceEqual([new("shipment_summary", true)]) &&
    (await viewReader.Read("shipment_summary", "{}", false, token.Token)).Documents.Single()["state"].AsString == "received",
    "A find-only role must discover and browse its view without catalog metadata privileges.");
var indexes = await session.Indexes("shipments", token.Token);
var compound = indexes.Documents.Single(index => index["name"].AsString == "shipment_state_reference");
Require(!indexes.Limited && indexes.Documents.Count == 2 &&
    compound["key"].AsBsonDocument.Names.SequenceEqual(["state", "reference"]) &&
    compound["key"]["reference"].AsInt32 == -1 && compound["hidden"].AsBoolean &&
    compound["partialFilterExpression"]["reference"]["$exists"].AsBoolean,
    "The read-only role can inspect index key order, direction, and options.");
var validation = await session.Validation("shipments", token.Token);
var settings = validation.Documents.Single();
Require(!validation.Limited && settings.ElementCount == 3 && settings["validationAction"].AsString == "warn" &&
    settings["validationLevel"].AsString == "moderate" &&
    settings["validator"]["$jsonSchema"]["required"].AsBsonArray.Single().AsString == "state" &&
    (await session.Validation("archive", token.Token)).Documents.Count == 0,
    "The read-only role sees MongoDB validation rules and settings without unrelated collection options.");
const string eligible = """{"eligible":true}""";
var ascending = await session.Read("archive", eligible, false, token.Token, order: MongoWorkspace.DocumentOrder.Ascending);
var descending = await session.Read("archive", eligible, false, token.Token, order: MongoWorkspace.DocumentOrder.Descending);
Require(ascending.Limited && ascending.Documents.Count == 50 && ascending.Documents[0]["_id"].AsString == "001" &&
    ascending.Documents[^1]["_id"].AsString == "050" && descending.Limited && descending.Documents.Count == 50 &&
    descending.Documents[0]["_id"].AsString == "051" && descending.Documents[^1]["_id"].AsString == "002",
    "MongoDB should filter and sort on the server before taking the document preview.");
var ascendingTail = await session.Read("archive", eligible, false, token.Token, order: MongoWorkspace.DocumentOrder.Ascending, offset: ascending.Documents.Count);
var descendingTail = await session.Read("archive", eligible, false, token.Token, order: MongoWorkspace.DocumentOrder.Descending, offset: descending.Documents.Count);
Require(!ascendingTail.Limited && ascendingTail.Documents.Single()["_id"].AsString == "051" &&
    !descendingTail.Limited && descendingTail.Documents.Single()["_id"].AsString == "001", "Sorted MongoDB pages lost the last matching document.");
int byteOffset = 0;
for (int expected = 1; expected <= 3; expected++)
{
    var page = await session.Read("archive", "{\"preview_bytes\":true}", false, token.Token,
        order: MongoWorkspace.DocumentOrder.Ascending, offset: byteOffset);
    Require(page.Documents.Single()["_id"].AsString == $"byte-{expected}" && page.Limited == (expected < 3),
        "MongoDB paging must advance by the number of documents displayed when the byte budget is reached.");
    byteOffset += page.Documents.Count;
}
var documents = await session.Read("shipments", """{"_id":{"$oid":"64f000000000000000000001"}}""", false, token.Token);
Require(documents.Documents.Count == 1 && !documents.Limited, "ObjectId lookup returned the wrong document.");
var sample = documents.Documents[0];
Require(sample["cost"].BsonType == BsonType.Decimal128 && sample["received"].BsonType == BsonType.DateTime &&
    sample["details"].AsBsonDocument["notes"].AsBsonArray[1].IsBsonNull, "BSON types or nested values were lost.");
Require(MongoWorkspace.ExtendedJson(sample).Contains("$numberDecimal"), "Canonical Extended JSON omitted type information.");
var grouped = await session.Read("shipments", """[{"$group":{"_id":"$state","count":{"$sum":1}}},{"$sort":{"_id":1}}]""", true, token.Token);
Require(grouped.Documents.Count == 2 && grouped.Documents[0]["count"].ToInt32() == 51 &&
    grouped.Documents[1]["count"].ToInt32() == 1, "The read-only pipeline did not return the expected groups.");
const string pipeline = """[{"$match":{"state":"received"}},{"$project":{"details":0}}]""";
var initial = await session.Read("shipments", pipeline, true, token.Token, new(1, false));
var input = await session.Read("shipments", pipeline, true, token.Token, new(2, false));
var output = await session.Read("shipments", pipeline, true, token.Token, new(2, true));
Require(initial.Limited && initial.Documents.Count == 50 && input.Documents.Single().Contains("details") &&
    !output.Documents.Single().Contains("details"), "Stage previews returned the wrong input, output, or window size.");
var preview = await session.Read("shipments", "{}", false, token.Token);
Require(preview.Documents.Count == 50 && preview.Limited, "The documents preview did not apply its limit.");
// Server status: hello and buildInfo work for any account; serverStatus needs clusterMonitor, which the reader lacks.
var serverStatus = await session.ServerStatus(token.Token);
Require(serverStatus.Facts.Any(fact => fact.Name == "Version" && fact.Value.Length > 0) &&
    serverStatus.Facts.Any(fact => fact.Name == "Role") &&
    serverStatus.Facts.Any(fact => fact.Name == "Server status" && fact.Value.Contains("clusterMonitor", StringComparison.Ordinal)) &&
    serverStatus.ActivityNote.Length > 0, "MongoDB server status failed.");
// Schema map: a $sample of the whole shipments collection keeps every BSON type and nested path.
var (sampled, estimated) = await session.Sample("shipments", 1000, token.Token);
var shape = MongoSchema.Analyze(sampled);
MongoSchema.Field Path(string path) => shape.Fields.Single(field => field.Path == path);
Require(sampled.Count == 52 && estimated == 52 && shape.Sampled == 52 && shape.Fields[0].Path == "_id" &&
    Path("_id").Present == 52 && Path("_id").Types.Keys.SequenceEqual(["objectId"]) &&
    Path("state").Present == 52 && Path("state").Distinct.SetEquals(["received", "pending"]) &&
    Path("cost").Types.Keys.SequenceEqual(["decimal"]) && Path("received").Types.Keys.SequenceEqual(["date"]) &&
    Path("received").Examples.SequenceEqual(["2025-01-15 00:00:00Z"]) && Path("details").Types.Keys.SequenceEqual(["object"]) &&
    Path("details.notes").Types.Keys.SequenceEqual(["array"]) && Path("reference").Present == 51 &&
    MongoSchema.FilterFor(Path("reference")) == """{ "reference": { "$exists": true } }""",
    $"The MongoDB schema sample was wrong: {string.Join(" / ", shape.Fields.Select(f => $"{f.Path}:{f.Present}:{MongoSchema.TypeMix(f, shape.Sampled)}"))}");
var schemaReport = MongoSchema.Report("shipments", shape, estimated);
Require(schemaReport.Figure!.Marks.Any(mark => mark.Key == "details.notes") && schemaReport.Sections[0].Table.Rows.Count == shape.Fields.Count &&
    schemaReport.Sections[1].Table.Rows.Count == 0, "The MongoDB schema report was incomplete.");
// Mixed types: the rarest type is what a click filters on; arrays of documents contribute their fields.
var mixed = MongoSchema.Analyze([
    """{"price":"12.50","tags":[{"name":"a"},{"name":{"$numberInt":"1"}}]}""",
    """{"price":{"$numberDouble":"3.5"}}""", """{"price":{"$numberDouble":"4.0"}}""", """{"price":null}"""]);
var price = mixed.Fields.Single(field => field.Path == "price");
Require(price.Present == 4 && price.Types["double"] == 2 && price.Types["string"] == 1 && price.Types["null"] == 1 &&
    MongoSchema.FilterFor(price) == """{ "price": { "$type": "string" } }""" &&
    mixed.Fields.Single(field => field.Path == "tags.name").Types.Count == 2 &&
    MongoSchema.Report("mixed", mixed, 4).Sections[1].Table.Rows.Count == 2, "MongoDB mixed-type analysis failed.");
// Search: the fixture server has no mongot, so the view says what search needs instead of failing.
var noSearch = await session.SearchIndexes("shipments", token.Token);
Require(noSearch is { Note: MongoSearch.Unavailable, Indexes.Count: 0 } && MongoSearch.Report(noSearch, null, "").FigureCaption.Contains("mongot"),
    $"A MongoDB server without search was reported wrongly: {noSearch.Note}");
try { await session.SearchIndexes("shipment_summary", token.Token); throw new InvalidOperationException("A view listed search indexes."); }
catch (ArgumentException) { }
// With a search-capable server (MongoDB Atlas local: mongod and mongot), the fixture's cargo collection is searched for real.
if (Environment.GetEnvironmentVariable("DBCOWBOY_MONGO_SEARCH_URI") is { Length: > 0 } searchUri)
{
    using var searching = new MongoWorkspace(searchUri, "cowboy_search");
    await searching.RefreshCollections(token.Token);
    var reading = await searching.SearchIndexes("cargo", token.Token);
    Require(reading.Note.Length == 0 && reading.Indexes.Count == 2 && reading.Indexes.All(i => i.Queryable && i.Status == "READY") &&
        reading.Indexes[0] is { Name: "cargo_text", Type: "search", Vectors.Count: 0 } &&
        reading.Indexes[1] is { Name: "cargo_vectors", Type: "vectorSearch", Vectors: [{ Path: "embedding", Dimensions: 3, Similarity: "cosine" }] },
        $"MongoDB search indexes were read wrongly: {string.Join(" / ", reading.Indexes.Select(i => $"{i.Name}:{i.Type}:{i.Status}"))}");
    var words = await searching.Search("cargo", reading.Indexes[0], "cold", 10, token.Token);
    var near = await searching.Search("cargo", reading.Indexes[1], "[0, 1, 0]", 3, token.Token);
    var nearReport = MongoSearch.Report(reading, near, "");
    Require(words is { Kind: "Text", Measure: "searchScore" } && words.Hits.Count == 2 && words.Hits.All(h => h.Score > 0 && h.Label is "north" or "northeast") &&
        near is { Kind: "Vector", LowerIsCloser: false } && near.Hits.Select(h => h.Label).SequenceEqual(["east", "northeast", "north"]) &&
        near.Hits.All(h => !h.Fields.Any(f => f.Name == "embedding") && h.Fields.Any(f => f.Name == "title")) && near.Hits[0].Score > near.Hits[2].Score &&
        nearReport.Sections[0].Table.Rows.Count == 3 && nearReport.Sections[1].Table.Rows.Count == 2,
        $"MongoDB search was wrong: {string.Join(", ", near.Hits.Select(h => $"{h.Label}={h.Score}"))} / {string.Join(", ", words.Hits.Select(h => h.Label))}");
    foreach (var (index, text) in new[] { (reading.Indexes[1], "[1, 0]"), (reading.Indexes[1], "cold"), (reading.Indexes[0], "[1, 0, 0]") })
    {
        try { await searching.Search("cargo", index, text, 3, token.Token); throw new InvalidOperationException($"MongoDB accepted a mismatched search: {index.Name} {text}"); }
        catch (ArgumentException) { }
    }
    Console.WriteLine("MongoDB Atlas Search and Vector Search checks passed.");
}
Console.WriteLine("MongoDB collection access, typed BSON, filtering, aggregation, indexes, validation, preview bounds, server status and schema sampling and search passed.");
