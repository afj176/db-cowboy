using System.Text;
using System.Text.RegularExpressions;

namespace DbCowboy;

public enum SqlTokenKind { Word, Keyword, String, Identifier, Comment, Number, Symbol }
public sealed record SqlToken(int Start, int Length, SqlTokenKind Kind, string Value);
internal readonly record struct SqlSpan(int Start, int End)
{
    public string TextIn(string document) => document[Start..End];
}
internal sealed record CompletionMember(string Qualifier, string Name, string Insert, bool IsColumn);
public sealed record Completion(string Label, string Insert, string Kind)
{
    internal CompletionMember? Member { get; init; }
    public override string ToString() => $"{Label}   ·   {Kind}";
}

/// <summary>Finds what an edit left alone, so an editor only has to recolor the rest.</summary>
internal static class SqlTokenChanges
{
    /// <summary>
    /// The new tokens [First, End) and the text range [From, To) that differ from the previous text. Tokens outside it
    /// are the same as before, apart from moving with the edit. The range always covers every changed character.
    /// </summary>
    public static (int First, int End, int From, int To) Between(string before, IReadOnlyList<SqlToken> old, string after, IReadOnlyList<SqlToken> now)
    {
        int shared = Math.Min(before.Length, after.Length);
        int head = before.AsSpan().CommonPrefixLength(after);
        int matching = 0;
        while (matching < shared && before[^(matching + 1)] == after[^(matching + 1)]) matching++;
        int tail = Math.Min(matching, shared - head), moved = after.Length - before.Length;
        // Text inserted beside an identical copy could be either one, so start from the earliest place it can be.
        head = Math.Min(head, Math.Max(0, after.Length - matching - Math.Max(0, moved)));

        int first = 0, most = Math.Min(old.Count, now.Count);
        while (first < most && now[first].Start + now[first].Length <= head && now[first] == old[first]) first++;
        int kept = 0;
        while (kept < most - first && now[^(kept + 1)] is var token && token.Start >= after.Length - tail &&
               old[^(kept + 1)] is var prior && token.Kind == prior.Kind && token.Length == prior.Length && token.Start == prior.Start + moved) kept++;

        int end = now.Count - kept;
        return (first, end, first == 0 ? 0 : now[first - 1].Start + now[first - 1].Length, kept == 0 ? after.Length : now[end].Start);
    }
}

/// <summary>PostgreSQL-aware lexical services. Strings, nested comments and dollar bodies remain opaque.</summary>
public static class SqlLanguage
{
    static readonly UTF8Encoding StrictUtf8 = new(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);
    static readonly (byte[] Signature, Encoding Encoding)[] SqlFileSignatures =
    [
        ([0xFF, 0xFE, 0, 0], new UTF32Encoding(false, false, true)),
        ([0, 0, 0xFE, 0xFF], new UTF32Encoding(true, false, true)),
        ([0xFF, 0xFE], new UnicodeEncoding(false, false, true)),
        ([0xFE, 0xFF], new UnicodeEncoding(true, false, true)),
        ([0xEF, 0xBB, 0xBF], StrictUtf8)
    ];
    static readonly HashSet<string> TransactionBoundaries = new(
        ["BEGIN", "START", "COMMIT", "END", "ROLLBACK", "ABORT"], StringComparer.OrdinalIgnoreCase);
    static readonly HashSet<string> ClauseBreaks = new(
        ["FROM", "WHERE", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "RETURNING", "UNION"], StringComparer.OrdinalIgnoreCase);

    public static readonly HashSet<string> Keywords = new(("SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER FULL CROSS ON AS WITH RECURSIVE INSERT INTO VALUES UPDATE SET DELETE RETURNING CREATE ALTER DROP TABLE VIEW INDEX UNIQUE PRIMARY KEY FOREIGN REFERENCES NOT NULL DEFAULT AND OR IS DISTINCT BETWEEN IN EXISTS CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL EXCEPT INTERSECT OVER PARTITION FILTER EXPLAIN ANALYZE FORMAT JSON TRUE FALSE BEGIN COMMIT ROLLBACK TRANSACTION READ ONLY SHOW EXTENSION VECTOR HALFVEC LATERAL MATERIALIZED CONCURRENTLY COUNT SUM AVG MIN MAX COALESCE CAST TEXT INTEGER BOOLEAN TIMESTAMP NOW ILIKE LIKE ANY ARRAY" ).Split(' '), StringComparer.OrdinalIgnoreCase);

