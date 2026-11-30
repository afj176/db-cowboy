using DbCowboy;
using System.Data;
using Npgsql;
int checks=0;
void Check(bool value,string name){if(!value)throw new Exception("FAIL: "+name);Console.WriteLine("PASS: "+name);checks++;}
async Task Reject(Func<Task> action,string name){try{await action();}catch{Check(true,name);return;}throw new Exception("FAIL expected rejection: "+name);}
var ct=CancellationToken.None;
const string rawCell = " { \"name\" : \"雪\", \"amount\" : 1.00e+1, \"amount\" : 2 } ";
var jsonCell = CellInspection.From(rawCell);
Check(jsonCell.Raw == rawCell && jsonCell.FormattedJson is { } formattedCell && formattedCell != rawCell &&
    formattedCell.Contains("1.00e+1", StringComparison.Ordinal),
    "the cell inspector preserves the original JSON value separately from its preview");
Check(CellInspection.From(DBNull.Value) is { Raw: null, FormattedJson: null } &&
    CellInspection.From("NULL") is { Raw: "NULL", FormattedJson: null } &&
    CellInspection.From("null") is { Raw: "null", FormattedJson: "null" },
    "cell inspection distinguishes SQL NULL, literal NULL, and JSON null");
var oversizedCell = "\"" + new string('雪', 350_000) + "\"";
Check(CellInspection.From(oversizedCell) is { FormattedJson: null } oversized && oversized.Raw == oversizedCell,
    "large multibyte values retain all raw text without allocating a JSON preview");
object[] numericDisplay = ["10", "1x", "2", "1000000000000000000000000000000000000000002",
    "1000000000000000000000000000000000000000001", "-1e99999", ".0001", "+1.0000e-4", "-0", DBNull.Value,
    "1e100000", "-0.0001", "-0.0001000000000000000000000000000000000001", "1e-100000"];
var numericKeys = numericDisplay.Select((value, index) => (Key: ResultValueOrder.From(value), Index: index));
Check(numericKeys.OrderBy(item => item.Key).Select(item => item.Index).SequenceEqual([9, 5, 12, 11, 8, 13, 6, 7, 2, 0, 4, 3, 10, 1]) &&
    numericKeys.OrderByDescending(item => item.Key).Select(item => item.Index).SequenceEqual([1, 10, 3, 4, 0, 2, 6, 7, 13, 8, 11, 12, 5, 9]),
    "result grid preserves exact decimal order, type grouping, and stable numeric ties");
// SSH host keys are shown and recorded in OpenSSH's form; these values come from ssh-keygen -l.
Check(SshTunnel.Fingerprint([]) == "SHA256:47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU", "an SSH fingerprint is SHA256: and unpadded base64");
var bastionKey = Convert.FromBase64String("AAAAC3NzaC1lZDI1NTE5AAAAIKnxGAqRwf1E0Td+evFbVJeeKceZQv/Bui1aGDMJPwNF");
Check(SshTunnel.Fingerprint(bastionKey) == "SHA256:c0lR8pOQ4ezHN+kl0A0uJzE39NSinDyoD4yg4xaQkk4" &&
    SshTunnel.KeyType("ssh-ed25519") == "ED25519" && SshTunnel.KeyType("rsa-sha2-512") == "RSA" && SshTunnel.KeyType("ssh-rsa") == "RSA" &&
    SshTunnel.KeyType("ecdsa-sha2-nistp256") == "ECDSA", "an ED25519 host key fingerprint and key type match ssh-keygen");
var unknownHost = new SshHostKeyUnknownException("cowboy", "bastion.example.org", 2222, "ED25519", SshTunnel.Fingerprint(bastionKey));
Check(unknownHost.Target == "cowboy@bastion.example.org:2222" && unknownHost.Message.EndsWith("\nED25519 SHA256:c0lR8pOQ4ezHN+kl0A0uJzE39NSinDyoD4yg4xaQkk4", StringComparison.Ordinal) &&
    unknownHost.Message.StartsWith("DB Cowboy has not connected to cowboy@bastion.example.org:2222 before.", StringComparison.Ordinal), "the host-key prompt names user@host:port, the key type and the fingerprint");
const string bastionLine = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIKnxGAqRwf1E0Td+evFbVJeeKceZQv/Bui1aGDMJPwNF";
Check(SshTunnel.KnownHost(["# comment", "other.example.org,bastion.example.org " + bastionLine], "bastion.example.org", 22, bastionKey) &&
    SshTunnel.KnownHost(["[bastion.example.org]:2222 " + bastionLine], "bastion.example.org", 2222, bastionKey) &&
    SshTunnel.KnownHost(["|1|AAECAwQFBgcICQoLDA0ODxAREhM=|5xLC3Fv83ARH0SGg8apxbTGM5wA= " + bastionLine], "bastion.example.org", 2222, bastionKey) &&
    !SshTunnel.KnownHost(["bastion.example.org " + bastionLine], "bastion.example.org", 2222, bastionKey) &&
    !SshTunnel.KnownHost(["bastion.example.org ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOtherKeyOtherKeyOtherKeyOtherKeyOtherKeyOth"], "bastion.example.org", 22, bastionKey) &&
    !SshTunnel.KnownHost(["!bastion.example.org,*.example.org " + bastionLine], "bastion.example.org", 22, bastionKey) &&
    !SshTunnel.KnownHost(["bastion.example.org " + bastionLine, "@revoked * " + bastionLine, "@revoked bastion.example.org " + bastionLine], "bastion.example.org", 22, bastionKey),
    "known_hosts matches plain, bracketed-port and hashed names, and never a different, negated or revoked key");

