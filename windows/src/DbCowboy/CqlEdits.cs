using System.Globalization;
using System.Net;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Reviewed row edits for Cassandra and ScyllaDB (README, Cassandra and ScyllaDB row edits): the part that needs no
/// server. Values travel as exact CQL literals. The workspace reads them with toJson(), which the server writes the
/// same way on every edition, and <see cref="FromJson"/> turns that into a literal; what someone types is read
/// against the column's type by <see cref="Normalize"/> and written back out in one canonical form, so nothing typed
/// reaches a statement except a value of that type. Text columns are edited as plain text; every other column as a
/// CQL literal. Each change runs as one lightweight transaction (<see cref="Statement"/>).
/// </summary>
internal static partial class CqlEdits
{
    /// <summary>A column type as system_schema names it: a native type, a collection, a tuple, a vector or a user-defined type.</summary>
    internal sealed record CqlType(string Name, IReadOnlyList<CqlType> Arguments, int Size = 0)
    {
        public bool IsText => Name is "text" or "varchar" or "ascii";
        public bool IsNative => Natives.Contains(Name);
        public bool IsUserType => !IsNative && Name is not ("list" or "set" or "map" or "tuple" or "vector");

        public override string ToString() => Name == "vector" ? $"vector<{Arguments[0]}, {Size}>"
            : Arguments.Count > 0 ? $"{Name}<{string.Join(", ", Arguments)}>"
            : IsUserType ? Identifier(Name) : Name;
    }

    internal sealed record Field(string Name, CqlType Type);

    /// <summary>The keyspace's user-defined types by name, each with its fields in order.</summary>
    internal sealed class UserTypes : Dictionary<string, IReadOnlyList<Field>>
    {
        public UserTypes() : base(StringComparer.Ordinal) { }
    }

    /// <summary>One column of a table as edits see it. Kind is system_schema's: partition_key, clustering, static or regular.</summary>
    internal sealed record Column(string Name, string Kind, string TypeName, CqlType Type)
    {
        public bool Key => Kind is "partition_key" or "clustering";
    }

    /// <summary>A table's columns in the order SELECT * returns them (partition key, clustering, then the rest by name).</summary>
    internal sealed record Shape(string Table, IReadOnlyList<Column> Columns, UserTypes Types)
    {
        public IReadOnlyList<Column> Partition => [.. Columns.Where(c => c.Kind == "partition_key")];
        public IReadOnlyList<Column> PrimaryKey => [.. Columns.Where(c => c.Key)];
        public Column? Find(string name) => Columns.FirstOrDefault(c => c.Name == name);

        public static IReadOnlyList<Column> Ordered(IEnumerable<(string Name, string Kind, int Position, string Type)> columns) =>
        [
            .. columns.Where(c => c.Kind == "partition_key").OrderBy(c => c.Position)
                .Concat(columns.Where(c => c.Kind == "clustering").OrderBy(c => c.Position))
                .Concat(columns.Where(c => c.Kind is not ("partition_key" or "clustering")).OrderBy(c => c.Name, StringComparer.Ordinal))
                .Select(c => new Column(c.Name, c.Kind, c.Type, ParseType(c.Type)))
        ];
    }

    static readonly HashSet<string> Natives = new(StringComparer.Ordinal)
    {
        "ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float", "inet", "int", "smallint",
        "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"
    };

    // ---- Types ----

    /// <summary>Reads a type as system_schema writes it, like frozen&lt;map&lt;text, frozen&lt;address&gt;&gt;&gt;; frozen is dropped.</summary>
    public static CqlType ParseType(string text)
    {
        int at = 0;
        var type = TypeAt(text, ref at);
        SkipSpace(text, ref at);
        if (at != text.Length) throw new FormatException($"The column type {text} couldn't be read.");
        return type;
    }

    static void SkipSpace(string text, ref int at) { while (at < text.Length && char.IsWhiteSpace(text[at])) at++; }

