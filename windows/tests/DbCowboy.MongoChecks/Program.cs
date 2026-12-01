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

// Change stream events: operation, key, time and changed fields; newest first and bounded.
var updateEvent = MongoChanges.Read(BsonDocument.Parse("""
    {"operationType":"update","documentKey":{"_id":"c1"},"wallTime":{"$date":"2025-01-01T00:00:05Z"},
     "updateDescription":{"updatedFields":{"qty":2,"status":"packed"},"removedFields":["note"]}}
    """));
var insertEvent = MongoChanges.Read(BsonDocument.Parse("""{"operationType":"insert","documentKey":{"_id":{"$oid":"64f000000000000000000009"}},"fullDocument":{"_id":{"$oid":"64f000000000000000000009"},"qty":1,"note":"x"}}"""));
Require(updateEvent is { Operation: "update", Key: "c1", Changed: "qty, status; removed note" } && MongoText.Time(updateEvent.Time!.Value) == "2025-01-01 00:00:05Z" &&
    insertEvent is { Operation: "insert", Key: "64f000000000000000000009", Changed: "qty, note", Time: null },
    $"MongoDB change events were read wrongly: {updateEvent} / {insertEvent}");
var keptEvents = new List<MongoChanges.Event>();
MongoChanges.Keep(keptEvents, Enumerable.Range(0, 250).Select(i => new MongoChanges.Event("insert", i.ToString(), null, "")));
Require(keptEvents.Count == MongoChanges.Kept && keptEvents[0].Key == "249" && keptEvents[^1].Key == "50" &&
    MongoChanges.Report("dispatch", keptEvents, "Watching", null, "").Facts.Any(f => f.Name == "Events shown" && f.Value.Contains("newest 200")),
    "The MongoDB change stream must keep the newest 200 events, newest first.");
var standaloneReport = MongoChanges.Report("dispatch", [], "Needs a replica set", null, MongoChanges.NeedsReplicaSet);
Require(standaloneReport.Figure is null && standaloneReport.FigureCaption == MongoChanges.NeedsReplicaSet && MongoChanges.Standalone(40573, ""),
    "A standalone server's change stream report must say what it needs.");
// Validation as a form: required fields, types, enums, bounds, patterns, nested properties and array items.
var form = MongoValidation.Fields(BsonDocument.Parse("""
    {"bsonType":"object","required":["a"],"properties":{"a":{"bsonType":["int","long"],"minimum":1,"description":"Count"},
     "b":{"enum":["x",2]},"c":{"bsonType":"object","additionalProperties":false,"properties":{"d":{"bsonType":"string","pattern":"^z"}}},
     "e":{"bsonType":"array","items":{"bsonType":"object","required":["f"],"properties":{"f":{"type":"number","exclusiveMaximum":true,"maximum":9.5}}}}}}
    """));
Require(form.Select(r => r.Field).SequenceEqual(["a", "b", "c", "c.d", "e", "e[]", "e[].f"]) &&
    form[0] is { Required: true, Type: "int, long", Rules: "minimum 1", Description: "Count" } && form[1] is { Type: "enum", Rules: "one of x, 2" } &&
    form[2].Rules == "no other fields" && form[3].Rules == "pattern ^z" && form[6] is { Required: true, Type: "number", Rules: "maximum 9.5 · exclusiveMaximum true" },
    $"The MongoDB validation form was wrong: {string.Join(" / ", form)}");
var operatorsOnly = MongoValidation.Report(new("c", BsonDocument.Parse("""{"qty":{"$gte":0}}"""), "", ""));
Require(operatorsOnly.Facts.Any(f => f is { Name: "Rules from", Value: "Query operators" }) && operatorsOnly.Sections.Any(s => s.Title == "Query operators" && s.Table.Rows.Count == 1) &&
    operatorsOnly.Sections[^1].Title == "Raw" && MongoValidation.Report(new("c", null, "", "")).Facts.Any(f => f is { Name: "Validator", Value: "None" }),
    "A MongoDB validator without $jsonSchema, or no validator, was described wrongly.");