// Saved engine connections: the JSON holds the address without its password, and the password lives apart, protected.
// The protected store is this Windows account's (DPAPI).
if (OperatingSystem.IsWindows())
{
    var previousDataHome = Environment.GetEnvironmentVariable("DBCOWBOY_DATA_HOME");
    var engineHome = Path.Combine(Path.GetTempPath(), "dbcowboy-engine-" + Guid.NewGuid().ToString("N"));
    Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", engineHome);
    try
    {
        const string engineSecret = "p@ss:w/rd-engine-secret";
        string full = "rediss://cowboy:" + Uri.EscapeDataString(engineSecret) + "@cache.example.org:6380/2";
        var savedAddress = EngineAddress.WithoutPassword(full);
        var stamp = new DateTimeOffset(2026, 11, 29, 9, 30, 0, TimeSpan.FromHours(1));
        var engineList = new List<EngineConnection>
        {
            new() { Engine = "redis", Name = "Cache", Address = savedAddress, PasswordPolicy = "system", Favorite = true, Production = true, LastConnected = stamp },
            new() { Engine = "sqlite", Name = "Field notes", Address = @"C:\data\field notes.db", PasswordPolicy = "ask" }
        };
        Store.Write(EngineConnections.ConnectionsFile, engineList);
        EngineConnections.SetSecret(engineList[0].Id, engineSecret);
        var engineJson = File.ReadAllText(Path.Combine(engineHome, EngineConnections.ConnectionsFile));
        var secretsJson = File.ReadAllText(Path.Combine(engineHome, EngineConnections.SecretsFile));
        var reread = Store.Read<List<EngineConnection>>(EngineConnections.ConnectionsFile)!;
        Check(reread.SequenceEqual(engineList) && savedAddress == "rediss://cowboy@cache.example.org:6380/2" &&
            EngineAddress.WithPassword(savedAddress, engineSecret) == full,
            "saved engine connections round-trip through engine-connections.json");
        foreach (var field in new[] { "\"id\"", "\"engine\"", "\"name\"", "\"address\"", "\"passwordPolicy\"", "\"favorite\"", "\"production\"", "\"lastConnected\"" })
            Check(engineJson.Contains(field, StringComparison.Ordinal), "engine-connections.json uses the shared field name " + field);
        Check(!engineJson.Contains("p@ss", StringComparison.Ordinal) && !engineJson.Contains("p%40ss", StringComparison.Ordinal) && !engineJson.Contains("engine-secret", StringComparison.Ordinal) &&
            !secretsJson.Contains("engine-secret", StringComparison.Ordinal) && !secretsJson.Contains("p@ss", StringComparison.Ordinal),
            "no password text appears in engine-connections.json or in the protected secret file");
        Check(EngineConnections.Secret(engineList[0].Id) == engineSecret && EngineConnections.Secret(engineList[1].Id) is null,
            "a saved engine password is read back for this Windows account by connection id");
        bool entropyRequired = false;
        try { Store.Unprotect(Store.Read<Dictionary<string, string>>(EngineConnections.SecretsFile)![engineList[0].Id.ToString()]); }
        catch (System.Security.Cryptography.CryptographicException) { entropyRequired = true; }
        Check(entropyRequired && Store.Unprotect(Store.Protect("legacy")) == "legacy", "engine secrets need their own entropy; PostgreSQL secrets still read without it");
        EngineConnections.SetSecret(engineList[0].Id, null);
        Check(EngineConnections.Secret(engineList[0].Id) is null, "removing a saved engine connection's secret removes it from the protected store");
        Check(EngineConnections.Ordered([.. engineList, engineList[0] with { Id = Guid.NewGuid(), Name = "Older", Favorite = false, LastConnected = stamp.AddDays(-1) }], "redis").Select(c => c.Name).SequenceEqual(["Cache", "Older"]) &&
            EngineConnections.Recent(engineList).Single().Name == "Cache", "saved engine connections list favorites first, then the most recent");
    }
    finally
    {
        Environment.SetEnvironmentVariable("DBCOWBOY_DATA_HOME", previousDataHome);
        try { Directory.Delete(engineHome, true); } catch (IOException) { }
    }
}

var (profile,password)=CheckTarget.Resolve();
await using var db=new Db(profile with { ReadOnly=false },password);
var serverVersion=await db.Test(ct);Check(serverVersion.StartsWith("17.")||serverVersion.StartsWith("18."),"Docker PostgreSQL 17 or 18 connection");
await db.Query("CREATE EXTENSION IF NOT EXISTS vector; CREATE SCHEMA IF NOT EXISTS cowboy_demo; DROP TABLE IF EXISTS cowboy_demo.documents; DROP TABLE IF EXISTS cowboy_demo.collections; CREATE TABLE cowboy_demo.collections(id integer PRIMARY KEY,name text NOT NULL); CREATE TABLE cowboy_demo.documents(id integer PRIMARY KEY,collection_id integer REFERENCES cowboy_demo.collections(id),title text NOT NULL,body text,metadata jsonb,embedding vector(3),compact halfvec(3)); INSERT INTO cowboy_demo.collections VALUES(1,'Field notes'); INSERT INTO cowboy_demo.documents SELECT i,1,'Note '||i,CASE WHEN i=1 THEN NULL ELSE 'Text '||i END,jsonb_build_object('topic',CASE WHEN i%2=0 THEN 'engineering' ELSE 'design' END),ARRAY[sin(i::float),cos(i::float),i/600.0]::vector,ARRAY[sin(i::float),cos(i::float),i/600.0]::halfvec FROM generate_series(1,600) i; CREATE INDEX ON cowboy_demo.documents USING hnsw(embedding vector_cosine_ops)",ct,false);
Check((await db.Relations(ct)).Any(x=>x.Schema=="cowboy_demo"&&x.Name=="documents"),"schema discovery");
const string editorBatch = "SELECT 1;\nSELECT '雪🙂', missing_editor_column;\nSELECT 3;";
var editorSpans = SqlLanguage.StatementSpans(editorBatch).ToArray();
int failingEditorStatement = -1;
SqlSpan? editorError = null;
try { await db.QueryEditor(editorSpans.Select(span => span.TextIn(editorBatch)).ToArray(), ct, true, index => failingEditorStatement = index); }
catch (PostgresException error) when (error.SqlState == "42703" && failingEditorStatement == 1)
{
    editorError = SqlLanguage.ErrorSpan(editorBatch, editorSpans[failingEditorStatement], error.Position);
}
Check(editorError?.Start == editorBatch.IndexOf("missing_editor_column", StringComparison.Ordinal) && editorError?.TextIn(editorBatch) == "m",
    "editor SQL maps a later statement's PostgreSQL position past multibyte and supplementary characters");
Check(SqlLanguage.ErrorSpan("🙂", new(0, 2), 1)?.TextIn("🙂") == "🙂" && SqlLanguage.ErrorSpan("🙂", new(0, 2), 2) == new SqlSpan(2, 2),
    "editor SQL selects a full surrogate pair and permits a position at the end of input");
Check(SqlLanguage.StatementSpans("CREATE RULE r AS ON INSERT TO t DO ALSO (SELECT 1; SELECT 2); SELECT ';'; -- done").Count() == 2,
    "the editor preserves semicolons inside PostgreSQL rule bodies and quoted values");
const string ruleBatch = """
    CREATE TEMP TABLE editor_rule_probe (value integer) ON COMMIT DROP;
    CREATE RULE probe AS ON INSERT TO editor_rule_probe DO INSTEAD
        (NOTIFY editor_rule_probe; NOTIFY editor_rule_probe_alt);
    SELECT 7;
    """;
var ruleStatements = SqlLanguage.StatementSpans(ruleBatch).Select(span => span.TextIn(ruleBatch)).ToArray();
var ruleResults = await db.QueryEditor(ruleStatements, ct, false, _ => { });
Check(ruleStatements.Length == 3 && (string)ruleResults.Table.Rows[0][0] == "7",
    "a PostgreSQL rule with multiple actions runs as a single editor statement");
