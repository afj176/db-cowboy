using System.Data;
using System.Globalization;
using Npgsql;

namespace DbCowboy;

public sealed record DatabaseOverview(string Database, string Size, string Version, int Tables, int VectorColumns, int Extensions);

internal enum ExtensionOperation { Install, Update, Remove }

internal sealed record ExtensionPlan(ExtensionOperation Action, ExtensionState Target, IReadOnlyList<string> Missing, string Sql)
{
    public bool Matches(ExtensionPlan? other) => other is not null && Action == other.Action && Sql == other.Sql &&
        Target.Name == other.Target.Name && Target.InstalledVersion == other.Target.InstalledVersion &&
        Target.DefaultVersion == other.Target.DefaultVersion && Target.Schema == other.Target.Schema &&
        Target.Requires.SequenceEqual(other.Target.Requires) && Missing.SequenceEqual(other.Missing);
}

internal sealed class ExtensionPlanChangedException() : InvalidOperationException("Extension state changed. Review the current inventory before applying a change.");

internal sealed class ExtensionChangeMode
{
    Guid? approvedSession;

    public bool IsEnabled(Guid? session) => session.HasValue && approvedSession == session;

    public void Set(bool enabled, Guid? eligibleSession) => approvedSession = enabled ? eligibleSession : null;

    public void KeepFor(Guid? eligibleSession)
    {
        if (approvedSession != eligibleSession) approvedSession = null;
    }
}

public sealed partial class Db
{
    internal async Task<(List<Relation> Relations, List<Completion> Completions, List<ForeignKeyInfo> ForeignKeys,
        List<VectorColumn> Vectors, List<ExtensionState> Extensions)> ReadWorkspaceSchema(CancellationToken ct)
    {
        var relations = await Relations(ct);
        var completions = await Completions(ct);
        var foreignKeys = await ForeignKeys(ct);
        var vectors = await Vectors(ct);
        var extensions = await Extensions(ct);
        ct.ThrowIfCancellationRequested();
        return (relations, completions, foreignKeys, vectors, extensions);
    }

    /// <summary>Every extension the server can install plus any installed without a control file entry.</summary>
    public async Task<List<ExtensionState>> Extensions(CancellationToken ct)
    {
        await using var connection = await source.OpenConnectionAsync(ct);
        await using var transaction = await connection.BeginTransactionAsync(ct);
        await using (var setup = new NpgsqlCommand($"SET TRANSACTION READ ONLY; {ManagedTransactionSettings}", connection, transaction))
            await setup.ExecuteNonQueryAsync(ct);
        var result = await ReadExtensionInventory(connection, transaction, ct);
        await transaction.CommitAsync(ct);
        return PgExtensions.Merge(result);
    }

    static async Task<List<ExtensionState>> ReadExtensionInventory(NpgsqlConnection connection, NpgsqlTransaction transaction, CancellationToken ct)
    {
        const string sql = """
            SELECT coalesce(a.name, e.extname), a.default_version, e.extversion, n.nspname, coalesce(a.comment, ''),
                   coalesce((SELECT v.requires::pg_catalog.text[] FROM pg_catalog.pg_available_extension_versions v
                             WHERE v.name = a.name AND v.version = a.default_version), ARRAY[]::pg_catalog.text[])
            FROM pg_catalog.pg_available_extensions a
            FULL JOIN pg_catalog.pg_extension e ON e.extname = a.name
            LEFT JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
            ORDER BY 1
            """;
        var entries = new List<ExtensionState>();
        await using var command = new NpgsqlCommand(sql, connection, transaction);
        await using var reader = await command.ExecuteReaderAsync(ct);
        string? Optional(int column) => reader.IsDBNull(column) ? null : reader.GetString(column);
        while (await reader.ReadAsync(ct))
        {
            var name = reader.GetString(0);
            entries.Add(new ExtensionState(name, Optional(1), Optional(2), Optional(3), reader.GetString(4), PgExtensions.Guide(name))
            {
                Requires = reader.GetFieldValue<string[]>(5).Order(StringComparer.Ordinal).ToArray()
            });
        }
        return entries;
    }

