using DbCowboy;
using System.Data;
using System.Text.Json;

int checks=0;void Check(bool ok,string name){if(!ok)throw new Exception("FAIL: "+name);checks++;Console.WriteLine("PASS: "+name);}
var commands = new Dictionary<string, Action>
{
    ["New SQL tab"] = () => { },
    ["Browse Orders · warehouse"] = () => { },
    ["Favorite Weekly Ångström · Query"] = () => { },
    ["Connect Staging · Saved connection"] = () => { }
};
Check(CommandSearch.Matches("warehouse  ord", commands.Keys).SequenceEqual(["Browse Orders · warehouse"]) &&
    CommandSearch.Matches("ång\tfavorite", commands.Keys).SequenceEqual(["Favorite Weekly Ångström · Query"]),
    "command search matches every word in any order and folds Unicode case");
Check(CommandSearch.Resolve(null, "saved staging", commands) == "Connect Staging · Saved connection" &&
    CommandSearch.Resolve(null, "   ", commands) is null && CommandSearch.Resolve(null, "unavailable", commands) is null,
    "Enter resolves the first match and ignores empty input or missing results");
Check(CommandSearch.Resolve("Connect Staging · Saved connection", "", commands) == "Connect Staging · Saved connection" &&
    CommandSearch.Resolve("Retired command", "new sql", commands) is null,
    "explicit selection survives empty text and a stale selection does not run a different command");
Check(CommandSearch.Matches("", Enumerable.Range(1, 75).Select(index => "Command " + index))
    .SequenceEqual(Enumerable.Range(1, 40).Select(index => "Command " + index)), "command results are bounded in catalog order");
var (original,password)=CheckTarget.Resolve();
var saved=new Profile{Name="Local words",Host="localhost",Port=14321,Database="postgres",Username="postgres",Ssl="Disable"};
var favorite=saved with{Id=Guid.NewGuid(),Name="Production reference",Favorite=true,Production=true};var recent=saved with{Id=Guid.NewGuid(),Name="Recent",LastConnected=DateTimeOffset.UtcNow};
Check(ConnectionProfiles.Ordered(new[]{saved,recent,favorite}).Select(p=>p.Id).SequenceEqual(new[]{favorite.Id,recent.Id,saved.Id}),"favorites and recent connections sort predictably");
Check(ConnectionProfiles.Ordered(new[]{saved,favorite},"production").Single().Id==favorite.Id,"search finds production profiles");
Check(ConnectionProfiles.Ordered(new[]{saved},"POSTGRES").Count()==1&&ConnectionProfiles.Ordered(new[]{saved},"  localhost ").Count()==1,"search matches user database host case-insensitively");
Check(ConnectionProfiles.Ordered(new[]{saved},"absent").Count()==0,"search supports honest empty state");
var edited=saved with{Name="Renamed"};var list=ConnectionProfiles.Upsert(new[]{saved,recent},edited);
Check(list.Count==2&&list[0].Name=="Renamed"&&list[0].Id==saved.Id,"editing preserves profile identity and list position");
Check(ConnectionProfiles.Upsert(list,favorite).Count==3,"saving a new profile adds it once");
var copy=ConnectionProfiles.Duplicate(favorite);Check(copy.Id!=favorite.Id&&copy.Name.EndsWith(" copy")&&!copy.Favorite&&copy.LastConnected==null&&copy.Host==favorite.Host,"duplicate retains endpoint with independent identity and history");
var key=ConnectionProfiles.SessionKey(saved,"example");
Check(key==ConnectionProfiles.SessionKey(saved with{Name="New name",Identity="Dot",Favorite=true,Production=true,LastConnected=DateTimeOffset.Now},"example"),"presentation edits do not require reconnect");
foreach(var changed in new[]{saved with{Host="127.0.0.1"},saved with{Port=9999},saved with{Database="another"},saved with{Username="other"},saved with{Ssl="Require"},saved with{RootCertificate="root.pem"},saved with{ReadOnly=false}})Check(key!=ConnectionProfiles.SessionKey(changed,"example"),"session key detects changed "+(changed.Host!=saved.Host?"host":changed.Port!=saved.Port?"port":changed.Database!=saved.Database?"database":changed.Username!=saved.Username?"user":changed.Ssl!=saved.Ssl?"TLS":changed.RootCertificate!=saved.RootCertificate?"certificate":"read-only default"));
Check(key!=ConnectionProfiles.SessionKey(saved,"different"),"password changes require reconnect");
Check(!JsonSerializer.Serialize(saved).Contains("Endpoint"),"derived endpoint display is not persisted");
var remembered=ConnectionProfiles.WithCredentials(saved,"example",true);
Check(Store.Unprotect(remembered.Secret)=="example"&&!JsonSerializer.Serialize(remembered).Contains("example"),"remembered passwords use Windows protection, not plain profile JSON");
Check(ConnectionProfiles.WithCredentials(remembered,"new",null).Secret==remembered.Secret,"ordinary reuse preserves saved ciphertext");
Check(ConnectionProfiles.WithCredentials(remembered,"session",false).Secret=="","explicit session-only password clears obsolete saved ciphertext");
Check(ConnectionProfiles.DefaultTls("localhost")=="Disable"&&ConnectionProfiles.DefaultTls("127.0.0.1")=="Disable"&&ConnectionProfiles.DefaultTls("::1")=="Disable","new local containers get a suitable TLS default");
Check(ConnectionProfiles.DefaultTls("db.example.com")=="VerifyFull","new remote hosts default to validated TLS");
Check(!JsonSerializer.Deserialize<Profile>("{\"Name\":\"Legacy\"}")!.Favorite,"legacy profiles load with compatible defaults");
var workspace=new WorkspaceState{LastSelectedConnection=recent.Id};workspace.Connections[saved.Id]=new([new(Guid.NewGuid(),"First","SELECT 1")],Guid.Empty,View:"Vector lab");workspace.Connections[recent.Id]=new([new(Guid.NewGuid(),"Second","SELECT 2")],Guid.Empty,View:"Query");
var restored=JsonSerializer.Deserialize<WorkspaceState>(JsonSerializer.Serialize(workspace))!;
Check(restored.LastSelectedConnection==recent.Id&&restored.Connections[saved.Id].View=="Vector lab"&&restored.Connections[recent.Id].Documents[0].Sql=="SELECT 2","selected profile and independent workspace views survive restart");
Check(JsonSerializer.Deserialize<ConnectionWorkspace>("{\"Documents\":[],\"ActiveDocument\":\"00000000-0000-0000-0000-000000000000\"}")!.View=="Query","legacy workspace defaults to query view");
var tableOverview = new ConnectionWorkspace([], Guid.Empty, "routes", "shipments", "Table", "Overview");
var tableOverviewRestored = JsonSerializer.Deserialize<ConnectionWorkspace>(JsonSerializer.Serialize(tableOverview));
Check(tableOverviewRestored is { Schema: "routes", Table: "shipments", TableSection: "Overview" } &&
    JsonSerializer.Deserialize<ConnectionWorkspace>("{}")!.TableSection == "Data",
    "saved table section round-trips and legacy workspace defaults to Data");