// GridFS: buckets need both collections; previews know images by their first bytes.
Require(MongoGridFs.Buckets(["fs.files", "fs.chunks", "lonely.files", "docs.chunks"]).SequenceEqual(["fs"]) &&
    MongoGridFs.Kind([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0], false) == "png" && MongoGridFs.Kind([0xFF, 0xD8, 0xFF, 0xE0], false) == "jpeg" &&
    MongoGridFs.Kind("GIF89a.."u8, false) == "gif" && MongoGridFs.Kind("RIFF\0\0\0\0WEBPVP8 "u8, false) == "webp" &&
    MongoGridFs.Kind("plain text"u8, false) == "text" && MongoGridFs.Kind([0x61, 0, 0x62], false) == "binary" &&
    MongoGridFs.Kind([0x61, 0xC3], true) == "text" && MongoGridFs.Kind([0x61, 0xC3], false) == "binary",
    "GridFS bucket or preview detection failed.");
// Time series chart: a line per series, dots with tooltips, and value and time labels.
var chartPoints = Enumerable.Range(0, 4).SelectMany(i => new[] { "a", "b" }.Select(s => new MongoTimeSeries.Point(
    new DateTime(2025, 1, 1, 0, i * 5, 0, DateTimeKind.Utc), s, new Dictionary<string, double> { ["v"] = i + (s == "b" ? 10 : 0) }))).ToList();
var chart = MongoTimeSeries.Chart(chartPoints, "v");
Require(chart.Marks.Count(m => m.Kind == "Dot") == 8 && chart.Marks.Count(m => m.Kind == "Line" && m.Role.StartsWith("series:")) == 6 &&
    chart.Marks.Any(m => m.Tip == "b · 2025-01-01 00:15:00Z · v 13") && chart.Marks.Any(m => m.Text == "00:15") && chart.Marks.Any(m => m.Text == "13") &&
    MongoText.Duration(86400) == "1 day" && MongoText.Duration(90) == "90 seconds" && MongoText.Number(12.50) == "12.5",
    "The MongoDB time series chart was drawn wrongly.");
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
// Extras (README, MongoDB views): time series, validation form, GridFS, index health and change streams, on the
// cowboy_extras fixture database.
using var extras = new MongoWorkspace(uri, "cowboy_extras");
await extras.RefreshCollections(token.Token);
var series = await extras.TimeSeries("readings", "temp", token.Token);
var seriesReport = MongoTimeSeries.Report(series);
Require(series.Current is { TimeField: "ts", MetaField: "sensor", Granularity: "minutes", BucketMaxSpanSeconds: 86400 } && series.Points.Count == 36 &&
    series.Measures.Order().SequenceEqual(["humidity", "temp"]) && series.Measure == "temp" &&
    series.Points.Select(p => p.Series).Distinct().Order().SequenceEqual(["east", "north", "south"]) &&
    series.Points[0].Time < series.Points[^1].Time && seriesReport.Figure!.Marks.Count(m => m.Kind == "Dot") == 36 &&
    seriesReport.Figure.Marks.Any(m => m.Tip == "north · 2025-01-01 00:55:00Z · temp 25.5") &&
    seriesReport.Facts.Any(f => f is { Name: "Bucket span", Value: "1 day" }) && seriesReport.Sections[0].Table.Rows.Count == 36,
    $"The MongoDB time series reading was wrong: {series.Current} {series.Points.Count} {string.Join(",", series.Measures)}");
var humidity = await extras.TimeSeries("readings", "humidity", token.Token);
var notSeries = await extras.TimeSeries("crates", "", token.Token);
Require(humidity.Measure == "humidity" && notSeries.Current is null && notSeries.All.Single().Name == "readings" &&
    MongoTimeSeries.Report(notSeries).Figure is null && (await session.TimeSeries("shipments", "", token.Token)).All.Count == 0,
    "MongoDB time series detection failed.");