int failedWrite = -1;
try
{
    await db.QueryEditor(["INSERT INTO cowboy_demo.collections VALUES (700, 'rollback probe');", "SELECT missing_editor_write;"],
        ct, false, index => failedWrite = index);
}
catch (PostgresException error) when (error.SqlState == "42703") { }
var editorRollback = await db.Query("SELECT count(*) FROM cowboy_demo.collections WHERE id=700", ct, true);
Check(failedWrite == 1 && (string)editorRollback.Table.Rows[0][0] == "0", "editor SQL maps the failed statement and rolls back earlier writes");
var schemaBefore = await db.ReadWorkspaceSchema(ct);
if (schemaBefore.Extensions.Any(item => item is { Name: "file_fdw", Available: true, Installed: false }))
{
    await db.Query("""
        DO $fixture$ BEGIN
            EXECUTE 'CRE' || 'ATE EXTENSION file_fdw';
            EXECUTE 'CRE' || 'ATE TABLE cowboy_demo.refresh_probe (embedding vector(3))';
        END $fixture$;
        """, ct, false);
    try
    {
        var refreshed = await db.ReadWorkspaceSchema(ct);
        Check(refreshed.Relations.Any(relation => relation is { Schema: "cowboy_demo", Name: "refresh_probe" }) &&
            refreshed.Vectors.Any(vector => vector is { Schema: "cowboy_demo", Table: "refresh_probe", Dimensions: 3 }) &&
            PgExtensions.PagesFor(refreshed.Extensions).Any(entry => entry.Page.Key == "fdw" &&
                entry.Extensions.Any(extension => extension.Name == "file_fdw")),
            "the workspace schema read finds relations, vector sources and extension destinations after indirect SQL writes");
    }
    finally
    {
        await db.Query("DROP TABLE cowboy_demo.refresh_probe; DROP EXTENSION file_fdw", ct, false);
    }
    var removed = await db.ReadWorkspaceSchema(ct);
    Check(removed.Relations.All(relation => relation is not { Schema: "cowboy_demo", Name: "refresh_probe" }) &&
        removed.Vectors.All(vector => vector is not { Schema: "cowboy_demo", Table: "refresh_probe" }) &&
        PgExtensions.PagesFor(removed.Extensions).All(entry => entry.Extensions.All(extension => extension.Name != "file_fdw")),
        "the next workspace schema read removes dropped relations, vector sources and extension destinations");
}
await db.Query("""
    CREATE TABLE cowboy_demo.partition_check (id integer PRIMARY KEY, label text) PARTITION BY RANGE (id);
    CREATE TABLE cowboy_demo.partition_check_branch PARTITION OF cowboy_demo.partition_check
        FOR VALUES FROM (0) TO (100) PARTITION BY RANGE (id);
    CREATE TABLE cowboy_demo.partition_check_leaf PARTITION OF cowboy_demo.partition_check_branch FOR VALUES FROM (0) TO (100);
    CREATE TABLE cowboy_demo.partition_check_other PARTITION OF cowboy_demo.partition_check FOR VALUES FROM (100) TO (200);
    CREATE INDEX ON cowboy_demo.partition_check_other (label);
    INSERT INTO cowboy_demo.partition_check SELECT id, 'partition fixture' FROM generate_series(1, 120) id;
    CREATE TABLE cowboy_demo.empty_partition_check (id integer) PARTITION BY RANGE (id);
    ANALYZE cowboy_demo.partition_check_leaf;
    ANALYZE cowboy_demo.partition_check_other;
    SELECT pg_catalog.pg_stat_force_next_flush();
    """, ct, false);
var nestedPartition = await db.TableFacts(new("cowboy_demo", "partition_check", "p", 120), ct);
var directLeafSize = await db.Query("""
    SELECT pg_catalog.pg_size_pretty(pg_catalog.pg_total_relation_size('cowboy_demo.partition_check_leaf') +
                                      pg_catalog.pg_total_relation_size('cowboy_demo.partition_check_other'))
    """, ct, true);
Check(nestedPartition is { StorageRelations: 2, Indexes: 3, LiveRows: 120, LastAnalyzed: not null } &&
    nestedPartition.TotalSize == (string)directLeafSize.Table.Rows[0][0],
    "partition overview sums nested leaf storage, real indexes, row estimates and recorded maintenance");
var emptyPartition = await db.TableFacts(new("cowboy_demo", "empty_partition_check", "p", 0), ct);
Check(emptyPartition is { StorageRelations: 0, Indexes: 0, TotalSize: "0 bytes", LiveRows: null, LastAnalyzed: null },
    "empty partitioned table has zero storage and unavailable row and maintenance statistics");
Check(await db.TableFacts(new("cowboy_demo", "no_such_partition", "p", 0), ct) is null,
    "a missing relation is distinguishable from an empty partitioned table");
var vectors=await db.Vectors(ct);Check(vectors.Count(x=>x.Schema=="cowboy_demo")==2,"vector and halfvec discovery");
var r=await db.Query("SELECT * FROM cowboy_demo.documents ORDER BY id LIMIT 250",ct,true);Check(r.Table.Rows.Count==250,"page row count");Check(r.Table.Rows[0]["body"]==DBNull.Value,"SQL NULL preserved");Check(((string)r.Table.Rows[0]["embedding"]).StartsWith("["),"unmapped pgvector display");
await db.Query("CREATE TABLE cowboy_demo.paging_probe (id integer PRIMARY KEY); INSERT INTO cowboy_demo.paging_probe SELECT generate_series(1, 250)", ct, false);
try
{
    var paging = (await db.Relations(ct)).Single(table => table is { Schema: "cowboy_demo", Name: "paging_probe" });
    var pagingKey = await db.PrimaryKey(paging, ct);
    var fullLastPage = await db.BrowseRows(paging, pagingKey, 0, ct);
    Check(fullLastPage.Ordered && fullLastPage.Rows.Rows.Count == 250 && !fullLastPage.HasNext,
        "a full final table page does not offer an empty next page");
    await db.Query("INSERT INTO cowboy_demo.paging_probe VALUES (251)", ct, false);
    var firstPage = await db.BrowseRows(paging, pagingKey, 0, ct);
    var secondPage = await db.BrowseRows(paging, pagingKey, 1, ct);
    Check(firstPage.HasNext && firstPage.Rows.Rows.Count == 250 && (string)firstPage.Rows.Rows[249]["id"] == "250" &&
        !secondPage.HasNext && secondPage.Rows.Rows.Count == 1 && (string)secondPage.Rows.Rows[0]["id"] == "251",
        "table paging uses a lookahead without including it in the visible result or export");
    var unordered = await db.BrowseRows(paging, [], 0, ct);
    Check(!unordered.Ordered && unordered.HasNext && unordered.Rows.Rows.Count == 250,
        "table paging keeps the lookahead when no readable primary key determines row order");
}
finally { await db.Query("DROP TABLE cowboy_demo.paging_probe", ct, false); }
var metadata=await db.Query("SELECT conname FROM pg_constraint WHERE contype='f' AND conrelid='cowboy_demo.documents'::regclass",ct,true);Check(metadata.Table.Rows.Count==1,"foreign key discovery");
await Reject(()=>db.Query("UPDATE cowboy_demo.documents SET title='blocked' WHERE id=1",ct,true),"read-only transaction rejects writes");
Check((string)(await db.Query("SELECT title FROM cowboy_demo.documents WHERE id=1",ct,true)).Table.Rows[0][0]=="Note 1","read-only rejected write did not persist");
try
{
    await db.Query("SET TRANSACTION READ WRITE", ct, true);
    Check(false, "read-only access mode is fixed before user SQL");
}
catch (PostgresException error) when (error.SqlState == PostgresErrorCodes.ActiveSqlTransaction)
{
    Check(true, "read-only access mode is fixed before user SQL");
}
foreach (var boundary in new[] { "BEGIN", "START TRANSACTION", "COMMIT", "END", "ROLLBACK", "ABORT", "PREPARE TRANSACTION 'fixture'" })
{
    try
    {
        await db.Query($"SELECT 1; /* transaction control */ {boundary}", ct, false);
        Check(false, $"managed batch rejects {boundary}");
    }
    catch (InvalidOperationException error) when (error.Message == "Run SQL within the transaction managed by DB Cowboy.")
    {
        Check(true, $"managed batch rejects {boundary}");
    }
}
Check(SqlLanguage.HasSingleStatement("SELECT $雪$semicolon; COMMIT$雪$; -- trailing comment") &&
    !SqlLanguage.HasSingleStatement("SELECT 'semi;colon'; SELECT 2"),
    "plan review distinguishes statement separators from quoted content");
