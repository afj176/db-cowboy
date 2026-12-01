using System.Globalization;
using System.Text;
using MongoDB.Bson;
using MongoDB.Bson.IO;

namespace DbCowboy;

/// <summary>Formatting the MongoDB views below share: values, numbers, times and durations as people read them.</summary>
internal static class MongoText
{
    static readonly JsonWriterSettings Relaxed = new() { OutputMode = JsonOutputMode.RelaxedExtendedJson };

    /// <summary>A number with at most three decimals and no trailing zeros: 12, 12.5, 0.333.</summary>
    public static string Number(double value)
    {
        if (!double.IsFinite(value)) return value.ToString(CultureInfo.InvariantCulture);
        var text = Math.Round(value, 3).ToString("0.###", CultureInfo.InvariantCulture);
        return text == "-0" ? "0" : text;
    }

    /// <summary>A UTC time as 2025-01-01 00:05:00Z.</summary>
    public static string Time(DateTime time) => time.ToUniversalTime().ToString("yyyy-MM-dd HH:mm:ss'Z'", CultureInfo.InvariantCulture);

    /// <summary>"1 day", "6 hours", "90 seconds" from a count of seconds.</summary>
    public static string Duration(long seconds) =>
        seconds > 0 && seconds % 86400 == 0 ? Plural(seconds / 86400, "day")
        : seconds > 0 && seconds % 3600 == 0 ? Plural(seconds / 3600, "hour")
        : seconds > 0 && seconds % 60 == 0 ? Plural(seconds / 60, "minute") : Plural(seconds, "second");

    static string Plural(long count, string unit) => $"{count.ToString("N0", CultureInfo.InvariantCulture)} {unit}{(count == 1 ? "" : "s")}";

    /// <summary>A value as people read it: strings bare, numbers plainly, ObjectIds as hex, dates as UTC, the rest as relaxed JSON.</summary>
    public static string Show(BsonValue value) => value.BsonType switch
    {
        BsonType.String => value.AsString,
        BsonType.ObjectId => value.AsObjectId.ToString(),
        BsonType.Int32 or BsonType.Int64 => value.ToInt64().ToString(CultureInfo.InvariantCulture),
        BsonType.Double => Number(value.AsDouble),
        BsonType.Decimal128 => value.AsDecimal128.ToString(),
        BsonType.Boolean => value.AsBoolean ? "true" : "false",
        BsonType.DateTime => Time(value.ToUniversalTime()),
        BsonType.Null => "null",
        _ => Json(value)
    };

    /// <summary>Compact relaxed Extended JSON.</summary>
    public static string Json(BsonValue value) => value.ToJson(Relaxed);

    public static bool IsNumber(BsonValue value) => value.BsonType is BsonType.Int32 or BsonType.Int64 or BsonType.Double or BsonType.Decimal128;
}

/// <summary>
/// The change stream view (README, MongoDB change stream): inserts, updates, replaces and deletes on one collection as
/// they happen, newest first and bounded. A change stream only reads; it needs a replica set or a sharded cluster.
/// </summary>
internal static class MongoChanges
{
    public const int Kept = 200;
    public const string NeedsReplicaSet = "Change streams need a replica set or a sharded cluster. This server is a standalone mongod, so it has no change stream to watch.";

    public sealed record Event(string Operation, string Key, DateTime? Time, string Changed);

    /// <summary>Whether a server error means the server is a standalone mongod.</summary>
    public static bool Standalone(int code, string message) =>
        code == 40573 || message.Contains("only supported on replica sets", StringComparison.OrdinalIgnoreCase);

    /// <summary>One event from a change stream document.</summary>
    public static Event Read(BsonDocument change)
    {
        string operation = change.TryGetValue("operationType", out var type) && type.IsString ? type.AsString : "unknown";
        string key = change.TryGetValue("documentKey", out var documentKey) && documentKey is BsonDocument keyDocument
            ? keyDocument.TryGetValue("_id", out var id) ? MongoText.Show(id) : MongoText.Json(keyDocument) : "";
        DateTime? time = change.TryGetValue("wallTime", out var wall) && wall.IsValidDateTime ? wall.ToUniversalTime()
            : change.TryGetValue("clusterTime", out var cluster) && cluster.IsBsonTimestamp ? DateTimeOffset.FromUnixTimeSeconds(cluster.AsBsonTimestamp.Timestamp).UtcDateTime : null;
        var parts = new List<string>();
        if (change.TryGetValue("updateDescription", out var description) && description is BsonDocument update)
        {
            if (update.TryGetValue("updatedFields", out var updated) && updated is BsonDocument fields && fields.ElementCount > 0)
                parts.Add(string.Join(", ", fields.Names));
            if (update.TryGetValue("removedFields", out var removed) && removed is BsonArray gone && gone.Count > 0)
                parts.Add("removed " + string.Join(", ", gone.Select(MongoText.Show)));
            if (update.TryGetValue("truncatedArrays", out var truncated) && truncated is BsonArray cut && cut.Count > 0)
                parts.Add("truncated " + string.Join(", ", cut.OfType<BsonDocument>().Select(t => t.GetValue("field", "").ToString())));
        }
        else if (change.TryGetValue("fullDocument", out var full) && full is BsonDocument document)
            parts.Add(string.Join(", ", document.Names.Where(name => name != "_id")));
        return new(operation, key, time, string.Join("; ", parts));
    }

