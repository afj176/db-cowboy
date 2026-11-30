using System.Data;

namespace DbCowboy;

public sealed record VectorScope(string? Model, string? Revision, string? Pipeline = null)
{
    public override string ToString()
    {
        static string Short(string value)=>value.Length>12?value[..12]+"…":value;
        return (Model?.Split('/')[^1]??"All vectors in this column")+(Revision==null?"":" · rev "+Short(Revision))+(Pipeline==null?"":" · pipeline "+Short(Pipeline));
    }
}
public sealed record VectorLabelOption(string Key,string Title);
public sealed record VectorSource(VectorColumn Vector, string LabelSql, string JoinSql, string MetadataSql, string OrderSql, bool HasModel, bool HasRevision, bool HasPipeline, string Description, string[]? Keys = null, VectorLabelOption[]? Labels = null, string? LabelKey = null, string? DeclaredType = null, ForeignKeyInfo? Context = null);
public sealed record VectorItem(string Label, string Metadata, double[] Values, double? Distance = null);

public sealed partial class Db
{
    public async Task<VectorSource> VectorSource(VectorColumn vector, CancellationToken ct, string? labelChoice = null)
    {
        var relation = new Relation(vector.Schema, vector.Table, "r", 0);
        var columns = (await Columns(relation, ct)).Where(column => column.Readable).ToList();
        var embedding = columns.FirstOrDefault(column => column.Name == vector.Column && column.VectorStorage)
            ?? throw new InvalidOperationException("This embedding column is no longer readable. Refresh the vector sources.");
        var labels = columns.Where(column => !column.VectorStorage && !column.Type.Contains("json")).ToList();
        string? label = new[] { "word", "title", "name", "label", "sense_text", "content", "text", "caption", "description", "body" }.FirstOrDefault(n => labels.Any(c => c.Name == n))
            ?? labels.FirstOrDefault(c => (c.Type == "text" || c.Type.StartsWith("character")) &&
                !new[] { "model", "model_revision", "pipeline", "input_sha256", "sense_sha256" }.Contains(c.Name))?.Name
            ?? labels.FirstOrDefault(c => c.Name == "id")?.Name;
        string labelSql = label == null ? "'Embedding'::text" : $"pg_catalog.left(t.{Q(label)}::text,160)";
        string join = "", description = "Labels from " + (label ?? "row");
        ForeignKeyInfo? context=null;
        var choices = labels.Select(column => new VectorLabelOption("row:" + column.Name, vector.Table + "." + column.Name)).ToList();
        string? chosen=label==null?null:"row:"+label;
        static string Value(string alias, string name) => $"CASE WHEN pg_catalog.octet_length(pg_catalog.to_jsonb({alias}.{Q(name)})::text)>8192 THEN pg_catalog.to_jsonb(pg_catalog.left({alias}.{Q(name)}::text,1500)) ELSE pg_catalog.to_jsonb({alias}.{Q(name)}) END";
        var metadata = new List<string>();
        var primaryKey = await PrimaryKey(relation, ct);
        if (primaryKey.Any(key => !columns.Any(column => column.Name == key && !column.VectorStorage))) primaryKey.Clear();
        foreach (var fk in (await ForeignKeys(ct)).Where(f => f.SourceSchema == vector.Schema && f.SourceTable == vector.Table))
        {
            var target = (await Columns(new(fk.TargetSchema, fk.TargetTable, "r", 0), ct)).Where(column => column.Readable).ToList();
            var targetLabels = target.Where(c => !c.Type.Contains("json") && !c.VectorStorage).ToList();
            string? name = new[] { "word", "title", "name", "label" }.FirstOrDefault(n => targetLabels.Any(c => c.Name == n));
            if (name == null) continue;
            context=fk;
            choices.AddRange(targetLabels.Select(c => new VectorLabelOption("linked:" + c.Name, fk.TargetTable + "." + c.Name)));
            join = $" LEFT JOIN {Q(fk.TargetSchema)}.{Q(fk.TargetTable)} linked ON " + string.Join(" AND ", fk.SourceColumns.Zip(fk.TargetColumns).Select(p => $"t.{Q(p.First)}=linked.{Q(p.Second)}"));
            labelSql = $"COALESCE(left(linked.{Q(name)}::text,160),{labelSql})";
            foreach (var c in target.Where(c => !c.VectorStorage &&
                new[] { "word", "title", "name", "definition", "parts_of_speech", "topics", "tags" }.Contains(c.Name)))
                metadata.Add($"'linked.{c.Name}',{Value("linked", c.Name)}");
            description = $"Labels via declared FK → {fk.TargetSchema}.{fk.TargetTable}.{name}"; break;
        }
        if(join.Length>0)chosen="linked:"+new[]{"word","title","name","label"}.First(n=>choices.Any(c=>c.Key=="linked:"+n));
        if(labelChoice!=null&&choices.Any(c=>c.Key==labelChoice))
        {
            chosen=labelChoice;string name=labelChoice[(labelChoice.IndexOf(':')+1)..];
            labelSql=$"COALESCE(left({(labelChoice.StartsWith("linked:")?"linked":"t")}.{Q(name)}::text,160),'Unlabeled')";
            description="Labels from "+choices.Single(c=>c.Key==labelChoice).Title;
        }
        var identityColumns = primaryKey.Concat(context?.SourceColumns ?? []).ToHashSet(StringComparer.Ordinal);
        var readableMetadata = columns.Where(column => !column.VectorStorage).Take(20).Select(column => column.Name);
        foreach (var name in readableMetadata.Concat(identityColumns).Distinct(StringComparer.Ordinal))
        {
            var value = identityColumns.Contains(name) ? $"pg_catalog.to_jsonb(t.{Q(name)})" : Value("t", name);
            metadata.Add($"'{name.Replace("'", "''")}',{value}");
        }
        var order = primaryKey.Count > 0 ? string.Join(", ", primaryKey.Select(key => "t." + Q(key)))
            : $"pg_catalog.md5(t.{Q(vector.Column)}::text), {labelSql}";
        return new(vector, labelSql, join, metadata.Count == 0 ? "'{}'::jsonb" : "pg_catalog.jsonb_build_object(" + string.Join(",", metadata) + ")",
            order, columns.Any(c => c.Name == "model"), columns.Any(c => c.Name == "model_revision"), columns.Any(c => c.Name == "pipeline"),
            description, primaryKey.ToArray(), choices.ToArray(), chosen, embedding.Type, context);
    }
    public async Task<List<VectorScope>> VectorScopes(VectorSource source, CancellationToken ct)
    {
        if (!source.HasModel && !source.HasRevision && !source.HasPipeline) return [new(null, null)];
        string model = source.HasModel ? "model::text" : "NULL::text";
        string revision = source.HasRevision ? "model_revision::text" : "NULL::text";
        string pipeline = source.HasPipeline ? "pipeline::text" : "NULL::text";
        var rows = await Query($"SELECT {model} AS model,{revision} AS revision,{pipeline} AS pipeline FROM {source.Vector.Qualified} WHERE {Q(source.Vector.Column)} IS NOT NULL GROUP BY 1,2,3 ORDER BY count(*) DESC,1,2,3 LIMIT 100", ct, true);
        return rows.Table.Rows.Cast<DataRow>().Select(r => new VectorScope(r[0] == DBNull.Value ? null : (string)r[0], r[1] == DBNull.Value ? null : (string)r[1], r[2] == DBNull.Value ? null : (string)r[2])).ToList();
    }
    public async Task<List<VectorItem>> VectorRows(VectorSource source, VectorScope scope, string search, double[]? seed, int metric, CancellationToken ct, VectorBookmark? bookmark = null, bool relatedKey = false)
    {
        var v = source.Vector; string column = "t." + Q(v.Column);
        string filter = source.HasModel ? " AND t.model::text IS NOT DISTINCT FROM @model" : "";
        if (source.HasRevision) filter += " AND t.model_revision::text IS NOT DISTINCT FROM @revision";
        if (source.HasPipeline) filter += " AND t.pipeline::text IS NOT DISTINCT FROM @pipeline";
        string distance = seed == null ? "NULL::double precision" : VectorDistance(v, seed, metric);
        string order = seed == null ? source.OrderSql : "distance, " + source.OrderSql;
        var args = new List<(string Name, object Value)> { ("search", search), ("limit", seed == null ? 500 : 25) };
        if (source.HasModel) args.Add(("model", (object?)scope.Model ?? DBNull.Value));
        if (source.HasRevision) args.Add(("revision", (object?)scope.Revision ?? DBNull.Value));
        if (source.HasPipeline) args.Add(("pipeline", (object?)scope.Pipeline ?? DBNull.Value));
        if (seed != null)
        {
            args.Add(("embedding", Embeddings.Serialize(seed)));
            args.Add(("dimensions", seed.Length));
            filter += FiniteDistance(distance);
        }
        if(bookmark!=null)
        {
            var keys=relatedKey?VectorExperimentIdentity.RecordColumns(source):source.Keys;
            if(keys is not {Length:>0} || !keys.Order().SequenceEqual(bookmark.Keys.Keys.Order()))throw new InvalidOperationException("The saved row key no longer matches this table. Explore a fresh sample.");
            int i=0;foreach(var key in keys){string parameter="key"+i++;filter+=$" AND to_jsonb(t.{Q(key)}) IS NOT DISTINCT FROM CAST(@{parameter} AS jsonb)";args.Add((parameter,bookmark.Keys[key]));}
        }
        // Every entry point forces a server READ ONLY transaction, independent of
        // the connection's ordinary SQL editor preference. No generated DDL/DML.
        // Filtered ANN scans can exhaust their candidate list before LIMIT 25.
        // Exact retrieval is the lab default: disable index scans only within
        // this read-only transaction. No index/schema/global setting is changed.
        string exact = seed == null ? "" : "SET LOCAL enable_indexscan=off; SET LOCAL enable_indexonlyscan=off; SET LOCAL enable_bitmapscan=off; ";
        var result = await Query(exact + $"SELECT {source.LabelSql} AS label,{source.MetadataSql}::text AS metadata,{column}::text AS embedding,{distance} AS distance FROM {v.Qualified} t{source.JoinSql} WHERE {column} IS NOT NULL{filter} AND (@search='' OR strpos(lower({source.LabelSql}),lower(@search))>0) ORDER BY {order} LIMIT @limit", ct, true, args.ToArray());
        return result.Table.Rows.Cast<DataRow>().Select(r => new VectorItem(r[0] == DBNull.Value ? "Unlabeled" : (string)r[0], (string)r[1], Embeddings.Parse((string)r[2]), r[3] == DBNull.Value ? null : double.Parse((string)r[3], System.Globalization.CultureInfo.InvariantCulture))).ToList();
    }

    internal async Task<(List<VectorItem> Rows, VectorItem? Seed, int? RankMetric)> ReadVectorInvestigation(
        VectorSource source, VectorScope scope, string filter, VectorInvestigation? view, CancellationToken ct)
    {
        int? rankMetric = view?.AnchorMetric ?? (view?.Anchor is null ? (int?)null : view.Metric);
        if (rankMetric is { } savedMetric)
        {
            int metric = Math.Clamp(savedMetric, 0, 2);
            rankMetric = metric;
            if (view?.Anchor is { } bookmark && VectorInvestigationState.Compatible(source, bookmark))
            {
                var seeds = await VectorRows(source, scope, "", null, 0, ct, bookmark);
                var seed = seeds.FirstOrDefault();
                if (seed is not null && (metric != 0 || seed.Values.Any(component => component != 0)))
                {
                    var ranked = await VectorRows(source, scope, view.AnchorSearch ?? "", seed.Values, metric, ct);
                    return (ranked, seed, rankMetric);
                }
            }
        }
        return (await VectorRows(source, scope, filter, null, 0, ct), null, rankMetric);
    }

    static string VectorDistance(VectorColumn vector, double[] seed, int metric)
    {
        if (seed.Length == 0 || seed.Any(value => !double.IsFinite(value)))
            throw new InvalidOperationException("Enter an embedding with finite components.");
        if (vector.Dimensions is { } dimensions && seed.Length != dimensions)
            throw new InvalidOperationException($"This column requires {dimensions:N0} dimensions. The search vector has {seed.Length:N0}.");
        if (metric == 0 && seed.All(value => value == 0))
            throw new InvalidOperationException("Cosine distance is undefined for a zero vector. Choose L2 distance or select another embedding.");

        string functionSchema = Q(vector.TypeSchema), value = "t." + Q(vector.Column);
        var distance = $"{value} OPERATOR({functionSchema}.{(metric == 1 ? "<->" : metric == 2 ? "<#>" : "<=>")}) CAST(@embedding AS {vector.CastType})";
        // The planner can reorder conditions, so put the dimension check inside the distance expression.
        return vector.Dimensions.HasValue ? distance : $"CASE WHEN {functionSchema}.vector_dims({value}) = @dimensions THEN {distance} END";
    }

    static string FiniteDistance(string distance) => $" AND pg_catalog.abs({distance}) < 'Infinity'::double precision";
}