await Reject(()=>db.Query("INSERT INTO cowboy_demo.collections VALUES(99,'rollback'); SELECT 1/0",ct,false),"SQL error rolls back transaction");Check((string)(await db.Query("SELECT count(*) FROM cowboy_demo.collections WHERE id=99",ct,true)).Table.Rows[0][0]=="0","multi-statement rollback");
var multi=await db.Query("SELECT 1 AS first; SELECT 2 AS second",ct,true);Check(multi.Table.Columns[0].ColumnName=="second","last result set policy");
var large=await db.Query("SELECT generate_series(1,2100)",ct,true);Check(large.Table.Rows.Count==2000&&large.Truncated,"result display cap");
var quoted=Db.Q("odd\" table");Check(quoted=="\"odd\"\" table\"","identifier quoting");
var search=await db.Query("SELECT id,embedding <=> CAST(@v AS vector) AS distance FROM cowboy_demo.documents ORDER BY embedding <=> CAST(@v AS vector) LIMIT 25",ct,true,("v","[0.84147096,0.5403023,0.0016666667]"));Check((string)search.Table.Rows[0][0]=="1","cosine nearest neighbor order");
var half=await db.Query("SELECT id FROM cowboy_demo.documents ORDER BY compact <-> CAST(@v AS halfvec) LIMIT 25",ct,true,("v","[0.84147096,0.5403023,0.0016666667]"));Check(half.Table.Rows.Count==25,"halfvec nearest neighbors");
using(var cancel=new CancellationTokenSource(250)){await Reject(()=>db.Query("SELECT pg_sleep(10)",cancel.Token,true),"query cancellation");}
Check((string)(await db.Query("SELECT 1",ct,true)).Table.Rows[0][0]=="1","connection reusable after cancellation");
var pca=Embeddings.Pca(new[]{new[]{-2d,-4d,0d},new[]{0d,0d,0d},new[]{2d,4d,0d}});Check(pca.Dimensions==3&&pca.Explained>.999,"PCA collinear explained variance");Check(pca.Points.All(p=>p.All(double.IsFinite)),"PCA finite coordinates");
var same=Embeddings.Pca(new[]{new[]{1d,1d},new[]{1d,1d}});Check(same.Explained==0&&same.Points.All(x=>x.All(v=>v==0)),"PCA identical-vector degeneracy");
await Reject(()=>Task.Run(()=>Embeddings.Parse("[1e999,2]")),"non-finite vectors rejected");await Reject(()=>Task.Run(()=>Embeddings.Pca(new[]{new[]{1d},new[]{1d,2d}})),"mixed dimensions rejected");
if (OperatingSystem.IsWindows())
    Check(Store.Unprotect(Store.Protect("integration password")) == "integration password", "Windows DPAPI round trip");
var scratch=Path.Combine(Directory.GetCurrentDirectory(),"artifacts","checks");Directory.CreateDirectory(scratch);var csv=new DataTable();csv.Columns.Add("quoted,header");csv.Rows.Add("a\"b\nc");Db.Csv(csv,Path.Combine(scratch,"quoted.csv"));Check(File.ReadAllText(Path.Combine(scratch,"quoted.csv")).Contains("\"a\"\"b\nc\""),"CSV newline and quote escaping");
Check(Db.CsvText(csv) == File.ReadAllText(Path.Combine(scratch, "quoted.csv")), "clipboard and file CSV preserve the same visible text");
var formulas = new DataTable(); formulas.Columns.Add("text"); formulas.Columns.Add("number", typeof(int));
formulas.Rows.Add("=HYPERLINK(\"x\")", -5); formulas.Rows.Add("-12.5", 3); formulas.Rows.Add("@cmd", 0);
var formulaCsv = Db.CsvText(formulas);
Check(formulaCsv.Contains("\"'=HYPERLINK(\"\"x\"\")\"") && formulaCsv.Contains("\"-5\"") && formulaCsv.Contains("\"-12.5\"") && formulaCsv.Contains("\"'@cmd\""),
    "CSV neutralizes spreadsheet formulas but keeps numbers exact");
Console.WriteLine($"{checks} checks passed. Docker fixture cowboy_demo retained for UI verification.");
// Advanced workspace regression gates.
var multiple=await db.Query("SELECT 1 AS x; SELECT 2 AS y",ct,true);Check(multiple.Results.Count==2,"all result sets preserved");
var duplicates=await db.Query("SELECT 1 AS a,2 AS a,3 AS a_1,4 AS a",ct,true);Check(duplicates.Table.Columns.Count==4&&duplicates.Table.Columns.Cast<DataColumn>().Select(c=>c.ColumnName).Distinct().Count()==4,"duplicate aliases safely disambiguated");
var columns=await db.Columns(new("cowboy_demo","documents","r",600),ct);Check(columns.Any(c=>c.Name=="title"&&!c.Nullable)&&columns.Any(c=>c.Name=="body"&&c.Nullable),"catalog nullable metadata");
var editorRole = "dbcowboy_editor_" + Guid.NewGuid().ToString("N");
await db.Query($"""
    CREATE TABLE cowboy_demo.role_edit_check (id integer, note text NOT NULL, private_note text,
        computed text GENERATED ALWAYS AS (note || '!') STORED, PRIMARY KEY (id) INCLUDE (note));
    INSERT INTO cowboy_demo.role_edit_check (id, note) VALUES (1, 'original');
    CREATE TABLE cowboy_demo.column_read_check (id integer PRIMARY KEY, note text NOT NULL);
    INSERT INTO cowboy_demo.column_read_check VALUES (99, 'visible');
    CREATE TABLE cowboy_demo.vector_grant_check (
        id integer PRIMARY KEY, label text NOT NULL, model text NOT NULL, embedding vector(3), withheld halfvec(3),
        other_embeddings vector[]
    );
    INSERT INTO cowboy_demo.vector_grant_check VALUES
        (1, 'Anchor', 'hidden scope', '[1,0,0]', '[1,0,0]', ARRAY['[1,0,0]'::vector]),
        (2, 'Near', 'hidden scope', '[0.9,0.1,0]', '[0.9,0.1,0]', NULL);
    CREATE TYPE cowboy_demo.vector AS ENUM ('not an embedding');
    CREATE TABLE cowboy_demo.vector_name_check (name_collision cowboy_demo.vector);
    CREATE ROLE {Db.Q(editorRole)} LOGIN PASSWORD 'fixture-editor';
    GRANT USAGE ON SCHEMA cowboy_demo TO {Db.Q(editorRole)};
    GRANT SELECT ON cowboy_demo.role_edit_check, cowboy_demo.collections TO {Db.Q(editorRole)};
    GRANT INSERT (id, note), UPDATE (id, note) ON cowboy_demo.role_edit_check TO {Db.Q(editorRole)};
    GRANT SELECT (note), UPDATE (note) ON cowboy_demo.column_read_check TO {Db.Q(editorRole)};
    GRANT SELECT (label, embedding, other_embeddings) ON cowboy_demo.vector_grant_check TO {Db.Q(editorRole)};
    GRANT SELECT ON cowboy_demo.vector_name_check TO {Db.Q(editorRole)};
    """, ct, false);