var rules = await extras.ValidationRules("crates", token.Token);
var rulesReport = MongoValidation.Report(rules);
var rows = rulesReport.Sections[0].Table.Rows.Cast<System.Data.DataRow>().Select(r => string.Join("|", r.ItemArray)).ToList();
Require(rules is { Level: "strict", Action: "error" } && rows.SequenceEqual([
        "sku|Yes|string|pattern ^CR-[0-9]{4}$|Crate code", "weight|Yes|double, int|minimum 0 · maximum 500|", "status||enum|one of packed, shipped, returned|",
        "dims||object||", "dims.w|Yes|int|minimum 1|", "dims.h||int||", "tags||array|maxItems 5|", "tags[]||string|minLength 2|"]) &&
    rulesReport.Facts.Any(f => f is { Name: "Required fields", Value: "sku, weight" }) && rulesReport.Sections[^1].Table.Rows.Count > 10 &&
    MongoValidation.Report(await session.ValidationRules("shipments", token.Token)).Facts.Any(f => f is { Name: "Validation action", Value: "warn" }) &&
    (await session.ValidationRules("archive", token.Token)).Validator is null,
    $"The MongoDB validation form was wrong: {string.Join(" / ", rows)}");
Require(extras.GridFsBuckets().SequenceEqual(["manifests"]) && session.GridFsBuckets().Count == 0, "GridFS buckets were found wrongly.");
var files = await extras.GridFsFiles("manifests", token.Token);
Require(files.Select(f => f.Name).SequenceEqual(["long.log", "blob.bin", "pixel.png", "notes.txt"]) &&
    files[3] is { ContentType: "text/plain", ChunkSize: 32, Chunks: 3 } && files[2].ContentType == "image/png" && files[0].Length == 70000,
    $"GridFS files were listed wrongly: {string.Join(", ", files)}");
var notes = await extras.GridFsPreview("manifests", files[3], token.Token);
var pixel = await extras.GridFsPreview("manifests", files[2], token.Token);
var blob = await extras.GridFsPreview("manifests", files[1], token.Token);
var log = await extras.GridFsPreview("manifests", files[0], token.Token);
var notesReport = MongoGridFs.Report("manifests", extras.GridFsBuckets(), files, files[3], notes);
Require(notes is { Kind: "text", Truncated: false } && System.Text.Encoding.UTF8.GetString(notes.Bytes).StartsWith("Crate manifest\nCR-0001") && notes.Bytes.Length == files[3].Length &&
    pixel is { Kind: "png", Truncated: false } && pixel.Bytes.Length == files[2].Length && blob is { Kind: "binary" } && blob.Bytes.Length == 16 &&
    log is { Kind: "text", Truncated: true } && log.Bytes.Length == MongoGridFs.TextBytes &&
    notesReport.Sections[0] is { Title: "Preview", Table.Rows.Count: 5 } && notesReport.Figure!.Marks.Any(m => m.Key == "3") &&
    MongoGridFs.Report("manifests", extras.GridFsBuckets(), files, files[1], blob).Sections[0].Table.Rows[0][1].ToString() == "00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f",
    $"GridFS previews were wrong: {notes.Kind} {pixel.Kind} {blob.Kind} {log.Kind} {log.Bytes.Length}");
// Index health: the read below uses by_city; nothing uses by_zip. The main fixture's reader lacks indexStats.
await extras.Read("stops", """{"city":"Leeds"}""", false, token.Token);
var health = await extras.IndexHealth("stops", token.Token);
var healthReport = MongoIndexHealth.Report(health);
var byName = health.Indexes.ToDictionary(i => i.Name);
Require(health.UsageNote.Length == 0 && health.SizeNote.Length == 0 && health.TotalSize > 0 && byName.Keys.Order().SequenceEqual(["_id_", "by_city", "by_zip"]) &&
    byName["by_city"].Uses >= 1 && byName["by_zip"].Uses == 0 && byName["by_zip"].Size > 0 && byName["by_zip"].Since is not null && byName["by_city"].Keys == """{ "city" : 1 }""" &&
    healthReport.Facts.Any(f => f is { Name: "Unused", Value: "by_zip" }) && healthReport.Figure!.Marks.Any(m => m.Role == "warn" && m.Key == "by_zip"),
    $"MongoDB index health was wrong: {string.Join(", ", health.Indexes)}");
