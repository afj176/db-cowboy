namespace DbCowboy;

/// <summary>What the query editor needs from a language: its name, how to color it, and how to complete a word.</summary>
internal sealed record EditorLanguage(
    string Name,
    Func<string, List<SqlToken>> Tokens,
    Func<string, int, IReadOnlyList<Completion>, (SqlSpan Prefix, IReadOnlyList<Completion> Items)?> CompleteAt,
    Func<string, string>? Format = null)
{
    public static readonly EditorLanguage PostgreSql = new("PostgreSQL", SqlLanguage.Tokens, SqlLanguage.CompleteAt, SqlLanguage.Format);
    public static readonly EditorLanguage Aql = new("AQL", AqlLanguage.Tokens, AqlLanguage.CompleteAt);
}

/// <summary>ArangoDB Query Language lexical services: keywords, functions, strings, comments and bind parameters.</summary>
public static class AqlLanguage
{
    public static readonly HashSet<string> Keywords = new((
        "FOR IN RETURN FILTER SEARCH SORT LIMIT LET COLLECT WINDOW WITH INTO KEEP AGGREGATE COUNT OPTIONS PRUNE " +
        "GRAPH SHORTEST_PATH K_SHORTEST_PATHS K_PATHS ALL_SHORTEST_PATHS OUTBOUND INBOUND ANY ALL NONE AT LEAST " +
        "DISTINCT ASC DESC NOT AND OR LIKE TRUE FALSE NULL INSERT UPDATE REPLACE REMOVE UPSERT").Split(' '),
        StringComparer.OrdinalIgnoreCase);

    /// <summary>Built-in functions offered by completion. Matching ignores case, as AQL does.</summary>
    public static readonly string[] Functions = (
        "LENGTH COUNT SUM AVERAGE AVG MIN MAX MEDIAN PERCENTILE STDDEV VARIANCE UNIQUE SORTED FIRST LAST NTH PUSH APPEND " +
        "FLATTEN UNION UNION_DISTINCT INTERSECTION MINUS OUTERSECTION SLICE POSITION CONTAINS_ARRAY REVERSE RANGE " +
        "CONCAT CONCAT_SEPARATOR CONTAINS LOWER UPPER SUBSTRING LEFT RIGHT TRIM LTRIM RTRIM SPLIT SUBSTITUTE " +
        "REGEX_TEST REGEX_MATCHES REGEX_REPLACE LIKE FIND_FIRST FIND_LAST TOKENS JSON_STRINGIFY JSON_PARSE " +
        "TO_STRING TO_NUMBER TO_BOOL TO_ARRAY IS_NULL IS_STRING IS_NUMBER IS_BOOL IS_ARRAY IS_OBJECT TYPENAME " +
        "HAS ATTRIBUTES VALUES KEEP UNSET MERGE MERGE_RECURSIVE ZIP MATCHES DOCUMENT PARSE_IDENTIFIER " +
        "DATE_NOW DATE_ISO8601 DATE_TIMESTAMP DATE_YEAR DATE_MONTH DATE_DAY DATE_HOUR DATE_ADD DATE_SUBTRACT DATE_DIFF " +
        "DATE_FORMAT DATE_TRUNC ABS CEIL FLOOR ROUND SQRT POW LOG RAND " +
        "DISTANCE GEO_DISTANCE GEO_CONTAINS GEO_INTERSECTS GEO_POINT IS_IN_POLYGON " +
        "ANALYZER BM25 TFIDF PHRASE STARTS_WITH EXISTS NGRAM_MATCH LEVENSHTEIN_MATCH BOOST MIN_MATCH " +
        "APPROX_NEAR_COSINE APPROX_NEAR_L2 APPROX_NEAR_INNER_PRODUCT COSINE_SIMILARITY L2_DISTANCE").Split(' ');

    public static List<SqlToken> Tokens(string text)
    {
        var tokens = new List<SqlToken>();
        for (int i = 0; i < text.Length;)
        {
            if (char.IsWhiteSpace(text[i])) { i++; continue; }
            int start = i;
            var kind = SqlTokenKind.Symbol;
            if (i + 1 < text.Length && text[i] == '/' && text[i + 1] == '/')
            {
                while (i < text.Length && text[i] is not '\r' and not '\n') i++;
                kind = SqlTokenKind.Comment;
            }
            else if (i + 1 < text.Length && text[i] == '/' && text[i + 1] == '*')
            {
                int end = text.IndexOf("*/", i + 2, StringComparison.Ordinal);
                i = end < 0 ? text.Length : end + 2;
                kind = SqlTokenKind.Comment;
            }
            else if (text[i] is '\'' or '"' or '`' or '´')
            {
                char quote = text[i++];
                while (i < text.Length)
                {
                    if (text[i] == '\\') { i = Math.Min(text.Length, i + 2); continue; }
                    if (text[i++] == quote) break;
                }
                kind = quote is '`' or '´' ? SqlTokenKind.Identifier : SqlTokenKind.String;
            }
            else if (text[i] == '@')
            {
                i++;
                if (i < text.Length && text[i] == '@') i++;
                while (i < text.Length && (char.IsLetterOrDigit(text[i]) || text[i] == '_')) i++;
                kind = SqlTokenKind.Identifier;
            }
            else if (char.IsLetter(text[i]) || text[i] is '_' or '$')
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

    /// <summary>
    /// Completes the word at the caret from the catalog (collections and graphs), keywords and functions.
    /// After a dot it offers nothing: AQL documents have no fixed fields to suggest.
    /// </summary>
    internal static (SqlSpan Prefix, IReadOnlyList<Completion> Items)? CompleteAt(string text, int caret, IReadOnlyList<Completion> catalog)
    {
        caret = Math.Clamp(caret, 0, text.Length);
        var tokens = Tokens(text);
        var token = tokens.Find(t => t.Start < caret && caret <= t.Start + t.Length);
        if (token?.Kind is SqlTokenKind.String or SqlTokenKind.Identifier or SqlTokenKind.Comment) return null;
        var span = new SqlSpan(token?.Kind is SqlTokenKind.Word or SqlTokenKind.Keyword ? token.Start : caret, caret);
        int previous = tokens.FindLastIndex(t => t.Start + t.Length <= span.Start && t.Kind != SqlTokenKind.Comment);
        if (previous >= 0 && tokens[previous].Value == ".") return (span, []);
        return (span, Complete(span.TextIn(text), catalog));
    }

    public static IReadOnlyList<Completion> Complete(string prefix, IEnumerable<Completion> catalog) => catalog
        .Concat(Keywords.Select(keyword => new Completion(keyword, keyword, "AQL")))
        .Concat(Functions.Select(name => new Completion(name, name + "(", "Function")))
        .Where(item => item.Label.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
        .OrderBy(item => item.Kind is "AQL" or "Function").ThenBy(item => item.Label, StringComparer.OrdinalIgnoreCase)
        .DistinctBy(item => item.Insert).Take(30).ToList();
}