    static CqlType TypeAt(string text, ref int at)
    {
        SkipSpace(text, ref at);
        string name;
        if (at < text.Length && text[at] == '"')
        {
            var builder = new StringBuilder();
            for (at++; ; at++)
            {
                if (at >= text.Length) throw new FormatException($"The column type {text} couldn't be read.");
                if (text[at] == '"') { if (at + 1 < text.Length && text[at + 1] == '"') { builder.Append('"'); at++; continue; } at++; break; }
                builder.Append(text[at]);
            }
            name = builder.ToString();
        }
        else
        {
            int start = at;
            while (at < text.Length && (char.IsLetterOrDigit(text[at]) || text[at] is '_' or '.')) at++;
            if (at == start) throw new FormatException($"The column type {text} couldn't be read.");
            name = text[start..at];
            var lower = name.ToLowerInvariant();
            if (Natives.Contains(lower) || lower is "list" or "set" or "map" or "tuple" or "vector" or "frozen") name = lower;
        }
        SkipSpace(text, ref at);
        if (at >= text.Length || text[at] != '<') return new CqlType(name, []);
        at++;
        var arguments = new List<CqlType>();
        int size = 0;
        while (true)
        {
            SkipSpace(text, ref at);
            if (name == "vector" && arguments.Count == 1)
            {
                int start = at;
                while (at < text.Length && char.IsAsciiDigit(text[at])) at++;
                if (!int.TryParse(text.AsSpan(start, at - start), NumberStyles.None, CultureInfo.InvariantCulture, out size) || size <= 0)
                    throw new FormatException($"The column type {text} couldn't be read.");
            }
            else arguments.Add(TypeAt(text, ref at));
            SkipSpace(text, ref at);
            if (at < text.Length && text[at] == ',') { at++; continue; }
            if (at < text.Length && text[at] == '>') { at++; break; }
            throw new FormatException($"The column type {text} couldn't be read.");
        }
        if (name == "frozen") return arguments.Count == 1 ? arguments[0] : throw new FormatException($"The column type {text} couldn't be read.");
        var expected = name switch { "list" or "set" or "vector" => 1, "map" => 2, "tuple" => -1, _ => 0 };
        if (expected == 0 || (expected > 0 && arguments.Count != expected) || arguments.Count == 0)
            throw new FormatException($"The column type {text} couldn't be read.");
        return new CqlType(name, arguments, size);
    }

    /// <summary>Why a column's type can't be edited here, or empty.</summary>
    public static string Unsupported(CqlType type, UserTypes types)
    {
        if (type.Name == "counter") return "counter";
        if (type.IsUserType && !types.ContainsKey(type.Name)) return $"the type {type.Name}, which this keyspace doesn't define";
        if (type.IsUserType) foreach (var field in types[type.Name]) if (Unsupported(field.Type, types) is { Length: > 0 } inner) return inner;
        foreach (var argument in type.Arguments) if (Unsupported(argument, types) is { Length: > 0 } inner) return inner;
        return "";
    }

    // ---- Literals ----

    public static string Quote(string text) => "'" + text.Replace("'", "''", StringComparison.Ordinal) + "'";

    public static string Identifier(string name) => "\"" + name.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";

    /// <summary>A user-defined type's field name as a literal writes it: bare when it is a plain lowercase name, quoted otherwise.</summary>
    static string FieldName(string name) => SimpleName().IsMatch(name) ? name : Identifier(name);

    /// <summary>"an int", "a double": the type name with its article.</summary>
    static string A(string type) => (type.Length > 0 && "aeio".Contains(type[0]) ? "an " : "a ") + type;

    [GeneratedRegex("^[a-z][a-z0-9_]*$")] private static partial Regex SimpleName();
    [GeneratedRegex("^-?[0-9]+$")] private static partial Regex IntegerPattern();
    [GeneratedRegex(@"^-?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][-+]?[0-9]+)?$")] private static partial Regex DecimalPattern();
    [GeneratedRegex("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$")] private static partial Regex UuidPattern();
    [GeneratedRegex("^0[xX]([0-9a-fA-F]{2})*$")] private static partial Regex BlobPattern();
    [GeneratedRegex("^-?([0-9]+(mo|ms|us|µs|ns|y|w|d|h|m|s))+$", RegexOptions.IgnoreCase)] private static partial Regex DurationPattern();
    [GeneratedRegex("^-?P(?=[0-9T])([0-9]+Y)?([0-9]+M)?([0-9]+W)?([0-9]+D)?(T(?=[0-9])([0-9]+H)?([0-9]+M)?([0-9]+S)?)?$")] private static partial Regex IsoDurationPattern();
    [GeneratedRegex(@"^[0-9]{4}-[0-9]{2}-[0-9]{2}([ T][0-9]{2}:[0-9]{2}(:[0-9]{2}(\.[0-9]{1,9})?)?)? ?(Z|[+-][0-9]{2}:?[0-9]{2})?$")] private static partial Regex TimestampPattern();
    [GeneratedRegex("^[0-9]{4}-[0-9]{2}-[0-9]{2}$")] private static partial Regex DatePattern();
    [GeneratedRegex(@"^[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,9})?$")] private static partial Regex TimePattern();
    [GeneratedRegex("^[0-9a-fA-F:.]+$")] private static partial Regex InetPattern();

