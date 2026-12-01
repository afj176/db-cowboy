using System.Data;
using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// The MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel over a
/// system-versioned table, replication, schema objects and activity. Each part is read in the workspace's read-only
/// transaction; this file turns what was read into reports and draws their figures, which only these views use.
/// </summary>
internal static partial class MySqlExtras
{
    internal static string Ident(string name) => $"`{name.Replace("`", "``")}`";
    static string N(long value) => value.ToString("N0", CultureInfo.InvariantCulture);
    static string Percent(double share) => (share * 100).ToString(share >= .1 || share == 0 ? "0.#" : "0.##", CultureInfo.InvariantCulture) + "%";

    static string Short(string text, int length)
    {
        var single = string.Join(' ', text.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries)).Trim();
        return single.Length > length ? single[..length] + "…" : single;
    }

    /// <summary>"MySQL 8.4" style version numbers: major and minor, or (0, 0) when the text has none.</summary>
    public static (int Major, int Minor) VersionNumber(string version) =>
        VersionPattern().Match(version) is { Success: true } match
            ? (int.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture), int.Parse(match.Groups[2].Value, CultureInfo.InvariantCulture))
            : (0, 0);

    [GeneratedRegex(@"(\d+)\.(\d+)")]
    private static partial Regex VersionPattern();

    // ---- Column histograms ----

    /// <summary>One bucket: the values it covers, its share of the table's rows, and its distinct values (-1 when unknown).</summary>
    public sealed record Bucket(string From, string To, double Share, long Distinct);

    public sealed record Histogram(string Table, string Column, string Type, IReadOnlyList<Bucket> Buckets, string Sampling,
        string Updated, double Nulls, int Requested, string DataType)
    {
        public string Name => $"{Table}.{Column}";
    }

    public sealed class HistogramReading
    {
        public string Version { get; set; } = "";
        public bool MariaDb { get; set; }
        public List<Histogram> Histograms { get; } = [];
        /// <summary>Columns of this database's tables without a histogram: table, column, data type.</summary>
        public List<(string Table, string Column, string Type)> Without { get; } = [];
        public Dictionary<string, long> TableRows { get; } = new(StringComparer.Ordinal);
        /// <summary>Why histograms couldn't be read, or empty.</summary>
        public string Note { get; set; } = "";
        public string Chosen { get; set; } = "";
    }

    public const string MySqlHistogramQuery =
        "SELECT TABLE_NAME, COLUMN_NAME, HISTOGRAM FROM information_schema.COLUMN_STATISTICS " +
        "WHERE SCHEMA_NAME = DATABASE() ORDER BY TABLE_NAME, COLUMN_NAME LIMIT 1000";
    /// <summary>MariaDB's histograms; the older binary types come back as hex so they survive the text protocol.</summary>
    public const string MariaDbHistogramQuery =
        "SELECT table_name, column_name, COALESCE(hist_type, ''), IF(hist_type = 'JSON_HB', CONVERT(histogram USING utf8mb4), HEX(histogram)), " +
        "COALESCE(min_value, ''), COALESCE(max_value, ''), COALESCE(nulls_ratio, 0), COALESCE(hist_size, 0) " +
        "FROM mysql.column_stats WHERE db_name = DATABASE() ORDER BY table_name, column_name LIMIT 1000";
    public const string HistogramColumnQuery =
        "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE FROM information_schema.COLUMNS c JOIN information_schema.TABLES t " +
        "ON t.TABLE_SCHEMA = c.TABLE_SCHEMA AND t.TABLE_NAME = c.TABLE_NAME AND t.TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED') " +
        "WHERE c.TABLE_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000";
    public const string TableRowsQuery =
        "SELECT TABLE_NAME, COALESCE(TABLE_ROWS, 0) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED')";

    /// <summary>A histogram value: MySQL writes strings and dates as base64:typeNN:… and numbers as they are.</summary>
    public static string HistogramValue(JsonElement value)
    {
        if (value.ValueKind == JsonValueKind.Number) return value.GetRawText();
        if (value.ValueKind != JsonValueKind.String) return value.ValueKind == JsonValueKind.Null ? "NULL" : value.GetRawText();
        var text = value.GetString() ?? "";
        if (!text.StartsWith("base64:", StringComparison.Ordinal)) return text;
        var colon = text.IndexOf(':', 7);
        try
        {
            var decoded = Encoding.UTF8.GetString(Convert.FromBase64String(text[(colon + 1)..]));
            return decoded.Any(c => char.IsControl(c) && c is not ('\t' or '\n')) ? "0x" + Convert.ToHexString(Convert.FromBase64String(text[(colon + 1)..])) : decoded;
        }
        catch (FormatException) { return text; }
    }

    /// <summary>
    /// A MySQL histogram from information_schema.COLUMN_STATISTICS: equi-height buckets are [lower, upper, cumulative
    /// frequency, distinct values] and singleton buckets [value, cumulative frequency].
    /// </summary>
    public static Histogram ParseMySql(string table, string column, string json)
    {
        using var document = JsonDocument.Parse(json);
        var root = document.RootElement;
        string Text(string name) => root.TryGetProperty(name, out var value) ? value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.GetRawText() : "";
        double Number(string name) => root.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number ? value.GetDouble() : 0;
        var type = Text("histogram-type");
        var buckets = new List<Bucket>();
        double previous = 0;
        if (root.TryGetProperty("buckets", out var list) && list.ValueKind == JsonValueKind.Array)
            foreach (var bucket in list.EnumerateArray())
            {
                var parts = bucket.EnumerateArray().ToArray();
                if (type == "singleton" && parts.Length >= 2)
                {
                    var cumulative = parts[1].GetDouble();
                    var value = HistogramValue(parts[0]);
                    buckets.Add(new(value, value, Math.Max(0, cumulative - previous), 1));
                    previous = cumulative;
                }
                else if (parts.Length >= 4)
                {
                    var cumulative = parts[2].GetDouble();
                    buckets.Add(new(HistogramValue(parts[0]), HistogramValue(parts[1]), Math.Max(0, cumulative - previous), parts[3].GetInt64()));
                    previous = cumulative;
                }
            }
        var sampling = root.TryGetProperty("sampling-rate", out var rate) && rate.ValueKind == JsonValueKind.Number ? Percent(rate.GetDouble()) + " of rows" : "";
        return new(table, column, type, buckets, sampling, Text("last-updated"), Number("null-values"), (int)Number("number-of-buckets-specified"), Text("data-type"));
    }

    /// <summary>
    /// A MariaDB histogram from mysql.column_stats. JSON_HB (10.8+) lists each bucket's start, share and distinct
    /// values; SINGLE_PREC_HB and DOUBLE_PREC_HB store bucket edges as fractions of the range from min to max, one or
    /// two bytes each, with an equal share of the rows in every bucket.
    /// </summary>
    public static Histogram ParseMariaDb(string table, string column, string type, string histogram, string min, string max, double nulls, string sampling)
    {
        var buckets = new List<Bucket>();
        var updated = "";
        if (type == "JSON_HB")
        {
            using var document = JsonDocument.Parse(histogram);
            var root = document.RootElement;
            if (root.TryGetProperty("collected_at", out var at)) updated = at.GetString() ?? "";
            if (root.TryGetProperty("histogram_hb", out var list) && list.ValueKind == JsonValueKind.Array)
            {
                var items = list.EnumerateArray().ToArray();
                for (int i = 0; i < items.Length; i++)
                {
                    var start = items[i].TryGetProperty("start", out var s) ? HistogramValue(s) : "";
                    var end = items[i].TryGetProperty("end", out var e) ? HistogramValue(e)
                        : i + 1 < items.Length && items[i + 1].TryGetProperty("start", out var next) ? HistogramValue(next) : max;
                    var share = items[i].TryGetProperty("size", out var size) && size.ValueKind == JsonValueKind.Number ? size.GetDouble() : 0;
                    var distinct = items[i].TryGetProperty("ndv", out var ndv) && ndv.ValueKind == JsonValueKind.Number ? ndv.GetInt64() : -1;
                    buckets.Add(new(start, end, share * (1 - nulls), distinct));
                }
            }
        }
        else if (type is "SINGLE_PREC_HB" or "DOUBLE_PREC_HB" && histogram.Length % 2 == 0)
        {
            byte[] bytes;
            try { bytes = Convert.FromHexString(histogram); } catch (FormatException) { bytes = []; }
            var width = type == "SINGLE_PREC_HB" ? 1 : 2;
            var scale = width == 1 ? 255.0 : 65535.0;
            var edges = new List<double> { 0 };
            for (int i = 0; i + width <= bytes.Length; i += width) edges.Add((width == 1 ? bytes[i] : bytes[i] | bytes[i + 1] << 8) / scale);
            edges.Add(1);
            bool numeric = double.TryParse(min, NumberStyles.Float, CultureInfo.InvariantCulture, out var low) &
                double.TryParse(max, NumberStyles.Float, CultureInfo.InvariantCulture, out var high);
            string At(double fraction) => fraction == 0 ? min : fraction == 1 ? max
                : numeric ? (low + fraction * (high - low)).ToString("G6", CultureInfo.InvariantCulture) : Percent(fraction) + " of the range";
            var share = (1 - nulls) / (edges.Count - 1);
            for (int i = 0; i + 1 < edges.Count; i++) buckets.Add(new(At(edges[i]), At(edges[i + 1]), share, -1));
        }
        return new(table, column, type, buckets, sampling, updated, nulls, buckets.Count, "");
    }

    /// <summary>The statement that would build a histogram for a column; DB Cowboy only shows it.</summary>
    public static string CreateHistogram(bool mariaDb, string table, string column) => mariaDb
        ? $"ANALYZE TABLE {Ident(table)} PERSISTENT FOR COLUMNS ({Ident(column)}) INDEXES ();"
        : $"ANALYZE TABLE {Ident(table)} UPDATE HISTOGRAM ON {Ident(column)} WITH 32 BUCKETS;";

    /// <summary>Whether the server can keep a histogram for a column of this type (MySQL has none for JSON or spatial columns).</summary>
    public static bool Histogrammable(bool mariaDb, string dataType) =>
        !(dataType is "json" or "geometry" or "point" or "linestring" or "polygon" or "multipoint" or "multilinestring" or "multipolygon" or "geometrycollection" or "vector")
        && (mariaDb || dataType is not ("blob" or "tinyblob" or "mediumblob" or "longblob"));

    /// <summary>
    /// The histogram as columns, one per bucket, each as tall as its share of the rows; the lowest value of each bucket
    /// is written under it. Its own layout: no other view draws vertical bars.
    /// </summary>
    public static Figure HistogramColumns(IReadOnlyList<Bucket> buckets, long rows, double width = 860, double height = 250)
    {
        const double left = 52, top = 16, bottom = 30, right = 12;
        var marks = new List<FigureMark>();
        double plotWidth = width - left - right, plotHeight = height - top - bottom;
        var most = Math.Max(1e-9, buckets.Count == 0 ? 1 : buckets.Max(b => b.Share));
        for (int tick = 0; tick <= 2; tick++)
        {
            double y = top + plotHeight - plotHeight * tick / 2;
            marks.Add(new("Line", left, y, plotWidth, 0, "line"));
            marks.Add(new("Text", 0, y - 7, left - 6, 0, "muted", Percent(most * tick / 2), Size: 10));
        }
        double slot = plotWidth / Math.Max(1, buckets.Count);
        int every = Math.Max(1, (int)Math.Ceiling(70 / slot));
        for (int i = 0; i < buckets.Count; i++)
        {
            var bucket = buckets[i];
            double h = bucket.Share / most * plotHeight, x = left + i * slot;
            var range = bucket.From == bucket.To ? bucket.From : $"{bucket.From} to {bucket.To}";
            var tip = $"{range} · {Percent(bucket.Share)} of rows" + (rows > 0 ? $" (about {N((long)Math.Round(bucket.Share * rows))})" : "") +
                (bucket.Distinct >= 0 ? $" · {N(bucket.Distinct)} distinct" : "");
            marks.Add(new("Rect", x + slot * .1, top + plotHeight - h, Math.Max(1, slot * .8), Math.Max(1, h), Figures.Series(0), Key: i.ToString(CultureInfo.InvariantCulture), Tip: tip));
            if (i % every == 0)
                marks.Add(new("Label", x, top + plotHeight + 6, slot * every, 0, "muted", Short(bucket.From, Math.Max(4, (int)(slot * every / 7))), Size: 10, Tip: tip));
        }
        return new(width, height, marks);
    }

    public static InsightReport HistogramReport(HistogramReading reading)
    {
        var chosen = reading.Histograms.FirstOrDefault(h => h.Name == reading.Chosen) ?? reading.Histograms.FirstOrDefault();
        reading.TableRows.TryGetValue(chosen?.Table ?? "", out var rows);
        var distinct = chosen is null || chosen.Buckets.Any(b => b.Distinct < 0) ? "" : N(chosen.Buckets.Sum(b => b.Distinct));
        var facts = ServerFacts.Kept(
            ("Server", reading.Version),
            ("Histograms", reading.Note.Length > 0 && reading.Histograms.Count == 0 ? "" : N(reading.Histograms.Count)),
            ("Column", chosen?.Name ?? ""),
            ("Histogram type", chosen is null ? "" : chosen.Type + (chosen.DataType.Length > 0 ? $" · {chosen.DataType} values" : "")),
            ("Buckets", chosen is null ? "" : N(chosen.Buckets.Count) + (chosen.Requested > 0 && chosen.Requested != chosen.Buckets.Count ? $" of {N(chosen.Requested)} requested" : "")),
            ("Sampling rate", chosen?.Sampling ?? ""),
            ("Last analyzed", chosen is null ? "" : chosen.Updated.Length > 0 ? chosen.Updated : "Not recorded for this histogram type"),
            ("Null values", chosen is null ? "" : Percent(chosen.Nulls)),
            ("Distinct values", distinct),
            ("Rows (estimate)", chosen is null || rows <= 0 ? "" : N(rows)));
        var buckets = ServerFacts.Table("Bucket", "From", "To", "Share of rows", "Rows (estimate)", "Distinct values", "Cumulative");
        double cumulative = 0;
        for (int i = 0; i < (chosen?.Buckets.Count ?? 0); i++)
        {
            var b = chosen!.Buckets[i];
            cumulative += b.Share;
            buckets.Rows.Add((i + 1).ToString(CultureInfo.InvariantCulture), b.From, b.To, Percent(b.Share), rows > 0 ? N((long)Math.Round(b.Share * rows)) : "",
                b.Distinct >= 0 ? N(b.Distinct) : "", Percent(cumulative));
        }
        var all = ServerFacts.Table("Table", "Column", "Type", "Buckets", "Sampling rate", "Last analyzed");
        foreach (var h in reading.Histograms) all.Rows.Add(h.Table, h.Column, h.Type, N(h.Buckets.Count), h.Sampling, h.Updated);
        var without = ServerFacts.Table("Table", "Column", "Data type", "To create one");
        foreach (var (table, column, type) in reading.Without) without.Rows.Add(table, column, type, CreateHistogram(reading.MariaDb, table, column));
        var how = reading.MariaDb
            ? "MariaDB builds histograms with ANALYZE TABLE … PERSISTENT FOR COLUMNS (…) INDEXES (); histogram_type and histogram_size set their kind and size, and the optimizer uses them when use_stat_tables allows it and optimizer_use_condition_selectivity is 3 or more."
            : "MySQL builds histograms with ANALYZE TABLE … UPDATE HISTOGRAM ON … WITH n BUCKETS (MySQL 8.0 or later) and drops them with DROP HISTOGRAM.";
        string caption = chosen is null
            ? (reading.Note.Length > 0 ? reading.Note : "No column in this database has a histogram yet. " + how + " DB Cowboy is read-only, so run it from a client that writes.")
            : $"{chosen.Name}: each column is a bucket, as tall as its share of the rows; its lowest value is written under it. " +
              (chosen.Type is "equi-height" or "JSON_HB" or "SINGLE_PREC_HB" or "DOUBLE_PREC_HB"
                  ? "Equal-height buckets hold about the same share of rows, so narrow value ranges mark common values."
                  : "A singleton histogram has one bucket per distinct value.");
        var figure = chosen is { Buckets.Count: > 0 } ? HistogramColumns(chosen.Buckets, rows) : null;
        return new InsightReport(facts, figure, caption,
        [
            new("Buckets", chosen is null ? (reading.Note.Length > 0 ? reading.Note : "Choose a column with a histogram.") : $"The buckets of {chosen.Name}, lowest values first.", buckets),
            new("Histograms", reading.Note.Length > 0 ? reading.Note : "Every histogram in this database.", all),
            new("Without a histogram", reading.Without.Count == 0 ? "Every column that can have a histogram has one." :
                how + " The statements below are shown, not run: DB Cowboy is read-only.", without)
        ]);
    }

    // ---- Time travel ----

    public sealed class TimeTravelReading
    {
        public string Version { get; set; } = "";
        public bool MariaDb { get; set; }
        public List<string> Tables { get; } = [];
        public string Table { get; set; } = "";
        public string Start { get; set; } = "";
        public string End { get; set; } = "";
        public string Earliest { get; set; } = "";
        public string Now { get; set; } = "";
        public long Span { get; set; }
        /// <summary>Every moment a row began or stopped being current, with its offset from the earliest in microseconds.</summary>
        public List<(string Moment, long Offset)> Changes { get; } = [];
        public string Moment { get; set; } = "";
        public double Fraction { get; set; }
        public long Count { get; set; }
        public long CurrentCount { get; set; }
        public DataTable? Rows { get; set; }
        public bool More { get; set; }
        public string Note { get; set; } = "";
    }

    /// <summary>The moment format both servers write and read back: 2024-06-01 00:00:00.000000.</summary>
    public const string MomentFormat = "%Y-%m-%d %H:%i:%s.%f";

    /// <summary>Whether text is a moment as the server formats it, safe to use as a literal.</summary>
    public static bool IsMoment(string text) => MomentPattern().IsMatch(text);

    [GeneratedRegex(@"^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}(\.\d{1,6})?$")]
    private static partial Regex MomentPattern();

    /// <summary>The offset in microseconds for a slider position between 0 and 1 over a span.</summary>
    public static long Offset(double fraction, long span) => (long)Math.Round(Math.Clamp(double.IsFinite(fraction) ? fraction : 1, 0, 1) * Math.Max(0, span));

    /// <summary>
    /// The history as a slider: a line from the earliest row_start to now, a tick at every change (click one to go
    /// there), and a dot at the chosen moment.
    /// </summary>
    public static Figure TimeTravelLine(TimeTravelReading reading, double width = 860)
    {
        const double left = 20, right = 20, line = 34;
        var marks = new List<FigureMark>();
        double span = Math.Max(1, reading.Span), length = width - left - right;
        double X(long offset) => left + Math.Clamp(offset / span, 0, 1) * length;
        marks.Add(new("Rect", left, line - 2, length, 4, "track"));
        for (int i = 0; i < reading.Changes.Count; i++)
        {
            var x = X(reading.Changes[i].Offset);
            marks.Add(new("Rect", x - 3, line - 9, 6, 18, "strong", Key: "change:" + i.ToString(CultureInfo.InvariantCulture), Tip: $"A change at {reading.Changes[i].Moment}. Click to see the table then."));
        }
        var at = left + Math.Clamp(reading.Fraction, 0, 1) * length;
        marks.Add(new("Dot", at - 7, line - 7, 14, 14, "accent", Tip: "Showing the table as of " + reading.Moment));
        marks.Add(new("Label", Math.Clamp(at - 120, 0, width - 240), 4, 240, 0, "ink", reading.Moment, Size: 11, Bold: true));
        marks.Add(new("Text", left, line + 14, 260, 0, "muted", "Earliest · " + reading.Earliest, Size: 10));
        marks.Add(new("Text", width - right - 200, line + 14, 200, 0, "muted", "Now · " + reading.Now, Size: 10));
        return new(width, line + 34, marks);
    }

    public static InsightReport TimeTravelReport(TimeTravelReading reading)
    {
        var facts = ServerFacts.Kept(
            ("Server", reading.Version),
            ("Versioned tables", reading.MariaDb ? N(reading.Tables.Count) : ""),
            ("Table", reading.Table),
            ("As of", reading.Moment),
            ("Rows then", reading.Rows is null ? "" : N(reading.Count)),
            ("Rows now", reading.Rows is null ? "" : N(reading.CurrentCount)),
            ("History from", reading.Earliest),
            ("Changes recorded", reading.Rows is null ? "" : N(reading.Changes.Count) + (reading.Changes.Count >= 1000 ? "+" : "")),
            ("Period columns", reading.Start.Length > 0 ? $"{reading.Start}, {reading.End}" : ""));
        var caption = reading.Rows is null ? reading.Note
            : $"Drag the slider to a moment between the earliest row_start and now, or click a tick to jump to a change. The rows below are {Ident(reading.Table)} FOR SYSTEM_TIME AS OF TIMESTAMP '{reading.Moment}'.";
        var changes = ServerFacts.Table("Moment", "Offset from the earliest");
        foreach (var (moment, offset) in reading.Changes) changes.Rows.Add(moment, Figures.Micros(offset));
        return new InsightReport(facts, reading.Rows is null ? null : TimeTravelLine(reading), caption,
        [
            new("Rows as of", reading.Rows is null ? reading.Note : $"{N(reading.Count)} rows were current at {reading.Moment}" + (reading.More ? "; the first 200 are shown." : "."),
                reading.Rows ?? ServerFacts.Table("Rows")),
            new("Changes", reading.Rows is null ? reading.Note : "Every moment a row version began or ended, earliest first.", changes)
        ]);
    }

    // ---- Replication ----

    /// <summary>One replication channel this server reads from (MariaDB calls it a connection).</summary>
    public sealed record Channel(string Name, string Source, string Io, string Sql, string Lag, string Gtid, string State, string IoError, string SqlError);

    public sealed class ReplicationReading
    {
        public string Version { get; set; } = "";
        public bool MariaDb { get; set; }
        public Dictionary<string, string> Variables { get; } = new(StringComparer.OrdinalIgnoreCase);
        public List<Channel>? Channels { get; set; }
        public string ChannelNote { get; set; } = "";
        public DataTable? Replicas { get; set; }
        public string ReplicaNote { get; set; } = "";
        public DataTable? BinaryLog { get; set; }
        public string BinaryLogNote { get; set; } = "";
        public Dictionary<string, string> Wsrep { get; } = new(StringComparer.OrdinalIgnoreCase);
        public bool Galera => Wsrep.TryGetValue("wsrep_on", out var on) && on is "ON" or "1";
    }

    /// <summary>
    /// The channels from SHOW REPLICA STATUS (MySQL) or SHOW ALL SLAVES STATUS (MariaDB), read by column name so
    /// either server's names work: Source_* and Replica_* on MySQL 8.0.22+, Master_* and Slave_* elsewhere.
    /// </summary>
    public static List<Channel> Channels(DataTable status)
    {
        var channels = new List<Channel>();
        foreach (DataRow row in status.Rows)
        {
            string Get(params string[] names)
            {
                foreach (var name in names)
                    if (status.Columns.Contains(name) && row[name] is string value) return value;
                return "";
            }
            var host = Get("Source_Host", "Master_Host");
            var port = Get("Source_Port", "Master_Port");
            var gtid = Get("Executed_Gtid_Set", "Gtid_Slave_Pos");
            var received = Get("Retrieved_Gtid_Set", "Gtid_IO_Pos");
            channels.Add(new(Get("Channel_Name", "Connection_name"), host + (port.Length > 0 && port != "3306" ? ":" + port : ""),
                Get("Replica_IO_Running", "Slave_IO_Running"), Get("Replica_SQL_Running", "Slave_SQL_Running"),
                Get("Seconds_Behind_Source", "Seconds_Behind_Master"),
                string.Join(" · ", new[] { received.Length > 0 ? "received " + received : "", gtid.Length > 0 ? "applied " + gtid : "" }.Where(p => p.Length > 0)).Replace("\n", "", StringComparison.Ordinal),
                Get("Replica_SQL_Running_State", "Slave_SQL_Running_State"),
                Join(Get("Last_IO_Errno"), Get("Last_IO_Error")), Join(Get("Last_SQL_Errno"), Get("Last_SQL_Error"))));
        }
        return channels;
        static string Join(string number, string message) => message.Length == 0 ? "" : number is "" or "0" ? message : $"{number}: {message}";
    }

    public static bool Healthy(Channel channel) => channel.Io == "Yes" && channel.Sql == "Yes" && channel.IoError.Length == 0 && channel.SqlError.Length == 0;

    /// <summary>The server's part in replication, from what could be read.</summary>
    public static string Role(ReplicationReading reading)
    {
        string Get(string name) => reading.Variables.TryGetValue(name, out var value) ? value : "";
        var parts = new List<string>();
        if (reading.Galera)
            parts.Add($"Galera node ({(reading.Wsrep.TryGetValue("wsrep_cluster_size", out var size) ? size : "?")} in the cluster)");
        if (reading.Channels is { Count: > 0 } channels)
            parts.Add($"Replica of {string.Join(", ", channels.Select(c => c.Source).Distinct())}");
        if (reading.Replicas is { Rows.Count: > 0 } replicas)
            parts.Add($"Source for {N(replicas.Rows.Count)} {(replicas.Rows.Count == 1 ? "replica" : "replicas")}");
        else if (Get("log_bin") is "1" or "ON" && reading.Channels is not { Count: > 0 })
            parts.Add(reading.Replicas is null ? "Writes a binary log, so it can be a source" : "Writes a binary log; no replica is connected");
        if (parts.Count == 0)
            return reading.Channels is null ? "Not a source (no binary log); whether it is a replica needs the privilege below" : "Standalone: not a replica, and no binary log";
        return string.Join("; ", parts);
    }

    /// <summary>
    /// Replication as a picture: the sources this server reads from on the left, this server in the middle, and the
    /// replicas reading from it on the right. Copper marks a channel that is stopped or has an error.
    /// </summary>
    public static Figure Topology(ReplicationReading reading, double width = 860)
    {
        const double boxWidth = 190, boxHeight = 46, gap = 16, top = 8;
        var marks = new List<FigureMark>();
        var sources = reading.Channels ?? [];
        var replicas = reading.Replicas?.Rows.Cast<DataRow>().ToList() ?? [];
        int rows = Math.Max(1, Math.Max(sources.Count, replicas.Count));
        double height = top * 2 + rows * (boxHeight + gap);
        double middle = (width - boxWidth) / 2, selfY = (height - boxHeight) / 2;
        void Box(double x, double y, string role, string title, string detail, string tip, string key = "")
        {
            marks.Add(new("Rect", x, y, boxWidth, boxHeight, role, Key: key, Tip: tip));
            marks.Add(new("Text", x + 10, y + 6, boxWidth - 20, 0, "on", title, key, tip, 12, true));
            marks.Add(new("Text", x + 10, y + 24, boxWidth - 20, 0, "on", detail, key, tip, 11));
        }
        string Get(string name) => reading.Variables.TryGetValue(name, out var value) ? value : "";
        for (int i = 0; i < sources.Count; i++)
        {
            var c = sources[i];
            double y = top + i * (boxHeight + gap) + (rows - sources.Count) * (boxHeight + gap) / 2;
            var healthy = Healthy(c);
            var lag = c.Lag.Length == 0 ? "lag unknown" : $"{c.Lag} s behind";
            marks.Add(new("Line", 20 + boxWidth, y + boxHeight / 2, middle - 20 - boxWidth, selfY + boxHeight / 2 - (y + boxHeight / 2), healthy ? "strong" : "accent", Tip: lag));
            marks.Add(new("Text", 26 + boxWidth, y + boxHeight / 2 - 16, middle - 32 - boxWidth, 0, healthy ? "muted" : "accent", lag, Size: 10));
            Box(20, y, healthy ? "teal" : "accent", c.Source.Length > 0 ? c.Source : "Source", (c.Name.Length > 0 ? c.Name + " · " : "") + $"IO {c.Io}, SQL {c.Sql}",
                $"{c.Source}: IO thread {c.Io}, SQL thread {c.Sql}, {lag}" + (c.IoError.Length > 0 ? " · " + c.IoError : "") + (c.SqlError.Length > 0 ? " · " + c.SqlError : ""));
        }
        Box(middle, selfY, "series:1", "This server" + (Get("server_id").Length > 0 ? $" · id {Get("server_id")}" : ""),
            Get("read_only") is "1" or "ON" ? "read only" : "accepts writes", Role(reading));
        for (int i = 0; i < replicas.Count; i++)
        {
            var row = replicas[i];
            double y = top + i * (boxHeight + gap) + (rows - replicas.Count) * (boxHeight + gap) / 2;
            string Field(params string[] names) => names.Where(n => row.Table.Columns.Contains(n)).Select(n => row[n] as string ?? "").FirstOrDefault(v => v.Length > 0) ?? "";
            var host = Field("Host");
            marks.Add(new("Line", middle + boxWidth, selfY + boxHeight / 2, width - 20 - boxWidth - middle - boxWidth, y + boxHeight / 2 - (selfY + boxHeight / 2), "strong"));
            Box(width - 20 - boxWidth, y, "series:0", "Replica · id " + Field("Server_Id", "Server_id"), host.Length > 0 ? host : "host not reported", "A replica reading this server's binary log");
        }
        return new(width, height, marks);
    }

    public static InsightReport ReplicationReport(ReplicationReading reading)
    {
        string Get(string name) => reading.Variables.TryGetValue(name, out var value) ? value : "";
        var position = reading.MariaDb
            ? string.Join(" · ", new[] { ("binlog", Get("gtid_binlog_pos")), ("current", Get("gtid_current_pos")), ("replica", Get("gtid_slave_pos")) }.Where(p => p.Item2.Length > 0).Select(p => $"{p.Item1} {p.Item2}"))
            : Get("gtid_executed").Replace("\n", "", StringComparison.Ordinal);
        var worst = reading.Channels?.Where(c => c.Lag.Length > 0).Select(c => ServerFacts.Number(c.Lag)).Where(double.IsFinite).DefaultIfEmpty(double.NaN).Max() ?? double.NaN;
        var facts = ServerFacts.Kept(
            ("Role", Role(reading)),
            ("Server", reading.Version),
            ("Server id", Get("server_id")),
            ("Read only", Get("read_only") is "1" or "ON" ? "Yes" : Get("read_only").Length > 0 ? "No" : ""),
            ("Binary log", Get("log_bin") is "1" or "ON" ? "On" + (Get("binlog_format").Length > 0 ? $" ({Get("binlog_format")})" : "") : Get("log_bin").Length > 0 ? "Off" : ""),
            ("GTID mode", reading.MariaDb ? "" : Get("gtid_mode")),
            ("GTID position", position.Length > 0 ? position : ""),
            ("Replication channels", reading.Channels is null ? "" : N(reading.Channels.Count)),
            ("Largest lag", double.IsFinite(worst) ? $"{worst:N0} s" : ""),
            ("Connected replicas", reading.Replicas is null ? "" : N(reading.Replicas.Rows.Count)));
        var channels = ServerFacts.Table("Channel", "Source", "IO thread", "SQL thread", "Seconds behind", "GTID", "SQL thread state", "Last IO error", "Last SQL error");
        foreach (var c in reading.Channels ?? [])
            channels.Rows.Add(c.Name.Length > 0 ? c.Name : "(default)", c.Source, c.Io, c.Sql, c.Lag.Length > 0 ? c.Lag : "Unknown (SQL thread not running)", c.Gtid, c.State, c.IoError, c.SqlError);
        var wsrep = ServerFacts.Table("Status", "Value");
        foreach (var (name, value) in reading.Wsrep.OrderBy(p => p.Key, StringComparer.Ordinal)) wsrep.Rows.Add(name, value);
        var monitor = reading.MariaDb ? "SLAVE MONITOR (also called REPLICA MONITOR)" : "REPLICATION CLIENT";
        var sections = new List<InsightSection>
        {
            new("Channels", reading.ChannelNote.Length > 0 ? reading.ChannelNote : reading.Channels!.Count == 0 ? "This server is not a replica: it has no replication channels." :
                $"Each source this server replicates from, from {(reading.MariaDb ? "SHOW ALL SLAVES STATUS" : "SHOW REPLICA STATUS")}.", channels),
            new("Replicas", reading.ReplicaNote.Length > 0 ? reading.ReplicaNote : reading.Replicas!.Rows.Count == 0 ? "No replica is connected to this server." :
                $"Replicas connected to this server, from {(reading.MariaDb ? "SHOW SLAVE HOSTS" : "SHOW REPLICAS")}.", reading.Replicas ?? ServerFacts.Table("Server id", "Host", "Port")),
            new("Binary log", reading.BinaryLogNote.Length > 0 ? reading.BinaryLogNote : "The binary log file and position this server is writing, which replicas read.",
                reading.BinaryLog ?? ServerFacts.Table("File", "Position"))
        };
        if (reading.Galera) sections.Add(new("Galera", "The node's wsrep status from SHOW GLOBAL STATUS LIKE 'wsrep_%'.", wsrep));
        var caption = reading.Channels is null && reading.Replicas is null
            ? $"Reading replication needs the {monitor} privilege" + (reading.MariaDb ? ", and BINLOG MONITOR for the binary log." : ".")
            : "Sources this server replicates from on the left, this server in the middle, its replicas on the right. Copper marks a stopped channel or one with an error.";
        return new InsightReport(facts, Topology(reading), caption, sections);
    }

    // ---- Schema objects ----

    public sealed record Parameter(string Routine, int Position, string Mode, string Name, string Type);

    public sealed class ObjectReading
    {
        public string Version { get; set; } = "";
        public bool MariaDb { get; set; }
        public DataTable? Routines { get; set; }
        public List<Parameter> Parameters { get; } = [];
        public string RoutineNote { get; set; } = "";
        public DataTable? Triggers { get; set; }
        public string TriggerNote { get; set; } = "";
        public DataTable? Events { get; set; }
        public string EventNote { get; set; } = "";
        public string Scheduler { get; set; } = "";
        public DataTable? Sequences { get; set; }
        public string SequenceNote { get; set; } = "";
        public DataTable? Invisible { get; set; }
        public string InvisibleNote { get; set; } = "";
        public DataTable? Generated { get; set; }
        public string GeneratedNote { get; set; } = "";
        public DataTable? Json { get; set; }
        public string JsonNote { get; set; } = "";
    }

    public const string RoutineQuery =
        "SELECT ROUTINE_NAME, ROUTINE_TYPE, COALESCE(DTD_IDENTIFIER, ''), COALESCE(ROUTINE_DEFINITION, ''), IS_DETERMINISTIC, SQL_DATA_ACCESS, " +
        "SECURITY_TYPE, DEFINER, CAST(CREATED AS CHAR), CAST(LAST_ALTERED AS CHAR), COALESCE(ROUTINE_COMMENT, '') " +
        "FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = DATABASE() ORDER BY ROUTINE_TYPE, ROUTINE_NAME LIMIT 1000";
    public const string ParameterQuery =
        "SELECT SPECIFIC_NAME, ORDINAL_POSITION, COALESCE(PARAMETER_MODE, ''), COALESCE(PARAMETER_NAME, ''), COALESCE(DTD_IDENTIFIER, '') " +
        "FROM information_schema.PARAMETERS WHERE SPECIFIC_SCHEMA = DATABASE() AND ORDINAL_POSITION > 0 ORDER BY SPECIFIC_NAME, ORDINAL_POSITION LIMIT 5000";
    public const string TriggerQuery =
        "SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER, ACTION_STATEMENT, DEFINER, CAST(CREATED AS CHAR) " +
        "FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE() ORDER BY EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER LIMIT 1000";
    public const string EventQuery =
        "SELECT EVENT_NAME, EVENT_TYPE, COALESCE(CAST(EXECUTE_AT AS CHAR), ''), COALESCE(INTERVAL_VALUE, ''), COALESCE(INTERVAL_FIELD, ''), " +
        "COALESCE(CAST(STARTS AS CHAR), ''), COALESCE(CAST(ENDS AS CHAR), ''), STATUS, ON_COMPLETION, COALESCE(CAST(LAST_EXECUTED AS CHAR), ''), " +
        "EVENT_DEFINITION, DEFINER, TIME_ZONE FROM information_schema.EVENTS WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME LIMIT 1000";
    public const string MySqlInvisibleQuery =
        "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(COALESCE(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`'), CONCAT('(', EXPRESSION, ')')) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, " +
        "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND IS_VISIBLE = 'NO' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000";
    public const string MariaDbInvisibleQuery =
        "SELECT TABLE_NAME AS `Table`, INDEX_NAME AS `Index`, GROUP_CONCAT(CONCAT('`', REPLACE(COLUMN_NAME, '`', '``'), '`', IF(SUB_PART IS NULL, '', CONCAT('(', SUB_PART, ')'))) ORDER BY SEQ_IN_INDEX SEPARATOR ', ') AS `Columns`, " +
        "MIN(NON_UNIQUE) = 0 AS `Unique`, INDEX_TYPE AS `Type` FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND IGNORED = 'YES' GROUP BY TABLE_NAME, INDEX_NAME, INDEX_TYPE ORDER BY TABLE_NAME, INDEX_NAME LIMIT 1000";
    public const string GeneratedQuery =
        "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IF(EXTRA LIKE '%STORED%', 'Stored', 'Virtual') AS `Kind`, " +
        "GENERATION_EXPRESSION AS `Expression` FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND COALESCE(GENERATION_EXPRESSION, '') <> '' " +
        "ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000";
    public const string MySqlJsonQuery =
        "SELECT TABLE_NAME AS `Table`, COLUMN_NAME AS `Column`, COLUMN_TYPE AS `Type`, IS_NULLABLE AS `Nullable`, 'Native JSON type' AS `Definition` " +
        "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND DATA_TYPE = 'json' ORDER BY TABLE_NAME, ORDINAL_POSITION LIMIT 2000";
    /// <summary>MariaDB's JSON is LONGTEXT with a json_valid check, so JSON columns are found by their check.</summary>
    public const string MariaDbJsonQuery =
        "SELECT c.TABLE_NAME AS `Table`, c.COLUMN_NAME AS `Column`, c.COLUMN_TYPE AS `Type`, c.IS_NULLABLE AS `Nullable`, CONCAT('CHECK (', k.CHECK_CLAUSE, ')') AS `Definition` " +
        "FROM information_schema.CHECK_CONSTRAINTS k JOIN information_schema.COLUMNS c ON c.TABLE_SCHEMA = k.CONSTRAINT_SCHEMA AND c.TABLE_NAME = k.TABLE_NAME " +
        "AND k.CHECK_CLAUSE = CONCAT('json_valid(`', REPLACE(c.COLUMN_NAME, '`', '``'), '`)') WHERE k.CONSTRAINT_SCHEMA = DATABASE() ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION LIMIT 2000";
    public const string SequenceListQuery = "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'SEQUENCE' ORDER BY TABLE_NAME LIMIT 200";

    /// <summary>A routine's signature from its parameters: PROCEDURE p(IN a int, OUT b int) or FUNCTION f(a int) RETURNS int.</summary>
    public static string Signature(string name, string type, string returns, IEnumerable<Parameter> parameters)
    {
        var list = string.Join(", ", parameters.OrderBy(p => p.Position).Select(p => (type == "PROCEDURE" && p.Mode.Length > 0 ? p.Mode + " " : "") + Ident(p.Name) + " " + p.Type));
        return $"{type} {Ident(name)}({list})" + (type == "FUNCTION" && returns.Length > 0 ? " RETURNS " + returns : "");
    }

    /// <summary>An event's schedule in CREATE EVENT's words: EVERY 1 DAY STARTS '…' or AT '…'.</summary>
    public static string Schedule(string type, string at, string value, string field, string starts, string ends) =>
        type == "ONE TIME" ? $"AT '{at}'"
            : $"EVERY {(value.Length > 0 && value.All(char.IsDigit) ? value : $"'{value}'")} {field}" + (starts.Length > 0 ? $" STARTS '{starts}'" : "") + (ends.Length > 0 ? $" ENDS '{ends}'" : "");

    public static InsightReport ObjectReport(ObjectReading reading)
    {
        int Count(DataTable? table) => table?.Rows.Count ?? 0;
        var kinds = new List<(string Kind, DataTable? Table, string Note)>
        {
            ("Routines", reading.Routines, reading.RoutineNote), ("Triggers", reading.Triggers, reading.TriggerNote), ("Events", reading.Events, reading.EventNote)
        };
        if (reading.MariaDb) kinds.Add(("Sequences", reading.Sequences, reading.SequenceNote));
        kinds.AddRange([("Invisible indexes", reading.Invisible, reading.InvisibleNote), ("Generated columns", reading.Generated, reading.GeneratedNote), ("JSON columns", reading.Json, reading.JsonNote)]);
        var facts = ServerFacts.Kept(
            [("Server", reading.Version), .. kinds.Select(k => (k.Kind, k.Table is null ? "Not readable" : N(Count(k.Table)))), ("Event scheduler", reading.Scheduler)]);
        var most = Math.Max(1, kinds.Max(k => Count(k.Table)));
        var rows = kinds.Select((k, i) => new Figures.BarRow(k.Kind, [new((double)Count(k.Table) / most, Figures.Series(i % 8), $"{k.Kind}: {Count(k.Table):N0}")],
            k.Table is null ? "not readable" : N(Count(k.Table)), k.Kind)).ToList();
        var invisibleWord = reading.MariaDb ? "IGNORED" : "INVISIBLE";
        var notes = new Dictionary<string, string>
        {
            ["Routines"] = "Stored procedures and functions with their parameters and bodies, from information_schema.ROUTINES and PARAMETERS. A body is empty unless this account defined the routine or has " +
                (reading.MariaDb ? "SHOW CREATE ROUTINE (MariaDB 11.3+) or SELECT on mysql.proc." : "SHOW_ROUTINE (MySQL 8.0.20+) or global SELECT."),
            ["Triggers"] = "Triggers on this database's tables, from information_schema.TRIGGERS. The TRIGGER privilege on a table is needed to see its triggers.",
            ["Events"] = "Scheduled events with their schedule and status, from information_schema.EVENTS (the EVENT privilege is needed to list them)." +
                (reading.Scheduler is "OFF" or "DISABLED" ? " The event scheduler is off, so no event runs until event_scheduler is ON." : ""),
            ["Sequences"] = "Sequences with their settings (SHOW CREATE SEQUENCE) and the next value not yet cached.",
            ["Invisible indexes"] = $"Indexes the optimizer ignores ({invisibleWord}). They are still maintained on every write; make one usable with ALTER TABLE … ALTER INDEX … {(reading.MariaDb ? "NOT IGNORED" : "VISIBLE")}, or drop it.",
            ["Generated columns"] = "Columns computed from an expression: virtual ones when read, stored ones when the row is written.",
            ["JSON columns"] = reading.MariaDb ? "MariaDB stores JSON as LONGTEXT with a json_valid check; these are the columns that have one." : "Columns of the native JSON type."
        };
        var sections = kinds.Select(k => new InsightSection(k.Kind, k.Note.Length > 0 ? k.Note : Count(k.Table) == 0 ? $"This database has no {k.Kind.ToLowerInvariant()}. " + notes[k.Kind] : notes[k.Kind],
            k.Table ?? ServerFacts.Table(k.Kind))).ToList();
        return new InsightReport(facts, Figures.Bars(rows, 860, 170, 120),
            "The objects in this database besides tables and views, by kind. Click a bar to see them; each list shows its definition.", sections);
    }

    // ---- Activity ----

    public sealed record Connection(long Id, string User, string Host, string Database, string Command, long Seconds, string State, string Statement, string Kind);

    public sealed class ActivityReading
    {
        public string Version { get; set; } = "";
        /// <summary>performance_schema.threads or information_schema.PROCESSLIST.</summary>
        public string Source { get; set; } = "";
        public string Note { get; set; } = "";
        public List<Connection> Connections { get; } = [];
        public bool HideSleeping { get; set; } = true;
        public long Self { get; set; }
    }

    public const string ThreadQuery =
        "SELECT PROCESSLIST_ID, COALESCE(PROCESSLIST_USER, ''), COALESCE(PROCESSLIST_HOST, ''), COALESCE(PROCESSLIST_DB, ''), COALESCE(PROCESSLIST_COMMAND, ''), " +
        "COALESCE(PROCESSLIST_TIME, 0), COALESCE(PROCESSLIST_STATE, ''), COALESCE(LEFT(PROCESSLIST_INFO, 2000), ''), COALESCE(CONNECTION_TYPE, '') " +
        "FROM performance_schema.threads WHERE TYPE = 'FOREGROUND' AND PROCESSLIST_ID IS NOT NULL ORDER BY PROCESSLIST_TIME DESC, PROCESSLIST_ID LIMIT 1000";
    public const string ProcessListQuery =
        "SELECT ID, COALESCE(USER, ''), COALESCE(HOST, ''), COALESCE(DB, ''), COALESCE(COMMAND, ''), COALESCE(TIME, 0), COALESCE(STATE, ''), " +
        "COALESCE(LEFT(INFO, 2000), ''), '' FROM information_schema.PROCESSLIST ORDER BY TIME DESC, ID LIMIT 1000";

    public static bool Sleeping(Connection c) => c.Command == "Sleep";
    /// <summary>Server threads that show in the list but run no client's statements.</summary>
    public static bool Background(Connection c) => c.Command is "Daemon" or "Binlog Dump" or "Binlog Dump GTID" or "Connect" && c.Statement.Length == 0 || c.User is "event_scheduler" or "system user";

    /// <summary>The Server view's activity: connections running a statement (not sleeping, not server threads), longest first.</summary>
    public static DataTable RunningTable(IEnumerable<Connection> connections)
    {
        var table = ServerFacts.Table("Connection", "User", "Host", "Database", "Command", "Seconds", "State", "Statement");
        foreach (var c in connections.Where(c => !Sleeping(c) && !Background(c)).OrderByDescending(c => c.Seconds).ThenBy(c => c.Id).Take(100))
            table.Rows.Add(c.Id.ToString(CultureInfo.InvariantCulture), c.User, c.Host, c.Database, c.Command, c.Seconds.ToString(CultureInfo.InvariantCulture),
                c.State, c.Statement.Length > 300 ? c.Statement[..300] : c.Statement);
        return table;
    }

    public static InsightReport ActivityReport(ActivityReading reading)
    {
        var shown = reading.Connections.Where(c => !(reading.HideSleeping && Sleeping(c))).ToList();
        var running = reading.Connections.Where(c => !Sleeping(c) && !Background(c)).ToList();
        var longest = running.Where(c => c.Id != reading.Self).OrderByDescending(c => c.Seconds).FirstOrDefault();
        var facts = ServerFacts.Kept(
            ("Connections", N(reading.Connections.Count)),
            ("Running a statement", N(running.Count)),
            ("Sleeping", N(reading.Connections.Count(Sleeping))),
            ("Server threads", N(reading.Connections.Count(c => Background(c) && !Sleeping(c)))),
            ("Longest running", longest is null ? "Nothing but this view" : $"{ServerFacts.Uptime(longest.Seconds)} · connection {longest.Id} ({longest.User})"),
            ("Read from", reading.Source));
        // Server threads (the event scheduler and the like) run for as long as the server has; they'd hide everything else.
        var top = shown.Where(c => c.Id != reading.Self && !Background(c)).OrderByDescending(c => c.Seconds).Take(12).ToList();
        var most = Math.Max(1, top.Count == 0 ? 1 : top.Max(c => c.Seconds));
        var bars = top.Select(c => new Figures.BarRow($"{c.Id} · {c.User}",
            [new((double)Math.Max(c.Seconds, 0) / most, Sleeping(c) ? "muted" : c.Seconds >= 60 ? "accent" : Figures.Series(0),
                $"{c.Command} for {ServerFacts.Uptime(c.Seconds)}" + (c.State.Length > 0 ? $" · {c.State}" : "") + (c.Statement.Length > 0 ? $" · {Short(c.Statement, 160)}" : ""))],
            $"{ServerFacts.Uptime(c.Seconds)} · {(c.State.Length > 0 ? c.State : c.Command)}", c.Id.ToString(CultureInfo.InvariantCulture))).ToList();
        var table = ServerFacts.Table("Connection", "User", "Host", "Database", "Command", "Time", "State", "Statement", "Connection type");
        foreach (var c in shown)
            table.Rows.Add(c.Id.ToString(CultureInfo.InvariantCulture), c.User, c.Host, c.Database, c.Command, ServerFacts.Uptime(c.Seconds), c.State, c.Statement, c.Kind);
        var users = ServerFacts.Table("User", "Connections", "Running", "Sleeping", "Longest");
        foreach (var group in reading.Connections.GroupBy(c => c.User.Length > 0 ? c.User : "(server)").OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal))
            users.Rows.Add(group.Key, N(group.Count()), N(group.Count(c => !Sleeping(c) && !Background(c))), N(group.Count(Sleeping)), ServerFacts.Uptime(group.Max(c => c.Seconds)));
        var caption = top.Count == 0 ? (reading.HideSleeping ? "Nothing else is running; sleeping connections are hidden." : "No other connection is open.")
            : "The connections in their current command longest, besides this one and the server's own threads. Green is running a statement, copper has run for a minute or more and grey is sleeping (idle).";
        return new InsightReport(facts, top.Count == 0 ? null : Figures.Bars(bars, 860, 170, 220), caption,
        [
            new("Connections", string.Join(" ", new[] { reading.Note, reading.HideSleeping ? "Sleeping (idle) connections are hidden." : "" }.Where(n => n.Length > 0)), table),
            new("By user", "Connections grouped by account.", users)
        ]);
    }
}