    /// <summary>Adds events that arrived (oldest first) to the list kept newest first, keeping the newest <see cref="Kept"/>.</summary>
    public static void Keep(List<Event> kept, IEnumerable<Event> arrived)
    {
        foreach (var change in arrived) kept.Insert(0, change);
        if (kept.Count > Kept) kept.RemoveRange(Kept, kept.Count - Kept);
    }

    static string Role(string operation) => operation switch { "insert" => "teal", "update" or "replace" => "accent", "delete" => "warn", _ => "muted" };

    public static InsightReport Report(string collection, IReadOnlyList<Event> events, string status, DateTime? since, string note)
    {
        var counts = events.GroupBy(e => e.Operation).Select(g => (Operation: g.Key, Count: g.Count()))
            .OrderByDescending(g => g.Count).ThenBy(g => g.Operation, StringComparer.Ordinal).ToList();
        var facts = ServerFacts.Kept(
            ("Collection", collection),
            ("Status", status),
            ("Events shown", note.Length > 0 ? "" : events.Count == 0 ? "None yet" : events.Count.ToString("N0", CultureInfo.InvariantCulture) + (events.Count >= Kept ? $" (the newest {Kept})" : "")),
            ("By operation", string.Join(" · ", counts.Select(c => $"{c.Operation} {c.Count:N0}"))),
            ("Watching since", since is { } started ? MongoText.Time(started) : ""));
        Figure? figure = null;
        if (counts.Count > 0)
        {
            double most = counts[0].Count;
            figure = Figures.Bars(counts.Select(c => new Figures.BarRow(c.Operation,
                [new Figures.Segment(c.Count / most, Role(c.Operation), $"{c.Operation}: {c.Count:N0} events")],
                c.Count.ToString("N0", CultureInfo.InvariantCulture), Tip: $"{c.Operation}: {c.Count:N0} events")).ToList(), 860, 120, 80);
        }
        var table = ServerFacts.Table("Time", "Operation", "Document key", "Changed fields");
        foreach (var e in events) table.Rows.Add(e.Time is { } time ? MongoText.Time(time) : "", e.Operation, e.Key, e.Changed);
        var caption = note.Length > 0 ? note
            : $"Newest first. DB Cowboy keeps the last {Kept} events and only reads the change stream; updates list the fields they set, not whole documents.";
        return new InsightReport(facts, figure, caption,
            [new InsightSection("Events", note.Length > 0 ? note : events.Count == 0 ? "Nothing has changed since watching started." : "", table)]);
    }
}

/// <summary>
/// Time series collections (README, MongoDB time series): their settings from listCollections, and the newest
/// measurements drawn as a line chart over the time field, one line per metaField value.
/// </summary>
internal static class MongoTimeSeries
{
    public const int PointLimit = 1000;
    const int MaxSeries = 8;

    public sealed record Settings(string Name, string TimeField, string MetaField, string Granularity, long? BucketMaxSpanSeconds, long? BucketRoundingSeconds, long? ExpireAfterSeconds);
    public sealed record Point(DateTime Time, string Series, IReadOnlyDictionary<string, double> Values);

    public sealed class Reading
    {
        public string Collection { get; set; } = "";
        public Settings? Current { get; set; }
        public List<Settings> All { get; } = [];
        public List<Point> Points { get; } = [];
        public List<string> Measures { get; } = [];
        public string Measure { get; set; } = "";
    }

    static long? Long(BsonDocument document, string name) => document.TryGetValue(name, out var value) && value.IsNumeric ? value.ToInt64() : null;

    /// <summary>A time series collection's settings from its listCollections entry, or null when it isn't one.</summary>
    public static Settings? Read(BsonDocument entry)
    {
        if (!entry.TryGetValue("type", out var type) || type != "timeseries") return null;
        var options = entry.TryGetValue("options", out var o) && o is BsonDocument d ? d : new BsonDocument();
        var series = options.TryGetValue("timeseries", out var t) && t is BsonDocument s ? s : new BsonDocument();
        string Text(string name) => series.TryGetValue(name, out var value) && value.IsString ? value.AsString : "";
        return new(entry.GetValue("name", "").ToString() ?? "", Text("timeField"), Text("metaField"), Text("granularity"),
            Long(series, "bucketMaxSpanSeconds"), Long(series, "bucketRoundingSeconds"), Long(options, "expireAfterSeconds"));
    }