try
{
    await using var editor = new Db(profile with { Username = editorRole, ReadOnly = false }, "fixture-editor");
    Check(await editor.FindReadableRelation("cowboy_demo", "column_read_check", ct) is { ObjectId: not null } &&
        await editor.FindReadableRelation("cowboy_demo", "documents", ct) is null,
        "saved table lookup finds a relation with column grants and omits a hidden relation");
    var editableRelation = new Relation("cowboy_demo", "role_edit_check", "r", 1);
    var actualKeys = await editor.PrimaryKey(editableRelation, ct);
    var editableColumns = await editor.Columns(editableRelation, ct);
    var rights = await editor.EditAccess(editableRelation, editableColumns, actualKeys, ct);
    Check(actualKeys.SequenceEqual(["id"]), "primary key excludes covering index columns");
    Check(rights is { Insert: true, Update: true, Delete: false }, "column grants enable only their row actions");
    Check(editableColumns.Where(column => column.CanAssign(ChangeKind.Insert, actualKeys)).Select(column => column.Name)
            .SequenceEqual(["id", "note"]) &&
        editableColumns.Where(column => column.CanAssign(ChangeKind.Update, actualKeys)).Select(column => column.Name)
            .SequenceEqual(["note"]), "row editor fields respect column grants, key columns and generated values");
    var readOnlyRelation = new Relation("cowboy_demo", "collections", "r", 1);
    var readOnlyRights = await editor.EditAccess(readOnlyRelation, await editor.Columns(readOnlyRelation, ct),
        await editor.PrimaryKey(readOnlyRelation, ct), ct);
    Check(readOnlyRights == default, "a read-only table role cannot stage row changes");
    var partial = (await editor.Relations(ct)).Single(item => item.Schema == "cowboy_demo" && item.Name == "column_read_check");
    var partialKeys = await editor.PrimaryKey(partial, ct);
    var partialColumns = await editor.Columns(partial, ct);
    var preview = await editor.BrowseRows(partial, partialKeys, 0, ct);
    var draft = await editor.TableDraft(partial, ct);
    var draftRows = (await editor.Query(draft, ct, true)).Table;
    Check(preview.PartialProjection && !preview.Ordered && preview.Rows.Columns.Count == 1 &&
        preview.Rows.Columns[0].ColumnName == "note" && (string)preview.Rows.Rows[0][0] == "visible" &&
        partialColumns.Where(column => column.Readable).Select(column => column.Name).SequenceEqual(["note"]) &&
        draftRows.Columns.Count == 1 && (string)draftRows.Rows[0][0] == "visible",
        "column grants limit browser data, metadata, key ordering and SQL drafts");
    Check(await editor.EditAccess(partial, partialColumns, partialKeys, ct) == default,
        "a restricted projection cannot stage edits without a complete read snapshot");
    var allowedVectors = await editor.Vectors(ct);
    Check(allowedVectors is [{ Table: "vector_grant_check", Column: "embedding", TypeSchema: "public" }],
        "restricted vector discovery includes the granted embedding and excludes withheld or unrelated types");
    var allowedSource = await editor.VectorSource(allowedVectors[0], ct, "row:model");
    var grantedScope = (await editor.VectorScopes(allowedSource, ct)).Single();
    var vectorRows = await editor.VectorRows(allowedSource, grantedScope, "", null, 0, ct);
    static bool ContainsLabelOnly(VectorItem row)
    {
        using var detail = System.Text.Json.JsonDocument.Parse(row.Metadata);
        return detail.RootElement.EnumerateObject().Select(member => member.Name).SequenceEqual(["label"]);
    }
    Check(allowedSource.Keys is { Length: 0 } && !allowedSource.HasModel && allowedSource.LabelKey == "row:label" &&
        vectorRows.Select(row => row.Label).Order().SequenceEqual(["Anchor", "Near"]) &&
        vectorRows.All(ContainsLabelOnly),
        "restricted vector sampling and labels do not reference inaccessible metadata or key columns");
    var nearest = await editor.VectorRows(allowedSource, grantedScope, "", [1, 0, 0], 0, ct);
    var coverage = await editor.VectorHealth(allowedSource, grantedScope, ct);
    Check(nearest.Count == 2 && nearest[0].Label == "Anchor" && coverage is { Rows: 2, Embedded: 2 },
        "restricted sources support exact neighbors and coverage with an embedding column grant");
    var original = (await editor.Query("SELECT * FROM cowboy_demo.role_edit_check", ct, true)).Table.Rows[0];
    await editor.CommitChanges([new(ChangeKind.Update, editableRelation, new() { ["note"] = "revised" },
        PendingChange.Snapshot(original))], ct);
    var revised = (await editor.Query("SELECT note FROM cowboy_demo.role_edit_check WHERE id = 1", ct, true)).Table.Rows[0][0];
    Check((string)revised == "revised", "staged update succeeds with the connected role's column grant");
}
finally
{
    await db.Query($"DROP OWNED BY {Db.Q(editorRole)}; DROP ROLE {Db.Q(editorRole)}; DROP TABLE cowboy_demo.role_edit_check, cowboy_demo.column_read_check, cowboy_demo.vector_grant_check, cowboy_demo.vector_name_check; DROP TYPE cowboy_demo.vector;", ct, false);
}
var edges=await db.ForeignKeys(ct);Check(edges.Any(k=>k.SourceTable=="documents"&&k.SourceColumns.SequenceEqual(new[]{"collection_id"})&&k.TargetColumns.SequenceEqual(new[]{"id"})),"structured relationship metadata");
var graphConstraints = Enumerable.Range(0, 42).Select(index =>
    $"CONSTRAINT ref_{index:00} FOREIGN KEY (parent_id) REFERENCES cowboy_demo.collections(id)");
await db.Query("CREATE TABLE cowboy_demo.graph_cap (parent_id integer, " + string.Join(", ", graphConstraints) + ")", ct, false);
var cappedGraph = await db.Relationships(new("cowboy_demo", "graph_cap", "r", 0), false, ct);
Check(cappedGraph.Limited && cappedGraph.Links.Count == 40 && cappedGraph.Links[0].Key.Name == "ref_00" &&
    cappedGraph.Links[^1].Key.Name == "ref_39", "relationship graph reports the limit and deterministic constraint order");
var completions=await db.Completions(ct);Check(completions.Any(c=>c.Label=="cowboy_demo.documents"&&c.Insert=="\"cowboy_demo\".\"documents\""),"schema-aware quoted completion");
var statements="SELECT 'a;b'; /* nested /* ; */ comment */ SELECT $$body;still$$; SELECT 3;";Check(SqlLanguage.CurrentStatement(statements,statements.IndexOf("body",StringComparison.Ordinal)).Contains("$$body;still$$"),"statement lexer ignores strings and nested comment semicolons");
Check(SqlLanguage.Tokens("SELECT E'a\\\';b'; SELECT 2").Count(t=>t.Kind==SqlTokenKind.String)==1,"escaped PostgreSQL strings lexed as one token");
var raw="select 'a; b' as literal, 4+2 as answer -- keep comment\nfrom (select 1) s where true";var formatted=SqlLanguage.Format(raw);Check((string)(await db.Query(formatted,ct,true)).Table.Rows[0][0]=="a; b","formatter preserves SQL string/comment semantics");
foreach (var (lineEnding, name) in new[] { ("\n", "LF"), ("\r\n", "CRLF"), ("\r", "CR") })
{
    var continued = $"  select 'a'{lineEnding}'b' AS label -- keep{lineEnding}from (select 1) s  ";
    var expected = $"  SELECT 'a'{lineEnding}'b' AS label -- keep{lineEnding}FROM (SELECT 1) s  ";
    var formattedContinuation = SqlLanguage.Format(continued);
    Check(formattedContinuation == expected && SqlLanguage.Format(formattedContinuation) == expected &&
        (string)(await db.Query(formattedContinuation, ct, true)).Table.Rows[0]["label"] == "ab",
        $"SQL formatting preserves whitespace, comments, and executable string continuation with {name}");
}
Check(SqlLanguage.Complete("doc",completions).Any(c=>c.Label=="documents"),"completion prefix matching");
const string importedSql = "SELECT '雪🙂';\r\n-- Next line\n";
var encodings = new System.Text.Encoding[]
{
    new System.Text.UTF8Encoding(false), new System.Text.UTF8Encoding(true),
    new System.Text.UnicodeEncoding(false, true), new System.Text.UnicodeEncoding(true, true),
    new System.Text.UTF32Encoding(false, true), new System.Text.UTF32Encoding(true, true)
};
foreach (var encoding in encodings)
    Check(SqlLanguage.DecodeFile([.. encoding.GetPreamble(), .. encoding.GetBytes(importedSql)]) == importedSql,
        $"SQL import preserves Unicode and line endings in {encoding.WebName} (BOM length {encoding.GetPreamble().Length})");
