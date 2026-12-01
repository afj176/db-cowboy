using System.Globalization;
using System.Text;

namespace DbCowboy;

/// <summary>
/// The Redis command console (README, Redis console): a command line with completion from COMMAND LIST and syntax
/// help from COMMAND DOCS, run only when COMMAND INFO says the command reads. Anything the server flags as writing,
/// administrative or dangerous is refused before it is sent, as are commands that change or hold the connection.
/// Search commands (FT.*) always run on database 0, where Search indexes live.
/// </summary>
internal static class RedisConsole
{
    public const int ReplyRows = 2000;

    /// <summary>Commands that change or hold the connection; the console runs each command on its own.</summary>
    static readonly HashSet<string> ConnectionCommands = new(StringComparer.OrdinalIgnoreCase)
    {
        "SELECT", "AUTH", "HELLO", "RESET", "QUIT", "MULTI", "EXEC", "DISCARD", "WATCH", "UNWATCH", "CLIENT", "READONLY", "READWRITE", "ASKING", "MONITOR", "SYNC", "PSYNC"
    };

    public sealed record Info(string Name, IReadOnlyList<string> Flags, IReadOnlyList<string> Categories, int FirstKey, int LastKey, int Step);

    public sealed class Run
    {
        public string Line { get; set; } = "";
        public IReadOnlyList<string> Arguments { get; set; } = [];
        public Info? Command { get; set; }
        public string Refused { get; set; } = "";
        public int Database { get; set; }
        public RedisNode Reply { get; set; } = RedisNode.Nil;
        public double Milliseconds { get; set; }
        public string Help { get; set; } = "";
    }