var url=ConnectionUrl.Parse("postgres://app:p%40ss@db.example.com:6543/orders?sslmode=require")!;
Check(url is{Host:"db.example.com",Port:6543,Database:"orders",Username:"app",Password:"p@ss",Ssl:"Require"},"a postgres URL fills host, port, database, user, password and TLS mode");
Check(ConnectionUrl.Parse("postgresql://app@db.example.com/orders") is{Port:null,Password:null,Ssl:null,Database:"orders"},"a URL leaves what it does not name untouched");
Check(ConnectionUrl.Parse("host=db.example.com port=5433 dbname=orders user=app password='a b' sslmode=verify-ca") is{Host:"db.example.com",Port:5433,Database:"orders",Password:"a b",Ssl:"VerifyCA"},"a libpq keyword string is read, including quoted values");
Check(ConnectionUrl.Parse("Host=h;Database=d") is{Host:"h",Database:"d",Port:null,Ssl:null}&&ConnectionUrl.Parse("Host=h;Port=5;SSL Mode=Require") is{Port:5,Ssl:"Require"},"an Npgsql string reports only the keys it names");
Check(ConnectionUrl.Parse("hello")==null&&ConnectionUrl.Parse("postgres://")==null&&ConnectionUrl.Parse("x=y")==null&&ConnectionUrl.Parse("")==null,"text that is not a connection string is rejected");
var nativeAddress = ConnectionUrl.Parse("postgresql:///?dbname=team%20%26%20notes&host=127.0.0.1&password=fixture%3Bpassword&port=5441&sslmode=verify-full&user=crew%2Bnew");
Check(nativeAddress is { Host: "127.0.0.1", Port: 5441, Database: "team & notes", Username: "crew+new",
    Password: "fixture;password", Ssl: "VerifyFull" }, "Windows imports named-parameter URLs from macOS and Linux");