foreach (byte[] malformed in new byte[][]
{
    [0xC0, 0x80],
    [0xFF, 0xFE, 0x00, 0xD8],
    [0x00, 0x00, 0xFE, 0xFF, 0x00, 0x11, 0x00, 0x00],
    [0x41, 0x00, 0x42]
})
{
    try
    {
        SqlLanguage.DecodeFile(malformed);
        throw new Exception("FAIL: SQL import accepted malformed text.");
    }
    catch (InvalidDataException)
    {
        Check(true, $"SQL import rejects malformed text ({Convert.ToHexString(malformed)})");
    }
}
foreach (var fragment in new[] { "SELECT 'tit", "SELECT \"tit", "SELECT $tag$tit", "-- tit", "/* outer /* inner */ tit" })
    Check(SqlLanguage.CompleteAt(fragment, fragment.Length, completions) is null,
        $"SQL completion stays outside a quoted fragment or comment ({fragment})");
foreach (var (fragment, expected) in new[]
{
    ("SELECT * FROM cowboy_demo.doc", "\"documents\""),
    ("SELECT documents.tit", "\"title\""),
    ("SELECT d.tit", "\"title\""),
    ("SELECT \"documents\".tit", "\"title\"")
})
{
    var suggestion = SqlLanguage.CompleteAt(fragment, fragment.Length, completions);
    var separator = fragment.LastIndexOf('.');
    Check(suggestion?.Prefix == new SqlSpan(separator + 1, fragment.Length) &&
        suggestion.Value.Items.Any(item => item.Insert == expected),
        $"SQL completion preserves the qualifier in {fragment}");
}
await db.Query("DROP TABLE IF EXISTS cowboy_demo.row_ops; CREATE TABLE cowboy_demo.row_ops(id integer PRIMARY KEY,label text NOT NULL DEFAULT 'default',n integer,generated integer GENERATED ALWAYS AS (n*2) STORED)",ct,false);
var rel=(await db.Relations(ct)).Single(relation => relation is { Schema: "cowboy_demo", Name: "row_ops" });
var insert=new PendingChange(ChangeKind.Insert,rel,new(){{"id","1"},{"n","4"}},[]);await db.CommitChanges([insert],ct);var inserted=await db.Query("SELECT * FROM cowboy_demo.row_ops WHERE id=1",ct,true);Check((string)inserted.Table.Rows[0]["label"]=="default"&&(string)inserted.Table.Rows[0]["generated"]=="8","staged insert uses defaults and generated fields");
Check((await db.Columns(rel,ct)).Single(c=>c.Name=="generated").Generated,"generated catalog flag");
var snapshot=PendingChange.Snapshot(inserted.Table.Rows[0]);await db.CommitChanges([new(ChangeKind.Update,rel,new(){{"label","hello"},{"n",null}},snapshot)],ct);var after=await db.Query("SELECT * FROM cowboy_demo.row_ops WHERE id=1",ct,true);Check((string)after.Table.Rows[0]["label"]=="hello"&&after.Table.Rows[0]["n"]==DBNull.Value,"staged typed edit and NULL");
var reviewed = new PendingChange(ChangeKind.Update, rel, new() { ["n"] = "NULL", ["label"] = "a\nb" }, PendingChange.Snapshot(after.Table.Rows[0]));
Check(reviewed.ReviewValues() == "n = SQL NULL → \"NULL\"\nlabel = \"hello\" → \"a\\nb\"" &&
    reviewed.ReviewOriginal().Contains("n = SQL NULL", StringComparison.Ordinal) &&
    (new PendingChange(ChangeKind.Insert, rel, [], [])).ReviewValues() == "Use database defaults for every column.",
    "staged review distinguishes SQL NULL, literal text, original values and defaults");
await Reject(()=>db.CommitChanges([new(ChangeKind.Insert,rel,new(){{"id","2"}},[]),new(ChangeKind.Update,rel,new(){{"label","stale"}},snapshot)],ct),"staged batch rejects concurrent changes");Check((string)(await db.Query("SELECT count(*) FROM cowboy_demo.row_ops WHERE id=2",ct,true)).Table.Rows[0][0]=="0","entire staged batch rolls back on conflict");
await db.Query("""
    CREATE FUNCTION cowboy_demo.pause_staged_insert() RETURNS trigger LANGUAGE plpgsql AS $$
    BEGIN
        IF NEW.id = 11 THEN PERFORM pg_sleep(20); END IF;
        IF NEW.id = 12 THEN PERFORM pg_sleep(3); END IF;
        RETURN NEW;
    END;
    $$;
    CREATE TRIGGER pause_staged_insert BEFORE INSERT ON cowboy_demo.row_ops
        FOR EACH ROW EXECUTE FUNCTION cowboy_demo.pause_staged_insert();
    CREATE CONSTRAINT TRIGGER pause_staged_commit AFTER INSERT ON cowboy_demo.row_ops
        DEFERRABLE INITIALLY DEFERRED FOR EACH ROW WHEN (NEW.id = 12)
        EXECUTE FUNCTION cowboy_demo.pause_staged_insert();
    """, ct, false);
