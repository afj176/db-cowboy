using System.Collections;
using System.Collections.Concurrent;
using System.Data;
using Cassandra;

namespace DbCowboy;

// Reviewed row edits for Cassandra and ScyllaDB (README, Cassandra and ScyllaDB row edits). Browsing stays read-only;
// only ApplyChanges writes, one change at a time, each as a lightweight transaction, stopping at the first conflict or
// error. Values are exact CQL literals (CqlEdits.cs): originals are read with toJson(), typed values are checked
// against the column's type.
internal sealed partial class CqlWorkspace : IEngineStepwiseEditor
{
    /// <summary>Each table's columns, kinds and types as row edits last read them, for planning and checking values.</summary>
    readonly ConcurrentDictionary<string, CqlEdits.Shape> shapes = new(StringComparer.Ordinal);
    /// <summary>The keyspace's user-defined types as last read, for checking typed values.</summary>
    CqlEdits.UserTypes userTypes = [];

    public string EngineName => Engine;
    public string Target => Identity;
    public string ApplyGuidance => CqlEdits.Guidance(Engine);
    public string ValueNote => CqlEdits.ValueNote;

    /// <summary>A table's columns in SELECT *'s order with their kinds and types, and the keyspace's types; null when it has none.</summary>
    async Task<CqlEdits.Shape?> EditShape(ISession session, string table, CancellationToken token)
    {
        var columns = new List<(string Name, string Kind, int Position, string Type)>();
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?", endpoint.Keyspace, table), token).ConfigureAwait(false))
            columns.Add((row.GetValue<string>("column_name"), row.GetValue<string>("kind"), row.GetValue<int>("position"), row.GetValue<string>("type")));
        if (columns.Count == 0) return null;
        var types = new CqlEdits.UserTypes();
        static IReadOnlyList<string> List(Row row, string column) =>
            row.IsNull(column) ? [] : (row.GetValue<object>(column) as IEnumerable)?.Cast<object>().Select(o => o?.ToString() ?? "").ToList() ?? [];
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?", endpoint.Keyspace), token).ConfigureAwait(false))
        {
            var names = List(row, "field_names");
            var fieldTypes = List(row, "field_types");
            try { types[row.GetValue<string>("type_name")] = names.Zip(fieldTypes, (name, type) => new CqlEdits.Field(name, CqlEdits.ParseType(type))).ToList(); }
            catch (FormatException) { }
        }
        try { return new CqlEdits.Shape(table, CqlEdits.Shape.Ordered(columns), types); }
        catch (FormatException) { return null; }
    }

    /// <summary>A browsed row's key from the toJson() columns after its first <paramref name="shown"/> ones, or null.</summary>
    static object?[]? RowKey(Row row, int shown, CqlEdits.Shape shape)
    {
        var key = shape.PrimaryKey;
        var values = new object?[key.Count];
        try
        {
            for (int i = 0; i < key.Count; i++)
                values[i] = row.IsNull(shown + i) ? null : CqlEdits.EditForm(CqlEdits.FromJson(row.GetValue<string>(shown + i), key[i].Type, shape.Types), key[i].Type);
        }
        catch (Exception error) when (error is FormatException or System.Text.Json.JsonException or InvalidOperationException) { return null; }
        return values;
    }

    public Task<EngineTableEdits> InspectEdits(string table, CancellationToken token) =>
        Read(async session => (await Inspect(session, table, token).ConfigureAwait(false)).Edits, token);

    async Task<(EngineTableEdits Edits, CqlEdits.Shape? Shape)> Inspect(ISession session, string table, CancellationToken token)
    {
        CqlEdits.Shape? shape;
        try { shape = await EditShape(session, table, token).ConfigureAwait(false); }
        catch (FormatException error) { return (new(table, [], [], $"{table} can't be edited here: {error.Message}", ""), null); }
        if (shape is null) return (new(table, [], [], $"{table} is no longer in {endpoint.Keyspace}, or its column types can't be read. Refresh the schema.", ""), null);
        var columns = shape.Columns.Select(c => new EngineColumn(c.Name, c.TypeName, !c.Key, false, false, false)).ToList();
        var key = shape.PrimaryKey.Select(c => c.Name).ToList();
        var reason = "";
        if (endpoint.Keyspace.StartsWith("system", StringComparison.Ordinal))
            reason = $"{endpoint.Keyspace} is a system keyspace, so its tables are read-only here.";
        else if (shape.Columns.Any(c => c.Type.Name == "counter"))
            reason = $"{table} is a counter table. Counters can't be edited this way: they only change by increments (UPDATE … SET c = c + 1), which can't be shown as before → after or checked for conflicts.";
        else if (shape.Columns.Select(c => (Column: c, Why: CqlEdits.Unsupported(c.Type, shape.Types))).FirstOrDefault(p => p.Why.Length > 0) is { Column: not null } odd)
            reason = $"{table}'s column {odd.Column.Name} uses {odd.Why}, so the table is read-only here.";
        shapes[table] = shape;
        userTypes = shape.Types;
        return (new EngineTableEdits(table, columns, key, reason, ""), shape);
    }

