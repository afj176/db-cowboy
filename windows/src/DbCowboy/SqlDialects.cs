namespace DbCowboy;

/// <summary>
/// Lexical rules for the SQL-like languages of the other engines: which quotes make strings or identifiers, which
/// comments exist, and their keywords. Coloring and completion follow these rules, not PostgreSQL's.
/// </summary>
internal sealed record SqlDialect(string Name, string StringQuotes, string IdentifierQuotes, bool HashComments, bool SlashComments,
    bool BracketIdentifiers, bool DollarStrings, HashSet<string> Keywords)
{
    static HashSet<string> Words(string text) => new(text.Split(' ', StringSplitOptions.RemoveEmptyEntries), StringComparer.OrdinalIgnoreCase);
    const string Common = "SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER CROSS ON AS WITH RECURSIVE AND OR NOT NULL IS IN EXISTS " +
        "BETWEEN LIKE CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL DISTINCT TRUE FALSE " +
        "COUNT SUM AVG MIN MAX COALESCE CAST OVER PARTITION EXPLAIN INSERT INTO VALUES UPDATE SET DELETE CREATE ALTER DROP " +
        "TABLE VIEW INDEX PRIMARY KEY";

    public static readonly SqlDialect MySql = new("MySQL", "'\"", "`", HashComments: true, SlashComments: false,
        BracketIdentifiers: false, DollarStrings: false, Words(Common + " SHOW DESCRIBE FORMAT JSON TREE ANALYZE STRAIGHT_JOIN " +
            "USE FORCE IGNORE REGEXP RLIKE DIV MOD XOR INTERVAL IFNULL IF JSON_EXTRACT JSON_UNQUOTE GROUP_CONCAT NOW CURDATE " +
            "SYSTEM_TIME FOR ROW_NUMBER LEAD LAG RANK WINDOW"));

    public static readonly SqlDialect Sqlite = new("SQLite", "'", "\"`", HashComments: false, SlashComments: false,
        BracketIdentifiers: true, DollarStrings: false, Words(Common + " QUERY PLAN PRAGMA GLOB MATCH ESCAPE COLLATE NOCASE " +
            "IFNULL IIF JSON_EXTRACT JSON_EACH JSON_TREE GROUP_CONCAT ROWID STRICT WITHOUT DATE DATETIME STRFTIME JULIANDAY " +
            "ROW_NUMBER LEAD LAG RANK WINDOW FILTER"));

    public static readonly SqlDialect Cql = new("CQL", "'", "\"", HashComments: false, SlashComments: true,
        BracketIdentifiers: false, DollarStrings: true, Words("SELECT FROM WHERE AND IN CONTAINS KEY LIMIT PER PARTITION ORDER BY " +
            "ASC DESC ALLOW FILTERING DISTINCT JSON AS COUNT TOKEN TTL WRITETIME MAXWRITETIME CAST NULL TRUE FALSE GROUP USING " +
            "INSERT UPDATE DELETE SET INTO VALUES IF EXISTS NOT CREATE ALTER DROP TABLE KEYSPACE INDEX TYPE MATERIALIZED VIEW " +
            "PRIMARY CLUSTERING ANN OF"));

    public List<SqlToken> Tokens(string text)
    {
        var tokens = new List<SqlToken>();
        for (int i = 0; i < text.Length;)
        {
            if (char.IsWhiteSpace(text[i])) { i++; continue; }
            int start = i;
            var kind = SqlTokenKind.Symbol;
            bool Starts(string value) => string.CompareOrdinal(text, i, value, 0, value.Length) == 0;
            if (Starts("--") || (HashComments && text[i] == '#') || (SlashComments && Starts("//")))
            {
                while (i < text.Length && text[i] is not '\r' and not '\n') i++;
                kind = SqlTokenKind.Comment;
            }
            else if (Starts("/*"))
            {
                int end = text.IndexOf("*/", i + 2, StringComparison.Ordinal);
                i = end < 0 ? text.Length : end + 2;
                kind = SqlTokenKind.Comment;
            }
            else if (DollarStrings && Starts("$$"))
            {
                int end = text.IndexOf("$$", i + 2, StringComparison.Ordinal);
                i = end < 0 ? text.Length : end + 2;
                kind = SqlTokenKind.String;
            }
            else if (StringQuotes.Contains(text[i]) || IdentifierQuotes.Contains(text[i]) || (BracketIdentifiers && text[i] == '['))
            {
                char open = text[i], close = open == '[' ? ']' : open;
                i++;
                while (i < text.Length)
                {
                    if (open != '[' && text[i] == '\\' && Name == "MySQL") { i = Math.Min(text.Length, i + 2); continue; }
                    if (text[i++] != close) continue;
                    if (open != '[' && i < text.Length && text[i] == close) { i++; continue; }
                    break;
                }
                kind = StringQuotes.Contains(open) ? SqlTokenKind.String : SqlTokenKind.Identifier;
            }
            else if (char.IsLetter(text[i]) || text[i] == '_')
            {
                while (i < text.Length && (char.IsLetterOrDigit(text[i]) || text[i] is '_' or '$')) i++;
                kind = Keywords.Contains(text[start..i]) ? SqlTokenKind.Keyword : SqlTokenKind.Word;
            }
            else if (char.IsDigit(text[i]))
            {
                i++;
                while (i < text.Length && (char.IsLetterOrDigit(text[i]) || text[i] == '.')) i++;
                kind = SqlTokenKind.Number;
            }
            else i++;
            tokens.Add(new SqlToken(start, i - start, kind, text[start..i]));
        }
        return tokens;
    }

    /// <summary>Completes the word at the caret from the catalog and keywords; after "table." it offers that table's columns.</summary>
    internal (SqlSpan Prefix, IReadOnlyList<Completion> Items)? CompleteAt(string text, int caret, IReadOnlyList<Completion> catalog)
    {
        caret = Math.Clamp(caret, 0, text.Length);
        var tokens = Tokens(text);
        var token = tokens.Find(t => t.Start < caret && caret <= t.Start + t.Length);
        if (token?.Kind is SqlTokenKind.String or SqlTokenKind.Comment) return null;
        if (token?.Kind == SqlTokenKind.Identifier) return null;
        var span = new SqlSpan(token?.Kind is SqlTokenKind.Word or SqlTokenKind.Keyword ? token.Start : caret, caret);
        var prefix = span.TextIn(text);
        int dot = tokens.FindLastIndex(t => t.Start + t.Length <= span.Start && t.Kind != SqlTokenKind.Comment);
        if (dot >= 1 && tokens[dot].Value == ".")
        {
            var qualifier = tokens[dot - 1].Value.Trim('`', '"', '[', ']');
            return (span, catalog.Where(item => item.Member is { } member &&
                    string.Equals(member.Qualifier, qualifier, StringComparison.OrdinalIgnoreCase) &&
                    member.Name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                .Select(item => item with { Insert = item.Member!.Insert }).DistinctBy(item => item.Insert).Take(30).ToArray());
        }
        return (span, catalog.Where(item => item.Member is null)
            .Concat(Keywords.Select(keyword => new Completion(keyword, keyword, Name)))
            .Where(item => item.Label.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            .OrderBy(item => item.Kind == Name).ThenBy(item => item.Label, StringComparer.OrdinalIgnoreCase)
            .DistinctBy(item => item.Insert).Take(30).ToArray());
    }

    public EditorLanguage Language => language ??= new EditorLanguage(Name, Tokens, CompleteAt);
    EditorLanguage? language;

    /// <summary>A catalog entry for a column, offered after "table.".</summary>
    internal static Completion Column(string table, string column, string insert) =>
        new(column, insert, "Column") { Member = new CompletionMember(table, column, insert, true) };
}