async Task<bool> WaitForSleepingWrite(string command, Task write)
{
    for (var attempt = 0; attempt < 50 && !write.IsCompleted; attempt++)
    {
        var probe = await db.Query("SELECT count(*) FROM pg_stat_activity WHERE wait_event = 'PgSleep' AND query LIKE @command",
            ct, true, ("command", command));
        if ((string)probe.Table.Rows[0][0] == "1") return true;
        await Task.Delay(50);
    }
    return false;
}
using (var writeCancellation = new CancellationTokenSource(TimeSpan.FromSeconds(12)))
{
    var pendingWrite = db.CommitChanges([
        new(ChangeKind.Insert, rel, new() { ["id"] = "10" }, []),
        new(ChangeKind.Insert, rel, new() { ["id"] = "11" }, [])
    ], writeCancellation.Token);
    var running = await WaitForSleepingWrite("INSERT INTO \"cowboy_demo\".\"row_ops\"%", pendingWrite);
    await writeCancellation.CancelAsync();
    var canceled = false;
    try { await pendingWrite; }
    catch (OperationCanceledException) { canceled = true; }
    var committed = await db.Query("SELECT count(*) FROM cowboy_demo.row_ops WHERE id IN (10,11)", ct, true);
    Check(running && canceled && (string)committed.Table.Rows[0][0] == "0", "canceling an in-flight staged batch rolls back earlier inserts");
}
await db.Query("DROP TRIGGER pause_staged_insert ON cowboy_demo.row_ops", ct, false);
using (var commitCancellation = new CancellationTokenSource(TimeSpan.FromSeconds(12)))
{
    var pendingCommit = db.CommitChanges([new(ChangeKind.Insert, rel, new() { ["id"] = "12" }, [])], commitCancellation.Token);
    var committing = await WaitForSleepingWrite("COMMIT%", pendingCommit);
    await commitCancellation.CancelAsync();
    await pendingCommit;
    var committed = await db.Query("SELECT count(*) FROM cowboy_demo.row_ops WHERE id = 12", ct, true);
    Check(committing && (string)committed.Table.Rows[0][0] == "1", "canceling after COMMIT starts waits for the committed batch");
}
await db.Query("DELETE FROM cowboy_demo.row_ops WHERE id = 12", ct, false);
using (var queryCancellation = new CancellationTokenSource(TimeSpan.FromSeconds(12)))
{
    var pendingQuery = db.Query("INSERT INTO cowboy_demo.row_ops(id) VALUES(12); SELECT 42 AS result", queryCancellation.Token, false);
    var committing = await WaitForSleepingWrite("COMMIT%", pendingQuery);
    await queryCancellation.CancelAsync();
    var result = await pendingQuery;
    var committed = await db.Query("SELECT count(*) FROM cowboy_demo.row_ops WHERE id = 12", ct, true);
    Check(committing && (string)result.Table.Rows[0][0] == "42" && (string)committed.Table.Rows[0][0] == "1",
        "canceling a reviewed SQL batch after COMMIT starts preserves the write and result");
}
var extensionState = await db.Query("SELECT count(*) FROM pg_available_extensions WHERE name = 'hstore' AND installed_version IS NULL", ct, true);
if ((string)extensionState.Table.Rows[0][0] == "1")
{
    using var extensionCancellation = new CancellationTokenSource(TimeSpan.FromSeconds(12));
    var pendingSql = db.Query("INSERT INTO cowboy_demo.row_ops(id) VALUES(13); CREATE EXTENSION hstore WITH SCHEMA cowboy_demo; SELECT pg_sleep(20)",
        extensionCancellation.Token, false);
    var running = await WaitForSleepingWrite("%SELECT pg_sleep(20)%", pendingSql);
    await extensionCancellation.CancelAsync();
    var canceled = false;
    try { await pendingSql; }
    catch (OperationCanceledException) { canceled = true; }
    var rolledBack = await db.Query("""
        SELECT (SELECT count(*) FROM cowboy_demo.row_ops WHERE id = 13),
               (SELECT count(*) FROM pg_extension WHERE extname = 'hstore')
        """, ct, true);
    Check(running && canceled && (string)rolledBack.Table.Rows[0][0] == "0" && (string)rolledBack.Table.Rows[0][1] == "0",
        "canceling reviewed SQL before COMMIT rolls back extension DDL and earlier writes");
}
await db.Query("DROP TRIGGER pause_staged_commit ON cowboy_demo.row_ops; DROP FUNCTION cowboy_demo.pause_staged_insert(); DELETE FROM cowboy_demo.row_ops WHERE id = 12", ct, false);
await Reject(()=>db.CommitChanges([new(ChangeKind.Insert,rel,new(){{"id","3"},{"generated","5"}},[])],ct),"generated assignments rejected");
await db.CommitChanges([new(ChangeKind.Delete,rel,[],PendingChange.Snapshot(after.Table.Rows[0]))],ct);Check((string)(await db.Query("SELECT count(*) FROM cowboy_demo.row_ops",ct,true)).Table.Rows[0][0]=="0","staged delete committed");
await db.Query("DROP TABLE cowboy_demo.row_ops",ct,false);
await db.Query("CREATE TABLE cowboy_demo.row_ops (id integer PRIMARY KEY); INSERT INTO cowboy_demo.row_ops VALUES (1)", ct, false);
try
{
    var replacement = (await db.Relations(ct)).Single(relation => relation is { Schema: "cowboy_demo", Name: "row_ops" });
    Check(rel.ObjectId is not null && replacement.ObjectId is not null && replacement.ObjectId != rel.ObjectId,
        "the table catalog distinguishes two PostgreSQL relations with the same name");
    bool refusedReplacement = false;
    try { await db.CommitChanges([new(ChangeKind.Insert, rel, new() { ["id"] = "2" }, [])], ct); }
    catch (InvalidOperationException error) when (error.Message.Contains("was replaced", StringComparison.Ordinal))
    { refusedReplacement = true; }
    var unchanged = await db.Query("SELECT id FROM cowboy_demo.row_ops ORDER BY id", ct, true);
    Check(refusedReplacement && unchanged.Table.Rows.Count == 1 && (string)unchanged.Table.Rows[0][0] == "1",
        "a staged insert cannot reach a replacement relation with the same name");
}
finally { await db.Query("DROP TABLE cowboy_demo.row_ops", ct, false); }
var extensionMode = new ExtensionChangeMode();
var alternativeSession = Guid.NewGuid();
Check(!extensionMode.IsEnabled(db.SessionIdentity), "the extensions workspace starts read-only");
extensionMode.Set(true, null);
Check(!extensionMode.IsEnabled(db.SessionIdentity), "an unavailable extension scope cannot enable writes");
extensionMode.Set(true, db.SessionIdentity);
extensionMode.KeepFor(db.SessionIdentity);
Check(extensionMode.IsEnabled(db.SessionIdentity) && !extensionMode.IsEnabled(alternativeSession),
    "extension write mode is bound to the current live connection");
extensionMode.KeepFor(alternativeSession);
Check(!extensionMode.IsEnabled(db.SessionIdentity) && !extensionMode.IsEnabled(alternativeSession),
    "switching connections clears extension write mode");