var transfer = saved with { Host = "[::1]", Database = "../雪%+?/#", Username = "crew:+#", Ssl = "VerifyCA", Production = true,
    Secret = "fixture-db-secret", Ssh = true, SshHost = "fixture-bastion", SshUser = "fixture-ssh-user", SshSecret = "fixture-ssh-secret",
    RootCertificate = @"C:\cert files\ca#1.pem", ClientCertificate = @"C:\cert files\client+1.pem", ClientKey = @"C:\cert files\key&1.pem" };
var exported = ConnectionUrl.Export(transfer);
var roundTrip = ConnectionUrl.Parse(exported);
Check(roundTrip == new ParsedConnection("::1", transfer.Port, transfer.Database, transfer.Username, null,
    transfer.Ssl, transfer.RootCertificate, transfer.ClientCertificate, transfer.ClientKey) && !exported.Contains("fixture-", StringComparison.Ordinal),
    "portable URL round-trips IPv6, escaped identifiers and TLS without saved credentials or SSH routing");
Check(ConnectionUrl.Parse("postgresql://old@old.example/old?host=db.example&dbname=new&user=crew&port=5441&ssl=true") is
    { Host: "db.example", Database: "new", Username: "crew", Port: 5441, Ssl: "Require" }, "named endpoint options override the URI authority and path");
Check(ConnectionUrl.Parse("postgresql://db.example/db?hostaddr=127.0.0.1") is null &&
    ConnectionUrl.Parse("postgresql:///?host=db.example&port=65536") is null &&
    ConnectionUrl.Parse("postgresql://localhost/db?sslmode=typo") is null &&
    ConnectionUrl.Parse("postgresql:///?host=db.example%2Cdb2.example") is null,
    "URL import rejects endpoint or TLS settings that would otherwise be silently changed");
var legacy=JsonSerializer.Deserialize<Profile>("{\"Name\":\"Legacy\",\"Production\":true}")!;
Check(legacy.Tag=="Production"&&!legacy.Ssh&&!legacy.AskPassword&&legacy.SshPort==22,"a profile saved before tags carries its production mark into the tag");
Check(ConnectionProfiles.Ordered(new[]{saved with{Tag="Staging"}},"staging").Count()==1,"search finds a connection by its tag");
var tunnelled=saved with{Ssh=true,SshHost="bastion",SshUser="me",SshSecret="x"};
Check(key!=ConnectionProfiles.SessionKey(tunnelled,"example")&&ConnectionProfiles.SessionKey(tunnelled,"example")!=ConnectionProfiles.SessionKey(tunnelled with{SshHost="other"},"example")&&ConnectionProfiles.SessionKey(tunnelled,"example")==ConnectionProfiles.SessionKey(tunnelled with{SshHostKey="SHA256:abc"},"example"),"an SSH tunnel is part of the session; recording its host key is not");
Check(key!=ConnectionProfiles.SessionKey(saved with{ClientCertificate="c.pem",ClientKey="c.key"},"example"),"client certificate changes require reconnect");
Check(!ConnectionProfiles.WithCredentials(saved with{AskPassword=true},"example",true).AskPassword&&ConnectionProfiles.WithCredentials(saved with{AskPassword=true},"example",null).AskPassword,"choosing to remember a password ends ask-every-time; plain reuse keeps it");
Check(ConnectionProfiles.DefaultName("orders","db.example.com")=="orders on db.example.com"&&ConnectionProfiles.DefaultName(" ","")=="postgres on localhost","an unnamed connection is named from its database and host");
Check(ConnectionCheck.Plan(saved).Select(s=>s.Key).SequenceEqual(new[]{"reach","tls","signin","database"})&&ConnectionCheck.Plan(tunnelled)[0].Key=="ssh","the connection check plans its stages, with the tunnel first when there is one");
var refused=await ConnectionCheck.Run(original with{Port=1},password,null,CancellationToken.None);
Check(!refused.Ok&&refused.Steps.Single(s=>s.State==CheckState.Failed).Key=="reach"&&refused.Steps.Skip(1).All(s=>s.State==CheckState.Pending),"an unreachable server fails at the first stage and tries nothing after it");
var absent=await ConnectionCheck.Run(original with{Database="no_such_database_here"},password,null,CancellationToken.None);
Check(!absent.Ok&&absent.Fix=="database"&&absent.Steps.Single(s=>s.State==CheckState.Failed).Key=="database"&&absent.Steps.First(s=>s.Key=="signin").State==CheckState.Ok,"a missing database fails at the last stage with sign-in shown as passed");
Check(absent.DiagnosticSummary == $"{absent.Headline}\n{absent.Advice}" &&
    !absent.DiagnosticSummary.Contains("no_such_database_here", StringComparison.Ordinal) &&
    !absent.DiagnosticSummary.Contains(absent.Raw, StringComparison.Ordinal),
    "the diagnostic summary omits the database name and raw driver output");