    /// <summary>An example literal for a type, for the message when a typed value doesn't fit.</summary>
    public static string Example(CqlType type, UserTypes types) => type.Name switch
    {
        "text" or "varchar" or "ascii" => "'text'",
        "tinyint" or "smallint" or "int" or "bigint" or "varint" or "counter" => "42",
        "float" or "double" => "2.5",
        "decimal" => "19.99",
        "boolean" => "true",
        "uuid" => "5b6962dd-3f90-4c93-8f61-eabfb4a03e57",
        "timeuuid" => "50554d6e-29bb-11e5-b345-feff819cdc9f",
        "blob" => "0xcafe",
        "timestamp" => "'2024-03-01 10:15:30.000+0000'",
        "date" => "'2024-03-01'",
        "time" => "'08:30:00'",
        "inet" => "'10.0.0.1'",
        "duration" => "1h30m",
        "list" or "vector" => $"[{Example(type.Arguments[0], types)}]",
        "set" => $"{{{Example(type.Arguments[0], types)}}}",
        "map" => $"{{{Example(type.Arguments[0], types)}: {Example(type.Arguments[1], types)}}}",
        "tuple" => "(" + string.Join(", ", type.Arguments.Select(a => Example(a, types))) + ")",
        _ => types.TryGetValue(type.Name, out var fields) && fields.Count > 0 ? $"{{{FieldName(fields[0].Name)}: {Example(fields[0].Type, types)}}}" : "{field: value}"
    };

    /// <summary>
    /// A typed value as the exact literal of its type, or a FormatException saying why it doesn't fit. At the top of a
    /// column's value a timestamp, date, time or inet may be typed without its quotes.
    /// </summary>
    public static string Normalize(string input, CqlType type, UserTypes types)
    {
        var trimmed = input.Trim();
        if (type.Name is "timestamp" or "date" or "time" or "inet" && trimmed.Length > 0 && trimmed[0] != '\'' &&
            !(type.Name is "timestamp" or "time" && IntegerPattern().IsMatch(trimmed)))
            return Scalar(type, trimmed, quoted: true);
        if (trimmed.Equals("null", StringComparison.OrdinalIgnoreCase))
            throw new FormatException("to remove the value, choose SQL NULL instead of typing null");
        var reader = new LiteralReader(trimmed, types);
        var value = reader.Value(type, nullable: false);
        reader.End();
        return value;
    }

    /// <summary>A column's value in the form the row dialog edits it: text columns as their text, others as their literal.</summary>
    public static string? EditForm(string literal, CqlType type) =>
        literal == "null" ? null : type.IsText ? Unquote(literal) : literal;

    /// <summary>The literal a column's edited value stands for (null is CQL null).</summary>
    public static string Literal(string? edited, CqlType type, UserTypes types) =>
        edited is null ? "null" : type.IsText ? TextLiteral(edited, type) : Normalize(edited, type, types);

    static string TextLiteral(string text, CqlType type)
    {
        if (type.Name == "ascii" && text.Any(c => c > 127)) throw new FormatException("an ascii column takes only ASCII characters");
        return Quote(text);
    }

    static string Unquote(string literal) =>
        literal.Length >= 2 && literal[0] == '\'' && literal[^1] == '\'' ? literal[1..^1].Replace("''", "'", StringComparison.Ordinal) : literal;

