# DB Cowboy documentation

DB Cowboy has native PostgreSQL clients for Windows, macOS, and Linux. This page covers the WinUI edition. For the other build commands, see the [repository README](../README.md#build-the-macos-and-linux-editions).

## What the app does

| Page | What it is for |
|---|---|
| Home | Where you are connected, facts about that database (largest tables, indexes never scanned, installed extensions) and the way into each page. |
| Connections | Saved profiles. Passwords are protected with Windows data protection for your account, or kept for the app session only. |
| SQL | Tabbed queries with completion, formatting, EXPLAIN plans, charts, snippets and history. Read-only is on by default. |
| Tables | Rows, columns, indexes with usage counts, foreign keys and a relationship diagram. Row changes are staged, then applied in one transaction after review. |
| Extensions | What the server offers and what is installed; install, update and remove with the exact statement shown first. |
| In this database | A navigation group that follows the connected database: one page per installed extension that has a dedicated view. Vector lab (pgvector) is one of them. |
| Activity | A snapshot of sessions in the connected database and local history for queries and estimated plans. Switch to **All connections** for older entries and other profiles. Clearing history applies to the selected scope, including entries hidden by search. |

Source layout: `windows/src/DbCowboy` holds the app. `Db*.cs` is the data layer, `MainWindow.*.cs` the pages, `MainWindow.Design.cs` and `BrandUi.cs` the shared brand helpers, `PgExtensions.cs` the extension guide and the list of extension pages.

After a failed connection check, **Copy diagnostic summary** copies the failed stage and suggested fix. **Copy technical details** also includes the endpoint details and the PostgreSQL driver message.

In the connection editor, **Copy PostgreSQL URL** copies the database endpoint and TLS settings for use on Windows, macOS, or Linux. The URL includes configured certificate paths. Enter passwords and configure SSH on the destination machine.

Duplicating a saved connection copies its endpoint, TLS settings, and SSH route. Enter new credentials in the duplicate. Changing the PostgreSQL endpoint clears its password. Changing the SSH route clears both credentials. You can save the edited profile offline.

## Build

Windows 10 version 2004 or newer, the .NET 10 SDK and the Windows SDK.

```powershell
dotnet build windows/src/DbCowboy/DbCowboy.csproj -c Debug -p:Platform=x64
```

Start the app against a disposable database with `DbCowboy.exe --integration-ui`; it connects a read-only fixture profile to `127.0.0.1:55439 / cowboy_test`. Set `DBCOWBOY_DATA_HOME` to keep that run out of your real profile.

## Test

```powershell
docker run -d --name cowboy-test -e POSTGRES_HOST_AUTH_METHOD=trust -e POSTGRES_DB=cowboy_test -p 127.0.0.1:55439:5432 pgvector/pgvector:pg17
dotnet run --project windows/tests/DbCowboy.Checks        # data layer against that container (PostgreSQL 17 or 18); creates a cowboy_demo schema
dotnet run --project windows/tests/DbCowboy.ChartChecks   # chart model, rendering, and database integration
./windows/tests/ReleasePayloadChecks.ps1                  # release payload guard
dotnet run --project windows/tests/DbCowboy.MongoChecks -- --parser-only  # Extended JSON and MongoDB read-only query checks
dotnet run --project windows/tests/DbCowboy.RedisChecks -- --parser-only  # Redis endpoint parsing and binary previews
dotnet run --project windows/tests/DbCowboy.SqliteChecks  # Disposable SQLite file workspace
dotnet run --project windows/tests/DbCowboy.MySqlChecks -- --parser-only  # MySQL and MariaDB endpoint and query protection
dotnet run --project windows/tests/DbCowboy.ArangoChecks -- --parser-only  # ArangoDB endpoint and typed JSON filter checks
```

`DbCowboy.VectorChecks` and `DbCowboy.ConnectionChecks` are read-only checks written against one specific local dataset (a `word_embeddings` table reached through a saved profile). They stop at once when that profile is absent. Setting `DBCOWBOY_CHECK_CONNECTION` to an Npgsql connection string for a local fixture (localhost only) runs them there instead; see `windows/tests/CheckTarget.cs`.

The Ubuntu Actions job runs the Linux, Windows C#, and macOS Swift CQL data layers against disposable Cassandra and ScyllaDB servers. It also exercises the GTK paging controls through a forward read, a failed query, a cancelled read, and a round trip between pages. The ScyllaDB fixture checks version reporting with and without permission to read `system.versions`. The macOS job runs the packaged app’s CQL driver check and exercises paging, error retention, cancellation, and index inspection in its SwiftUI workspace against native Cassandra. Its fixture binds to loopback and checks that Cassandra writes its logs and system data to the temporary test directory.

The Ubuntu job also runs the Windows PostgreSQL, MySQL, MariaDB, and ArangoDB data layers against disposable servers. PostgreSQL uses a separate database for the Windows suite. The Windows job starts a fresh loopback PostgreSQL cluster and creates temporary SQLite files before launching the portable and installed WinUI packages. It checks credential protection, PostgreSQL read-only controls and workbench results, and the SQLite file workflow. The installer check verifies both Start menu shortcuts, then verifies that uninstall removes the shortcuts, registration, and installed directory. For a local portable run, use `windows/tests/PackagedDatabaseCheck.ps1 -Archive <zip> -PostgresBin <postgres-bin>`.

The Linux job installs the Debian package on a fresh Ubuntu image. It checks the launcher and icons, starts the app as an unprivileged user, and purges the package. The purge checks verify that package files are removed and the user’s settings survive.

The portable Swift PostgreSQL suite runs on Ubuntu against the GTK job’s fixture. It covers pgvector, extensions, and PostgreSQL TLS through an isolated SSH bastion. The macOS job also opens its live PostgreSQL fixture in the native workbench. It checks the read-only defaults, batch results, estimated plans, the SQL review sheet, and the table’s rows and indexes. The macOS startup check also drives the connection and SSH editors through route changes, password import, and an offline save in an isolated profile store.

The three native startup checks stage edits across two PostgreSQL tables and refresh index metadata with the batch still open. They replace one table while the other is open, verify that removing the stale change restores Apply, and commit the remaining row with SQL still in read-only mode. The build jobs also check that the test row and table were cleaned up. The macOS and GTK startup checks also run an exact-neighbor search inside each Vector Lab visualization and check that it keeps the selected view and retains the ranked PostgreSQL distances.

The native MySQL and MariaDB startup checks exercise paging, read-only query rejection, and index and foreign-key inspection. MySQL checks statement digests with the `cowboy_digest_reader` account. MariaDB opens version history and verifies the row comparison with `cowboy_reader`. The GTK and Windows startup checks can take both fixture URIs using `DBCOWBOY_STARTUP_MYSQL_URI` and `DBCOWBOY_STARTUP_MARIADB_URI`.

The packaged SQLite startup checks use `DBCOWBOY_STARTUP_SQLITE_FILE` and `DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE`. Point both to the disposable files prepared by [Native builds](../.github/workflows/build.yml). The check verifies the paging controls, the displayed rows after a rejected write, and both clean and capped integrity reports.

To exercise CQL paging and index inspection in a packaged app, load [the CQL fixture](../.github/fixtures/cql.cql) on a disposable loopback server. Set `DBCOWBOY_STARTUP_CQL_URI` to the fixture reader’s connection URI, then run the Windows portable startup script or launch the Linux or macOS executable with `--startup-check`. Use `127.0.0.1` and an explicit port for Linux and macOS.

The native startup checks can exercise ArangoDB edge links. Load [the ArangoDB fixture](../.github/fixtures/arango.js) into a disposable loopback server and set `DBCOWBOY_STARTUP_ARANGO_URI` to its read-only fixture connection. Run `windows/tests/StartupCheck.ps1` with the portable ZIP or launch the Linux or macOS executable with `--startup-check`. The checks verify exact destination matches and that a missing destination leaves the open edge visible.

The macOS Actions job runs the packaged driver and SwiftUI checks against a scripted loopback HTTP fixture. It verifies the request sequence, the fixture reader, and the bounded AQL reads. The Ubuntu job runs all three data layers against a live ArangoDB container.

The Windows job starts its own loopback MongoDB instance with `PackagedDatabaseCheck.ps1 -IncludeMongo`. To use an existing disposable server, load [the MongoDB fixture](../.github/fixtures/mongo.js) and set `DBCOWBOY_STARTUP_MONGO_URI` to its `cowboy_reader` URI before running the Windows portable startup check. The check verifies that a failed stage read keeps the previous output and that a successful full-pipeline read replaces it.

For Redis startup checks, load [the Redis fixture](../.github/fixtures/redis.sh) into a disposable loopback server and set `DBCOWBOY_STARTUP_REDIS_URI` to its `cowboy_reader` URI for database 3. The native checks verify that pattern edits preserve and label previous results, a rejected database switch leaves the open key and page intact, and a successful switch to database 0 starts with fresh paging and inspection state.

The GTK startup check takes the same MongoDB and Redis fixture variables. Both must use the seeded reader at `127.0.0.1` with an explicit port.

## Publish

The Native builds workflow uses one pull request label to select the next package version. Use `version:major`, `version:minor` or `version:patch` to bump the corresponding part of the highest stable release tag on the base branch. On a branch push, a label applies only if that pull request merged at the build commit. Unlabeled builds use a patch bump. Tagged releases build the commit identified by the tag across Windows, macOS and Linux. In a manual release, an existing tag selects its commit. A new version uses the commit that launched the workflow.

The Release workflow uploads the four platform packages and `SHA256SUMS.txt` to a draft. It checks GitHub's reported size and SHA-256 for each file before publishing. A failed check leaves the draft available for a retry. To publish a replacement for an existing public release, use a new version.

```powershell
./windows/scripts/Publish.ps1 -Version <version>
```

This writes a self-contained payload and a zip to `windows/artifacts/DbCowboy-<version>-win-x64` and refuses to overwrite an existing release. Add `-Installer -InnoCompiler <path-to-ISCC.exe>` to build the installer from `windows/packaging/DbCowboy.iss`. `windows/scripts/Assert-ReleasePayload.ps1` runs as part of it and rejects profile data in the payload. `python -I windows/scripts/Verify-Release.py <version>` then checks the finished zip: it is intact, the app files are present, nothing excluded is inside, and any `.sha256` files beside the zip and installer match.

## Other documents

- `restricted-connection-discovery.md`: why discovery only lists schemas the role may use.
