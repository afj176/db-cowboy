<div align="center">

<img src="docs/images/rowdy.png" width="150" alt="Rowdy, the DB Cowboy mascot, tipping his copper hat">

# DB Cowboy

**One workspace for every database.** A free, native app for Windows, macOS and Linux.

[Website](https://dbcowboy.site) · [Download](https://github.com/afj176/db-cowboy/releases/latest) · [Build from source](#build-from-source)

</div>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/table-dark.png">
  <img src="docs/images/table.png" alt="DB Cowboy showing the shipments table of a PostgreSQL database, with the connection rail on the left, the object list, the rows grid and the row inspector">
</picture>

DB Cowboy opens PostgreSQL, MongoDB, Redis, SQLite, MySQL and MariaDB, ArangoDB, and Cassandra and ScyllaDB in the
same workspace: your saved connections on the left, the database's objects beside them, every table, collection, key
or query in its own tab, and an inspector for the row or document you picked. New connections open read-only.

## What you can do

| Database | In DB Cowboy |
| --- | --- |
| **PostgreSQL** | Browse and filter rows, columns, indexes, foreign keys and a relationship diagram. Write SQL in tabs with completion, formatting, history, saved queries, estimated plans and charts. Stage row edits and apply them in one reviewed transaction. Install and manage extensions, and explore pgvector embeddings in Vector Lab. |
| **MongoDB** | Browse collections and views, filter with Extended JSON, page through documents, preview aggregation pipelines stage by stage, and inspect typed BSON, indexes and validation rules. Stage document edits and apply them after review: with **Enable document edits** on a collection, edit a document as relaxed Extended JSON or field by field, insert and delete documents, and review each change as a field diff with the exact `replaceOne`, `insertOne` or `deleteOne` that will run. Edits and deletes are filtered on the whole original document, so a document someone changed since it was staged is a conflict, never overwritten, and fields you leave alone keep their BSON types. A replica set or sharded cluster applies the batch in one transaction; a standalone server can't, so it applies the changes one at a time, stops at the first conflict, says up front that it isn't atomic and afterwards exactly which changes were written. Views stay read-only. **Schema** samples up to 1,000 documents and draws every field path with how often it appears and its mix of BSON types; fields with mixed types are called out, and a click opens the documents that have a field (or its rarest type). **Search** lists a collection's Atlas Search and Vector Search indexes and runs `$search` for words or `$vectorSearch` from a pasted vector, best first; it needs MongoDB Atlas, or MongoDB Community 8.2+ with mongot, and says so otherwise. **More views** follows a collection's **Change stream** live (it needs a replica set and says so on a standalone server), charts a **Time series** collection with one line per meta field value, lists **Validation rules** as fields with their types and rules, previews **GridFS files** (text and images) from their chunks, and shows **Index health**: each index's size and how often it has been used, with unused ones flagged. |
| **Redis** | Scan keys grouped by prefix and inspect hashes, lists, sets, sorted sets, streams and strings, with TTL and type. Stage typed edits and apply them in one reviewed transaction: with **Enable edits** on a key, set a string, set or delete hash fields, push, set or remove list elements, add or remove set members, set or remove sorted set members' scores, add or delete stream entries, set a JSON path when the JSON module is loaded, set or remove a TTL, rename or delete the key, or create a key of any of these types. Review shows each change before and after with the exact commands; the batch runs in `MULTI … EXEC` once `WATCH` and a fresh `TYPE` and `DUMP` digest of every key confirm nothing changed since it was staged, so a conflict writes nothing. On a Redis Cluster a batch keeps to keys in one hash slot. The console stays read-only. **Memory** measures a sample of keys with `MEMORY USAGE` and draws key prefixes as a treemap, with the biggest keys and their encodings; a click lists a prefix's keys. **Modules** lists the loaded modules, Search indexes with their schemas and the module keys in a sample; JSON keys open by path, time series show their newest samples, and Bloom, Cuckoo, Top-K and Count-Min keys show their figures. **Search** queries Search indexes with `FT.SEARCH`, finds the nearest documents by a `VECTOR` field with KNN, and searches Redis 8 vector sets with `VSIM`, from a pasted vector or one of the set's elements. **Live** draws memory, fragmentation, operations per second, hit rate and clients as sparklines, refreshed every two seconds. **Slow log** lists `SLOWLOG GET` and charts `LATENCY HISTORY` per event. **Streams** shows consumer groups' lag and pending entries and flags stuck consumers. **Pub/Sub** lists channels and listens to a channel or pattern on its own connection. **Key shape** draws a sorted set's scores, a geo set's coordinates, a HyperLogLog's estimate or a bitmap's bits. **Console** runs commands with completion and syntax help and refuses anything the server flags as writing or administrative. Standalone servers and Redis Cluster: **Cluster** shows shards, slot ranges, node health and which node owns a key; key browsing on a cluster lists the connected node's keys. |
| **SQLite** | Open a local file, browse tables and views, run read-only SQL, see query plans drawn as steps with full scans marked, and check file integrity. Stage row edits and apply them in one reviewed transaction: with **Enable row edits** on a table, stage inserts, edits and deletes, review each change with the exact statement and values that will run, and apply the batch with `BEGIN IMMEDIATE`; it rolls back whole if any row changed since it was staged. The file is opened for writing only while a batch is applied, rows are found by rowid (or the primary key of a `WITHOUT ROWID` table), and views, virtual tables and generated columns stay read-only. **Space** draws every table and index by the pages it uses, with the free pages a `VACUUM` would give back. It reads `dbstat`, or counts the file's b-tree pages where the SQLite build leaves `dbstat` out. **Capabilities** shows the SQLite version and features compiled in (FTS5, JSON, R*Tree, math functions and more), the file's settings, its virtual tables and whether this build can read them, and the quick and foreign-key checks. Loading extensions stays blocked. **Search** lists the file's FTS5 tables with their tokenizer and runs a full-text search ranked by bm25, with the matched words marked. **JSON** finds columns that hold JSON and draws a value as a tree whose nodes copy their `->>` path; **R*Tree** draws a spatial index's entries as boxes; **Traits** badges STRICT, WITHOUT ROWID, AUTOINCREMENT and generated columns with each index's selectivity from `sqlite_stat1`; **Triggers and views** lists each trigger's timing, event and body and the tables each view reads. Drop a file on the window to open it; recent files are remembered in local settings. |
| **MySQL and MariaDB** | Browse tables and views, run read-only SQL, see query plans drawn as steps with full table scans marked, view indexes and foreign keys, MySQL statement digests and MariaDB row history. Stage row edits and apply them in one reviewed transaction: with **Enable row edits** on a table, stage inserts, edits and deletes, review each change with the exact statement and values that will run, and apply the batch on a separate connection; it rolls back whole if any row changed since it was staged. Edits and deletes need a primary key or a unique key on `NOT NULL` columns; views, generated columns and tables in non-transactional engines such as MyISAM stay read-only. **Health** reads the server's own instrumentation for the connected database: the statements that took the most time, full scans, unused and redundant indexes, table I/O, lock waits and the latest deadlock. **Plugins** lists every plugin with its type and status, the storage engines and MySQL components; on MariaDB it also lists the plugins available to install. **Search** runs `MATCH … AGAINST` on `FULLTEXT` indexes, in boolean mode when you use its operators, and on MariaDB 11.7+ finds the rows nearest a vector with `VEC_DISTANCE`, by the distance the column's vector index uses. MySQL's `VECTOR` columns are listed; MySQL has no distance functions outside HeatWave. **Histograms** draws a column's optimizer histogram, or shows the `ANALYZE TABLE` statement that would build one; **Time travel** shows a MariaDB system-versioned table at any moment on a slider; **Replication** shows the server's role, each channel's threads, lag, GTID position and errors, its replicas and Galera status; **Objects** lists routines, triggers, events, sequences, invisible indexes and generated and JSON columns with their definitions; **Activity** lists every connection with sleeping ones hidden unless you ask. |
| **ArangoDB** | Browse document and edge collections, filter by field, inspect named graphs and follow edges to their documents. Stage document edits and apply them after review: with **Enable document edits** on a collection, edit, insert and delete documents and edges as JSON or field by field (an edge's `_from` and `_to` stay editable and are checked as document handles), and review each change as a field diff with the exact document API request. Edits and deletes send the staged `_rev` in `If-Match`, so a document changed since it was staged is a conflict, and the batch runs in one stream transaction that a conflict aborts whole. System collections stay read-only. Write AQL with bind parameters and recent queries, and see each plan as readable steps that point out full collection scans. ArangoDB parses every query first, and one that would change data is refused. **Explore** draws a named graph from a document to a chosen depth and direction, expands a document's neighbours on click, finds the shortest path between two documents and points out edges to missing documents. **Services** lists the database's Foxx services and user-defined AQL functions. **Search** ranks ArangoSearch and search-alias views by BM25, searches vector indexes with `APPROX_NEAR_COSINE` or `APPROX_NEAR_L2` (ArangoDB 3.12.4+ started with `--vector-index`), and shows how an analyzer splits text. **Collections** lists every index of every collection with its fields, selectivity, memory and options, the collection's figures and its JSON Schema rule in words. **Queries** shows running and slow AQL queries with their bind variables; DB Cowboy never kills one. **Profile**, next to Explain, runs a read-only query with profiling and adds each step's own time and row counts to the drawn plan. |
| **Cassandra and ScyllaDB** | Browse keyspaces and tables with partition and clustering keys, TTL and indexes, and page through CQL `SELECT` results. Stage row edits and review them before anything is written: with **Enable row edits** on a table, stage inserts, edits and deletes by a row's full primary key, see each change's exact CQL statement and its values before and after, and apply. Each change is a lightweight transaction (`IF NOT EXISTS`, `IF` each changed column still holds its original value, `IF` the originals or `IF EXISTS` for a delete) at the chosen consistency with `SERIAL` or `LOCAL_SERIAL`, so a row someone else changed is never overwritten. Lightweight transactions across partitions can't be atomic, so changes apply one at a time in order and stop at the first conflict or error, saying which were written; the rest stay staged. A write is an upsert and a delete writes a tombstone. Text columns are edited as text and every other column as a CQL literal checked against its type, collections, tuples and user-defined types included; counter tables stay read-only. **Data model** draws how a table's rows are partitioned and sorted and lists the queries it can answer; before a query runs, its `WHERE` clause is checked against the keys and the editor explains what the server would refuse. **Trace** runs a query with tracing on and draws each step by node, with the tombstones and SSTables read. **Search** lists secondary and storage-attached indexes and `vector<float, n>` columns, and on Cassandra 5.0+ finds the nearest rows with `ANN OF`. **Cluster** shows every node's data center, rack, release, tokens and schema version, warns when they disagree, and on ScyllaDB how each table's tablets are spread; **Hot spots** lists ScyllaDB's large partitions, rows and cells; **Node health** reads thread pools, caches, compactions and clients; **Table options** explains each setting; **Types and views** lists user-defined types, materialized views, functions, aggregates and `DESCRIBE` output; a row's cells show their write time and remaining TTL. A consistency picker (LOCAL_ONE by default) explains each level. |

Across every database:

- **Saved connections** with a name, a password kept in your system credential store, for the session, or asked for
  each time, and a **Production** flag that keeps a warning in view. Paste a connection string and the fields fill in.
- **A query editor for every engine** that colors its own language (SQL dialects, CQL and AQL), runs with Ctrl Enter
  (⌘Return on macOS), keeps recent queries for each connection and saves queries by name.
- **Server status** for MySQL, MariaDB, MongoDB, Redis, ArangoDB, Cassandra and ScyllaDB: version, uptime, connections
  and health figures such as cache and buffer pool hit rates, and what is running now (processlist, `$currentOp`,
  `CLIENT LIST`, running AQL queries or connected clients). When the account lacks a privilege, the view says which.
- **Read-only by default.** Turn on editing for a session when you mean it. PostgreSQL changes are shown in full and
  confirmed before they run. MySQL, MariaDB and SQLite tables take staged row edits once you turn on **Enable row
  edits**, reviewed and applied in one transaction; MongoDB and ArangoDB collections take staged document edits once
  you turn on **Enable document edits**; Redis keys take typed edits with **Enable edits**; Cassandra and ScyllaDB
  tables take row edits with **Enable row edits**, applied one lightweight transaction at a time. Every engine's query
  editor or console stays read-only.
- **SSH tunnels** for PostgreSQL. The first time you reach a bastion, DB Cowboy shows its key fingerprint and waits
  for you to trust it before sending a password or key. Keys already in your own `known_hosts` are trusted.
- **Verified TLS** for remote servers, with your own CA, client certificate and key where you need them.
- **Command search** (Ctrl K, ⌘K on macOS) for actions, tables, connections and saved queries.
- **Charts** of any SQL or CQL result: bar, line, area, scatter, donut or a single number, exported as PNG or SVG.
- **Export** SQL and CQL results as CSV or JSON.
- **Light and dark** appearance that follows your system.

<table>
<tr>
<td><img src="docs/images/query.png" alt="A SQL tab with a query and a stacked bar chart of packages per week"></td>
<td><img src="docs/images/mongo.png" alt="A MongoDB collection with a document list and a typed field tree"></td>
</tr>
<tr>
<td><img src="docs/images/connect.png" alt="The New connection dialog with the seven engines listed on the left"></td>
<td><img src="docs/images/redis-dark.png" alt="A Redis hash in the dark appearance, marked as a production connection"></td>
</tr>
</table>

## Install

| Platform | Download | Notes |
| --- | --- | --- |
| Windows 11 x64 | `DbCowboy-Setup-x64.exe` | Installs for your user without administrator rights. SmartScreen may ask before it runs. |
| Windows 10 2004+ or 11, x64 | `DbCowboy-win-x64.zip` | Portable. Extract and run `DbCowboy.exe`. |
| macOS on Apple silicon | `DbCowboy-mac-arm64.dmg` | Open the disk image and drag DB Cowboy to Applications. If macOS says it can't check the app, Control-click it and choose **Open** the first time. A ZIP is also available. |
| Ubuntu 24.04 amd64 | `DbCowboy-linux-amd64.deb` | `sudo apt install ./DbCowboy-linux-amd64.deb` |

Every release lists SHA-256 checksums in `SHA256SUMS.txt`.

**Your data stays on your computer.** DB Cowboy has no account, telemetry or update check and talks only to the
databases you connect to. Settings, saved connections, drafts and history live in `%LOCALAPPDATA%\DbCowboy` on
Windows, `~/Library/Application Support/DB Cowboy` on macOS and `~/.config/db-cowboy` on Linux. Passwords go to
Windows data protection, the macOS Keychain or the Secret Service on Linux, never into those files. On Windows, set
`DBCOWBOY_DATA_HOME` to use another folder, or put an empty `portable.flag` next to `DbCowboy.exe` to keep everything
in a `data` folder beside it.

## Build from source

Each platform is its own native app that shares the same design and connection rules:

| Folder | Stack |
| --- | --- |
| [`windows/`](windows/) | C# and WinUI 3 on .NET 10 |
| [`mac/`](mac/) | Swift and SwiftUI, macOS 13 or later |
| [`linux/`](linux/) | C++20, GTK 4 and libadwaita |

**Windows** needs the .NET 10 SDK; [Inno Setup](https://jrsoftware.org/isinfo.php) 6.5.2 or later only for the installer.

```powershell
dotnet build windows/src/DbCowboy/DbCowboy.csproj -c Debug -p:Platform=x64
.\windows\scripts\Publish.ps1 -Version 1.2.3 -Installer -InnoCompiler "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
```

**macOS** (Apple silicon) needs the Xcode command-line tools and Homebrew packages. The app, disk image and ZIP land in
`mac/artifacts/`.

```sh
brew install libpq mongo-c-driver@1 mysql-client@8.4 cassandra-cpp-driver
bash mac/package.sh
```

**Linux** (Ubuntu 24.04):

```sh
sudo apt install cmake g++ pkg-config libgtk-4-dev libadwaita-1-dev libpq-dev libsecret-1-dev libjson-glib-dev \
  libmongoc-dev libhiredis-dev libsqlite3-dev libmysqlclient-dev libcurl4-openssl-dev libuv1-dev libssl-dev \
  zlib1g-dev glib-networking
cmake -S linux -B linux/artifacts
cmake --build linux/artifacts -j
cpack --config linux/artifacts/CPackConfig.cmake -B linux/artifacts
```

### Checks

The [Native builds](.github/workflows/build.yml) workflow builds, packages and verifies each edition in its own job
(`windows`, `mac`, `linux`): parsers, charts, packaging, and each app's window startup. The Windows job checks the
packaged app's startup against PostgreSQL, MongoDB and SQLite on Windows. The `checks` job runs
[`dev/checks/run.sh`](dev/checks/run.sh), described below, once per engine on Ubuntu, so every engine is checked on
every edition's data layer in parallel. The `mac` job also runs the packaged macOS app's own checks and startup
against Homebrew servers.

Everything that needs a database also runs locally with [`dev/checks/run.sh`](dev/checks/run.sh). It needs Docker and, for
the Windows edition, the .NET 10 SDK; run it from Git Bash (or `dev/checks/run.ps1` from PowerShell). It starts
disposable PostgreSQL (pgvector), MongoDB, MongoDB Atlas local (Search and change streams), Redis and a one-node Redis
Cluster, MySQL 8.4, MariaDB 11.8 and 11.4, ArangoDB (and a second one with `--vector-index`), Cassandra 5.0 and
ScyllaDB 6.2 from [`dev/checks/compose.yml`](dev/checks/compose.yml), seeds them from
[`.github/fixtures`](.github/fixtures), and then checks every edition against them:

- **Windows**: the `windows/tests` checks projects with `dotnet run`, and the published app's `--startup-check`
  against the servers.
- **Linux**: builds the app in [`dev/checks/linux.Dockerfile`](dev/checks/linux.Dockerfile) and runs every
  `--check-*`, the PostgreSQL `--check` with its SSH server, TLS and gnome-keyring fixtures, and `--startup-check`
  under Xvfb.
- **macOS**: compiles the data layer for each engine with Swift for Linux
  ([`mac/tests/foundation`](mac/tests/foundation)) and runs its checks. These cover the macOS data layer, not its
  windows; the app's own `--check` and `--startup-check` against servers still need a Mac
  (`.github/fixtures/mysql-macos.sh` and `check-cassandra-native.sh` show the Homebrew setup).

```sh
dev/checks/run.sh                                  # everything (each run starts from fresh servers)
dev/checks/run.sh --engine redis --edition linux   # one engine on one edition
dev/checks/run.sh --engine mysql,arango --keep     # leave the servers running afterwards
dev/checks/run.sh --reuse --keep --engine mysql    # check again against the kept servers
dev/checks/run.sh --no-startup                     # skip the window startup checks
docker compose -p dbcowboy-checks down -v          # stop kept servers
```

The servers listen on 127.0.0.1 ports 46000 to 46800. A summary lists every step with its time, logs go to
`dev/checks/.out/logs`, and the script exits non-zero if anything failed. The Cassandra fixture rows have a one-hour
TTL, so reuse kept CQL servers within the hour. The fixtures also include optional extension data (Citus, pgmq,
pg_cron, PostGIS, TimescaleDB) for checks that run when you set the matching `DBCOWBOY_TEST_*` variable against such a
server. The runner sets `DBCOWBOY_TEST_EDITS=1` for every edition, so the MySQL, MariaDB and SQLite checks also apply
reviewed row edits: on MySQL and MariaDB to the `cowboy_edits` database from `.github/fixtures/mysql-edits.sql`, as
`cowboy_writer` (the checks derive its address from the reader's), and on SQLite to files the checks build. The
MongoDB and ArangoDB checks apply reviewed document edits to the `cowboy_edits` database from
`.github/fixtures/mongo-edits.js` and `arango-edits.js` as `cowboy_writer`, and check that the read-only reader is
refused: on MongoDB both one by one on the standalone server and in one transaction on Atlas local. The Redis checks
apply typed edits to the `edits:*` keys in database 3 from `.github/fixtures/redis.sh` as `cowboy_writer`, and the
Cassandra and ScyllaDB checks apply row edits to the `cowboy_edits` keyspace from `.github/fixtures/cql-edits.cql` as
`cowboy_writer`.

Without Docker, the checks run against any disposable server you point them at:

```powershell
# Windows: parsers and charts need no database
dotnet run --project windows/tests/DbCowboy.RedisChecks -c Release -- --parser-only
dotnet run --project windows/tests/DbCowboy.ChartChecks -c Release -- --no-db
# Windows: data layer against a disposable local PostgreSQL 17 or 18 with pgvector
$env:DBCOWBOY_CHECK_CONNECTION = 'Host=127.0.0.1;Port=55439;Database=cowboy_test;Username=postgres;SSL Mode=Disable'
dotnet run --project windows/tests/DbCowboy.Checks -c Release
```

```sh
# The Linux executable carries its own checks
dbcowboy --check-connections                      # saved connections and SSH host keys, no server needed
DBCOWBOY_TEST_URL=postgresql://… dbcowboy --check # PostgreSQL data layer against a disposable server
dbcowboy --startup-check                          # opens the window and drives the UI
```

The macOS app runs `--check-*` and `--startup-check` the same way, and `mac/tests` covers its packaging script.

### Releases

Every pull request merged into `main` is released by [Release on merge](.github/workflows/release-on-merge.yml). Its
label picks the version: `release: patch` (the default with no label), `release: minor` or `release: major`, or
`release: skip` for changes that shouldn't ship, such as documentation or CI. The merge commit is tagged `vX.Y.Z`, and
[Release](.github/workflows/release.yml) builds all three editions from that tag with every check, uploads them with
`SHA256SUMS.txt` to a draft, checks every upload and publishes it. The [website](https://dbcowboy.site) links to the
latest release's files. Release also runs from a pushed `v1.2.3` tag or by hand from the Actions tab with a version.

To sign and notarize the macOS app, add the repository secrets `MAC_SIGNING_CERTIFICATE` (base64 Developer ID
Application `.p12`), `MAC_SIGNING_PASSWORD`, `MAC_NOTARY_KEY` (base64 App Store Connect API key), `MAC_NOTARY_KEY_ID`
and `MAC_NOTARY_ISSUER`. Without them the release still ships macOS with an ad hoc signature and says so in its notes.

## Rowdy

Rowdy is the database in the copper hat. He shows up where it helps: welcoming you, connecting, and when a search
comes back empty. Each edition keeps the poses it uses with its own files (`windows/src/DbCowboy/Assets/Rowdy`,
`windows/packaging/art`, `mac/Resources`, `linux/assets`), and CI checks that the shared ones stay identical. Please
keep him as drawn, without recolouring or redrawing him.

## License

[MIT](LICENSE). Third-party components and their licences are listed in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The Manrope font is under the SIL Open Font License 1.1.