    /// <summary>A scalar's text as its canonical literal; <paramref name="quoted"/> says it came from inside quotes.</summary>
    static string Scalar(CqlType type, string text, bool quoted)
    {
        string Fail(string why) => throw new FormatException(why);
        switch (type.Name)
        {
            case "text" or "varchar" or "ascii":
                return quoted ? TextLiteral(text, type) : Fail("text goes in single quotes, like 'text'");
            case "timestamp":
                if (!quoted) return IntegerPattern().IsMatch(text) ? text : Fail("a timestamp goes in quotes, like '2024-03-01 10:15:30.000+0000'");
                if (!TimestampPattern().IsMatch(text)) Fail("a timestamp reads like 2024-03-01 10:15:30.000+0000");
                return Quote(text.EndsWith('Z') ? text[..^1].TrimEnd() + "+0000" : text);
            case "date":
                if (!quoted || !DatePattern().IsMatch(text)) Fail("a date reads like '2024-03-01'");
                return Quote(text);
            case "time":
                if (!quoted) return IntegerPattern().IsMatch(text) && !text.StartsWith('-') ? text : Fail("a time reads like '08:30:00' or '08:30:00.250'");
                if (!TimePattern().IsMatch(text)) Fail("a time reads like '08:30:00' or '08:30:00.250'");
                return Quote(text);
            case "inet":
                if (!quoted || !InetPattern().IsMatch(text) || !IPAddress.TryParse(text, out _)) Fail("an inet is an IP address like '10.0.0.1' or '::1'");
                return Quote(text);
        }
        if (quoted) Fail($"{A(type.ToString())} isn't quoted, like {Example(type, [])}");
        switch (type.Name)
        {
            case "tinyint" or "smallint" or "int" or "bigint":
                (long low, long high) = type.Name switch { "tinyint" => (sbyte.MinValue, sbyte.MaxValue), "smallint" => (short.MinValue, short.MaxValue), "int" => (int.MinValue, int.MaxValue), _ => (long.MinValue, long.MaxValue) };
                if (!IntegerPattern().IsMatch(text) || !long.TryParse(text, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out var number) || number < low || number > high)
                    Fail($"{A(type.Name)} is a whole number from {low:N0} to {high:N0}");
                return text;
            case "varint":
                return IntegerPattern().IsMatch(text) ? text : Fail("a varint is a whole number");
            case "decimal":
                return DecimalPattern().IsMatch(text) ? text : Fail("a decimal is a number like 19.99");
            case "float" or "double":
                return DecimalPattern().IsMatch(text) || text is "NaN" or "Infinity" or "-Infinity" ? text : Fail($"{A(type.Name)} is a number like 2.5, NaN or Infinity");
            case "boolean":
                return text.Equals("true", StringComparison.OrdinalIgnoreCase) ? "true" : text.Equals("false", StringComparison.OrdinalIgnoreCase) ? "false" : Fail("a boolean is true or false");
            case "uuid" or "timeuuid":
                if (!UuidPattern().IsMatch(text)) Fail($"a {type.Name} reads like {Example(type, [])}");
                if (type.Name == "timeuuid" && text[14] != '1') Fail("a timeuuid is a version 1 UUID (its 13th digit is 1)");
                return text.ToLowerInvariant();
            case "blob":
                return BlobPattern().IsMatch(text) ? "0x" + text[2..].ToLowerInvariant() : Fail("a blob is 0x and two hex digits for each byte, like 0xcafe");
            case "duration":
                return DurationPattern().IsMatch(text) || IsoDurationPattern().IsMatch(text) ? text : Fail("a duration reads like 1h30m or 2d");
            case "counter":
                return Fail("a counter can't be set; it only changes by increments");
            default:
                return Fail($"{A(type.ToString())} isn't a single value");
        }
    }

    /// <summary>Reads one literal against a type, and writes it back out canonically.</summary>
    sealed class LiteralReader(string text, UserTypes types)
    {
        int at;

        FormatException Problem(string why) => new($"{why} (at character {Math.Min(at, text.Length) + 1})");

        void Space() { while (at < text.Length && char.IsWhiteSpace(text[at])) at++; }

        bool Take(char c) { Space(); if (at < text.Length && text[at] == c) { at++; return true; } return false; }

        void Expect(char c, string what) { if (!Take(c)) throw Problem($"expected {what}"); }