    public static List<SqlToken> Tokens(string sql)
    {
        var tokens = new List<SqlToken>();
        for (int i = 0; i < sql.Length;)
        {
            if (char.IsWhiteSpace(sql[i])) { i++; continue; }
            int start = i; var kind = SqlTokenKind.Symbol;
            if (i + 1 < sql.Length && sql[i..(i + 2)] == "--") { i += 2; while (i < sql.Length && sql[i] is not '\r' and not '\n') i++; kind = SqlTokenKind.Comment; }
            else if (i + 1 < sql.Length && sql[i..(i + 2)] == "/*")
            {
                i += 2; int depth = 1;
                while (i < sql.Length && depth > 0) { if (i + 1 < sql.Length && sql[i..(i + 2)] == "/*") { depth++; i += 2; } else if (i + 1 < sql.Length && sql[i..(i + 2)] == "*/") { depth--; i += 2; } else i++; }
                kind = SqlTokenKind.Comment;
            }
            else if (sql[i] is '\'' or '"')
            {
                char quote = sql[i++]; bool escape = quote == '\'' && start > 0 && (sql[start - 1] is 'e' or 'E') && (start < 2 || !char.IsLetterOrDigit(sql[start - 2]));
                while (i < sql.Length) { if (escape && sql[i] == '\\') { i = Math.Min(sql.Length, i + 2); continue; } if (sql[i++] != quote) continue; if (i < sql.Length && sql[i] == quote) { i++; continue; } break; }
                kind = quote == '"' ? SqlTokenKind.Identifier : SqlTokenKind.String;
            }
            else if (sql[i] == '$' && Regex.Match(sql[i..], @"^\$(?:[a-zA-Z_\u0080-\uffff][a-zA-Z_0-9\u0080-\uffff]*)?\$") is { Success: true } dollar)
            {
                int end = sql.IndexOf(dollar.Value, i + dollar.Length, StringComparison.Ordinal); i = end < 0 ? sql.Length : end + dollar.Length; kind = SqlTokenKind.String;
            }
            else if (char.IsLetter(sql[i]) || sql[i] == '_') { while (i < sql.Length && (char.IsLetterOrDigit(sql[i]) || sql[i] is '_' or '$')) i++; kind = Keywords.Contains(sql[start..i]) ? SqlTokenKind.Keyword : SqlTokenKind.Word; }
            else if (char.IsDigit(sql[i])) { i++; while (i < sql.Length && (char.IsDigit(sql[i]) || sql[i] == '.')) i++; kind = SqlTokenKind.Number; }
            else i++;
            tokens.Add(new(start, i - start, kind, sql[start..i]));
        }
        return tokens;
    }

    internal static string DecodeFile(ReadOnlySpan<byte> bytes)
    {
        const string invalid = "This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.";
        Encoding encoding = StrictUtf8;
        foreach (var (signature, alternative) in SqlFileSignatures)
        {
            if (!bytes.StartsWith(signature)) continue;
            encoding = alternative;
            bytes = bytes[signature.Length..];
            break;
        }
        string sql;
        try { sql = encoding.GetString(bytes); }
        catch (DecoderFallbackException error) { throw new InvalidDataException(invalid, error); }
        if (sql.Contains('\0')) throw new InvalidDataException(invalid);
        return sql;
    }

    internal static bool HasSingleStatement(string sql) => StatementSpans(sql).Take(2).Count() == 1;

    internal static void ValidateManagedBatch(string sql)
    {
        foreach (var (_, first, second) in ScanStatements(sql))
        {
            if (TransactionBoundaries.Contains(first.Value) ||
                (first.Value.Equals("PREPARE", StringComparison.OrdinalIgnoreCase) &&
                 second?.Value.Equals("TRANSACTION", StringComparison.OrdinalIgnoreCase) == true))
                throw new InvalidOperationException("Run SQL within the transaction managed by DB Cowboy.");
        }
    }

    internal static IEnumerable<SqlSpan> StatementSpans(string sql) => ScanStatements(sql).Select(statement => statement.Span);

    static IEnumerable<(SqlSpan Span, SqlToken First, SqlToken? Second)> ScanStatements(string sql)
    {
        int start = 0, parentheses = 0;
        SqlToken? firstToken = null, secondToken = null;
        SqlSpan Trim(int end)
        {
            int first = start;
            while (first < end && char.IsWhiteSpace(sql[first])) first++;
            while (end > first && char.IsWhiteSpace(sql[end - 1])) end--;
            return new(first, end);
        }
        foreach (var token in Tokens(sql))
        {
            if (token.Kind == SqlTokenKind.Comment) continue;
            if (token.Kind == SqlTokenKind.Symbol)
            {
                if (token.Value == "(") parentheses++;
                else if (token.Value == ")" && parentheses > 0) parentheses--;
                else if (token.Value == ";" && parentheses == 0)
                {
                    if (firstToken is not null) yield return (Trim(token.Start + 1), firstToken, secondToken);
                    start = token.Start + 1;
                    firstToken = secondToken = null;
                    continue;
                }
            }
            if (firstToken is null) firstToken = token;
            else secondToken ??= token;
        }
        if (firstToken is not null) yield return (Trim(sql.Length), firstToken, secondToken);
    }

