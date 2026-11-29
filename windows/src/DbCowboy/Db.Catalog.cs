using System.Data;
using System.Text.Json;
using Npgsql;
using NpgsqlTypes;

namespace DbCowboy;

public sealed partial class Db
{
    public const int SessionSnapshotLimit = 200;

    public async Task<QueryResult> Sessions(CancellationToken ct)
    {
        var result = await Query("""
            SELECT pid, usename AS role, application_name AS application, datname AS database, state,
                   wait_event_type, wait_event, query_start,
                   now() - query_start AS age, LEFT(query, 1000) AS query
            FROM pg_catalog.pg_stat_activity
            WHERE datname = pg_catalog.current_database() AND pid <> pg_catalog.pg_backend_pid()
            ORDER BY query_start DESC NULLS LAST, pid
            LIMIT @limit
            """, ct, true, ("limit", SessionSnapshotLimit + 1));
        if (result.Table.Rows.Count <= SessionSnapshotLimit) return result;
        result.Table.Rows.RemoveAt(SessionSnapshotLimit);
        return result with { Truncated = true };
    }

    public async Task<List<ColumnInfo>> Columns(Relation relation, CancellationToken ct)
    {
        var r = await Query("""
            SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod), NOT a.attnotnull,
                   (a.attgenerated <> '' OR a.attidentity <> ''), pg_catalog.pg_get_expr(d.adbin, d.adrelid),
                   pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'INSERT'),
                   pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'UPDATE'),
                   pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT'),
                   coalesce(element.typname, t.typname) IN ('vector', 'halfvec', 'sparsevec') AND EXISTS (
                       SELECT FROM pg_catalog.pg_extension e
                       WHERE e.extname = 'vector' AND e.extnamespace = coalesce(element.typnamespace, t.typnamespace))
            FROM pg_catalog.pg_attribute a
            JOIN pg_catalog.pg_type t ON t.oid = a.atttypid
            LEFT JOIN pg_catalog.pg_type element ON t.typcategory = 'A' AND element.oid = t.typelem
            LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum
            WHERE a.attrelid = pg_catalog.to_regclass(@relation) AND a.attnum > 0 AND NOT a.attisdropped
            ORDER BY a.attnum
            """, ct, true, ("relation", relation.Qualified));
        return r.Table.Rows.Cast<DataRow>().Select(row => new ColumnInfo((string)row[0], (string)row[1],
            (string)row[2] == "t", (string)row[3] == "t", row[4] == DBNull.Value ? null : (string)row[4],
            (string)row[5] == "t", (string)row[6] == "t", (string)row[7] == "t", (string)row[8] == "t")).ToList();
    }

    public async Task<List<string>> PrimaryKey(Relation relation, CancellationToken ct)
    {
        var result = await Query("""
            SELECT a.attname
            FROM pg_catalog.pg_index i
            CROSS JOIN LATERAL pg_catalog.unnest(i.indkey) WITH ORDINALITY AS part(number, position)
            JOIN pg_catalog.pg_attribute a ON a.attrelid = i.indrelid AND a.attnum = part.number
            WHERE i.indrelid = pg_catalog.to_regclass(@relation) AND i.indisprimary AND part.position <= i.indnkeyatts
            ORDER BY part.position
            """, ct, true, ("relation", relation.Qualified));
        return result.Table.Rows.Cast<DataRow>().Select(row => (string)row[0]).ToList();
    }

    public async Task<RowEditAccess> EditAccess(Relation relation, IReadOnlyList<ColumnInfo> columns,
        IReadOnlyCollection<string> keys, CancellationToken ct)
    {
        if (relation.Kind is not ("r" or "p")) return default;
        var result = await Query("""
            SELECT NOT pg_catalog.pg_is_in_recovery() AND NOT pg_catalog.current_setting('default_transaction_read_only')::boolean,
                   pg_catalog.has_table_privilege(c.oid, 'INSERT'),
                   pg_catalog.has_table_privilege(c.oid, 'DELETE')
            FROM pg_catalog.pg_class c
            WHERE c.oid = pg_catalog.to_regclass(@relation) AND c.relkind IN ('r', 'p')
              AND pg_catalog.has_table_privilege(c.oid, 'SELECT')
            """, ct, true, ("relation", relation.Qualified));
        if (result.Table.Rows.Count == 0 || (string)result.Table.Rows[0][0] != "t") return default;
        var row = result.Table.Rows[0];
        return new RowEditAccess((string)row[1] == "t" || columns.Any(column => column.CanAssign(ChangeKind.Insert, keys)),
            keys.Count > 0 && columns.Any(column => column.CanAssign(ChangeKind.Update, keys)),
            keys.Count > 0 && (string)row[2] == "t");
    }