        public void End() { Space(); if (at != text.Length) throw Problem("unexpected text after the value"); }

        string Quoted()
        {
            var builder = new StringBuilder();
            for (at++; ; at++)
            {
                if (at >= text.Length) throw Problem("a quoted value isn't closed");
                if (text[at] == '\'') { if (at + 1 < text.Length && text[at + 1] == '\'') { builder.Append('\''); at++; continue; } at++; return builder.ToString(); }
                builder.Append(text[at]);
            }
        }

        string Token()
        {
            Space();
            int start = at;
            while (at < text.Length && !char.IsWhiteSpace(text[at]) && text[at] is not (',' or ';' or ':' or '[' or ']' or '{' or '}' or '(' or ')' or '\'' or '"')) at++;
            return text[start..at];
        }

        public string Value(CqlType type, bool nullable)
        {
            Space();
            if (at >= text.Length) throw Problem($"expected {A(type.ToString())} value");
            int start = at;
            if (nullable && text[at] is 'n' or 'N' && Token() is var word && word.Equals("null", StringComparison.OrdinalIgnoreCase)) return "null";
            at = start;
            switch (type.Name)
            {
                case "list" or "vector":
                {
                    Expect('[', "[ to start a list");
                    var items = Items(']', () => Value(type.Arguments[0], false));
                    if (type.Name == "vector" && items.Count != type.Size) throw Problem($"a {type} holds exactly {type.Size:N0} numbers, not {items.Count:N0}");
                    return "[" + string.Join(", ", items) + "]";
                }
                case "set":
                    Expect('{', "{ to start a set");
                    return "{" + string.Join(", ", Items('}', () => Value(type.Arguments[0], false))) + "}";
                case "map":
                    Expect('{', "{ to start a map");
                    return "{" + string.Join(", ", Items('}', () =>
                    {
                        var key = Value(type.Arguments[0], false);
                        Expect(':', ": between a key and its value");
                        return key + ": " + Value(type.Arguments[1], false);
                    })) + "}";
                case "tuple":
                {
                    Expect('(', "( to start a tuple");
                    int index = 0;
                    var items = Items(')', () => index < type.Arguments.Count ? Value(type.Arguments[index++], true) : throw Problem($"this tuple has {type.Arguments.Count:N0} values"));
                    if (items.Count != type.Arguments.Count) throw Problem($"this tuple has {type.Arguments.Count:N0} values, not {items.Count:N0}");
                    return "(" + string.Join(", ", items) + ")";
                }
            }
            if (type.IsUserType)
            {
                if (!types.TryGetValue(type.Name, out var fields)) throw Problem($"the type {type.Name} isn't defined in this keyspace");
                Expect('{', "{ to start a " + type.Name);
                var set = new Dictionary<string, string>(StringComparer.Ordinal);
                Items('}', () =>
                {
                    Space();
                    string name;
                    if (at < text.Length && text[at] == '"')
                    {
                        var builder = new StringBuilder();
                        for (at++; ; at++)
                        {
                            if (at >= text.Length) throw Problem("a quoted field name isn't closed");
                            if (text[at] == '"') { if (at + 1 < text.Length && text[at + 1] == '"') { builder.Append('"'); at++; continue; } at++; break; }
                            builder.Append(text[at]);
                        }
                        name = builder.ToString();
                    }
                    else name = Token().ToLowerInvariant();
                    var field = fields.FirstOrDefault(f => f.Name == name) ?? throw Problem($"{type.Name} has no field {name}");
                    if (set.ContainsKey(name)) throw Problem($"{name} is given twice");
                    Expect(':', ": after the field name");
                    set[name] = Value(field.Type, true);
                    return "";
                });
                return "{" + string.Join(", ", fields.Where(f => set.ContainsKey(f.Name)).Select(f => $"{FieldName(f.Name)}: {set[f.Name]}")) + "}";
            }
            Space();
            if (at < text.Length && text[at] == '\'') return Scalar(type, Quoted(), quoted: true);
            var token = Token();
            if (token.Length == 0) throw Problem($"expected {A(type.ToString())} value");
            try { return Scalar(type, token, quoted: false); }
            catch (FormatException error) { at = start; throw Problem(error.Message); }
        }