    /// <summary>A series name for a metaField value: a string as it is, a document's single value, else relaxed JSON.</summary>
    public static string SeriesName(BsonValue? meta) => meta switch
    {
        null => "All measurements",
        BsonDocument { ElementCount: 1 } single when !single[0].IsBsonDocument && !single[0].IsBsonArray => MongoText.Show(single[0]),
        _ => MongoText.Show(meta)
    };

    /// <summary>One measurement: its time, its series, and its numeric top-level fields.</summary>
    public static Point? ReadPoint(BsonDocument document, Settings settings)
    {
        if (!document.TryGetValue(settings.TimeField, out var time) || !time.IsValidDateTime) return null;
        var values = new Dictionary<string, double>(StringComparer.Ordinal);
        foreach (var element in document)
            if (element.Name != "_id" && element.Name != settings.TimeField && element.Name != settings.MetaField && MongoText.IsNumber(element.Value))
                values[element.Name] = element.Value.ToDouble();
        return new(time.ToUniversalTime(), SeriesName(settings.MetaField.Length > 0 && document.TryGetValue(settings.MetaField, out var meta) ? meta : null), values);
    }

    /// <summary>The numeric fields in the order they first appear.</summary>
    public static List<string> MeasuresOf(IEnumerable<Point> points)
    {
        var seen = new List<string>();
        foreach (var point in points) foreach (var name in point.Values.Keys) if (!seen.Contains(name)) seen.Add(name);
        return seen;
    }

    static string TickTime(DateTime time, TimeSpan span) =>
        time.ToString(span < TimeSpan.FromDays(1) ? "HH:mm" : span < TimeSpan.FromDays(60) ? "MM-dd HH:mm" : "yyyy-MM-dd", CultureInfo.InvariantCulture);

    /// <summary>
    /// A line chart: value against time, one coloured line per series (the first eight by name), dots with tooltips
    /// when there are few enough points, gridlines with value labels at the left and times underneath.
    /// </summary>
    public static Figure Chart(IReadOnlyList<Point> points, string measure, double width = 860, double height = 260)
    {
        var marks = new List<FigureMark>();
        var drawn = points.Where(p => p.Values.ContainsKey(measure)).ToList();
        if (drawn.Count == 0) return new(width, 40, [new("Text", 0, 8, 0, 0, "muted", measure.Length == 0 ? "No numeric fields to draw." : $"No values for {measure}.")]);
        var names = drawn.Select(p => p.Series).Distinct().Order(StringComparer.Ordinal).Take(MaxSeries).ToList();
        drawn = drawn.Where(p => names.Contains(p.Series)).ToList();
        double left = 64, right = width - 16, top = 30, bottom = height - 24;
        long first = drawn.Min(p => p.Time.Ticks), last = drawn.Max(p => p.Time.Ticks);
        double low = drawn.Min(p => p.Values[measure]), high = drawn.Max(p => p.Values[measure]);
        if (last == first) { first -= TimeSpan.TicksPerMinute; last += TimeSpan.TicksPerMinute; }
        if (high == low) { low -= 1; high += 1; }
        double X(DateTime t) => left + (t.Ticks - first) / (double)(last - first) * (right - left);
        double Y(double v) => bottom - (v - low) / (high - low) * (bottom - top);
        for (int i = 0; i <= 4; i++)
        {
            double value = low + (high - low) * i / 4, y = Y(value);
            marks.Add(new("Line", left, y, right - left, 0, "line"));
            marks.Add(new("Text", 0, y - 8, left - 8, 0, "muted", MongoText.Number(value), Size: 11));
            var tick = new DateTime(first + (last - first) * i / 4, DateTimeKind.Utc);
            marks.Add(new("Label", Math.Clamp(X(tick) - 50, 0, width - 100), bottom + 6, 100, 0, "muted", TickTime(tick, new TimeSpan(last - first)), Size: 11));
        }
        bool dots = drawn.Count <= 400;
        double legend = left;
        for (int s = 0; s < names.Count; s++)
        {
            var role = Figures.Series(s);
            var line = drawn.Where(p => p.Series == names[s]).OrderBy(p => p.Time).ToList();
            for (int i = 1; i < line.Count; i++)
            {
                double x1 = X(line[i - 1].Time), y1 = Y(line[i - 1].Values[measure]);
                marks.Add(new("Line", x1, y1, X(line[i].Time) - x1, Y(line[i].Values[measure]) - y1, role));
            }
            if (dots)
                foreach (var p in line)
                    marks.Add(new("Dot", X(p.Time) - 3, Y(p.Values[measure]) - 3, 6, 6, role,
                        Tip: $"{p.Series} · {MongoText.Time(p.Time)} · {measure} {MongoText.Number(p.Values[measure])}"));
            marks.Add(new("Rect", legend, 5, 10, 10, role, Tip: names[s]));
            marks.Add(new("Text", legend + 14, 2, 0, 0, "muted", names[s], Size: 11));
            legend += 14 + Math.Min(names[s].Length, 24) * 6.5 + 16;
        }
        return new(width, height, marks);
    }

