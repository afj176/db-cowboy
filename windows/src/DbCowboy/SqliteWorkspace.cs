using System.Data;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;
using Microsoft.Data.Sqlite;
using SQLitePCL;
using static SQLitePCL.raw;

namespace DbCowboy;

internal sealed class SqliteWorkspace
{
    public const int PageSize = 100;
    internal sealed record Relation(string Name, string Kind, string Definition)
    {
        public override string ToString() => $"{Name} · {Kind}";
    }

    internal sealed record Overview(string SQLiteVersion, string JournalMode, long FileBytes, IReadOnlyList<Relation> Relations);
    internal sealed record Result(DataTable Table, bool MoreRows);
    sealed class Authorization { public bool Denied; }
    public string FilePath { get; }
    readonly string openedPath;
    readonly (uint Volume, uint High, uint Low) openedIdentity;

    public SqliteWorkspace(string path)
    {
        FilePath = Path.GetFullPath(path);
        if (!File.Exists(FilePath)) throw new ArgumentException("Choose an existing SQLite database file.");
        openedPath = File.ResolveLinkTarget(FilePath, returnFinalTarget: true)?.FullName ?? FilePath;
        openedIdentity = Identity(FilePath);
    }

    public bool ProtectsExportDestination(string destination)
    {
        var fullDestination = Path.GetFullPath(destination);
        var targetIdentity = File.Exists(fullDestination) ? Identity(fullDestination) : ((uint, uint, uint)?)null;
        if (targetIdentity == openedIdentity) return true;
        foreach (var suffix in new[] { "", "-wal", "-shm", "-journal" })
        {
            if (string.Equals(FilePath + suffix, fullDestination, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(openedPath + suffix, fullDestination, StringComparison.OrdinalIgnoreCase) ||
                (targetIdentity.HasValue && File.Exists(openedPath + suffix) && Identity(openedPath + suffix) == targetIdentity.Value))
                return true;
        }
        return false;
    }

    void RequireOriginalFile()
    {
        if (!File.Exists(FilePath) || Identity(FilePath) != openedIdentity)
            throw new InvalidOperationException("The SQLite file changed on disk. Reopen it to continue.");
    }

    static (uint Volume, uint High, uint Low) Identity(string path)
    {
        using var handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        if (!GetFileInformationByHandle(handle, out var information))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        return (information.Volume, information.IndexHigh, information.IndexLow);
    }

    [StructLayout(LayoutKind.Sequential)]
    struct FileInformation
    {
        public uint Attributes, CreatedLow, CreatedHigh, AccessLow, AccessHigh, WriteLow, WriteHigh, Volume,
            SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    static extern bool GetFileInformationByHandle(SafeFileHandle handle, out FileInformation information);

    public Overview Discover(CancellationToken token) => Read(token, database =>
    {
        var relations = new List<Relation>();
        using (var command = Command(database,
            """
            SELECT name, type, coalesce(sql, '')
            FROM main.sqlite_schema
            WHERE type IN ('table', 'view') AND substr(name, 1, 7) <> 'sqlite_'
            ORDER BY name COLLATE NOCASE, name
            """))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) relations.Add(new Relation(rows.GetString(0), rows.GetString(1), rows.GetString(2)));
        using var journal = Command(database, "PRAGMA main.journal_mode");
        return new Overview(database.ServerVersion, (string?)journal.ExecuteScalar() ?? "", new FileInfo(FilePath).Length, relations);
    });

    public Result Browse(Relation relation, int page, CancellationToken token) => Read(token, database =>
    {
        if (page < 0) throw new ArgumentOutOfRangeException(nameof(page));
        var columns = ReadStructure(database, relation.Name);
        var keys = columns.Rows.Cast<DataRow>().Where(row => ((long)row["PK"]) > 0)
            .OrderBy(row => (long)row["PK"]).Select(row => Identifier((string)row["Column"])).ToArray();
        var order = keys.Length == 0 ? "" : $" ORDER BY {string.Join(", ", keys)}";
        using var command = Command(database, $"SELECT * FROM main.{Identifier(relation.Name)}{order} LIMIT $limit OFFSET $offset");
        command.Parameters.AddWithValue("$limit", PageSize + 1);
        command.Parameters.AddWithValue("$offset", (long)page * PageSize);
        return Materialize(command, PageSize);
    });

    public DataTable Structure(Relation relation, CancellationToken token) =>
        Read(token, database => ReadStructure(database, relation.Name));

    public Result Indexes(Relation relation, CancellationToken token) => Read(token, database =>
    {
        var table = MetadataTable("Index", "Position", "Column or expression", "Order", "Collation", "Unique", "Origin", "Partial");
        using var transaction = database.BeginTransaction(deferred: true);
        using var list = Command(database, $"PRAGMA main.index_list({Identifier(relation.Name)})");
        list.Transaction = transaction;
        using var indexes = list.ExecuteReader();
        while (indexes.Read())
        {
            token.ThrowIfCancellationRequested();
            var name = indexes.GetString(1);
            var origin = indexes.GetString(3) switch { "pk" => "Primary key", "u" => "Unique constraint", _ => "Explicit" };
            using var terms = Command(database, $"PRAGMA main.index_xinfo({Identifier(name)})");
            terms.Transaction = transaction;
            using var columns = terms.ExecuteReader();
            while (columns.Read())
            {
                if (!columns.GetBoolean(5)) continue;
                if (table.Rows.Count == 2000) return new Result(table, true);
                var term = columns.IsDBNull(2) ? (columns.GetInt32(1) == -1 ? "(rowid)" : "(expression)") : columns.GetString(2);
                table.Rows.Add(name, columns.GetInt32(0) + 1, term, columns.GetBoolean(3) ? "DESC" : "ASC",
                    columns.IsDBNull(4) ? DBNull.Value : columns.GetString(4), indexes.GetBoolean(2) ? "Yes" : "No", origin,
                    indexes.GetBoolean(4) ? "Yes" : "No");
            }
        }
        return new Result(table, false);
    });

    public Result ForeignKeys(Relation relation, CancellationToken token) => Read(token, database =>
    {
        var table = MetadataTable("Constraint", "Position", "Column", "Target table", "Target column", "On update", "On delete");
        using var command = Command(database, $"PRAGMA main.foreign_key_list({Identifier(relation.Name)})");
        using var rows = command.ExecuteReader();
        while (rows.Read())
        {
            if (table.Rows.Count == 2000) return new Result(table, true);
            table.Rows.Add(rows.GetInt32(0), rows.GetInt32(1) + 1, rows.GetString(3), rows.GetString(2),
                rows.IsDBNull(4) ? "(parent primary key)" : rows.GetString(4), rows.GetString(5), rows.GetString(6));
        }
        return new Result(table, false);
    });

    static DataTable MetadataTable(params string[] columns)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        foreach (var name in columns) table.Columns.Add(name, typeof(string));
        return table;
    }