        List<string> Items(char close, Func<string> item)
        {
            var items = new List<string>();
            if (Take(close)) return items;
            while (true)
            {
                items.Add(item());
                if (Take(',')) continue;
                Expect(close, $"{close} or a comma");
                return items;
            }
        }
    }

    // ---- Values read with toJson() ----

    /// <summary>The exact literal of a value the server wrote with toJson(), checked against the column's type.</summary>
    public static string FromJson(string? json, CqlType type, UserTypes types)
    {
        if (json is null) return "null";
        var trimmed = json.Trim();
        // Java writes NaN and the infinities of float and double bare, outside JSON.
        if (trimmed is "NaN" or "Infinity" or "-Infinity") return trimmed;
        using var document = JsonDocument.Parse(trimmed);
        return FromJson(document.RootElement, type, types);
    }

    static bool JsonString(CqlType type) =>
        type.IsText || type.Name is "uuid" or "timeuuid" or "timestamp" or "date" or "time" or "inet" or "blob" or "duration";

    static string FromJson(JsonElement value, CqlType type, UserTypes types)
    {
        if (value.ValueKind == JsonValueKind.Null) return "null";
        string Join(IEnumerable<string> items) => string.Join(", ", items);
        switch (type.Name)
        {
            case "list" or "vector": return "[" + Join(value.EnumerateArray().Select(v => FromJson(v, type.Arguments[0], types))) + "]";
            case "set": return "{" + Join(value.EnumerateArray().Select(v => FromJson(v, type.Arguments[0], types))) + "}";
            case "map": return "{" + Join(value.EnumerateObject().Select(p => MapKey(p.Name, type.Arguments[0], types) + ": " + FromJson(p.Value, type.Arguments[1], types))) + "}";
            case "tuple": return "(" + Join(value.EnumerateArray().Select((v, i) => FromJson(v, type.Arguments[i], types))) + ")";
        }
        if (type.IsUserType)
        {
            var fields = types.TryGetValue(type.Name, out var known) ? known : throw new FormatException($"the type {type.Name} isn't defined in this keyspace");
            return "{" + Join(value.EnumerateObject().Select(p =>
            {
                var field = fields.FirstOrDefault(f => f.Name == p.Name) ?? throw new FormatException($"{type.Name} has no field {p.Name}");
                return FieldName(field.Name) + ": " + FromJson(p.Value, field.Type, types);
            })) + "}";
        }
        if (value.ValueKind == JsonValueKind.String) return JsonScalar(value.GetString()!, type);
        if (value.ValueKind is JsonValueKind.True or JsonValueKind.False) return Scalar(type, value.GetRawText(), quoted: false);
        return Scalar(type, value.GetRawText(), quoted: false);
    }

    /// <summary>A string toJson() wrote for a scalar, as its literal.</summary>
    static string JsonScalar(string text, CqlType type) =>
        type.IsText ? TextLiteral(text, type)
        : type.Name is "timestamp" or "date" or "time" or "inet" ? Scalar(type, text, quoted: true)
        : Scalar(type, text, quoted: false);

    /// <summary>A map key from toJson(): JSON object keys are strings, so a non-string key is its JSON text inside one.</summary>
    static string MapKey(string key, CqlType type, UserTypes types)
    {
        if (JsonString(type)) return JsonScalar(key, type);
        using var document = JsonDocument.Parse(key);
        return FromJson(document.RootElement, type, types);
    }

    // ---- Statements ----

    /// <summary>The column's literal for a staged value, or why it can't be written.</summary>
    static string ValueLiteral(Column column, string? edited, UserTypes types)
    {
        try { return Literal(edited, column.Type, types); }
        catch (FormatException error) { throw new InvalidOperationException($"{column.Name} is {column.TypeName}: {error.Message}."); }
    }

    static string Target(string keyspace, string table) => $"{Identifier(keyspace)}.{Identifier(table)}";

    static string KeyWhere(Shape shape, EngineChange change, IEnumerable<Column> key) =>
        string.Join(" AND ", key.Select(c => $"{Identifier(c.Name)} = {ValueLiteral(c, change.OriginalValue(c.Name) as string, shape.Types)}"));