    public static InsightReport Report(Reading reading)
    {
        var all = ServerFacts.Table("Collection", "Time field", "Meta field", "Granularity", "Bucket span");
        foreach (var s in reading.All)
            all.Rows.Add(s.Name, s.TimeField, s.MetaField, s.Granularity, s.BucketMaxSpanSeconds is { } listedSpan ? MongoText.Duration(listedSpan) : "");
        var listed = new InsightSection("Time series collections",
            reading.All.Count == 0 ? "This database has no time series collections. They need MongoDB 5.0 or later." : "", all);
        if (reading.Current is not { } settings)
        {
            return new InsightReport(ServerFacts.Kept(("Collection", reading.Collection), ("Type", "Not a time series collection")), null,
                $"{reading.Collection} is not a time series collection." + (reading.All.Count == 0
                    ? " This database has none; time series collections need MongoDB 5.0 or later."
                    : " The time series collections in this database are listed below."), [listed]);
        }
        var shown = reading.Points.Where(p => p.Values.ContainsKey(reading.Measure)).ToList();
        int series = reading.Points.Select(p => p.Series).Distinct().Count();
        var facts = ServerFacts.Kept(
            ("Collection", settings.Name),
            ("Time field", settings.TimeField),
            ("Meta field", settings.MetaField.OrIfEmpty("None")),
            ("Granularity", settings.Granularity.OrIfEmpty("Custom buckets")),
            ("Bucket span", settings.BucketMaxSpanSeconds is { } span ? MongoText.Duration(span) : ""),
            ("Bucket rounding", settings.BucketRoundingSeconds is { } rounding ? MongoText.Duration(rounding) : ""),
            ("Expire after", settings.ExpireAfterSeconds is { } expire ? MongoText.Duration(expire) : ""),
            ("Measures", string.Join(", ", reading.Measures).OrIfEmpty("None")),
            ("Points read", reading.Points.Count.ToString("N0", CultureInfo.InvariantCulture) + (reading.Points.Count >= PointLimit ? $" (the newest {PointLimit:N0})" : "")),
            ("Series", series.ToString("N0", CultureInfo.InvariantCulture)),
            ("Range", reading.Points.Count == 0 ? "" : $"{MongoText.Time(reading.Points.Min(p => p.Time))} to {MongoText.Time(reading.Points.Max(p => p.Time))}"));
        var table = ServerFacts.Table("Time", "Series", reading.Measure.OrIfEmpty("Value"));
        foreach (var p in shown.OrderByDescending(p => p.Time)) table.Rows.Add(MongoText.Time(p.Time), p.Series, MongoText.Number(p.Values[reading.Measure]));
        var caption = reading.Points.Count == 0 ? $"{settings.Name} has no measurements yet."
            : $"{reading.Measure} over {settings.TimeField}, " + (settings.MetaField.Length > 0 ? $"one line per {settings.MetaField} value" : "one line") +
              $"; the newest {PointLimit:N0} measurements at most." + (series > MaxSeries ? $" The first {MaxSeries} series by name are drawn." : "");
        return new InsightReport(facts, reading.Points.Count == 0 ? null : Chart(reading.Points, reading.Measure), caption,
            [new InsightSection("Points", "Newest first.", table), listed]);
    }
}

/// <summary>
/// A collection's validator as a readable form (README, MongoDB validation): each field its $jsonSchema describes, with
/// whether it's required, its type, and its rules; the validation level and action; and the raw validator.
/// </summary>
internal static class MongoValidation
{
    public sealed record Rule(string Field, bool Required, string Type, string Rules, string Description);
    public sealed record Reading(string Collection, BsonDocument? Validator, string Level, string Action);

    static readonly string[] Plain = ["minimum", "exclusiveMinimum", "maximum", "exclusiveMaximum", "minLength", "maxLength", "pattern",
        "minItems", "maxItems", "uniqueItems", "minProperties", "maxProperties"];