    CqlEdits.Shape Shape(string table) =>
        shapes.TryGetValue(table, out var shape) ? shape : throw new InvalidOperationException($"Turn row edits on for {table} again to see its statements.");

    public Task<EngineChange> SnapshotRow(EngineTableEdits table, EngineChangeKind kind, IReadOnlyList<object?> key, CancellationToken token) =>
        Read(async session =>
        {
            if (!table.CanChangeRows) throw new InvalidOperationException(table.ChangeReason);
            var shape = await EditShape(session, table.Table, token).ConfigureAwait(false) ?? throw new InvalidOperationException($"{table.Table} is no longer in {endpoint.Keyspace}.");
            var primary = shape.PrimaryKey;
            if (key.Count != primary.Count || !primary.Select(c => c.Name).SequenceEqual(table.Key))
                throw new InvalidOperationException("Read the table again before staging a change to this row.");
            if (key.Any(value => value is null))
                throw new InvalidOperationException("This row has no clustering value: it holds only its partition's static columns, so it can't be staged as a row.");
            string where;
            try { where = string.Join(" AND ", primary.Select((c, i) => $"{CqlEdits.Identifier(c.Name)} = {CqlEdits.Literal(key[i] as string, c.Type, shape.Types)}")); }
            catch (FormatException) { throw new InvalidOperationException("Read the table again before staging a change to this row."); }
            var rows = await Execute(session, new SimpleStatement(
                $"SELECT {string.Join(", ", shape.Columns.Select(c => $"toJson({CqlEdits.Identifier(c.Name)})"))} FROM {Identifier(endpoint.Keyspace)}.{Identifier(table.Table)} WHERE {where}"),
                token, Level(ReadConsistency)).ConfigureAwait(false);
            var row = rows.FirstOrDefault() ?? throw new InvalidOperationException("This row is no longer in the table. Read the table again.");
            var original = new List<KeyValuePair<string, object?>>();
            for (int i = 0; i < shape.Columns.Count; i++)
            {
                var column = shape.Columns[i];
                string? edited;
                try { edited = CqlEdits.EditForm(CqlEdits.FromJson(row.IsNull(i) ? null : row.GetValue<string>(i), column.Type, shape.Types), column.Type); }
                catch (Exception error) when (error is FormatException or System.Text.Json.JsonException)
                {
                    throw new InvalidOperationException($"{column.Name}'s value couldn't be read back exactly ({error.Message}), so this row can't be staged.");
                }
                original.Add(new(column.Name, edited));
            }
            shapes[table.Table] = shape;
            return new EngineChange(kind, table, new Dictionary<string, string?>(), original);
        }, token);

    public string? CheckValue(EngineColumn column, string? value)
    {
        if (value is null) return null;
        CqlEdits.CqlType type;
        try { type = CqlEdits.ParseType(column.Type); }
        catch (FormatException error) { return error.Message; }
        try { CqlEdits.Literal(value, type, userTypes); return null; }
        catch (FormatException error) { return $"{column.Name} is {column.Type}: {error.Message}. For example: {CqlEdits.Example(type, userTypes)}"; }
    }

    public string? CheckChange(EngineChange change) =>
        change.Kind == EngineChangeKind.Insert && shapes.TryGetValue(change.Table.Table, out var shape) ? CqlEdits.CheckInsert(shape, change.Values.Keys) : null;

    public IReadOnlyList<EngineStatement> Plan(EngineChange change) =>
        [new EngineStatement(CqlEdits.Statement(endpoint.Keyspace, Shape(change.Table.Table), change), [])];

    public string ReviewValues(EngineChange change) =>
        shapes.TryGetValue(change.Table.Table, out var shape) ? CqlEdits.ReviewValues(Engine, shape, change) : change.ReviewValues(Engine);