    internal static SqlSpan? CurrentStatementSpan(string sql, int caret)
    {
        SqlSpan? last = null;
        foreach (var statement in StatementSpans(sql))
        {
            if (caret <= statement.End) return statement;
            last = statement;
        }
        return last;
    }

    public static string CurrentStatement(string sql, int caret) => CurrentStatementSpan(sql, caret)?.TextIn(sql) ?? "";

    internal static SqlSpan? ErrorSpan(string document, SqlSpan statement, int oneBasedPosition)
    {
        if (oneBasedPosition <= 0) return null;
        int offset = statement.Start;
        foreach (var scalar in document.AsSpan(statement.Start, statement.End - statement.Start).EnumerateRunes())
        {
            int length = scalar.Utf16SequenceLength;
            if (--oneBasedPosition == 0) return new(offset, offset + length);
            offset += length;
        }
        return oneBasedPosition == 1 ? new(offset, offset) : null;
    }

    public static string Format(string sql)
    {
        var text = new StringBuilder(sql.Length);
        int previousEnd = 0, depth = 0;
        foreach (var token in Tokens(sql))
        {
            var gap = sql.AsSpan(previousEnd, token.Start - previousEnd);
            bool keyword = token.Kind == SqlTokenKind.Keyword;
            // PostgreSQL concatenates adjacent quoted strings across a newline.
            // Preserve existing separators and break only before top-level clauses.
            if (keyword && depth == 0 && ClauseBreaks.Contains(token.Value) && previousEnd > 0 &&
                !gap.IsEmpty && gap.IndexOfAnyExcept(' ', '\t') < 0)
                text.Append('\n');
            else
                text.Append(gap);
            text.Append(keyword ? token.Value.ToUpperInvariant() : token.Value);
            if (token.Kind == SqlTokenKind.Symbol)
            {
                if (token.Value == "(") depth++;
                else if (token.Value == ")" && depth > 0) depth--;
            }
            previousEnd = token.Start + token.Length;
        }
        return text.Append(sql.AsSpan(previousEnd)).ToString();
    }

    public static IReadOnlyList<Completion> Complete(string prefix, IEnumerable<Completion> catalog) => catalog
        .Concat(Keywords.Select(k => new Completion(k, k, "SQL")))
        .Where(c => c.Label.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) || c.Label.Contains("." + prefix, StringComparison.OrdinalIgnoreCase))
        .OrderBy(c => !c.Label.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)).ThenBy(c => c.Kind == "SQL")
        .DistinctBy(c => c.Insert).Take(30).ToList();

    internal static (SqlSpan Prefix, IReadOnlyList<Completion> Items)? CompleteAt(
        string sql, int caret, IReadOnlyList<Completion> catalog)
    {
        caret = Math.Clamp(caret, 0, sql.Length);
        var tokens = Tokens(sql);
        var token = tokens.Find(t => t.Start < caret && caret <= t.Start + t.Length);
        if (token?.Kind is SqlTokenKind.String or SqlTokenKind.Identifier or SqlTokenKind.Comment)
            return null;
        var span = new SqlSpan(token?.Kind is SqlTokenKind.Word or SqlTokenKind.Keyword ? token.Start : caret, caret);
        var prefix = span.TextIn(sql);
        int dot = tokens.FindLastIndex(t => t.Start + t.Length <= span.Start && t.Kind != SqlTokenKind.Comment);
        if (dot < 1 || tokens[dot].Value != ".")
            return (span, Complete(prefix, catalog));

        var qualifier = tokens.FindLastIndex(dot - 1, t => t.Kind != SqlTokenKind.Comment);
        var name = qualifier < 0 ? null : tokens[qualifier] switch
        {
            { Kind: SqlTokenKind.Identifier, Value: var quoted } when quoted.Length >= 2 && quoted.EndsWith('"') =>
                quoted[1..^1].Replace("\"\"", "\""),
            { Kind: SqlTokenKind.Word or SqlTokenKind.Keyword, Value: var unquoted } =>
                string.Concat(unquoted.Select(ch => char.IsAsciiLetterUpper(ch) ? char.ToLowerInvariant(ch) : ch)),
            _ => null
        };
        if (name is null)
            return (span, []);

        var members = catalog.Where(item => item.Member is not null);
        var qualified = members.Where(item => item.Member!.Qualifier == name).ToArray();
        // An unrecognized qualifier can be a SQL alias.
        var eligible = qualified.Length > 0 ? qualified : members.Where(item => item.Member!.IsColumn);
        return (span, eligible
            .Where(item => item.Member!.Name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            .Select(item => item with { Insert = item.Member!.Insert })
            .DistinctBy(item => item.Insert).Take(30).ToArray());
    }
}