    internal static ExtensionPlan? PlanExtension(ExtensionOperation action, string name, IReadOnlyList<ExtensionState> inventory)
    {
        var target = inventory.FirstOrDefault(entry => entry.Name == name);
        if (target is null) return null;
        var missing = action == ExtensionOperation.Install
            ? target.Requires.Where(requirement => !inventory.Any(entry => entry.Installed && entry.Name == requirement)).ToArray()
            : [];
        string? version = target.DefaultVersion is { } available ? "'" + available.Replace("'", "''") + "'" : null;
        var identifier = Q(target.Name);
        var sql = action switch
        {
            ExtensionOperation.Install when !target.Installed && version is not null =>
                $"CREATE EXTENSION {identifier} VERSION {version}" + (missing.Length == 0 ? "" : " CASCADE"),
            ExtensionOperation.Update when target.Outdated => $"ALTER EXTENSION {identifier} UPDATE TO {version}",
            ExtensionOperation.Remove when target.Installed && target.Name != "plpgsql" => $"DROP EXTENSION {identifier} RESTRICT",
            _ => null
        };
        return sql is null ? null : new ExtensionPlan(action, target, missing, sql);
    }

    internal async Task ApplyExtension(ExtensionPlan plan, CancellationToken ct)
    {
        await using var connection = await source.OpenConnectionAsync(ct);
        await using var transaction = await connection.BeginTransactionAsync(ct);
        await using (var setup = new NpgsqlCommand(ManagedTransactionSettings, connection, transaction))
            await setup.ExecuteNonQueryAsync(ct);
        var inventory = await ReadExtensionInventory(connection, transaction, ct);
        if (!plan.Matches(PlanExtension(plan.Action, plan.Target.Name, inventory))) throw new ExtensionPlanChangedException();
        await using (var command = new NpgsqlCommand(plan.Sql, connection, transaction))
            await command.ExecuteNonQueryAsync(ct);
        try { await CommitWrite(transaction, ct); }
        catch (NpgsqlException error) when (connection.State != ConnectionState.Open)
        {
            throw new InvalidOperationException("Commit outcome unknown. Refresh the extension inventory before retrying.", error);
        }
    }

    /// <summary>Configuration parameters registered under the extension's prefixes.</summary>
    public async Task<List<ExtensionSetting>> ExtensionSettings(string extension, CancellationToken ct)
    {
        // Underscore is a LIKE wildcard; escape it so "pg_cron" does not match unrelated names.
        var patterns = PgExtensions.SettingPrefixes(extension).Select(p => p.Replace("_", "\\_") + ".%").ToArray();
        string initialize = "";
        if (extension == "vector")
        {
            var type = await Query("""
                SELECT n.nspname FROM pg_catalog.pg_extension e
                JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
                JOIN pg_catalog.pg_type t ON t.typnamespace = n.oid AND t.typname = 'vector'
                WHERE e.extname = 'vector' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                  AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
                """, ct, true);
            // Register the pgvector settings in the same backend that reads them, even with pooling.
            if (type.Table.Rows.Count > 0)
                initialize = $"SELECT '[0]'::{Q((string)type.Table.Rows[0][0])}.\"vector\" IS NOT NULL; ";
        }
        var result = await Query(
            initialize + "SELECT name, setting, coalesce(unit, ''), coalesce(short_desc, ''), context FROM pg_catalog.pg_settings WHERE name LIKE ANY(@patterns) ORDER BY name LIMIT 200",
            ct, true, ("patterns", patterns));
        return result.Table.Rows.Cast<DataRow>().Select(r => new ExtensionSetting((string)r[0], (string)r[1], (string)r[2], (string)r[3], (string)r[4])).ToList();
    }

    /// <summary>What the extension added to this database and which user columns and indexes rely on it.</summary>
    public async Task<ExtensionFootprint> ExtensionFootprint(string extension, CancellationToken ct)
    {
        var counts = await Query(
            """
            SELECT count(*) FILTER (WHERE d.classid = 'pg_proc'::regclass),
                   count(*) FILTER (WHERE d.classid = 'pg_type'::regclass),
                   count(*) FILTER (WHERE d.classid = 'pg_operator'::regclass),
                   count(*) FILTER (WHERE d.classid = 'pg_am'::regclass),
                   count(*) FILTER (WHERE d.classid = 'pg_class'::regclass)
            FROM pg_depend d
            JOIN pg_extension e ON e.oid = d.refobjid AND d.refclassid = 'pg_extension'::regclass
            WHERE e.extname = @name AND d.deptype = 'e'
            """, ct, true, ("name", extension));
        var columns = await Query(
            """
            SELECT n.nspname || '.' || c.relname, a.attname, format_type(a.atttypid, a.atttypmod)
            FROM pg_attribute a
            JOIN pg_class c ON c.oid = a.attrelid
            JOIN pg_namespace n ON n.oid = c.relnamespace
            JOIN pg_type t ON t.oid = a.atttypid
            LEFT JOIN pg_type element ON t.typcategory = 'A' AND element.oid = t.typelem
            JOIN pg_depend d ON d.classid = 'pg_type'::regclass AND d.objid = coalesce(element.oid, t.oid)
                            AND d.deptype = 'e' AND d.refclassid = 'pg_extension'::regclass
            JOIN pg_extension e ON e.oid = d.refobjid
            WHERE e.extname = @name AND a.attnum > 0 AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'm')
              AND n.nspname NOT IN ('pg_catalog', 'information_schema')
              AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
              AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
            ORDER BY 1, 2 LIMIT 200
            """, ct, true, ("name", extension));
        int Count(int column) => counts.Table.Rows.Count == 0 ? 0 : int.Parse((string)counts.Table.Rows[0][column], CultureInfo.InvariantCulture);
        var uses = columns.Table.Rows.Cast<DataRow>().Select(r => new ExtensionUse((string)r[0], (string)r[1], (string)r[2])).ToList();
        var indexes = await ExtensionIndexes(extension, ct);
        return new(Count(0), Count(1), Count(2), Count(3), Count(4), uses, indexes);
    }