    static string Types(BsonDocument schema) =>
        schema.TryGetValue("bsonType", out var bson) ? Names(bson)
        : schema.TryGetValue("type", out var type) ? Names(type)
        : schema.Contains("enum") ? "enum" : "any";

    static string Names(BsonValue value) => value is BsonArray list ? string.Join(", ", list.Select(MongoText.Show)) : MongoText.Show(value);

    /// <summary>The rules of one field's schema, in a fixed order, as "minimum 0 · maximum 500".</summary>
    public static string Rules(BsonDocument schema)
    {
        var rules = new List<string>();
        if (schema.TryGetValue("enum", out var choices) && choices is BsonArray list) rules.Add("one of " + string.Join(", ", list.Select(MongoText.Show)));
        foreach (var key in Plain) if (schema.TryGetValue(key, out var value)) rules.Add($"{key} {MongoText.Show(value)}");
        if (schema.TryGetValue("additionalProperties", out var more))
            rules.Add(more is BsonBoolean { Value: false } ? "no other fields" : more is BsonDocument ? "other fields must match a schema" : "other fields allowed");
        foreach (var key in new[] { "anyOf", "oneOf", "allOf" })
            if (schema.TryGetValue(key, out var options) && options is BsonArray each) rules.Add($"{key} {each.Count} schemas");
        if (schema.Contains("not")) rules.Add("must not match a schema");
        if (schema.TryGetValue("patternProperties", out var patterns) && patterns is BsonDocument named) rules.Add("fields matching " + string.Join(", ", named.Names));
        return string.Join(" · ", rules);
    }

    /// <summary>Every field a $jsonSchema describes, depth first: properties, then array items as name[].</summary>
    public static List<Rule> Fields(BsonDocument schema, string prefix = "")
    {
        var rows = new List<Rule>();
        var required = schema.TryGetValue("required", out var names) && names is BsonArray list ? list.Where(n => n.IsString).Select(n => n.AsString).ToHashSet(StringComparer.Ordinal) : [];
        if (schema.TryGetValue("properties", out var properties) && properties is BsonDocument fields)
            foreach (var field in fields)
            {
                var path = prefix.Length == 0 ? field.Name : prefix + "." + field.Name;
                var sub = field.Value as BsonDocument ?? new BsonDocument();
                rows.Add(Row(path, required.Contains(field.Name), sub));
                rows.AddRange(Children(sub, path));
            }
        return rows;
    }

    static Rule Row(string path, bool required, BsonDocument schema) =>
        new(path, required, Types(schema), Rules(schema),
            schema.TryGetValue("description", out var d) && d.IsString ? d.AsString : schema.TryGetValue("title", out var t) && t.IsString ? t.AsString : "");

    static List<Rule> Children(BsonDocument schema, string path)
    {
        var rows = Fields(schema, path);
        if (schema.TryGetValue("items", out var items))
        {
            if (items is BsonDocument one)
            {
                rows.Add(Row(path + "[]", false, one));
                rows.AddRange(Children(one, path + "[]"));
            }
            else if (items is BsonArray tuple)
                for (int i = 0; i < tuple.Count; i++)
                    if (tuple[i] is BsonDocument position)
                    {
                        rows.Add(Row($"{path}[{i}]", false, position));
                        rows.AddRange(Children(position, $"{path}[{i}]"));
                    }
        }
        return rows;
    }

    static string LevelMeaning(string level) => level switch
    {
        "off" => "Validation is off, so nothing is checked.",
        "moderate" => "Inserts, and updates to documents that already pass, are checked; documents that already fail can still be updated.",
        _ => "Every insert and update is checked."
    };

    static string ActionMeaning(string action) => action switch
    {
        "warn" => "A document that fails is still written, and the server logs a warning.",
        "errorAndLog" => "A document that fails is rejected, and the server logs it.",
        _ => "A document that fails is rejected."
    };

