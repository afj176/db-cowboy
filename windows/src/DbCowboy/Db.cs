using System.Data;
using System.Globalization;
using System.Text;
using Npgsql;
namespace DbCowboy;

public sealed record Relation(string Schema, string Name, string Kind, long Estimate, string? ObjectId = null) { public string Qualified => $"{Db.Q(Schema)}.{Db.Q(Name)}"; public override string ToString() => Name; }
public sealed record VectorColumn(string Schema, string Table, string Column, string Type, string TypeSchema = "public",
    int? Dimensions = null) { public string Qualified => $"{Db.Q(Schema)}.{Db.Q(Table)}"; public string CastType => $"{Db.Q(TypeSchema)}.{Db.Q(Type)}"; public override string ToString() => $"{Schema}.{Table} · {Column} ({Type})"; }
public sealed record QueryResult(DataTable Table, int Affected, bool Truncated, IReadOnlyList<DataTable>? Sets = null) { public IReadOnlyList<DataTable> Results => Sets ?? [Table]; }
public sealed partial class Db : IAsyncDisposable
{
    public Guid SessionIdentity { get; } = Guid.NewGuid();
    readonly NpgsqlDataSource source; public Profile Profile { get; }
    readonly SshTunnel? tunnel;
    /// <summary>The SSH server's host key as seen by this session's tunnel; null without a tunnel.</summary>
    public string? TunnelHostKey => tunnel?.HostKey;
    /// <summary>A session, optionally through an SSH tunnel that it then owns and closes with itself.</summary>
    public Db(Profile profile, string password, SshTunnel? tunnel = null)
    {
        Profile = profile; this.tunnel = tunnel;
        var b = new NpgsqlDataSourceBuilder(profile.ConnectionString(password, tunnel == null ? null : ("127.0.0.1", tunnel.LocalPort)));
        b.UseSslClientAuthenticationOptionsCallback(options =>
        {
            // .NET on Windows caches TLS credentials for the whole process, and a connection with no client certificate
            // can pick up the credential of an earlier connection that had one, so it would present a certificate
            // applied to a different connection. Whether sessions may resume is part of what the cache matches on,
            // so connections with a certificate are kept apart from those without by giving them a different setting.
            options.AllowTlsResume = string.IsNullOrWhiteSpace(profile.ClientCertificate);
            // Through a tunnel the socket goes to 127.0.0.1, but the certificate belongs to the real server, so TLS names and verifies that host.
            if (tunnel != null) options.TargetHost = profile.Host;
        });
        b.EnableUnmappedTypes(); source = b.Build();
    }
    /// <summary>Opens the profile's SSH tunnel when it has one, then the session over it.</summary>
    public static async Task<Db> Connect(Profile profile, string password, CancellationToken ct)
    {
        var tunnel = profile.Ssh ? await SshTunnel.Open(profile, ct) : null;
        try { return new Db(profile, password, tunnel); } catch { tunnel?.Dispose(); throw; }
    }
    public static string Q(string value) => "\"" + value.Replace("\"", "\"\"") + "\"";
    const string ManagedTransactionSettings = "SET LOCAL standard_conforming_strings = on; SET LOCAL statement_timeout = '60s'; SET LOCAL lock_timeout = '5s'";
    public async Task<string> Test(CancellationToken ct) { await using var c = await source.OpenConnectionAsync(ct); return c.PostgreSqlVersion.ToString(); }
    public Task<QueryResult> Query(string sql, CancellationToken ct, bool? readOnly = null, params (string Name, object Value)[] args) =>
        QueryStatements([sql], ct, readOnly ?? Profile.ReadOnly, args, null);

    internal Task<QueryResult> QueryEditor(IReadOnlyList<string> statements, CancellationToken ct, bool readOnly, Action<int> recordFailure) =>
        QueryStatements(statements, ct, readOnly, [], recordFailure);

    async Task<QueryResult> QueryStatements(IReadOnlyList<string> statements, CancellationToken ct, bool readOnlyRun,
        (string Name, object Value)[] args, Action<int>? recordFailure)
    {
        foreach (var sql in statements) SqlLanguage.ValidateManagedBatch(sql);
        await using var c = await source.OpenConnectionAsync(ct); await using var tx = await c.BeginTransactionAsync(ct);
        // Acquire a snapshot before user SQL so PostgreSQL keeps the current transaction read-only.
        var setupSql = readOnlyRun
            ? $"SET TRANSACTION READ ONLY; {ManagedTransactionSettings}; SELECT pg_catalog.pg_current_snapshot()"
            : ManagedTransactionSettings;
        await using (var setup = new NpgsqlCommand(setupSql, c, tx))
            await setup.ExecuteNonQueryAsync(ct);
        var table = new DataTable(); var sets = new List<DataTable>(); bool truncated = false; int affected = 0; int resultNumber = 0;
        for (int index = 0; index < statements.Count; index++)
        {
            await using var command = new NpgsqlCommand(statements[index], c, tx) { AllResultTypesAreUnknown = true };
            foreach (var argument in args) command.Parameters.AddWithValue(argument.Name, argument.Value);
            try
            {
                await using var reader = await command.ExecuteReaderAsync(ct);
                do
                {
                    var current = new DataTable("Result " + ++resultNumber);
                    for (int i = 0; i < reader.FieldCount; i++)
                    {
                        string original = reader.GetName(i), name = original;
                        int suffix = 1;
                        while (current.Columns.Contains(name)) name = original + "_" + suffix++;
                        current.Columns.Add(name, typeof(string));
                    }
                    int rows = 0;
                    while (await reader.ReadAsync(ct))
                    {
                        if (rows++ >= 2000) { truncated = true; continue; }
                        var values = new object[reader.FieldCount];
                        for (int i = 0; i < values.Length; i++) values[i] = reader.IsDBNull(i) ? DBNull.Value : reader.GetString(i);
                        current.Rows.Add(values);
                    }
                    if (current.Columns.Count == 0) continue;
                    table = current;
                    sets.Add(current);
                    if (sets.Count > 25) throw new InvalidOperationException("Run at most 25 result-producing statements at once.");
                } while (await reader.NextResultAsync(ct));
                affected += Math.Max(0, reader.RecordsAffected);
            }
            catch (PostgresException)
            {
                recordFailure?.Invoke(index);
                throw;
            }
        }
        if (readOnlyRun) await tx.CommitAsync(ct);
        else await CommitWrite(tx, ct);
        return new(table, affected, truncated, sets);
    }