    static string Condition(Shape shape, EngineChange change, Column c) =>
        $"{Identifier(c.Name)} = {ValueLiteral(c, change.OriginalValue(c.Name) as string, shape.Types)}";

    /// <summary>
    /// The one statement a change runs, a lightweight transaction: an insert IF NOT EXISTS; an edit IF each changed
    /// column still holds its original value (and, when those were all empty, a column that wasn't, so a deleted row
    /// isn't written again); a delete IF every regular column still holds its original value, or IF EXISTS.
    /// </summary>
    public static string Statement(string keyspace, Shape shape, EngineChange change)
    {
        Column Known(string name) => shape.Find(name) ?? throw new InvalidOperationException($"{name} is no longer a column of {shape.Table}.");
        var table = Target(keyspace, shape.Table);
        switch (change.Kind)
        {
            case EngineChangeKind.Insert:
            {
                if (CheckInsert(shape, change.Values.Keys) is { } missing) throw new InvalidOperationException(missing);
                var columns = shape.Columns.Where(c => change.Values.ContainsKey(c.Name)).ToList();
                foreach (var name in change.Values.Keys) Known(name);
                return $"INSERT INTO {table} ({string.Join(", ", columns.Select(c => Identifier(c.Name)))}) " +
                       $"VALUES ({string.Join(", ", columns.Select(c => ValueLiteral(c, change.Values[c.Name], shape.Types)))}) IF NOT EXISTS";
            }
            case EngineChangeKind.Update:
            {
                if (change.Values.Count == 0) throw new InvalidOperationException("An edit needs at least one changed value.");
                var changed = shape.Columns.Where(c => change.Values.ContainsKey(c.Name)).ToList();
                foreach (var name in change.Values.Keys) if (Known(name).Key) throw new InvalidOperationException($"{name} is part of the primary key, so an edit can't change it.");
                // Static columns belong to the partition: an edit of only those names the partition, not the row.
                bool partitionOnly = changed.All(c => c.Kind == "static");
                var scope = shape.Columns.Where(c => partitionOnly ? c.Kind == "static" : c.Kind == "regular").ToList();
                var conditions = changed.Select(c => Condition(shape, change, c)).ToList();
                if (changed.All(c => change.OriginalValue(c.Name) is null) &&
                    scope.FirstOrDefault(c => !change.Values.ContainsKey(c.Name) && change.OriginalValue(c.Name) is not null) is { } present)
                    conditions.Add(Condition(shape, change, present));
                return $"UPDATE {table} SET {string.Join(", ", changed.Select(c => $"{Identifier(c.Name)} = {ValueLiteral(c, change.Values[c.Name], shape.Types)}"))} " +
                       $"WHERE {KeyWhere(shape, change, partitionOnly ? shape.Partition : shape.PrimaryKey)} IF {string.Join(" AND ", conditions)}";
            }
            default:
            {
                var regular = shape.Columns.Where(c => c.Kind == "regular").ToList();
                var guard = regular.Any(c => change.OriginalValue(c.Name) is not null)
                    ? string.Join(" AND ", regular.Select(c => Condition(shape, change, c))) : "EXISTS";
                return $"DELETE FROM {table} WHERE {KeyWhere(shape, change, shape.PrimaryKey)} IF {guard}";
            }
        }
    }

    /// <summary>Why an insert with these columns can't be staged (a primary key column left out), or null.</summary>
    public static string? CheckInsert(Shape shape, IEnumerable<string> assigned)
    {
        var missing = shape.PrimaryKey.Where(c => !assigned.Contains(c.Name)).Select(c => c.Name).ToList();
        return missing.Count == 0 ? null
            : $"An insert needs every primary key column; set {string.Join(", ", missing)}. {(missing.Count == 1 ? "It finds" : "They find")} the row, and Cassandra and ScyllaDB have no defaults for them.";
    }

    // ---- What the review and the messages say ----

    public static string Guidance(string engine) =>
        $"{engine} applies the changes one at a time, in this order, each as a lightweight transaction (IF …) that is refused if the row changed since it was staged. " +
        "Lightweight transactions across partitions can't be atomic, so the first conflict or error stops the batch and the changes before it stay written. " +
        "A write is an upsert, and a delete writes a tombstone.";