var limited = await session.IndexHealth("shipments", token.Token);
Require(limited.UsageNote == MongoIndexHealth.UsageNeedsPrivilege && limited.Indexes.All(i => i.Size > 0) &&
    MongoIndexHealth.Report(limited).Facts.Any(f => f.Name == "Index usage") && !MongoIndexHealth.Report(limited).Facts.Any(f => f.Name == "Unused"),
    "MongoDB index health must say what index usage needs when the account can't read it.");
// Change streams: a standalone server says it needs a replica set.
var standaloneNote = await extras.ChangeStreamNote(token.Token);
if (standaloneNote.Length > 0)
{
    try { using var refused = await extras.Watch("dispatch", token.Token); throw new InvalidOperationException("A standalone MongoDB server opened a change stream."); }
    catch (ArgumentException error) { Require(error.Message == MongoChanges.NeedsReplicaSet, $"The change stream refusal was unclear: {error.Message}"); }
}
Console.WriteLine("MongoDB time series, validation form, GridFS and index health checks passed" + (standaloneNote.Length > 0 ? " (change streams need a replica set here)." : "."));
// On a replica set (Atlas local), the checks write through their own connection and the view sees each change.
if (Environment.GetEnvironmentVariable("DBCOWBOY_MONGO_SEARCH_URI") is { Length: > 0 } replicaUri)
{
    using var watching = new MongoWorkspace(replicaUri, "cowboy_extras");
    await watching.RefreshCollections(token.Token);
    Require(await watching.ChangeStreamNote(token.Token) == "", "A replica set member must offer change streams.");
    using var watch = await watching.Watch("dispatch", token.Token);
    var writer = new MongoDB.Driver.MongoClient(System.Text.RegularExpressions.Regex.Replace(replicaUri, "//[^@/]*@", "//"));
    var dispatch = writer.GetDatabase("cowboy_extras").GetCollection<BsonDocument>("dispatch");
    var id = "check-" + Guid.NewGuid().ToString("N")[..8];
    await dispatch.InsertOneAsync(new BsonDocument { { "_id", id }, { "qty", 1 }, { "note", "x" } }, cancellationToken: token.Token);
    await dispatch.UpdateOneAsync(new BsonDocument("_id", id), BsonDocument.Parse("""{"$set":{"qty":2,"status":"packed"},"$unset":{"note":""}}"""), cancellationToken: token.Token);
    await dispatch.DeleteOneAsync(new BsonDocument("_id", id), token.Token);
    var seen = new List<MongoChanges.Event>();
    for (int attempt = 0; attempt < 15 && seen.Count(e => e.Key == id) < 3; attempt++) MongoChanges.Keep(seen, await watch.Next(token.Token));
    var mine = seen.Where(e => e.Key == id).ToList();
    Require(mine.Select(e => e.Operation).SequenceEqual(["delete", "update", "insert"]) && mine[1].Changed == "qty, status; removed note" &&
        mine[2].Changed == "qty, note" && mine.All(e => e.Time is not null) &&
        MongoChanges.Report("dispatch", seen, "Watching", DateTime.UtcNow, "").Sections[0].Table.Rows.Count == seen.Count,
        $"The MongoDB change stream was wrong: {string.Join(" / ", seen)}");
    Console.WriteLine("MongoDB change stream checks passed.");
}
Console.WriteLine("MongoDB collection access, typed BSON, filtering, aggregation, indexes, validation, preview bounds, server status and schema sampling and search passed.");
// Reviewed document edits (DBCOWBOY_TEST_EDITS=1): on the standalone server (one by one, and the reader refused) and on
// Atlas local (one transaction).
if (Environment.GetEnvironmentVariable("DBCOWBOY_TEST_EDITS") == "1")
{
    Console.WriteLine(await MongoEditChecks.RunAll(uri, refusalChecked: true));
    if (Environment.GetEnvironmentVariable("DBCOWBOY_MONGO_SEARCH_URI") is { Length: > 0 } atlasUri)
        Console.WriteLine(await MongoEditChecks.RunAll(atlasUri, refusalChecked: false));
}