    internal async Task<IReadOnlyList<ExtensionIndexUse>> ExtensionIndexes(string extension, CancellationToken ct)
    {
        var indexes = await Query(
            """
            SELECT pg_catalog.format('%I.%I', n.nspname, t.relname), i.relname, am.amname,
                   pg_catalog.pg_size_pretty(pg_catalog.pg_relation_size(i.oid)), pg_catalog.pg_relation_size(i.oid) AS size_bytes,
                   coalesce((SELECT pg_catalog.string_agg(pg_catalog.format('%I.%I', ns.nspname, op.opcname), ', ' ORDER BY k.ordinality)
                             FROM pg_catalog.unnest(x.indclass::oid[]) WITH ORDINALITY k(oid, ordinality)
                             JOIN pg_catalog.pg_opclass op ON op.oid = k.oid
                             JOIN pg_catalog.pg_namespace ns ON ns.oid = op.opcnamespace), ''),
                   coalesce(pg_catalog.array_to_string(i.reloptions, ', '), 'Default'), x.indisvalid,
                   coalesce(pg_catalog.pg_stat_get_numscans(i.oid), 0)
            FROM pg_catalog.pg_index x
            JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid
            JOIN pg_catalog.pg_class t ON t.oid = x.indrelid
            JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace
            JOIN pg_catalog.pg_am am ON am.oid = i.relam
            WHERE n.nspname NOT IN ('pg_catalog', 'information_schema')
              AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
              AND pg_catalog.has_table_privilege(t.oid, 'SELECT')
              AND EXISTS (
                  SELECT 1 FROM pg_catalog.pg_depend d
                  JOIN pg_catalog.pg_extension e ON e.oid = d.refobjid
                  WHERE e.extname = @name AND d.deptype = 'e' AND d.refclassid = 'pg_catalog.pg_extension'::pg_catalog.regclass
                    AND ((d.classid = 'pg_catalog.pg_opclass'::pg_catalog.regclass AND d.objid = ANY (x.indclass::oid[]))
                      OR (d.classid = 'pg_catalog.pg_am'::pg_catalog.regclass AND d.objid = am.oid))
              )
            ORDER BY size_bytes DESC, 1, 2 LIMIT 200
            """, ct, true, ("name", extension));
        return indexes.Table.Rows.Cast<DataRow>().Select(r => new ExtensionIndexUse((string)r[0], (string)r[1], (string)r[2],
            (string)r[3], long.Parse((string)r[4], CultureInfo.InvariantCulture), (string)r[5], (string)r[6], (string)r[7] == "t",
            long.Parse((string)r[8], CultureInfo.InvariantCulture))).ToList();
    }

    public async Task<DatabaseOverview> Overview(CancellationToken ct)
    {
        var result = await Query(
            $"""
            SELECT current_database(),
                   pg_size_pretty(pg_database_size(current_database())),
                   current_setting('server_version'),
                   (SELECT count(*) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                     WHERE c.relkind IN ('r', 'p') AND n.nspname <> 'information_schema' AND left(n.nspname, 3) <> 'pg_'
                       AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                       AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))),
                   (SELECT count(*) {ReadableVectorCatalogue}),
                   (SELECT count(*) FROM pg_extension)
            """, ct, true);
        var row = result.Table.Rows[0];
        return new((string)row[0], (string)row[1], (string)row[2], int.Parse((string)row[3]), int.Parse((string)row[4]), int.Parse((string)row[5]));
    }
}