    public static InsightReport Report(Reading reading)
    {
        var table = ServerFacts.Table("Field", "Required", "Type", "Rules", "Description");
        if (reading.Validator is not { ElementCount: > 0 } validator)
            return new InsightReport(ServerFacts.Kept(("Collection", reading.Collection), ("Validator", "None")), null,
                $"{reading.Collection} has no validator, so MongoDB accepts any document here.",
                [new InsightSection("Fields", "No validator is configured.", table)]);
        var schema = validator.TryGetValue("$jsonSchema", out var s) && s is BsonDocument d ? d : null;
        var operators = validator.Where(e => e.Name != "$jsonSchema").ToList();
        var rows = schema is null ? [] : Fields(schema);
        foreach (var row in rows) table.Rows.Add(row.Field, row.Required ? "Yes" : "", row.Type, row.Rules, row.Description);
        string level = reading.Level.OrIfEmpty("strict"), action = reading.Action.OrIfEmpty("error");
        var top = schema is not null && schema.TryGetValue("required", out var r) && r is BsonArray required ? string.Join(", ", required.Select(MongoText.Show)) : "";
        var facts = ServerFacts.Kept(
            ("Collection", reading.Collection),
            ("Validation level", reading.Level.Length > 0 ? level : "strict (the default)"),
            ("Validation action", reading.Action.Length > 0 ? action : "error (the default)"),
            ("Rules from", schema is not null && operators.Count > 0 ? "$jsonSchema and query operators" : schema is not null ? "$jsonSchema" : "Query operators"),
            ("Required fields", schema is null ? "" : top.OrIfEmpty("None")),
            ("Fields described", schema is null ? "" : rows.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Other fields", schema is null ? "" : schema.TryGetValue("additionalProperties", out var more) && more is BsonBoolean { Value: false } ? "Not allowed" : "Allowed"),
            ("Document type", schema is null ? "" : Types(schema) is var t && t != "any" ? t : ""));
        var sections = new List<InsightSection>
        {
            new("Fields", schema is null ? "This validator uses query operators only; they are listed under Query operators." : "", table)
        };
        if (operators.Count > 0)
        {
            var query = ServerFacts.Table("Operator", "Extended JSON");
            foreach (var element in operators) query.Rows.Add(element.Name, MongoText.Json(element.Value));
            sections.Add(new("Query operators", "Conditions outside $jsonSchema; a document must match them too.", query));
        }
        var raw = ServerFacts.Table("Extended JSON");
        var full = new BsonDocument { { "validator", validator } };
        if (reading.Level.Length > 0) full["validationLevel"] = reading.Level;
        if (reading.Action.Length > 0) full["validationAction"] = reading.Action;
        foreach (var line in full.ToJson(new JsonWriterSettings { OutputMode = JsonOutputMode.RelaxedExtendedJson, Indent = true }).Split('\n'))
            raw.Rows.Add(line.TrimEnd('\r'));
        sections.Add(new("Raw", "The validator and settings as stored, in relaxed Extended JSON.", raw));
        return new InsightReport(facts, null, $"{LevelMeaning(level)} {ActionMeaning(action)}", sections);
    }
}

/// <summary>
/// GridFS (README, MongoDB GridFS): buckets (name.files beside name.chunks), their files, and a preview read from the
/// chunks: the first 64 KB of text, or a PNG, JPEG, GIF or WebP image up to 16 MB. Everything here only reads.
/// </summary>
internal static class MongoGridFs
{
    public const int TextBytes = 64 * 1024;
    public const int ImageBytes = 16 * 1024 * 1024;
    public const int FileLimit = 200;

    public sealed record FileEntry(BsonValue Id, string Name, long Length, int ChunkSize, DateTime? Uploaded, string ContentType)
    {
        public long Chunks => ChunkSize > 0 ? (Length + ChunkSize - 1) / ChunkSize : 0;
    }

    /// <summary>A preview: its kind (text, png, jpeg, gif, webp or binary), the bytes read, whether it stops short, and a note.</summary>
    public sealed record Preview(string Kind, byte[] Bytes, bool Truncated, string Note);

    /// <summary>Bucket names: every name.files collection that has a name.chunks beside it.</summary>
    public static List<string> Buckets(IEnumerable<string> collections)
    {
        var names = collections.ToHashSet(StringComparer.Ordinal);
        return names.Where(n => n.EndsWith(".files", StringComparison.Ordinal) && names.Contains(n[..^6] + ".chunks"))
            .Select(n => n[..^6]).Order(StringComparer.Ordinal).ToList();
    }

    public static FileEntry ReadFile(BsonDocument file)
    {
        string type = file.TryGetValue("contentType", out var top) && top.IsString ? top.AsString
            : file.TryGetValue("metadata", out var meta) && meta is BsonDocument m && m.TryGetValue("contentType", out var inner) && inner.IsString ? inner.AsString : "";
        return new(file.GetValue("_id", BsonNull.Value), file.TryGetValue("filename", out var name) && name.IsString ? name.AsString : "(no name)",
            file.TryGetValue("length", out var length) && length.IsNumeric ? length.ToInt64() : 0,
            file.TryGetValue("chunkSize", out var size) && size.IsNumeric ? size.ToInt32() : 0,
            file.TryGetValue("uploadDate", out var date) && date.IsValidDateTime ? date.ToUniversalTime() : null, type);
    }