    static Task CommitWrite(NpgsqlTransaction transaction, CancellationToken ct)
    {
        ct.ThrowIfCancellationRequested();
        // Wait for COMMIT once it is sent so cancellation cannot conceal a committed write.
        return transaction.CommitAsync(CancellationToken.None);
    }
    const string ReadableRelationSql = """
            SELECT n.nspname, c.relname, c.relkind, c.reltuples::bigint, c.oid::text
            FROM pg_catalog.pg_class c
            JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
            WHERE c.relkind IN ('r', 'p', 'v', 'm', 'f') AND left(n.nspname, 3) <> 'pg_'
              AND n.nspname <> 'information_schema' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
              AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))
            """;

    static Relation ReadRelation(DataRow row) => new((string)row[0], (string)row[1], (string)row[2],
        long.Parse((string)row[3]), (string)row[4]);

    public async Task<List<Relation>> Relations(CancellationToken ct)
    {
        var result = await Query(ReadableRelationSql + "\nORDER BY 1, 2", ct, true);
        return result.Table.Rows.Cast<DataRow>().Select(ReadRelation).ToList();
    }

    internal async Task<Relation?> FindReadableRelation(string schema, string name, CancellationToken ct)
    {
        var result = await Query(ReadableRelationSql + "\nAND n.nspname = @schema AND c.relname = @name",
            ct, true, ("schema", schema), ("name", name));
        return result.Table.Rows.Count == 1 ? ReadRelation(result.Table.Rows[0]) : null;
    }
    const string ReadableVectorCatalogue = """
        FROM pg_catalog.pg_extension e
        JOIN pg_catalog.pg_type t ON t.typnamespace = e.extnamespace AND t.typname IN ('vector', 'halfvec')
        JOIN pg_catalog.pg_attribute a ON a.atttypid = t.oid AND a.attnum > 0 AND NOT a.attisdropped
        JOIN pg_catalog.pg_class c ON c.oid = a.attrelid
        JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        JOIN pg_catalog.pg_namespace tn ON tn.oid = t.typnamespace
        WHERE e.extname = 'vector' AND c.relkind IN ('r', 'p', 'm', 'v', 'f')
          AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
          AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
          AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
        """;

    public async Task<List<VectorColumn>> Vectors(CancellationToken ct)
    {
        var result = await Query("SELECT n.nspname, c.relname, a.attname, t.typname, tn.nspname, NULLIF(a.atttypmod, -1)\n" +
            ReadableVectorCatalogue + "\nORDER BY 1, 2, 3", ct, true);
        return result.Table.Rows.Cast<DataRow>().Select(row =>
            new VectorColumn((string)row[0], (string)row[1], (string)row[2], (string)row[3], (string)row[4],
                row.IsNull(5) ? null : int.Parse((string)row[5], CultureInfo.InvariantCulture))).ToList();
    }
    public async ValueTask DisposeAsync() { await source.DisposeAsync(); tunnel?.Dispose(); }
    public static void Csv(DataTable table, string path)
    {
        using var writer = new StreamWriter(path, false, new UTF8Encoding(true));
        WriteCsv(table, writer);
    }

    internal static string CsvText(DataTable table)
    {
        using var writer = new StringWriter(CultureInfo.InvariantCulture);
        WriteCsv(table, writer);
        return writer.ToString();
    }

    static void WriteCsv(DataTable table, TextWriter writer)
    {
        static string Escape(object? value)
        {
            var text = value == DBNull.Value ? "" : Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
            // Text that a spreadsheet would run as a formula gets a leading apostrophe (OWASP CSV injection).
            // Numbers, including negative ones, are left exactly as stored.
            if (value is string && text.Length > 0 && "=+-@\t\r".Contains(text[0]) &&
                !decimal.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out _))
                text = "'" + text;
            return "\"" + text.Replace("\"", "\"\"") + "\"";
        }
        writer.WriteLine(string.Join(",", table.Columns.Cast<DataColumn>().Select(column => Escape(column.ColumnName))));
        foreach (DataRow row in table.Rows) writer.WriteLine(string.Join(",", row.ItemArray.Select(Escape)));
    }
}