    public Result CheckIntegrity(CancellationToken token) => Read(token, database =>
    {
        using var command = Command(database, "PRAGMA main.integrity_check(21)");
        var result = Materialize(command, 20);
        if (result.Table.Rows.Count == 0) throw new InvalidOperationException("SQLite returned no integrity result.");
        return result;
    });

    /// <summary>Pages per table and index from dbstat, plus the file's page totals (README, SQLite space).</summary>
    public SqliteSpace.Measure Space(CancellationToken token) => Read(token, database =>
    {
        // The read transaction holds a shared lock from the first read, so no writer commits while pages are counted.
        using var transaction = database.BeginTransaction(deferred: true);
        SqliteCommand Run(string sql) { var command = Command(database, sql); command.Transaction = transaction; return command; }
        long Pragma(string name) { using var command = Run($"PRAGMA main.{name}"); return Convert.ToInt64(command.ExecuteScalar() ?? 0L, CultureInfo.InvariantCulture); }
        var owners = new Dictionary<string, (string Kind, string Table)>(StringComparer.Ordinal)
        {
            ["sqlite_schema"] = ("internal", ""), ["sqlite_master"] = ("internal", "")
        };
        var roots = new Dictionary<long, string> { [1] = "sqlite_schema" };
        using (var command = Run("SELECT name, type, tbl_name, rootpage FROM main.sqlite_schema WHERE type IN ('table', 'index')"))
        using (var rows = command.ExecuteReader())
            while (rows.Read())
            {
                var name = rows.GetString(0);
                var kind = name.StartsWith("sqlite_", StringComparison.Ordinal) && rows.GetString(1) == "table" ? "internal" : rows.GetString(1);
                owners[name] = (kind, kind == "internal" ? "" : rows.GetString(2));
                if (!rows.IsDBNull(3) && rows.GetInt64(3) > 0) roots[rows.GetInt64(3)] = name;
            }
        long pageSize = Pragma("page_size"), pageCount = Pragma("page_count"), free = Pragma("freelist_count");
        string journal;
        using (var command = Run("PRAGMA main.journal_mode")) journal = (string?)command.ExecuteScalar() ?? "";
        var items = new List<SqliteSpace.Item>();
        bool measured = true;
        string reason = "";
        try
        {
            using var command = Run(SqliteSpace.DbstatQuery);
            using var rows = command.ExecuteReader();
            while (rows.Read())
            {
                token.ThrowIfCancellationRequested();
                var name = rows.GetString(0);
                var (kind, owner) = owners.TryGetValue(name, out var known) ? known : ("internal", "");
                items.Add(new(name, kind, owner, rows.GetInt64(1), rows.GetInt64(2), rows.GetInt64(3), rows.GetInt64(4)));
            }
        }
        catch (SqliteException ex) when (ex.Message.Contains("no such table", StringComparison.OrdinalIgnoreCase))
        {
            // No dbstat in this build (the bundled Windows SQLite leaves it out): count each b-tree's pages from the
            // file itself, unless a write-ahead log still holds pages the file doesn't have yet.
            items.Clear();
            var wal = new FileInfo(FilePath + "-wal");
            if (wal.Exists && wal.Length > 0)
            {
                measured = false;
                reason = "The write-ahead log holds changes the file doesn't have yet, so per-table sizes can't be counted until it is checkpointed. File totals are shown.";
            }
            else
            {
                using var file = new FileStream(FilePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                var header = new byte[100];
                file.ReadExactly(header);
                var counted = SqliteSpace.WalkPages(file, pageSize, header[20], roots.Keys, pageCount, token);
                foreach (var (root, name) in roots)
                {
                    var (kind, owner) = owners.TryGetValue(name, out var known) ? known : ("internal", "");
                    var (pages, unused, payload) = counted[root];
                    items.Add(new(name, kind, owner, pages, pages * pageSize, unused, payload));
                }
            }
        }
        return new SqliteSpace.Measure(pageSize, pageCount, free, SqliteSpace.AutoVacuumName(Pragma("auto_vacuum")), journal,
            new FileInfo(FilePath).Length, measured, items, reason);
    });

    /// <summary>The build's features, the file's settings and virtual tables, and the quick and foreign-key checks (README, SQLite capabilities).</summary>
    public SqliteCapabilities.Reading Capabilities(CancellationToken token) => Read(token, database =>
    {
        var reading = new SqliteCapabilities.Reading { Version = database.ServerVersion };
        using (var command = Command(database, "PRAGMA compile_options"))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) reading.Options.Add(rows.GetString(0));
        foreach (var name in SqliteCapabilities.SettingNames)
        {
            using var command = Command(database, $"PRAGMA main.{name}");
            reading.Settings[name] = Convert.ToString(command.ExecuteScalar(), CultureInfo.InvariantCulture) ?? "";
        }
        using (var command = Command(database, "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name"))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) reading.VirtualTables.Add(new(rows.GetString(0), SqliteCapabilities.ModuleOf(rows.GetString(1))));
        using (var command = Command(database, "PRAGMA main.quick_check(20)"))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) reading.QuickCheck.Add(rows.GetString(0));
        using (var command = Command(database, "PRAGMA main.foreign_key_check"))
        using (var rows = command.ExecuteReader())
            while (rows.Read() && reading.ForeignKeyProblems.Count < 200)
                reading.ForeignKeyProblems.Add((rows.GetString(0), rows.IsDBNull(1) ? "" : Convert.ToString(rows.GetValue(1), CultureInfo.InvariantCulture) ?? "",
                    rows.GetString(2), Convert.ToString(rows.GetValue(3), CultureInfo.InvariantCulture) ?? ""));
        return reading;
    });

    /// <summary>The file's full-text tables and whether this build has FTS5 (README, SQLite search).</summary>
    public SqliteSearch.Reading SearchTables(CancellationToken token) => Read(token, database =>
    {
        var reading = new SqliteSearch.Reading();
        using (var command = Command(database, "PRAGMA compile_options"))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) reading.Fts5 |= rows.GetString(0) == "ENABLE_FTS5";
        var found = new List<(string Name, string Sql)>();
        using (var command = Command(database, "SELECT name, sql FROM main.sqlite_schema WHERE type = 'table' AND sql LIKE 'CREATE VIRTUAL TABLE%' ORDER BY name"))
        using (var rows = command.ExecuteReader())
            while (rows.Read()) found.Add((rows.GetString(0), rows.GetString(1)));
        foreach (var (name, sql) in found)
        {
            var module = SqliteCapabilities.ModuleOf(sql);
            if (module is not ("fts5" or "fts4" or "fts3")) continue;
            var columns = new List<string>();
            long count = -1;
            try
            {
                columns = SearchColumns(database, name);
                using var command = Command(database, $"SELECT count(*) FROM main.{Identifier(name)}");
                count = Convert.ToInt64(command.ExecuteScalar(), CultureInfo.InvariantCulture);
            }
            catch (SqliteException) when (!token.IsCancellationRequested) { }
            reading.Tables.Add(new(name, module, columns, SqliteSearch.Option(sql, "tokenize") ?? (module == "fts5" ? "unicode61" : "simple"),
                SqliteSearch.Option(sql, "content"), count));
        }
        return reading;
    });

    static List<string> SearchColumns(SqliteConnection database, string table)
    {
        var columns = new List<string>();
        using var command = Command(database, $"PRAGMA main.table_info({Identifier(table)})");
        using var rows = command.ExecuteReader();
        while (rows.Read()) columns.Add(rows.GetString(1));
        return columns;
    }

    /// <summary>
    /// An FTS5 MATCH query on one table, best match first by bm25, with snippet() marking the matched terms in
    /// brackets (README, SQLite search). The query text is bound, never spliced into the SQL.
    /// </summary>
    public SearchHits.Search FullText(string table, string query, int limit, CancellationToken token) => Read(token, database =>
    {
        if (string.IsNullOrWhiteSpace(query) || query.Contains('\0')) throw new ArgumentException("Enter what to search for.");
        var columns = SearchColumns(database, table);
        if (columns.Count == 0) throw new ArgumentException($"{table} isn't a full-text table in this file.");
        var id = Identifier(table);
        var shown = columns.Take(4).ToList();
        var watch = System.Diagnostics.Stopwatch.StartNew();
        using var command = Command(database,
            $"SELECT rowid, bm25({id}), snippet({id}, -1, '[', ']', '…', 12){string.Concat(shown.Select(c => ", " + Identifier(c)))} " +
            $"FROM main.{id} WHERE {id} MATCH $query ORDER BY rank LIMIT {Math.Clamp(limit, 1, 200)}");
        command.Parameters.AddWithValue("$query", query);
        var hits = new List<SearchHits.Hit>();
        try
        {
            using var rows = command.ExecuteReader();
            while (rows.Read())
            {
                var rowid = Convert.ToString(rows.GetValue(0), CultureInfo.InvariantCulture) ?? "";
                var fields = new List<(string, string)>();
                for (int i = 0; i < shown.Count; i++)
                {
                    var value = rows.IsDBNull(3 + i) ? "" : Convert.ToString(rows.GetValue(3 + i), CultureInfo.InvariantCulture) ?? "";
                    fields.Add((shown[i], value.Length > 160 ? value[..160] + "…" : value));
                }
                var first = fields.Select(f => f.Item2).FirstOrDefault(v => v.Length > 0) ?? "";
                var label = first.Length == 0 ? $"rowid {rowid}" : first.Length > 48 ? first[..48] + "…" : first;
                hits.Add(new(label, rows.GetDouble(1), rows.IsDBNull(2) ? "" : SqliteSearch.Marked(rows.GetString(2)), fields, rowid));
            }
        }
        catch (SqliteException error) when (!token.IsCancellationRequested && error.SqliteErrorCode == 1)
        {
            throw new ArgumentException($"SQLite couldn't read that search: {error.Message.Replace("SQLite Error 1: ", "")}");
        }
        return new SearchHits.Search("Text", table, query, "bm25", true, hits, watch.Elapsed.TotalMilliseconds);
    });

    public Result Query(string sql, bool explain, CancellationToken token) => Read(token, database =>
    {
        if (string.IsNullOrWhiteSpace(sql) || sql.Contains('\0'))
            throw new ArgumentException("Enter one SQLite SELECT statement.");
        if (Encoding.UTF8.GetByteCount(sql) > 128 * 1024)
            throw new ArgumentException("SQLite query text exceeds 128 KB.");
        var authorization = new Authorization();
        if (sqlite3_set_authorizer(database.Handle!, (strdelegate_authorizer)AuthorizeRead, authorization) != SQLITE_OK)
            throw new InvalidOperationException("Could not enable SQLite read-only query restrictions.");
        var statement = explain ? $"EXPLAIN QUERY PLAN {sql}" : sql;
        try
        {
            RequireSingleStatement(database.Handle!, statement);
            using var command = Command(database, statement);
            return Materialize(command, 200);
        }
        catch (SqliteException) when (authorization.Denied)
        {
            throw new ArgumentException("The read-only SQLite workspace allows SELECT and EXPLAIN. Write and configuration commands are disabled.");
        }
    });

    static int AuthorizeRead(object context, int action, string first, string second, string database, string origin)
    {
        if (action is SQLITE_SELECT or SQLITE_READ or SQLITE_RECURSIVE ||
            (action == SQLITE_FUNCTION && !string.Equals(second, "load_extension", StringComparison.OrdinalIgnoreCase)))
            return SQLITE_OK;
        ((Authorization)context).Denied = true;
        return SQLITE_DENY;
    }

    static void RequireSingleStatement(sqlite3 handle, string text)
    {
        var result = sqlite3_prepare_v2(handle, Encoding.UTF8.GetBytes(text), out var statement, out var tail);
        using (statement)
        {
            SqliteException.ThrowExceptionForRC(result, handle);
            if (statement is null || statement.IsInvalid || sqlite3_stmt_readonly(statement) == 0)
                throw new ArgumentException("Enter one SQLite SELECT statement.");
        }
        if (!tail.IsEmpty)
        {
            var next = sqlite3_prepare_v2(handle, tail, out var extra);
            using (extra)
            {
                if (next != SQLITE_OK || extra is { IsInvalid: false })
                    throw new ArgumentException("Run one SQLite statement at a time.");
            }
        }
    }

    static DataTable ReadStructure(SqliteConnection database, string relation)
    {
        using var command = Command(database, $"PRAGMA main.table_xinfo({Identifier(relation)})");
        using var reader = command.ExecuteReader();
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        table.Columns.Add("Column", typeof(string));
        table.Columns.Add("Declared type", typeof(string));
        table.Columns.Add("NOT NULL", typeof(bool));
        table.Columns.Add("Default", typeof(string));
        table.Columns.Add("PK", typeof(long));
        table.Columns.Add("Storage", typeof(string));
        while (reader.Read())
        {
            var storage = reader.GetInt32(6) switch { 1 => "Hidden", 2 => "Virtual generated", 3 => "Stored generated", _ => "Stored" };
            table.Rows.Add(reader.GetString(1), reader.GetString(2), reader.GetBoolean(3),
                reader.IsDBNull(4) ? DBNull.Value : reader.GetString(4), reader.GetInt64(5), storage);
        }
        return table;
    }

    static Result Materialize(SqliteCommand command, int maximum)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        using var reader = command.ExecuteReader();
        var aliases = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        for (int column = 0; column < reader.FieldCount; column++)
        {
            var title = reader.GetName(column);
            if (title.Length == 0) title = $"Column {column + 1}";
            var name = title;
            for (int suffix = 2; !aliases.Add(name); suffix++) name = $"{title} ({suffix})";
            table.Columns.Add(name, typeof(string));
        }

        while (reader.Read())
        {
            if (table.Rows.Count == maximum) return new Result(table, true);
            var values = new object[reader.FieldCount];
            for (var column = 0; column < values.Length; column++)
            {
                if (reader.IsDBNull(column)) values[column] = DBNull.Value;
                else if (reader.GetFieldType(column) == typeof(byte[]))
                {
                    var bytes = sqlite3_column_blob(reader.Handle!, column);
                    var preview = bytes[..Math.Min(bytes.Length, 32)];
                    values[column] = $"X'{Convert.ToHexString(preview)}'{(bytes.Length > preview.Length ? "…" : "")} · {bytes.Length} bytes";
                }
                else if (Convert.ToString(reader.GetValue(column), CultureInfo.InvariantCulture) is { } value)
                {
                    var length = Math.Min(value.Length, 800);
                    if (length < value.Length && char.IsHighSurrogate(value[length - 1])) length--;
                    values[column] = value.Length == length ? value : $"{value[..length]}…";
                }
                else values[column] = "";
            }
            table.Rows.Add(values);
        }
        return new Result(table, false);
    }

    T Read<T>(CancellationToken token, Func<SqliteConnection, T> read)
    {
        token.ThrowIfCancellationRequested();
        RequireOriginalFile();
        using var database = new SqliteConnection(new SqliteConnectionStringBuilder
        {
            DataSource = FilePath,
            Mode = SqliteOpenMode.ReadOnly,
            Cache = SqliteCacheMode.Private,
            Pooling = false,
            DefaultTimeout = 5
        }.ToString());
        database.Open();
        RequireOriginalFile();
        using (var setup = Command(database, "PRAGMA trusted_schema=OFF; PRAGMA query_only=ON"))
            setup.ExecuteNonQuery();
        sqlite3_limit(database.Handle!, SQLITE_LIMIT_LENGTH, 16 * 1024 * 1024);
        sqlite3_progress_handler(database.Handle!, 2_000, _ => token.IsCancellationRequested ? 1 : 0, null!);
        try
        {
            var result = read(database);
            token.ThrowIfCancellationRequested();
            return result;
        }
        catch (SqliteException) when (token.IsCancellationRequested)
        {
            throw new OperationCanceledException(token);
        }
    }

    static SqliteCommand Command(SqliteConnection connection, string sql)
    {
        var command = connection.CreateCommand();
        command.CommandText = sql;
        return command;
    }

    static string Identifier(string name) => $"\"{name.Replace("\"", "\"\"")}\"";
}