    const int TablePageSize = 250;

    public sealed record TablePage(DataTable Rows, bool PartialProjection, bool Ordered, bool HasNext);

    async Task<IReadOnlyList<string>?> ReadableProjection(Relation relation, CancellationToken ct)
    {
        var result = await Query("""
            SELECT pg_catalog.has_table_privilege(c.oid, 'SELECT'), a.attname
            FROM pg_catalog.pg_class c
            LEFT JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped
                AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
            WHERE c.oid = CAST(@relation AS pg_catalog.regclass)
            ORDER BY a.attnum
            """, ct, true, ("relation", relation.Qualified));
        if (result.Table.Rows.Count > 0 && (string)result.Table.Rows[0][0] == "t") return null;
        var columns = result.Table.Rows.Cast<DataRow>().Select(row => row[1]).OfType<string>().ToArray();
        if (columns.Length == 0) throw new InvalidOperationException("The current role cannot read any columns in this relation.");
        return columns;
    }

    public async Task<TablePage> BrowseRows(Relation relation, IReadOnlyList<string> primaryKey, int page, CancellationToken ct)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(page);
        var columns = await ReadableProjection(relation, ct);
        bool ordered = primaryKey.Count > 0 && (columns is null || primaryKey.All(columns.Contains));
        var order = ordered ? " ORDER BY " + string.Join(", ", primaryKey.Select(Q)) : "";
        var projection = columns is null ? "*" : string.Join(", ", columns.Select(Q));
        var response = await Query($"SELECT {projection} FROM {relation.Qualified}{order} LIMIT @limit OFFSET @offset",
            ct, true, ("limit", TablePageSize + 1), ("offset", (long)page * TablePageSize));
        bool hasNext = response.Table.Rows.Count > TablePageSize;
        if (hasNext) response.Table.Rows.RemoveAt(TablePageSize);
        return new TablePage(response.Table, columns is not null, ordered, hasNext);
    }

    public async Task<string> TableDraft(Relation relation, CancellationToken ct)
    {
        var columns = await ReadableProjection(relation, ct);
        var projection = columns is null ? "*" : string.Join(", ", columns.Select(Q));
        return $"SELECT {projection}\rFROM {relation.Qualified}\rLIMIT 100;";
    }
    public async Task<List<Completion>> Completions(CancellationToken ct)
    {
        var r = await Query("SELECT table_schema,table_name,column_name FROM information_schema.columns WHERE table_schema NOT IN('pg_catalog','information_schema') AND pg_catalog.has_schema_privilege(table_schema,'USAGE') ORDER BY table_schema,table_name,ordinal_position LIMIT 1900", ct, true);
        var completions = new List<Completion>();
        foreach (DataRow row in r.Table.Rows)
        {
            string schema = (string)row[0], table = (string)row[1], column = (string)row[2];
            completions.Add(new(schema + "." + table, Q(schema) + "." + Q(table), "table")
                { Member = new(schema, table, Q(table), false) });
            completions.Add(new(table, Q(schema) + "." + Q(table), "table"));
            completions.Add(new(column, Q(column), table + " column"));
            completions.Add(new(table + "." + column, Q(table) + "." + Q(column), "column")
                { Member = new(table, column, Q(column), true) });
        }
        return completions.DistinctBy(x => (x.Label, x.Insert)).ToList();
    }
    public async Task<List<ForeignKeyInfo>> ForeignKeys(CancellationToken ct)
    {
        var r = await Query("SELECT co.conname,ns.nspname,sc.relname,(SELECT json_agg(a.attname ORDER BY k.ord)::text FROM unnest(co.conkey) WITH ORDINALITY k(num,ord) JOIN pg_attribute a ON a.attrelid=co.conrelid AND a.attnum=k.num),nt.nspname,tc.relname,(SELECT json_agg(a.attname ORDER BY k.ord)::text FROM unnest(co.confkey) WITH ORDINALITY k(num,ord) JOIN pg_attribute a ON a.attrelid=co.confrelid AND a.attnum=k.num) FROM pg_constraint co JOIN pg_class sc ON sc.oid=co.conrelid JOIN pg_namespace ns ON ns.oid=sc.relnamespace JOIN pg_class tc ON tc.oid=co.confrelid JOIN pg_namespace nt ON nt.oid=tc.relnamespace WHERE co.contype='f' AND ns.nspname NOT IN('pg_catalog','information_schema') AND pg_catalog.has_schema_privilege(ns.oid,'USAGE') AND pg_catalog.has_schema_privilege(nt.oid,'USAGE') AND pg_catalog.has_table_privilege(sc.oid,'SELECT') AND pg_catalog.has_table_privilege(tc.oid,'SELECT') ORDER BY 2,3,1 LIMIT 1000", ct, true);
        return r.Table.Rows.Cast<DataRow>().Select(row => new ForeignKeyInfo((string)row[0], (string)row[1], (string)row[2], JsonSerializer.Deserialize<string[]>((string)row[3])!, (string)row[4], (string)row[5], JsonSerializer.Deserialize<string[]>((string)row[6])!)).ToList();
    }

    public async Task<RelationshipGraph> Relationships(Relation focus, bool wholeSchema, CancellationToken ct)
    {
        const int limit = 40;
        var response = await Query("""
            SELECT f.conname, sn.nspname, src.relname, src.relkind, src.reltuples::bigint,
                   tn.nspname, dst.relname, dst.relkind, dst.reltuples::bigint,
                   cols.source_columns, cols.target_columns, src.oid::text, dst.oid::text
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
            JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
            JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
            JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
            CROSS JOIN LATERAL (
                SELECT pg_catalog.json_agg(a.attname ORDER BY part.position)::text AS source_columns,
                       pg_catalog.json_agg(b.attname ORDER BY part.position)::text AS target_columns
                FROM ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                    WITH ORDINALITY AS part(source_number, target_number, position)
                JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
                JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
            ) cols
            WHERE f.contype = 'f' AND (NOT @whole_schema OR f.conparentid = 0)
              AND ((sn.nspname = @schema AND (@whole_schema OR src.relname = @relation))
                OR (tn.nspname = @schema AND (@whole_schema OR dst.relname = @relation)))
              AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE') AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
              AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE') AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
            ORDER BY sn.nspname, src.relname, tn.nspname, dst.relname, f.conname, f.oid
            LIMIT @limit
            """, ct, true, ("schema", focus.Schema), ("relation", focus.Name), ("whole_schema", wholeSchema), ("limit", limit + 1));
        var links = response.Table.Rows.Cast<DataRow>().Take(limit).Select(row =>
        {
            Relation Endpoint(int offset, int objectIdColumn) => new((string)row[offset], (string)row[offset + 1], (string)row[offset + 2],
                long.Parse((string)row[offset + 3], System.Globalization.CultureInfo.InvariantCulture), (string)row[objectIdColumn]);
            var source = Endpoint(1, 11);
            var target = Endpoint(5, 12);
            var key = new ForeignKeyInfo((string)row[0], source.Schema, source.Name, JsonSerializer.Deserialize<string[]>((string)row[9])!,
                target.Schema, target.Name, JsonSerializer.Deserialize<string[]>((string)row[10])!);
            return new RelationshipLink(key, source, target);
        }).ToArray();
        return new RelationshipGraph(links, response.Table.Rows.Count > limit);
    }

    public async Task<ReferenceDraftPage> ReferenceDrafts(Relation relation, IReadOnlyDictionary<string, string?> rowValues,
        string? column, CancellationToken ct)
    {
        const int limit = 100;
        var result = await Query("""
            SELECT f.conname, pg_catalog.format('%I.%I', tn.nspname, dst.relname),
                   CASE WHEN pg_catalog.bool_or((CAST(@row AS pg_catalog.jsonb) ->> a.attname) IS NULL) THEN NULL
                        ELSE pg_catalog.format('SELECT * FROM %I.%I WHERE %s LIMIT 100;',
                            tn.nspname, dst.relname, pg_catalog.string_agg(
                                pg_catalog.format('%I = %L', b.attname, CAST(@row AS pg_catalog.jsonb) ->> a.attname),
                                ' AND ' ORDER BY part.position))
                   END AS draft_sql
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
            JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
            JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
            JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
            CROSS JOIN LATERAL ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                WITH ORDINALITY AS part(source_number, target_number, position)
            JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
            JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
            WHERE f.contype = 'f' AND sn.nspname = @schema AND src.relname = @relation
              AND (@source_oid = '' OR src.oid::text = @source_oid)
              AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE') AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
              AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE') AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
            GROUP BY f.oid, f.conname, tn.nspname, dst.relname
            HAVING @column = '' OR pg_catalog.bool_or(a.attname::text = @column)
            ORDER BY f.conname, f.oid LIMIT @limit
            """, ct, true, ("row", JsonSerializer.Serialize(rowValues)), ("schema", relation.Schema),
            ("relation", relation.Name), ("source_oid", relation.ObjectId ?? ""),
            ("column", column ?? ""), ("limit", limit + 1));
        return new ReferenceDraftPage(result.Table.Rows.Cast<DataRow>().Take(limit).Select(row =>
            new ReferenceDraft((string)row[0], (string)row[1], row.IsNull(2) ? null : (string)row[2])).ToArray(),
            result.Table.Rows.Count > limit);
    }
    /// <summary>Apply every staged mutation in one transaction; stale/multi-match operations abort the batch.</summary>
    public async Task CommitChanges(IReadOnlyList<PendingChange> changes, CancellationToken ct)
    {
        if (changes.Count == 0) return;
        if (changes.Count > 1000) throw new InvalidOperationException("Apply at most 1,000 changes in one batch.");
        var types = new Dictionary<string, List<ColumnInfo>>();
        foreach (var relation in changes.Select(c => c.Relation).Distinct()) types[relation.Qualified] = await Columns(relation, ct);
        await using var c = await source.OpenConnectionAsync(ct); await using var tx = await c.BeginTransactionAsync(ct);
        await using (var setup = new NpgsqlCommand("SET LOCAL statement_timeout='30s';SET LOCAL lock_timeout='5s'", c, tx)) await setup.ExecuteNonQueryAsync(ct);
        foreach (var relation in changes.Select(change => change.Relation).Where(relation => relation.ObjectId is not null)
                     .DistinctBy(relation => (relation.Qualified, relation.ObjectId)).OrderBy(relation => relation.Qualified, StringComparer.Ordinal))
        {
            // Keep the inspected relation locked until commit so a concurrent DROP/CREATE cannot change the target.
            await using var hold = new NpgsqlCommand($"SELECT 1 FROM {relation.Qualified} LIMIT 0", c, tx);
            await hold.ExecuteNonQueryAsync(ct);
            await using var identity = new NpgsqlCommand("SELECT pg_catalog.to_regclass(@qualified)::pg_catalog.oid::text", c, tx);
            identity.Parameters.AddWithValue("qualified", relation.Qualified);
            if (await identity.ExecuteScalarAsync(ct) as string != relation.ObjectId)
                throw new InvalidOperationException($"{relation.Qualified} was replaced after the batch was staged. Discard the staged changes and reload the table.");
        }
        foreach (var change in changes)
        {
            var columns = types[change.Relation.Qualified]; var parameters = new List<NpgsqlParameter>();
            string Value(string name, string? value)
            {
                var col = columns.Single(x => x.Name == name); if (col.Generated) throw new InvalidOperationException($"{name} is generated or identity and cannot be assigned.");
                string parameter = "p" + parameters.Count; parameters.Add(new(parameter, NpgsqlDbType.Text) { Value = value is null ? DBNull.Value : value });
                return $"CAST(@{parameter} AS {col.Type})";
            }
            string Where()
            {
                if (change.Original.Count == 0) throw new InvalidOperationException("An original row snapshot is required.");
                return string.Join(" AND ", change.Original.Select(pair => { string name = "p" + parameters.Count; parameters.Add(new(name, NpgsqlDbType.Text) { Value = pair.Value is null ? DBNull.Value : pair.Value }); return $"{Q(pair.Key)}::text IS NOT DISTINCT FROM @{name}"; }));
            }
            string sql;
            if (change.Kind == ChangeKind.Insert) sql = change.Values.Count == 0 ? $"INSERT INTO {change.Relation.Qualified} DEFAULT VALUES RETURNING 1" : $"INSERT INTO {change.Relation.Qualified} ({string.Join(",", change.Values.Keys.Select(Q))}) VALUES ({string.Join(",", change.Values.Select(pair => Value(pair.Key, pair.Value)))}) RETURNING 1";
            else if (change.Kind == ChangeKind.Update) { if (change.Values.Count == 0) continue; string set = string.Join(",", change.Values.Select(pair => $"{Q(pair.Key)}={Value(pair.Key, pair.Value)}")); sql = $"UPDATE {change.Relation.Qualified} SET {set} WHERE {Where()} RETURNING 1"; }
            else sql = $"DELETE FROM {change.Relation.Qualified} WHERE {Where()} RETURNING 1";
            await using var cmd = new NpgsqlCommand(sql, c, tx); cmd.Parameters.AddRange(parameters.ToArray());
            int count = 0; await using (var reader = await cmd.ExecuteReaderAsync(ct)) while (await reader.ReadAsync(ct)) count++;
            if (count != 1) throw new InvalidOperationException($"{change.Kind} matched {count} rows; a row may have changed. The entire batch was rolled back.");
        }
        await CommitWrite(tx, ct);
    }
}