    /// <summary>
    /// The words of a command line as redis-cli reads them: separated by spaces, with "double quotes" (and \n, \t,
    /// \", \\ and \xHH escapes inside them) or 'single quotes' keeping spaces in a word.
    /// </summary>
    public static List<string> Tokenize(string line)
    {
        var words = new List<string>();
        int i = 0;
        while (true)
        {
            while (i < line.Length && char.IsWhiteSpace(line[i])) i++;
            if (i >= line.Length) return words;
            var word = new StringBuilder();
            while (i < line.Length && !char.IsWhiteSpace(line[i]))
            {
                char c = line[i];
                if (c is '"' or '\'')
                {
                    char quote = c;
                    i++;
                    bool closed = false;
                    while (i < line.Length)
                    {
                        if (line[i] == quote) { closed = true; i++; break; }
                        if (quote == '"' && line[i] == '\\' && i + 1 < line.Length)
                        {
                            char e = line[i + 1];
                            if (e == 'x' && i + 3 < line.Length && int.TryParse(line.AsSpan(i + 2, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var hex))
                            { word.Append((char)hex); i += 4; continue; }
                            word.Append(e switch { 'n' => '\n', 'r' => '\r', 't' => '\t', 'b' => '\b', 'a' => '\a', _ => e });
                            i += 2;
                            continue;
                        }
                        if (quote == '\'' && line[i] == '\\' && i + 1 < line.Length && line[i + 1] == '\'') { word.Append('\''); i += 2; continue; }
                        word.Append(line[i++]);
                    }
                    if (!closed) throw new ArgumentException("A quoted word isn't closed.");
                    continue;
                }
                word.Append(c);
                i++;
            }
            words.Add(word.ToString());
        }
    }

    /// <summary>COMMAND INFO's reply for one command: flags, ACL categories (Redis 6+) and where its keys are.</summary>
    public static Info? ParseInfo(RedisNode reply)
    {
        var parts = reply.All;
        if (parts.Count < 6) return null;
        return new(parts[0].Value, parts[2].All.Select(f => f.Value.ToLowerInvariant()).ToList(),
            parts.Count > 6 ? parts[6].All.Select(c => c.Value.ToLowerInvariant()).ToList() : [],
            (int)parts[3].Number, (int)parts[4].Number, (int)parts[5].Number);
    }

    /// <summary>The name COMMAND INFO and DOCS know a command by: "xinfo|groups" for a container's subcommand.</summary>
    public static string LookupName(IReadOnlyList<string> arguments, IReadOnlyCollection<string> known)
    {
        if (arguments.Count == 0) return "";
        var name = arguments[0].ToLowerInvariant();
        if (arguments.Count > 1 && known.Contains(name + "|" + arguments[1].ToLowerInvariant())) return name + "|" + arguments[1].ToLowerInvariant();
        return name;
    }

    /// <summary>Why the console won't send this command, or empty when it reads.</summary>
    public static string Refusal(string shown, Info? info)
    {
        var name = shown.ToUpperInvariant();
        var top = name.Split('|')[0];
        if (ConnectionCommands.Contains(top))
            return $"{name.Replace('|', ' ')} changes or holds the connection, and the console runs each command on its own. Change the database in the connection URI.";
        if (info is null) return $"Redis doesn't know {name.Replace('|', ' ')}, or this account may not look it up (COMMAND INFO).";
        bool Has(string flag) => info.Flags.Contains(flag);
        bool In(string category) => info.Categories.Contains(category);
        name = name.Replace('|', ' ');
        if (Has("write") || In("@write")) return $"{name} writes data, and DB Cowboy only reads.";
        if (Has("admin") || In("@admin") || In("@dangerous")) return $"{name} is an administrative command (the server flags it {(Has("admin") || In("@admin") ? "admin" : "dangerous")}), and DB Cowboy only reads. The Slow log and Cluster views read what they can of it.";
        if (Has("may_replicate")) return $"{name} may write or replicate (the server flags it may_replicate), and DB Cowboy only reads.";
        if (Has("pubsub") || In("@pubsub")) return $"{name} is a Pub/Sub command; the Pub/Sub view lists channels and listens on a connection of its own.";
        if (Has("blocking") || In("@blocking")) return $"{name} can block the connection; read streams and lists in the key inspector or the Streams view.";
        // A command that touches keys must be flagged readonly; EVAL and FCALL aren't, since their scripts may write.
        if (!Has("readonly") && (info.FirstKey > 0 || Has("movablekeys")))
            return $"{name} touches keys but the server doesn't flag it readonly, so DB Cowboy doesn't send it." +
                (In("@scripting") ? " Scripts can run as reads with EVAL_RO or FCALL_RO." : "");
        return "";
    }

    /// <summary>Search commands run on database 0: indexes cover it, and FT.SEARCH from another database damages the index.</summary>
    public static bool SearchCommand(string name) => name.StartsWith("FT.", StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// Completions for the line so far: command names for the first word, a container's subcommands for the second.
    /// known holds COMMAND LIST's names in lower case ("get", "xinfo|groups").
    /// </summary>
    public static List<string> Complete(string line, IEnumerable<string> known, int limit = 12)
    {
        var words = line.TrimStart().Split(' ');
        if (words.Length == 1)
        {
            var prefix = words[0].ToLowerInvariant();
            return known.Where(n => !n.Contains('|') && n.StartsWith(prefix, StringComparison.Ordinal)).Order(StringComparer.Ordinal)
                .Take(limit).Select(n => n.ToUpperInvariant()).ToList();
        }
        if (words.Length == 2)
        {
            var container = words[0].ToLowerInvariant() + "|";
            var prefix = words[1].ToLowerInvariant();
            return known.Where(n => n.StartsWith(container + prefix, StringComparison.Ordinal) && !n.EndsWith("|help", StringComparison.Ordinal))
                .Order(StringComparer.Ordinal).Take(limit).Select(n => words[0].ToUpperInvariant() + " " + n[container.Length..].ToUpperInvariant()).ToList();
        }
        return [];
    }

    /// <summary>One COMMAND DOCS argument as redis-cli shows it: [optional], a | b for one of, "x [x ...]" when repeated.</summary>
    static string Argument(RedisNode argument)
    {
        var type = argument.Get("type").Value;
        var token = argument.Get("token").Value;
        var flags = argument.Get("flags").All.Select(f => f.Value).ToList();
        string inner = type switch
        {
            "pure-token" => token,
            "oneof" => string.Join(" | ", argument.Get("arguments").All.Select(Argument)),
            "block" => string.Join(" ", argument.Get("arguments").All.Select(Argument)),
            _ => argument.Get("display_text").Value.OrIfEmpty(argument.Get("name").Value)
        };
        if (type != "pure-token" && token.Length > 0) inner = token + " " + inner;
        if (type == "oneof" && !flags.Contains("optional")) inner = "<" + inner + ">";
        if (flags.Contains("multiple_token")) inner = $"{inner} [{inner} ...]";
        else if (flags.Contains("multiple")) inner = token.Length > 0 ? $"{inner} [{inner[(token.Length + 1)..]} ...]" : $"{inner} [{inner} ...]";
        return flags.Contains("optional") ? "[" + inner + "]" : inner;
    }

    /// <summary>
    /// Syntax help from a COMMAND DOCS reply (name, then its documentation): the usage line, the summary, and the
    /// version it arrived in.
    /// </summary>
    public static string Syntax(RedisNode docs)
    {
        var items = docs.All;
        if (items.Count < 2) return "";
        var name = items[0].Value.Replace('|', ' ').ToUpperInvariant();
        var doc = items[1];
        var usage = string.Join(" ", new[] { name }.Concat(doc.Get("arguments").All.Select(Argument)));
        var summary = doc.Get("summary").Value;
        var since = doc.Get("since").Value;
        return usage + (summary.Length > 0 ? " — " + summary : "") + (since.Length > 0 ? $" (since {since})" : "");
    }

    /// <summary>The reply as rows: one per value, nested arrays numbered 1.2.3, at most <see cref="ReplyRows"/>.</summary>
    public static List<(string Path, string Kind, string Value)> Rows(RedisNode reply)
    {
        var rows = new List<(string, string, string)>();
        void Walk(RedisNode node, string path)
        {
            if (rows.Count >= ReplyRows) return;
            if (node.Error) { rows.Add((path, "error", node.Text ?? "")); return; }
            if (node.IsNil) { rows.Add((path, "nil", "(nil)")); return; }
            if (node.Items is { } items)
            {
                if (items.Count == 0) rows.Add((path, "array", "(empty)"));
                for (int i = 0; i < items.Count; i++) Walk(items[i], path.Length == 0 ? (i + 1).ToString(CultureInfo.InvariantCulture) : $"{path}.{i + 1}");
                return;
            }
            rows.Add((path, node.Text is { } t && long.TryParse(t, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out _) ? "integer" : "text", node.Text ?? ""));
        }
        Walk(reply, "");
        return rows;
    }

    static long Count(RedisNode node) => node.Items is { } items ? 1 + items.Sum(Count) : 1;

    public static InsightReport Report(Run run)
    {
        var name = run.Arguments.Count == 0 ? "" : run.Arguments[0].ToUpperInvariant() + (run.Command?.Name.Contains('|') == true && run.Arguments.Count > 1 ? " " + run.Arguments[1].ToUpperInvariant() : "");
        var rows = run.Refused.Length > 0 ? [] : Rows(run.Reply);
        var facts = ServerFacts.Kept(
            ("Command", name),
            ("Server flags", run.Command is null ? "" : string.Join(", ", run.Command.Flags)),
            ("ACL categories", run.Command is null ? "" : string.Join(" ", run.Command.Categories)),
            ("Ran on", run.Refused.Length > 0 ? "Not sent" : $"db {run.Database}" + (SearchCommand(name) && run.Database == 0 ? " (Search indexes live in database 0)" : "")),
            ("Took", run.Refused.Length > 0 ? "" : run.Milliseconds.ToString("0.0", CultureInfo.InvariantCulture) + " ms"),
            ("Reply", run.Refused.Length > 0 ? "" : run.Reply.Error ? "Error" : run.Reply.IsNil ? "Nil" : run.Reply.Items is { } items ? $"Array of {items.Count:N0}" : "Value"));
        var caption = run.Refused.Length > 0 ? "Refused: " + run.Refused : run.Help;
        var table = ServerFacts.Table("#", "Type", "Value");
        foreach (var (path, kind, value) in rows) table.Rows.Add(path, kind, value.Length > 2000 ? value[..2000] + "…" : value);
        return new(facts, null, caption, run.Refused.Length > 0 ? [] :
        [
            new("Reply", Count(run.Reply) > ReplyRows ? $"The first {ReplyRows:N0} values of the reply." : run.Reply.Error ? "Redis returned an error." : "", table)
        ]);
    }
}