    /// <summary>What the first bytes are: png, jpeg, gif, webp, text (UTF-8 without NUL) or binary.</summary>
    public static string Kind(ReadOnlySpan<byte> head, bool truncated)
    {
        if (head.StartsWith(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A })) return "png";
        if (head.StartsWith(new byte[] { 0xFF, 0xD8, 0xFF })) return "jpeg";
        if (head.StartsWith("GIF87a"u8) || head.StartsWith("GIF89a"u8)) return "gif";
        if (head.Length >= 12 && head.StartsWith("RIFF"u8) && head[8..12].SequenceEqual("WEBP"u8)) return "webp";
        return head.Length > 0 && head.IndexOf((byte)0) < 0 && Utf8(head, truncated) is not null ? "text" : "binary";
    }

    /// <summary>The bytes as UTF-8 text, dropping a character cut at the end when the read stopped short; null when not UTF-8.</summary>
    public static string? Utf8(ReadOnlySpan<byte> bytes, bool truncated)
    {
        var strict = new UTF8Encoding(false, true);
        for (int cut = 0; cut <= (truncated ? Math.Min(3, bytes.Length) : 0); cut++)
        {
            try { return strict.GetString(bytes[..(bytes.Length - cut)]); }
            catch (DecoderFallbackException) { }
        }
        return null;
    }

    static string KindName(string kind) => kind switch
    {
        "png" => "PNG image", "jpeg" => "JPEG image", "gif" => "GIF image", "webp" => "WebP image", "text" => "Text", _ => "Binary data"
    };

    public static InsightReport Report(string bucket, IReadOnlyList<string> buckets, IReadOnlyList<FileEntry> files, FileEntry? chosen, Preview? preview)
    {
        if (buckets.Count == 0)
            return new InsightReport(ServerFacts.Kept(("Buckets", "None")), null,
                "This database has no GridFS buckets. A bucket is a pair of collections named name.files and name.chunks.", []);
        var facts = ServerFacts.Kept(
            ("Bucket", bucket),
            ("Files", files.Count.ToString("N0", CultureInfo.InvariantCulture) + (files.Count >= FileLimit ? $" (the newest {FileLimit})" : "")),
            ("Total size", ServerFacts.Bytes(files.Sum(f => (double)f.Length))),
            ("Buckets here", string.Join(", ", buckets)),
            ("Previewing", chosen?.Name ?? ""),
            ("Preview", chosen is null || preview is null ? "" : preview.Note.Length > 0 ? preview.Note
                : preview.Kind == "text" && preview.Truncated ? $"Text, the first {ServerFacts.Bytes(preview.Bytes.Length)} of {ServerFacts.Bytes(chosen.Length)}"
                : $"{KindName(preview.Kind)}, {ServerFacts.Bytes(preview.Bytes.Length)}"));
        var table = ServerFacts.Table("File", "Size", "Content type", "Uploaded", "Chunk size", "Chunks", "_id");
        foreach (var f in files)
            table.Rows.Add(f.Name, ServerFacts.Bytes(f.Length), f.ContentType, f.Uploaded is { } at ? MongoText.Time(at) : "",
                ServerFacts.Bytes(f.ChunkSize), f.Chunks.ToString("N0", CultureInfo.InvariantCulture), MongoText.Show(f.Id));
        Figure? figure = null;
        if (files.Count > 0)
        {
            double largest = Math.Max(1, files.Max(f => f.Length));
            figure = Figures.Bars(files.Take(40).Select((f, i) => new Figures.BarRow(f.Name,
                [new Figures.Segment(f.Length / largest, ReferenceEquals(f, chosen) ? "accent" : "teal", "")],
                ServerFacts.Bytes(f.Length), i.ToString(CultureInfo.InvariantCulture),
                $"{f.Name} · {ServerFacts.Bytes(f.Length)}" + (f.ContentType.Length > 0 ? $" · {f.ContentType}" : ""))).ToList(), 860, 220, 110);
        }
        var sections = new List<InsightSection> { new("Files", files.Count == 0 ? $"{bucket} has no files." : "Newest first, by upload date.", table) };
        if (preview is not null && chosen is not null)
        {
            if (preview.Kind == "text")
            {
                var lines = ServerFacts.Table("Line", "Text");
                var text = Utf8(preview.Bytes, preview.Truncated) ?? "";
                int number = 0;
                foreach (var line in text.Split('\n').Take(2000)) lines.Rows.Add((++number).ToString(CultureInfo.InvariantCulture), line.TrimEnd('\r'));
                sections.Insert(0, new("Preview", preview.Truncated ? $"The first {ServerFacts.Bytes(preview.Bytes.Length)} of {chosen.Name}." : chosen.Name, lines));
            }
            else if (preview.Kind == "binary")
            {
                var dump = ServerFacts.Table("Offset", "Hex", "Text");
                for (int at = 0; at < Math.Min(preview.Bytes.Length, 512); at += 16)
                {
                    var row = preview.Bytes.AsSpan(at, Math.Min(16, preview.Bytes.Length - at));
                    dump.Rows.Add(at.ToString("X4", CultureInfo.InvariantCulture), Convert.ToHexString(row).ToLowerInvariant() is var hex
                        ? string.Join(" ", Enumerable.Range(0, row.Length).Select(i => hex.Substring(i * 2, 2))) : "",
                        new string(row.ToArray().Select(b => b is >= 32 and < 127 ? (char)b : '.').ToArray()));
                }
                sections.Insert(0, new("Preview", $"{chosen.Name} isn't text or an image DB Cowboy draws; its first bytes are shown.", dump));
            }
        }
        var caption = files.Count == 0 ? "" : "File sizes. Click a file to preview it: text shows its first 64 KB, and PNG, JPEG, GIF and WebP images show in full up to 16 MB. Previews read the chunks only.";
        return new InsightReport(facts, figure, caption, sections);
    }
}