extensionMode.Set(true, db.SessionIdentity);
extensionMode.KeepFor(null);
Check(!extensionMode.IsEnabled(db.SessionIdentity), "leaving the eligible workspace clears extension write mode");
var extensions = await db.Extensions(ct);
if (Db.PlanExtension(ExtensionOperation.Install, "hstore", extensions) is { } install)
{
    Check(install.Sql == $"CREATE EXTENSION \"hstore\" VERSION '{install.Target.DefaultVersion}'" && install.Missing.Count == 0,
        "extension install review pins the exact version");
    await using (var blocker = new NpgsqlConnection(profile.ConnectionString(password)))
    {
        await blocker.OpenAsync(ct);
        await using var transaction = await blocker.BeginTransactionAsync(ct);
        await using var hold = new NpgsqlCommand("LOCK TABLE pg_catalog.pg_extension IN SHARE MODE", blocker, transaction);
        await hold.ExecuteNonQueryAsync(ct);
        using var cancelInstall = new CancellationTokenSource(TimeSpan.FromSeconds(4));
        var installing = db.ApplyExtension(install, cancelInstall.Token);
        var waiting = false;
        for (int attempt = 0; attempt < 45 && !waiting && !installing.IsCompleted; attempt++)
        {
            var probe = await db.Query("SELECT count(*) FROM pg_catalog.pg_stat_activity WHERE wait_event_type = 'Lock' AND query = @ddl",
                ct, true, ("ddl", install.Sql));
            waiting = (string)probe.Table.Rows[0][0] == "1";
            if (!waiting) await Task.Delay(50);
        }
        await cancelInstall.CancelAsync();
        var canceled = false;
        try { await installing; }
        catch (OperationCanceledException) { canceled = true; }
        Check(waiting && canceled, "extension change cancels while waiting for PostgreSQL DDL lock");
    }
    Check(install.Matches(Db.PlanExtension(ExtensionOperation.Install, "hstore", await db.Extensions(ct))),
        "cancelled extension install leaves the approved plan unapplied");
    await db.ApplyExtension(install, ct);
    var rejected = false;
    try { await db.ApplyExtension(install, ct); }
    catch (ExtensionPlanChangedException) { rejected = true; }
    Check(rejected, "revalidation rejects a stale extension installation before DDL");

    var removal = Db.PlanExtension(ExtensionOperation.Remove, "hstore", await db.Extensions(ct))!;
    Check(removal.Target.Schema == "public" && removal.Target.InstalledVersion == install.Target.DefaultVersion &&
        removal.Sql == "DROP EXTENSION \"hstore\" RESTRICT", "installed extension matches reviewed version and removal uses RESTRICT");
    await db.Query("CREATE TABLE cowboy_demo.use_hstore (value public.hstore)", ct, false);
    var blocked = false;
    try { await db.ApplyExtension(removal, ct); }
    catch (PostgresException error) when (error.SqlState == "2BP01") { blocked = true; }
    Check(blocked, "RESTRICT preserves tables using the extension");
    await db.Query("DROP TABLE cowboy_demo.use_hstore", ct, false);
    await db.ApplyExtension(removal, ct);

    var versionPath = await db.Query("""
        SELECT path.source
        FROM pg_catalog.pg_extension_update_paths('hstore') path
        JOIN pg_catalog.pg_available_extension_versions v ON v.name = 'hstore' AND v.version = path.source
        WHERE path.target = (SELECT default_version FROM pg_catalog.pg_available_extensions WHERE name = 'hstore')
          AND path.path IS NOT NULL AND path.source <> path.target
        ORDER BY path.source DESC LIMIT 1
        """, ct, true);
    var previous = (string)versionPath.Table.Rows[0][0];
    await db.Query("CREATE EXTENSION hstore VERSION '" + previous.Replace("'", "''") + "'", ct, false);
    var update = Db.PlanExtension(ExtensionOperation.Update, "hstore", await db.Extensions(ct))!;
    Check(update.Target.InstalledVersion == previous && update.Sql == $"ALTER EXTENSION \"hstore\" UPDATE TO '{install.Target.DefaultVersion}'",
        "extension update review pins the destination version and captures the current version");
    await db.ApplyExtension(update, ct);
    var updated = Db.PlanExtension(ExtensionOperation.Remove, "hstore", await db.Extensions(ct))!;
    Check(updated.Target.InstalledVersion == install.Target.DefaultVersion, "extension update reaches the reviewed version");
    await db.ApplyExtension(updated, ct);
}
extensions = await db.Extensions(ct);
if (Db.PlanExtension(ExtensionOperation.Install, "earthdistance", extensions) is { } earth &&
    Db.PlanExtension(ExtensionOperation.Install, "cube", extensions) is { } cube)
{
    Check(earth.Missing.SequenceEqual(["cube"]) && earth.Sql.EndsWith(" CASCADE", StringComparison.Ordinal),
        "extension install review lists missing direct dependencies");
    await db.ApplyExtension(cube, ct);
    var rejected = false;
    try { await db.ApplyExtension(earth, ct); }
    catch (ExtensionPlanChangedException) { rejected = true; }
    Check(rejected, "revalidation rejects an install plan when its dependency set changes");
    await db.ApplyExtension(Db.PlanExtension(ExtensionOperation.Remove, "cube", await db.Extensions(ct))!, ct);
    await db.ApplyExtension(earth, ct);
    extensions = await db.Extensions(ct);
    var installedEarth = Db.PlanExtension(ExtensionOperation.Remove, "earthdistance", extensions)!;
    var installedCube = Db.PlanExtension(ExtensionOperation.Remove, "cube", extensions)!;
    Check(installedEarth.Target.Installed && installedCube.Target.Installed, "the reviewed install applies its missing dependency");
    await db.ApplyExtension(installedEarth, ct);
    await db.ApplyExtension(installedCube, ct);
}
const string planJson = """[{"Plan":{"Node Type":"Limit","Total Cost":12.5,"Plan Rows":5,"Plans":[{"Node Type":"Seq Scan","Relation Name":"documents","Total Cost":30,"Plan Rows":600}]},"Settings":{"work_mem":"4MB"}},{"Plan":{"Node Type":"Result"}}]""";
var parsed = QueryPlans.Parse(planJson);
var rootOperator = parsed.Roots[0];
Check(parsed.Roots.Count == 2 && rootOperator.Children.Single().Relation == "documents" && rootOperator.Rows == 5 &&
    parsed.Roots[1].Rows is null && parsed.Roots[1].Cost is null, "query plan preserves all roots and estimate availability");
Check(parsed.Raw == planJson && rootOperator.Detail.Contains("\"Total Cost\"") && !rootOperator.Detail.Contains("\"Plans\""),
    "query plan keeps the full envelope and separates child operators from node details");
const string unsupportedPlan = """[{"Plan":{"Node Type":"Limit","Plans":[{}]}}]""";
var fallback = QueryPlans.Parse(unsupportedPlan);
Check(fallback.Roots.Count == 0 && fallback.Raw == unsupportedPlan, "query plan retains raw JSON when the outline is unavailable");
var plan = await db.Query("EXPLAIN (VERBOSE, FORMAT JSON) SELECT * FROM cowboy_demo.documents WHERE id=1", ct, true);
var livePlanJson = (string)plan.Table.Rows[0][0];
var livePlan = QueryPlans.Parse(livePlanJson);
Check(livePlan.Raw == livePlanJson && livePlan.Roots.Single().Rows >= 1 && livePlan.Roots.Single().Detail.Contains("\"Output\""),
    "live verbose PostgreSQL JSON plan keeps output columns and the full response");
using(var cancelled=new CancellationTokenSource()){cancelled.Cancel();await Reject(()=>Task.Run(()=>Embeddings.Pca(new[]{new[]{1d,2d},new[]{2d,3d}},cancelled.Token)),"PCA worker honors cancellation");}
Check(Math.Abs(Embeddings.Cosine(new[]{1d,0d},new[]{1d,0d})-1)<1e-12&&double.IsNaN(Embeddings.Cosine(new[]{0d,0d},new[]{1d,0d})),"cosine diagnostics handle zero vectors");
Console.WriteLine($"TOTAL {checks} checks passed.");
Check(SqlLanguage.CurrentStatement("SELECT 1;",9)=="SELECT 1;","current statement remains runnable after trailing semicolon");
Check(SqlLanguage.CurrentStatement("SELECT 1; SELECT 2;  ",21)=="SELECT 2;","current statement resolves trailing whitespace");
var metadataFields=EmbeddingMetadata.Flatten("{\"id\":\"1\",\"metadata\":\"{\\\"topic\\\":\\\"design\\\"}\"}");Check(metadataFields["metadata.topic"]=="design","nested JSON embedding metadata categories");
using(var pretty=System.Text.Json.JsonDocument.Parse(EmbeddingMetadata.Pretty("{\"metadata\":\"{\\\"topic\\\":\\\"design\\\"}\",\"body\":\"{unfinished text\"}"))) Check(pretty.RootElement.GetProperty("metadata").GetProperty("topic").GetString()=="design"&&pretty.RootElement.GetProperty("body").GetString()=="{unfinished text","point inspector expands JSON metadata while preserving ordinary text");
Console.WriteLine($"FINAL {checks} checks passed.");