var passed=await ConnectionCheck.Run(original,password,null,CancellationToken.None);
Check(passed.Ok&&passed.Steps.All(s=>s.State is CheckState.Ok or CheckState.Skipped)&&passed.Steps.Last().Detail.StartsWith("PostgreSQL "),"a working connection passes every stage and reports the server version");
await using var db=new Db(original,password);var ct=CancellationToken.None;
if (args.Contains("--references-fixture"))
{
    var peerSettings = new Npgsql.NpgsqlConnectionStringBuilder(original.ConnectionString(password))
    {
        ApplicationName = "DB Cowboy activity fixture peer",
        Pooling = false
    };
    await using (var peer = new Npgsql.NpgsqlConnection(peerSettings.ConnectionString))
    {
        await peer.OpenAsync(ct);
        var sessions = await db.Sessions(ct);
        var rows = sessions.Table.Rows.Cast<DataRow>().ToArray();
        Check(!sessions.Truncated && rows.Any(row => Equals(row["pid"], peer.ProcessID.ToString()) &&
            Equals(row["application"], peerSettings.ApplicationName)), "activity includes other sessions and their application names");
        Check(rows.All(row => !Equals(row["state"], "active") || !Equals(row["application"], "DB Cowboy")),
            "activity excludes its own snapshot connection from active sessions");
    }
    var relations = await db.Relations(ct);
    var assignments = relations.Single(relation => relation is { Schema: "public", Name: "route_assignments", ObjectId: not null });
    var assignment = (await db.Query("SELECT * FROM public.route_assignments", ct, true)).Table.Rows[0];
    var values = PendingChange.Snapshot(assignment);
    var choices = await db.ReferenceDrafts(assignments, values, null, ct);
    Check(!choices.Limited && choices.Choices is
        [{ Constraint: "previous_assignment_fk", Sql: null }, { Constraint: "route_zone_fk", Target: "\"routes.archive\".\"route.zone\"", Sql: not null }],
        "reference picker lists all outgoing constraints and marks the SQL NULL key");
    var filtered = await db.ReferenceDrafts(assignments, values, "Zone A", ct);
    var draft = filtered.Choices.Single().Sql!;
    Check(draft.Contains("a = '2' AND b = '7'") && draft.EndsWith("LIMIT 100;") &&
        (await db.Query(draft, ct, true)).Table.Rows.Count == 1,
        "bounded draft preserves declared composite key order and opens the quoted target");
    Check((await db.ReferenceDrafts(assignments, values, "id", ct)).Choices.Count == 0,
        "a cell lookup excludes constraints that do not use the selected column");
    var otherId = relations.Single(relation => relation is { Schema: "public", Name: "route_audit", ObjectId: not null }).ObjectId;
    Check(otherId != assignments.ObjectId &&
        (await db.ReferenceDrafts(assignments with { ObjectId = otherId }, values, null, ct)).Choices.Count == 0,
        "a foreign-key lookup ignores a same-name relation with a different object ID");
    var labels = new Relation("public", "route_labels", "r", 0);
    var textRows = (await db.Query("SELECT * FROM public.route_labels ORDER BY id", ct, true)).Table.Rows;
    var arrayDraft = (await db.ReferenceDrafts(labels, PendingChange.Snapshot(textRows[0]), "label", ct)).Choices.Single().Sql!;
    var arrayResult = (await db.Query(arrayDraft, ct, true)).Table;
    Check(arrayResult.Rows.Count == 1 && (string)arrayResult.Rows[0][0] == (string)textRows[0]["label"] &&
        (await db.ReferenceDrafts(labels, PendingChange.Snapshot(textRows[1]), "label", ct)).Choices.Single().Sql is null,
        "draft round-trips a typed array containing quotes and backslashes, and omits SQL for NULL");
    await using var restricted = new Db(original with { Username = "dbcowboy_restricted" }, "cowboy-discovery-fixture");
    var readable = await restricted.ReferenceDrafts(new("cowboy_visible", "child", "r", 0),
        new Dictionary<string, string?> { ["visible_id"] = "1", ["hidden_id"] = "99" }, null, ct);
    Check(readable.Choices is [{ Constraint: "visible_link", Sql: not null }],
        "reference lookup omits targets in schemas hidden from the connected role");
    var scopeFocus = new Relation("routes.archive", "route.zone", "r", 0);
    var tableGraph = await db.Relationships(scopeFocus, false, ct);
    var schemaGraph = await db.Relationships(scopeFocus, true, ct);
    Check(tableGraph.Links is [{ Key.Name: "route_zone_fk", Source.Schema: "public", Target.Name: "route.zone" }] &&
        tableGraph.Links[0].Key.SourceColumns.SequenceEqual(["Zone A", "zone_b"]) &&
        tableGraph.Links[0].Key.TargetColumns.SequenceEqual(["a", "b"]),
        "selected-table diagram includes the cross-schema relation and paired key columns");
    var diagramTarget = (await db.Relations(ct)).Single(relation => relation.Qualified == scopeFocus.Qualified);
    Check(diagramTarget.ObjectId is not null && tableGraph.Links[0].Target.ObjectId == diagramTarget.ObjectId,
        "opening a quoted diagram table preserves the same relation identity as the explorer");
    Check(!schemaGraph.Limited && schemaGraph.Links.Count == 2 &&
        schemaGraph.Links.Select(link => link.Target.Name).Order().SequenceEqual(["route.label", "route.zone"]),
        "schema diagram includes incoming links for other tables in that schema");
    var localGraph = await db.Relationships(assignments, false, ct);
    Check(localGraph.Links.Count == 3 && localGraph.Links.Any(link =>
        link.Key.Name == "previous_assignment_fk" && link.Source.Qualified == link.Target.Qualified),
        "selected-table diagram keeps incoming, outgoing and self links");
    var restrictedGraph = await restricted.Relationships(new("cowboy_visible", "child", "r", 0), true, ct);
    Check(restrictedGraph.Links is [{ Key.Name: "visible_link", Target.Schema: "cowboy_visible" }],
        "schema diagram omits constraints that reference a hidden schema");
    Console.WriteLine($"FINAL {checks} connection and foreign-key checks passed.");
    return;
}
async Task<string> Snapshot(){var r=await db.Query("SELECT count(*)::text AS rows,md5(string_agg(md5(to_jsonb(t)::text),'' ORDER BY md5(to_jsonb(t)::text))) AS fingerprint FROM public.word_embeddings t; SELECT count(*)::text AS rows,md5(string_agg(md5(to_jsonb(t)::text),'' ORDER BY id)) AS fingerprint FROM public.words t",ct,true);return string.Join("|",r.Results.SelectMany(t=>t.Rows.Cast<DataRow>()).Select(r=>string.Join(",",r.ItemArray)));}
var before=await Snapshot();
var first=await PreparedConnection.Open(original,password,ct);await using var firstDb=first.Database;
Check(first.Relations.Count>0&&first.Vectors.Count>0&&first.Sources.Count>0,"connection preparation validates catalogs before session replacement");
var alias=original with{Id=Guid.NewGuid(),Name="Read-only alias",ReadOnly=true};var second=await PreparedConnection.Open(alias,password,ct);await using var secondDb=second.Database;
Check(first.Database.Profile.Id!=second.Database.Profile.Id&&second.Relations.Count==first.Relations.Count,"multiple saved profiles prepare independent sessions on the existing database");
bool failed=false;try{var invalid=await PreparedConnection.Open(original with{Port=1},password,ct);await invalid.Database.DisposeAsync();}catch{failed=true;}
Check(failed,"unreachable next connection fails before replacement");
Check((await first.Database.Query("SELECT current_database()",ct,true)).Table.Rows[0][0].ToString()==original.Database,"previous session remains usable after failed switch preparation");
using(var cancelled=new CancellationTokenSource()){cancelled.Cancel();bool stopped=false;try{var invalid=await PreparedConnection.Open(original,password,cancelled.Token);await invalid.Database.DisposeAsync();}catch(OperationCanceledException){stopped=true;}Check(stopped,"cancelled connection preparation does not replace active session");}
Check(await Snapshot()==before,"words and word_embeddings full-row fingerprints unchanged during read-only connection validation");
Console.WriteLine($"FINAL {checks} checks passed. No DDL/DML was issued. Existing database was read only.");