/// <summary>
/// Index health (README, MongoDB index health): each index's size from $collStats and how often it has been used
/// since the counters started from $indexStats, flagging indexes nothing has used.
/// </summary>
internal static class MongoIndexHealth
{
    public const string UsageNeedsPrivilege = "Index usage needs the indexStats privilege: the clusterMonitor role, or a role that grants indexStats on this database.";
    public const string SizeNeedsPrivilege = "Index sizes need the collStats privilege, which the read role includes.";

    public sealed record Index(string Name, string Keys, long? Size, long? Uses, DateTime? Since);

    public sealed class Reading
    {
        public string Collection { get; set; } = "";
        public List<Index> Indexes { get; } = [];
        public long? TotalSize { get; set; }
        public string SizeNote { get; set; } = "";
        public string UsageNote { get; set; } = "";
    }

    /// <summary>Unused: no recorded use, apart from the _id index, which MongoDB always keeps.</summary>
    public static bool Unused(Index index) => index.Uses == 0 && index.Name != "_id_";

    public static InsightReport Report(Reading reading)
    {
        var unused = reading.Indexes.Where(Unused).Select(i => i.Name).ToList();
        var since = reading.Indexes.Where(i => i.Since.HasValue).Select(i => i.Since!.Value).DefaultIfEmpty().Min();
        bool usage = reading.UsageNote.Length == 0;
        var facts = ServerFacts.Kept(
            ("Collection", reading.Collection),
            ("Indexes", reading.Indexes.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Total index size", reading.TotalSize is { } total ? ServerFacts.Bytes(total) : ""),
            ("Unused", usage ? unused.Count == 0 ? "None" : string.Join(", ", unused) : ""),
            ("Counting since", usage && since != default ? MongoText.Time(since) : ""),
            ("Index usage", reading.UsageNote),
            ("Index sizes", reading.SizeNote));
        double largest = Math.Max(1, reading.Indexes.Max(i => i.Size) ?? 0);
        var figure = reading.Indexes.Count == 0 ? null : Figures.Bars(reading.Indexes.Select(i => new Figures.BarRow(i.Name,
            i.Size is { } size ? [new Figures.Segment(size / largest, Unused(i) ? "warn" : "teal", "")] : [],
            (i.Size is { } s ? ServerFacts.Bytes(s) : "size unknown") + " · " + (i.Uses is { } uses ? $"{uses:N0} uses" : "uses unknown"), i.Name,
            $"{i.Name} · {i.Keys}" + (Unused(i) ? " · not used since " + MongoText.Time(i.Since ?? default) : ""))).ToList(), 860, 220, 170);
        var table = ServerFacts.Table("Index", "Keys", "Size", "Uses", "Counting since", "Note");
        foreach (var i in reading.Indexes)
            table.Rows.Add(i.Name, i.Keys, i.Size is { } s ? ServerFacts.Bytes(s) : "", i.Uses?.ToString("N0", CultureInfo.InvariantCulture) ?? "",
                i.Since is { } at ? MongoText.Time(at) : "",
                Unused(i) ? $"Not used since {(i.Since is { } from ? MongoText.Time(from) : "the counters started")}" : i.Name == "_id_" && i.Uses == 0 ? "Required; MongoDB keeps it" : "");
        var caption = "Bar length is each index's size on disk; amber marks an index with no recorded use. Usage counts start when the server starts or the index is built, so after a restart every index looks unused for a while.";
        return new InsightReport(facts, figure, caption,
            [new InsightSection("Indexes", usage ? "" : reading.UsageNote, table)]);
    }
}