    /// <summary>
    /// Writes the changes in order, each one lightweight transaction at the workspace's consistency with SERIAL (or
    /// LOCAL_SERIAL for a LOCAL_ level) for its condition. The first conflict or error stops the batch: an
    /// <see cref="EnginePartialApplyException"/> says how many were written. A statement already sent is never
    /// abandoned, so cancelling stops before the next change.
    /// </summary>
    public async Task ApplyChanges(IReadOnlyList<EngineChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        if (changes.Count > EngineChangeBatch.Limit) throw new InvalidOperationException($"Apply at most {EngineChangeBatch.Limit:N0} changes in one batch.");
        int applied = 0;
        try
        {
            await Read(async session =>
            {
                // The tables as they are now: one whose columns, kinds or types changed since staging stops the batch first.
                var now = new Dictionary<string, CqlEdits.Shape>(StringComparer.Ordinal);
                foreach (var staged in changes.Select(c => c.Table).DistinctBy(t => t.Table))
                {
                    shapes.TryGetValue(staged.Table, out var before);
                    var (edits, shape) = await Inspect(session, staged.Table, token).ConfigureAwait(false);
                    if (!edits.Editable || shape is null) throw new EnginePartialApplyException(edits.ReadOnlyReason + " Nothing was written.", 0);
                    if (!staged.SameShape(edits) || before is null ||
                        !before.Columns.Select(c => (c.Name, c.Kind, c.TypeName)).SequenceEqual(shape.Columns.Select(c => (c.Name, c.Kind, c.TypeName))))
                        throw new EnginePartialApplyException($"{staged.Table} changed after the batch was staged. Discard the staged changes and read the table again. Nothing was written.", 0);
                    now[staged.Table] = shape;
                }
                var statements = new List<string>();
                foreach (var change in changes)
                {
                    try { statements.Add(CqlEdits.Statement(endpoint.Keyspace, now[change.Table.Table], change)); }
                    catch (InvalidOperationException error) { throw new EnginePartialApplyException(error.Message + " Nothing was written.", 0); }
                }
                var level = Level(ReadConsistency);
                var serial = ReadConsistency.StartsWith("LOCAL_", StringComparison.Ordinal) ? ConsistencyLevel.LocalSerial : ConsistencyLevel.Serial;
                for (int i = 0; i < changes.Count; i++)
                {
                    var change = changes[i];
                    var shape = now[change.Table.Table];
                    if (token.IsCancellationRequested) throw new EnginePartialApplyException(CqlEdits.Stopped(applied, changes.Count), applied);
                    RowSet result;
                    try
                    {
                        var statement = new SimpleStatement(statements[i]).SetConsistencyLevel(level).SetSerialConsistencyLevel(serial);
                        result = await session.ExecuteAsync(statement).ConfigureAwait(false);
                    }
                    catch (UnauthorizedException error) { throw new EnginePartialApplyException(CqlEdits.Denied(shape, change, i, changes.Count, error.Message), applied); }
                    catch (Exception error) when (error is WriteTimeoutException or ReadTimeoutException or OperationTimedOutException)
                    {
                        throw new EnginePartialApplyException(CqlEdits.Failed(shape, change, i, changes.Count,
                            "timed out waiting for the replicas, so it may or may not have been written: read the table before you apply it again (if it was written, its condition will refuse it)"), applied);
                    }
                    catch (UnavailableException error)
                    {
                        throw new EnginePartialApplyException(CqlEdits.Failed(shape, change, i, changes.Count,
                            $"was not written: not enough replicas are up for {error.Consistency} ({error.RequiredReplicas:N0} needed, {error.AliveReplicas:N0} up); choose a lower read consistency"), applied);
                    }
                    catch (DriverException error)
                    {
                        throw new EnginePartialApplyException(CqlEdits.Failed(shape, change, i, changes.Count, $"was refused by {Engine}: {error.Message.TrimEnd('.')}"), applied);
                    }
                    var row = result.FirstOrDefault();
                    var columns = result.Columns;
                    var appliedIndex = Array.FindIndex(columns, c => c.Name == "[applied]");
                    if (row is not null && appliedIndex >= 0 && !row.GetValue<bool>(appliedIndex))
                    {
                        // What the checked columns hold now, as the server returned them with the refusal.
                        var current = string.Join(", ", columns.Select((c, index) => (c, index))
                            .Where(p => p.index != appliedIndex && shape.Find(p.c.Name) is { Key: false })
                            .Select(p => $"{p.c.Name} = {(row.IsNull(p.index) ? "null" : p.c.TypeCode == ColumnTypeCode.Udt ? "(changed)" : Display(row.GetValue<object>(p.index), 0))}"));
                        throw new EnginePartialApplyException(CqlEdits.Conflict(shape, change, i, changes.Count, current), applied);
                    }
                    applied++;
                }
                return true;
            }, token).ConfigureAwait(false);
        }
        catch (EnginePartialApplyException) { throw; }
        catch (OperationCanceledException) { throw new EnginePartialApplyException(CqlEdits.Stopped(applied, changes.Count), applied); }
        catch (NoHostAvailableException) { throw new EnginePartialApplyException($"Could not connect to {Engine}, so nothing was written. {CqlEdits.Kept(0, changes.Count)}", 0); }
        catch (UnauthorizedException error) { throw new EnginePartialApplyException($"This account can't read the tables to write ({error.Message.TrimEnd('.')}). Nothing was written. {CqlEdits.Kept(0, changes.Count)}", 0); }
        catch (Exception error) when (error is DriverException or InvalidOperationException or ArgumentException)
        {
            throw new EnginePartialApplyException($"{error.Message.TrimEnd('.')}. {CqlEdits.Written(applied)} {CqlEdits.Kept(applied, changes.Count)}", applied);
        }
    }
}