    public const string ValueNote =
        "Text columns take the text as typed. Every other column takes a CQL literal, such as 42, 2.5, true, 0xcafe, 2024-03-01 10:15:30.000+0000 " +
        "(dates, times and addresses may leave out their quotes), ['a', 'b'], {'a', 'b'}, {'key': 1}, (1, 'one') or {field: 'value'} for a user-defined type. " +
        "An insert needs every primary key column; a column left out stays unset. SQL NULL removes the value with a tombstone.";

    /// <summary>The key of the row a change touches, as "depot = 'western', sequence = 2".</summary>
    public static string KeyText(Shape shape, EngineChange change) =>
        string.Join(", ", shape.PrimaryKey.Select(c => $"{c.Name} = {Shown(change.Kind == EngineChangeKind.Insert ? change.Values.GetValueOrDefault(c.Name) : change.OriginalValue(c.Name) as string, c, shape.Types)}"));

    static string Shown(string? edited, Column column, UserTypes types)
    {
        try { return Literal(edited, column.Type, types); }
        catch (FormatException) { return edited ?? "null"; }
    }

    /// <summary>Before → after for an edit, the values of an insert, and what a delete does.</summary>
    public static string ReviewValues(string engine, Shape shape, EngineChange change)
    {
        var key = "Row: " + KeyText(shape, change);
        return change.Kind switch
        {
            EngineChangeKind.Delete => $"{key}\n{engine} will delete the row shown below by writing a tombstone.",
            EngineChangeKind.Insert => string.Join('\n', shape.Columns.Where(c => change.Values.ContainsKey(c.Name))
                .Select(c => $"{c.Name} = {Shown(change.Values[c.Name], c, shape.Types)}")) + "\nThis is an upsert, written only if no row has this key (IF NOT EXISTS).",
            _ => key + "\n" + string.Join('\n', shape.Columns.Where(c => change.Values.ContainsKey(c.Name))
                .Select(c => $"{c.Name} = {Shown(change.OriginalValue(c.Name) as string, c, shape.Types)} → {Shown(change.Values[c.Name], c, shape.Types)}")) +
                (shape.Columns.Where(c => change.Values.ContainsKey(c.Name)).All(c => c.Kind == "static")
                    ? "\nStatic columns belong to the partition, so this changes them for every row of the partition." : "")
        };
    }

    /// <summary>"The 2 changes before it were written and stay written." or "Nothing was written."</summary>
    public static string Written(int applied) => applied switch
    {
        0 => "Nothing was written.",
        1 => "The change before it was written and stays written.",
        _ => $"The {applied:N0} changes before it were written and stay written."
    };

    public static string Kept(int applied, int total) =>
        total - applied == 1 ? "1 unapplied change stays staged." : $"{total - applied:N0} unapplied changes stay staged.";

    public static string Which(Shape shape, EngineChange change, int index, int total) =>
        $"Change {index + 1:N0} of {total:N0} ({change.Kind} on {shape.Table}, {KeyText(shape, change)})";

    /// <summary>A change whose condition didn't hold. <paramref name="now"/> is what the server says the checked columns hold now.</summary>
    public static string Conflict(Shape shape, EngineChange change, int index, int total, string now) =>
        $"{Which(shape, change, index, total)} was not applied: " +
        (change.Kind == EngineChangeKind.Insert ? "a row with this key already exists" : "the row changed or was deleted since it was staged") +
        (now.Length > 0 ? $" (now {now})" : "") + $". {Written(index)} {Kept(index, total)}";

    public static string Failed(Shape shape, EngineChange change, int index, int total, string why) =>
        $"{Which(shape, change, index, total)} {why}. {Written(index)} {Kept(index, total)}";

    public static string Denied(Shape shape, EngineChange change, int index, int total, string detail) =>
        $"This account can't write to the table {shape.Table} ({detail.TrimEnd('.')}). {Which(shape, change, index, total)} was not applied. {Written(index)} {Kept(index, total)}";

    public static string Stopped(int applied, int total) =>
        $"Apply cancelled after {applied:N0} of {total:N0} changes. {(applied == 0 ? "Nothing was written." : applied == 1 ? "The change applied was written and stays written." : "The changes applied were written and stay written.")} {Kept(applied, total)}";
}
