<div align="center">

<img src="mascots/01-welcome.png" width="160" alt="Rowdy, the DB Cowboy mascot, tipping his copper cowboy hat">

# DB Cowboy

**Your data. Your frontier.** A native database workspace for Windows, macOS, and Linux.

[Website](https://dbcowboy.site) · [Install on Windows, macOS, or Linux](#install) · [Latest release](https://github.com/afj176/db-cowboy/releases/latest)

</div>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/home-dark.png">
  <source media="(prefers-color-scheme: light)" srcset="docs/images/home-light.png">
  <img src="docs/images/home-light.png" alt="DB Cowboy Home page connected to a local Postgres database, with database facts and the way into each workspace">
</picture>

## Platforms

| Platform | Native stack | Current scope |
| --- | --- | --- |
| [Windows](windows/) | C# and WinUI 3 | SQL, charts and plans, staged table editing, extensions, SSH, pgvector |
| [macOS](mac/) | Swift and SwiftUI | SQL, charts and plans, staged table editing, extensions, SSH, pgvector |
| [Linux](linux/) | C++ and GTK 4 | SQL, charts and plans, staged table editing, extensions, SSH, pgvector |

The approved Survey Office previews live in [designs](designs/) and the Rowdy artwork lives in [mascots](mascots/). All three editions include PostgreSQL tools and read-only workspaces for MongoDB, Redis, SQLite, MySQL, MariaDB, ArangoDB, Cassandra and ScyllaDB.

## Build the macOS and Linux editions

On Apple silicon macOS, install Xcode command-line tools and run `brew install libpq mongo-c-driver@1 mysql-client@8.4 cassandra-cpp-driver`, then run `bash mac/package.sh`. The app, disk image, and ZIP are written to `mac/artifacts/`. The packaging check verifies the target architecture across the executable and its bundled dependencies. The local build uses an ad hoc signature for verification.

On Ubuntu 24.04 amd64, install `cmake`, `g++`, `pkg-config`, `libgtk-4-dev`, `libadwaita-1-dev`, `libpq-dev`, `libsecret-1-dev`, `libjson-glib-dev`, `libmongoc-dev`, `libhiredis-dev`, `libsqlite3-dev`, `libmysqlclient-dev`, `libcurl4-openssl-dev`, `libuv1-dev`, `libssl-dev`, `zlib1g-dev`, and `glib-networking`. Run `cmake -S linux -B linux/artifacts`, then `cmake --build linux/artifacts` and `cpack --config linux/artifacts/CPackConfig.cmake -B linux/artifacts`.

Open the **MongoDB** workspace from Survey Office to discover collections, query with Extended JSON filters and read-only aggregation, and inspect typed BSON documents. MongoDB credentials are kept for the current session unless you save the connection.

The MongoDB explorer groups collections and views and filters their names with **Find object**. Views support document filters and aggregation. Index and validation inspection are available for collections.

Selecting a collection or view opens a preview. Rerunning a preview or changing the document order keeps the last successful result visible if the read fails or is cancelled. **Previous read** identifies documents loaded with a different filter or order. Paging resumes once the displayed result matches both controls.

In **Documents**, choose **Server order**, **_id ascending**, or **_id descending**. MongoDB applies the filter and sort before reading up to 50 documents. For collections sorted by `_id`, use **Previous page** and **Next page** to keep browsing. Large documents may shorten a page. Run an edited filter to start again at page 1. Views and aggregations keep their bounded previews.

In an aggregation, choose **Stage input** or **Stage output** and enter a stage number starting at 1. **Run** previews the documents immediately before or after that stage, using the same read-only validation and document limit as the full pipeline.

The aggregation result heading shows which scope produced the displayed rows. **Previous read** appears when the pipeline, scope, or stage changes and stays visible if a rerun fails or is cancelled.

Choose **Indexes** and **Load indexes** to inspect a MongoDB collection’s index definitions. The BSON inspector preserves compound key order, directions, and options such as hidden and partial indexes. **Copy Extended JSON** copies the selected definition.

Choose **Validation** and **Load validation** to inspect the collection’s rule, validation level, and action as configured in MongoDB. Collections with no validation settings show an empty state. The connected role needs permission to read collection metadata.

Open **Redis** to scan keys on a standalone endpoint, filter hash fields, and inspect data types and expiration. Values are shown as bounded previews. Use a `redis://` or `rediss://` URI with an optional database number and an account with read permissions. A password is only sent to a remote server over `rediss://`; plain `redis://` with a password is limited to this computer. When Redis reports its server mode, the browser identifies Cluster and Sentinel endpoints during connection setup and asks for a standalone endpoint.

You can return to Survey Office and reopen any database workspace during the same app session. The workspace keeps the connection or open SQLite file, query drafts, and loaded results in memory. Choose **Disconnect** or **Close file** to end the session.

Every engine workspace opens inside the main window and has **Saved connections**. Choose **Save connection…** to keep the address with a name, and choose where its password lives: your system credential store, this app session, or ask each time. The address is saved without its password. Mark a saved connection as **Production** to show the Production badge while it is open. Saved connections appear in Survey Office under **Recent connections** with their engine, and **Remove** deletes the saved address and its kept password. See [docs/engine-connections.md](docs/engine-connections.md).

In a server workspace, enter another URI and choose **Switch connection** to move to a different database or server. The current connection and results stay available if the new connection fails or is cancelled.

After a successful MongoDB switch, the new connection starts in **Documents** with an empty filter and aggregation pipeline. A failed or cancelled switch keeps both drafts and the current preview.

The key browser groups each scan page by the key's first colon-delimited prefix, such as `shipment:*`. Expand each group to see its full keys. Keys without a prefix appear under **Other keys**. Use **Previous keys** and **Next keys** to navigate the current scan.

The key inspector provides **Fields** (or **Entries**, depending on key type), **Key details**, and **TTL**. Select an entry and use **Copy value preview** to copy the bounded display value, including its hexadecimal representation for binary data. Key details show the logical database, type, and available count. TTL shows a readable duration and the exact milliseconds reported by the last read. Use **Refresh key** to update it.

If a key expires while its contents are being read, the inspector shows it as unavailable. If the key changes type during the read, the inspector retries once from the first page.

The hash inspector previews the read-only `HSCAN` command for **Refresh key**, **Previous entries**, and **Next entries**. Changing the field pattern previews a fresh scan from cursor `0`. Binary arguments use hexadecimal escapes, and longer arguments are marked with an ellipsis.

Editing a key or hash field pattern marks the displayed results as belonging to the previous scan or read. **Scan** or **Refresh key** applies the new pattern. Paging resumes when the applied pattern matches the controls. A blank pattern behaves like `*`.

Use **Previous entries** and **Next entries** to page through hash fields, sets, lists, sorted sets, and streams. DB Cowboy keeps up to 100 previous positions for each active scan and rereads a page when you revisit it. Paging pauses while a pattern edit is pending. Lists, sorted sets, and streams show up to 100 entries per page. Streams continue in entry ID order and show a preview notice when any entry has more than eight fields.

Use **Copy key** to copy the selected Redis key in full. Text keys copy as text. Binary keys, empty keys, and keys with control characters copy as quoted Redis CLI arguments.

Open **SQLite** in Survey Office to browse a local file, page through table rows, inspect generated columns, and run read-only SQL or query plans. You can export results and copy a table or view definition.

On a SQLite table, **Indexes** shows the ordered index terms, sort direction, collation, uniqueness, and partial-index flag. **Foreign keys** shows outgoing column mappings in key order, including references that use the parent primary key and their update and delete actions.

Use **Check file integrity** to check the open database for structural and index inconsistencies. The read-only check displays up to 20 diagnostic messages. You can cancel it or export the displayed results. If another process replaces the SQLite file, use **Open SQLite file** to read the replacement.

Open **MySQL and MariaDB** in Survey Office to browse tables and views, inspect generated columns, run read-only SELECT statements, or preview JSON query plans. The workspace accepts `mysql://` and `mariadb://` connection URIs and verifies TLS for remote endpoints.

**Indexes** shows the server's index fields, including term order, prefixes, and MySQL visibility or MariaDB ignored status where available. **Foreign keys** shows outgoing column mappings, target schemas, and update and delete rules. Both views use the connected account's read permissions.

**Statement digests** shows up to 100 normalized statements from the selected database, ranked by total time. The view requires Performance Schema and permission to read its statement digest table.

On a MariaDB system-versioned table, **Version history** shows up to 100 current and historical row versions, newest first, with their validity periods. **Rows** opens the current data.
**Row comparison** shows changed columns between adjacent versions with the same visible primary key. The comparison checks the underlying values and flags changes beyond the displayed preview.

Open **ArangoDB** to browse document and edge collections and match a field to a typed JSON value. Select a named graph to inspect its edge definitions and orphan vertex collections. From an edge document, choose **From** or **To** to open that exact document in the read-only browser. The edge stays visible if the document is missing or the read fails. A link is disabled when its collection is unavailable to the current connection. Enter a connection URI with your username and database, and use HTTPS for remote endpoints.

Editing an ArangoDB filter keeps the previous page visible and pauses paging. **Browse** applies the new filter and opens its first page. A failed read keeps the previous page and shows the error.

Open **Cassandra and ScyllaDB** to browse a keyspace, inspect partition and clustering keys, see default TTL and GC grace, and run paged CQL SELECT statements. Use **Previous page** and **Next page** to move through results. The app retains up to 100 previous page positions and reads each page again when you revisit it. Use **Refresh schema** to pick up table changes and export the current results as CSV or JSON. Use a `cassandra://` or `scylla://` URI with a keyspace and a read-only account. Remote connections require verified TLS. On macOS and Linux, each server certificate must include the node's IP address as a subject alternative name.

For a selected CQL table, **Indexes** shows the name, kind, and server-reported options for each visible secondary index, including its target.

If a CQL read fails or is cancelled, the last successful page remains visible. An invalid statement shows the server’s query error.

GitHub builds share one version and one source commit across all three native editions. Apply one of `version:patch`, `version:minor`, or `version:major` to choose the bump. Pull request builds use the latest release tag reachable from the PR base. Branch builds use the merged pull request’s label and the latest reachable release tag. Unlabeled pull requests and direct pushes use a patch bump. When starting the Release workflow from a branch, leave **Override the version** blank to use that same rule. A tag selects its own version, and an explicit version lets you select or retry a specific release.

The Release workflow signs the macOS app with Developer ID and notarizes the app and disk image before publishing the three editions. The signing job uses GitHub Actions secrets `MAC_SIGNING_CERTIFICATE` (base64-encoded Developer ID Application P12), `MAC_SIGNING_PASSWORD` (P12 password), `MAC_NOTARY_KEY` (base64-encoded App Store Connect API private key), `MAC_NOTARY_KEY_ID`, and `MAC_NOTARY_ISSUER`. Normal CI builds use ad hoc signatures and require no Apple credentials.

The build checks the version embedded in each platform’s package. On Windows it also checks the version registered by Setup and verifies the extracted and installed payloads against their SHA-256 manifest.

All three connection editors can import PostgreSQL URLs, libpq keyword strings, and Npgsql connection fields, and copy a PostgreSQL URL without its password. On macOS and Linux, under **TLS certificates**, choose a root CA, client certificate, or client private key. Use `sslmode=verify-full` for a remote server and supply its CA when needed. Use **Profile actions** to test an endpoint or save the current connection with its SQL drafts. Mark a profile as **Production connection** to flag it in the workspace and write reviews. Under **Password storage**, choose **Ask when connecting**, **This app session**, or your system credential store. The session option reuses a password after a successful connection to the same endpoint and SSH route. Reconnect with the password field blank to use the cached credential. Removing a saved profile also removes its cached or saved password and keeps its SQL drafts and any open connection.

On macOS and Linux, `verify-full` uses the operating system’s CA bundle when the profile, libpq environment, and user `root.crt` file supply no CA. PostgreSQL still verifies the server name.

Use **SSH…** to route PostgreSQL through a bastion with a password or a private key. The tunnel listens on loopback and preserves the PostgreSQL hostname for TLS verification. Save the working connection to retain its SSH settings and recorded server key. The first time you connect through a bastion, DB Cowboy shows its key type and SHA256 fingerprint and asks you to **Trust and connect** before any password or key is sent. A bastion already listed in your own `known_hosts` (`~/.ssh/known_hosts`, or `%USERPROFILE%\.ssh\known_hosts` on Windows) is trusted without asking. A changed bastion key blocks the connection until you reset the recorded key in the SSH settings.

Open **Profile actions → Connection library** to search saved profiles by name, endpoint, or tag. Favorites appear first, followed by recently used profiles. An active profile offers **Open workspace** to return to its live results and staged edits. If its saved settings changed, choose **Reconnect to apply**. The active profile also offers explicit reconnect and disconnect actions. A duplicate keeps the connection settings and gets its own password, passphrase, and connection history entries.

Choose **New connection** or **Edit endpoint** to configure a profile before connecting. **Save profile** works offline. **Save & connect** checks the endpoint and loads its catalogue before saving the profile and switching workspaces. Set **On connect** to open read-only or allow writes after review. Read-only is the default, and an edited route starts read-only until its profile is saved and connected. Configure the SSH bastion in the editor if needed. **Test connection** reports the PostgreSQL role, version, and TLS status and records a successful probe's SSH host key in the draft. A failed connection attempt in the editor identifies where it stopped and keeps the driver message under **Technical details**. **Copy diagnostic summary** copies the failed stage and suggested fix. **Copy technical details** also includes the driver message. Editing the connection settings clears the previous test result. **Cancel test** abandons the probe and returns to the editor. Automatic TLS verifies remote hosts and disables TLS for loopback and local sockets. When changing the endpoint or SSH route, re-enter any passwords you want the profile to remember.

Connections keeps the latest failed open or reconnect beside the saved profile for the current app session. After an authentication failure, enter a fresh password to retry or edit the profile to replace its saved credential. A failed switch or reconnect keeps the active PostgreSQL session open. Editing the PostgreSQL endpoint clears the entered database password. Editing the SSH route clears both entered credentials, and an imported PostgreSQL password applies to the imported endpoint.

The macOS and Linux workbench includes syntax-highlighted SQL tabs, query history, estimated plans, CSV export, foreign-key lists and relationship diagrams, extension management, and server activity. Relationship diagrams cover the selected table or its schema, and each table card opens the row browser. Saved profiles and the scratch editor each keep their own query history and drafts in the local application settings directory.

Use **Refresh schema** in Object explorer or Commands to pick up tables and views created or dropped outside DB Cowboy. The workbench keeps a readable relation selected and clears its inspection if it disappears, changes type, or gains or loses a primary key.

Use **Refresh table view** to reload the selected table page or its current metadata view. Metadata refresh stays available while edits are staged. Apply or discard the batch before reloading rows.

The native **Survey Office** home shows the active endpoint, PostgreSQL database statistics, recent connections and queries, and shortcuts to SQL, tables, extensions, activity, and Vector Lab. Open a table from **Largest tables**, see indexes with zero recorded scans, or open extension management. **Refresh insights** reloads the summaries for the current connection. Use **Home** or **Workbench** in the title bar to switch views.

**Appearance** offers System, Survey Paper, Blueprint, Canyon Clay, Pine Night, and Midnight Transit on all three editions. The app remembers the choice and uses system colors when high contrast is active. macOS also offers the picker in **DB Cowboy → Settings**.

Linux remembers the main window’s size and maximized state when you close it. The desktop manages its position.

**Activity** shows a refreshable PostgreSQL session snapshot and counts of active, idle, and lock-waiting sessions. Search local SQL history, see elapsed time for queries and estimated plans, or open an entry as a draft. Choose **All connections** to see history across workspaces. Clearing history applies to the selected scope and preserves saved drafts.

Reconnecting a saved profile reopens its last SQL, table, Activity, or Vector Lab view. When the table is still accessible, row browsing resumes on the first page in read-only mode. **Resume last table** in Commands reopens the remembered table from another view. A remembered Vector Lab view opens SQL when pgvector is unavailable.

The Rows view loads 250 rows per page in primary-key order when available. **Next page** is enabled when PostgreSQL returns another row. Enable row edits to open the per-column form for an insert or update, or use row selection to stage several visible rows for deletion. Each field offers a default or the original value, SQL NULL when allowed, and PostgreSQL text input for the column type. Updates and deletes require a primary key. Review the batch to remove individual changes, discard it, or apply it in one transaction. A stale row rolls back the whole batch. After a successful commit, the open table page reloads. If the batch empties a later page, the browser returns to the first page.

Open **Chart** from a result grid to plot the displayed rows as a bar, stacked bar, line, area, scatter, donut, or big number. Pick an X column, one or more measures, and an optional series column. Auto detects numeric and timestamp axes. Choose Sum, Average, Count, or Raw to control aggregation, then export as PNG or SVG. Missing measures break a line or area instead of drawing it through the missing value.

Save a chart from a SQL result to keep its mapping, title, unit, colors, and legend with the query. After reopening the query, run it and choose **Saved charts** from SQL tools or **Commands**. Each chart is tied to its original result set. Closing the chart leaves its definition in **Saved charts**, where **Remove** deletes it. Result rows stay in memory.

Search loaded rows or open a column header to sort and filter. Ascending sorts put SQL nulls first, followed by numbers and then text. Decimal and scientific notation sort by exact numeric value, and ties keep their loaded order. Column filters support contains matching, `=exact`, and `@NULL` for SQL nulls. Charts and CSV exports use the rows currently shown in the grid.

Select rows and choose **Copy selection** to copy their column headers and tab-separated values in display order. Copying works in read-only mode. Changing the row-edit mode clears any selection for bulk row changes and preserves the staged batch. While row edits are off, **Review changes** opens the batch for inspection or removal.

SQLite, MySQL, MariaDB, Cassandra, and ScyllaDB also support search, column filters, sorting, and **Copy selection** within the loaded result page. Clipboard copies and CSV or JSON exports follow display order. SQLite protects the open database and its associated files from being replaced by an export.

In MySQL, MariaDB, Cassandra, and ScyllaDB, **Copy CSV** copies the visible result page with its column headers.

Results with columns and no matching rows can still be exported. CSV contains the column headers and JSON contains an empty array.

In the non-PostgreSQL workspaces, press ⌘Return on macOS or Ctrl+Enter on Windows and Linux to run the current query, scan Redis keys, or browse ArangoDB documents. Escape cancels an active request and keeps the workspace open. On macOS, Escape closes the workspace when no request is running.

Double-click a cell in PostgreSQL, SQLite, MySQL, MariaDB, Cassandra, or ScyllaDB to inspect its full loaded value. The inspector distinguishes SQL NULL from text and offers a formatted view for JSON with duplicate properties and number spellings preserved. **Copy value** copies the original text. Use the cell menu to copy a cell or filter to its exact value within the loaded results. In PostgreSQL, the menu can also open a foreign-key lookup draft.

Drag the right edge of a column header to resize it. The new width stays in place as you sort, filter, or page through results with the same columns. Loading a new result clears row selection. The MariaDB row comparison has its own search and filters for changed columns.

Use command search to find actions, connections, tables, and saved queries. Separate words with spaces to match them in any order, such as `schema refresh` or `orders browse`. **Complete SQL** opens suggestions for the active draft. **Table overview** opens the selected relation’s metadata, and **Follow foreign key** opens reference choices for a selected table row.

Use **Table → Query this table in SQL** to open a SELECT draft. From a selected row or cell, **Follow foreign key** lists the readable matching constraints and opens the chosen reference query as a draft for review. If the source table was replaced while its rows were open, refresh the schema and select a new row before following a key.

Use **Relationships** to see incoming and outgoing foreign keys for the selected table, or switch to **Schema** to include other tables in its schema. Choose a table in the diagram to open it.

The object explorer groups relations by schema and searches by qualified name. Hide or show the explorer with the sidebar button. Use ⌘⌥1–6 on macOS or Alt+1–6 on Windows and Linux to switch table views. Shortcut 5 opens relationships and shortcut 6 opens the overview.

The staged-changes bar counts inserts, updates, and deletes. **Discard batch** clears the local changes after confirmation. **Review & apply** shows the previous and proposed values for edited fields. Expand the original row for context, or remove individual changes before committing the rest.

You can browse and stage edits across tables on the same PostgreSQL connection. The batch keeps each change tied to its original table. If a refresh finds that a staged table was replaced or is no longer visible, remove that table’s changes from the review before applying the rest.

The staged batch stays available for review or discard if a schema refresh removes its original table from the explorer. Each edition checks PostgreSQL relation identity in the write transaction, so replacing a table with another of the same name cannot redirect the batch.

The table browser explains when a relation is read-only, the connection lacks write access, or a primary key is required. Edit dialogs show columns your PostgreSQL role can write. PostgreSQL applies row-level policies and constraints at commit.

Open **Commands** with ⌘K on macOS or Ctrl+K on Linux. Search available workspace actions, saved connections, tables, and favorite queries, then press Enter to open the selected result.

The status strips show elapsed time for the current or last operation. Open **Session log**, or choose **Activity** in the Windows status strip, to search or copy timestamped workspace messages. The latest 200 entries stay in memory for the current run.

**Run statement** executes the selection or the statement at the caret. **Run all** executes the tab in one transaction and lets you switch between result sets. DB Cowboy manages the transaction boundary. The PostgreSQL workbench displays up to 2,000 rows per result set. When **Read-only SQL** is off, DB Cowboy shows the endpoint and full SQL for confirmation before each run. **Explain plan** accepts a single statement. **Format SQL** preserves comments, quoted identifiers, and string contents. **Completions** suggests SQL keywords and visible PostgreSQL relations and columns.

**Read-only SQL** and **Enable row edits** are separate session controls. The connection profile supplies their initial settings. Row edits require review and apply before PostgreSQL receives the batch.

The SQL editors show the caret's line and column. Tab inserts four spaces, and **Format SQL** formats the selection when one is active. Run all with ⌘⇧Return on macOS or Ctrl+Shift+Enter on Windows and Linux. When PostgreSQL reports an error position, the editor selects the corresponding character in the original SQL, including when you run a selection or a batch.

In **Completions**, a schema prefix such as `public.` offers visible relations, and a table prefix offers visible columns. An alias offers column suggestions from the connected catalog. Choosing a suggestion after a dot preserves the prefix you typed.

**Explain plan** opens a tree of PostgreSQL planner estimates. Select an operator to inspect its attributes or return to the complete JSON response. Switch between plans and existing results in the same query tab.

**Cancel SQL** interrupts a running query when PostgreSQL permits it and stops a batch before commit. If the server declines the signal, the batch stops after the current statement returns. Once commit starts, the app waits for its outcome. If you cancel the schema refresh after a successful commit, the app keeps the query results and reports that the SQL committed.

**Cancel read** on macOS and Linux and **Cancel active** on Windows stop PostgreSQL table loads and schema refreshes. Cancelling keeps the previous result visible.

Use **Cancel changes** while a staged PostgreSQL batch is running. Cancellation before commit rolls back the batch and keeps the pending edits available for review. Once commit starts, the app waits for the outcome.

**Query tools** renames or favorites the active tab, saves the selected SQL as a snippet, opens the local query library, and reopens recently closed tabs. A reopened draft stays in the recovery list if saving it to the active workspace fails. **Open SQL file** reads UTF-8 or a Unicode file with a byte-order mark and opens a new draft for review. Malformed text and NUL characters are rejected before a draft opens. **Save SQL file** writes the active tab to disk as UTF-8.

Use **Move tab left** or **Move tab right** in Query tools to change the saved tab order. Linux also supports dragging the tabs.

Use **Export** to save the visible grid as CSV or JSON. **Copy selected row as JSON** copies one row from the inspector or Query tools. JSON preserves SQL nulls, literal `NULL` text, and columns with repeated aliases.

**Extensions** opens a built-in guide with documentation for 85 PostgreSQL extensions, including when disconnected. Search by name or description and filter by category or status. When connected, the inventory shows installed and available versions, updates and extensions with a dedicated view. Turn on **Enable extension changes** to review an install, update, or removal. The option applies only to the open Extensions workspace and current connection. SQL and table access settings stay independent. Installs and updates pin the reviewed version, and DB Cowboy rechecks the inventory before applying the change. Removal uses PostgreSQL's `RESTRICT` behavior.

Cancelling an extension installation, update, or removal before commit rolls back the change. Once commit starts, the app waits for the outcome.

Open read-only extension tools from **In this database** on Home or in Object explorer. They also appear in Commands and the extension inventory. The shortcuts follow the connected database’s installed extensions and refresh after extension changes, committed SQL with writes enabled, or **Refresh schema**. Refreshing a view such as **Query stats** or **Foreign data** returns to Extensions when its extension has been removed. You can compare trigrams, open tracked SQL as a draft, inspect shared buffers and foreign data, or plot PostGIS column samples. Dedicated tools also cover TimescaleDB, pg_cron, pg_partman, PGMQ, Citus, Apache AGE, and pgvector.

Query stats, Buffer cache, Hypertables, and Queues chart total statement execution time, cached bytes per relation, chunk counts, and queue depth alongside the detail tables.

Open **Footprint and settings** for an installed extension to see the objects it owns, readable columns using its types, indexes on readable tables, and configuration parameters registered in the session.

The pgvector footprint shows index size, operator classes, build parameters, validity, and scan counts. The index-size chart compares the largest readable approximate vector indexes, and **Settings** shows the HNSW and IVFFlat tuning values reported for the diagnostics session.

Open a relation's **Overview** for storage, estimated live and dead rows, and maintenance timestamps. Partitioned tables report totals across their leaf partitions. **Indexes** includes the method, size, scan and entry counts, validity, and definition.

Use **Activity** to view current sessions, the largest readable tables, and valid non-constraint indexes with zero recorded scans.

**Vector Lab** discovers pgvector columns, counts missing embeddings, and loads a sample for a selected model, revision, or pipeline. Choose an embedding to find its exact PostgreSQL neighbors under the label filter, or explore comparable rows in the loaded sample with the constellation, PCA atlas, and cosine similarity matrix. Vector Lab runs in read-only transactions.

Paste a numeric JSON array in **Exact nearest neighbors** to search the selected embedding space with your own vector. Pasted vectors stay in the current session.

Nearest-neighbor searches compare embeddings of the same size. Cosine searches omit rows with undefined distances. When a sample has mixed dimensions, use the dimension picker to explore each size separately. The largest group opens first unless a saved view restores another group’s focused row.

Run an exact-neighbor search from Constellation, PCA atlas, or Similarity matrix to keep the current visualization. The ranked list shows each match in server order with its PostgreSQL distance. Select a ranked row to focus it. On macOS and Linux, **Explore results** in Nearest rows opens those results in the PCA atlas. Choose **Load sample** to return to the regular sample.

Use **Draft index** on an unindexed column to open an HNSW statement in SQL for review. Fixed-dimension columns, including sparse vectors, get a schema-qualified operator class. Mixed dimensions and dense dimensions beyond the HNSW limit get a commented expression-index template. If pgvector is installed and the workspace has no readable vector columns, **Draft vector table** opens a starter table with the installed vector type.

**Column health** shows whole-column coverage, missing embeddings by model, revision, and pipeline, and coverage of linked records when the target is readable. It reports dimensions, zero vectors, and the norm range from up to 500 sampled vectors. Choose an embedding set from the report to explore it.

Load a sample to choose labels from readable columns on the source table or its linked record. The chosen labels also drive label filtering and appear in nearest-neighbor results and search experiments. **Color by** groups points and adds a legend in PCA atlas and Constellation for sampled metadata fields with 2–20 categories. Saved investigations retain label and color choices.

In the PCA atlas, use the zoom controls to inspect dense clusters. Turn on **Select region**, then drag across the plot to see which sampled embeddings lie inside the region. Windows also supports Shift+drag.

Select an embedding and open **Metadata** to inspect readable source and linked-record fields. Long values appear as previews, with SQL nulls shown separately.

Use **Previous focus** to retrace the embeddings you selected in the current sample. The pinned reference stays in place.

The **Vector fingerprint** shows the signed mean of contiguous component bands. Pin a reference to see both fingerprints on the same scale, and hover over a band to read its component range and mean.

In **Search experiments**, compare PostgreSQL’s chosen plan with an exact search in one snapshot. Review row overlap, missed neighbors, timings, and the actual plans. **Compare pipelines** finds another embedding of the same record, then shows how the record’s neighbors and ranks change between embedding spaces. If the selected record has no counterpart, use **Explore other space** to open a fresh sample from the target pipeline.

On a saved connection profile, use **Investigations** (**Views** on Windows) to name and reopen a Vector Lab view. Saving the same name for the same vector column replaces that view. The lab also resumes the last sample for that profile. Saved views keep the column, embedding space, filter, view, and distance metric. A readable primary key lets the lab fetch the focused and pinned embeddings again, including rows outside the preview. A ranked view created from a keyed row reruns the read-only search using the live seed and the metric that produced the ranking. If the seed becomes unavailable, the lab opens the regular sample and explains why. Pasted vectors stay in the session.

## Windows edition

- **SQL that keeps up with you.** Tabbed queries saved per connection, completion from the connected schema, formatting, EXPLAIN plans, snippets and history. Turn any result into a bar, line, area, scatter, donut or big-number chart and export it as PNG or SVG.
- **Tables you can trust.** Browse rows, columns, indexes with usage counts, foreign keys and a relationship diagram. Inserts, edits and deletes are staged locally and applied in one transaction only after *Review & apply*.
- **Read-only by default.** New connections start read-only; with it off, each run still asks before executing. Production connections can be marked so they stand out.
- **Extensions, explained.** See what the server offers and what is installed, then install, update or remove with the exact statement shown first. Installed extensions with a dedicated view (Query stats for pg_stat_statements, Text similarity for pg_trgm, PostGIS, pg_cron and more) add their own page.
- **Vector lab for pgvector.** Map stored `vector` and `halfvec` columns as a neighbour constellation, PCA atlas or similarity matrix, find the exact nearest rows, and check coverage and index recall. It explores embeddings you already have; it does not create them.
- **Native and local.** A WinUI 3 app with Mica, light and dark themes, and a command search in the title bar (Ctrl+K).

## Screenshots

| SQL with a chart | Tables |
| --- | --- |
| <img src="docs/images/sql-chart-dark.png" alt="SQL page running a monthly revenue query with a stacked bar chart of the result"> | <img src="docs/images/tables-light.png" alt="Tables page showing the customers table rows next to the schema tree"> |
| **Vector lab** | **Home, light theme** |
| <img src="docs/images/vector-lab-dark.png" alt="Vector lab PCA atlas of a 384-dimension embedding column, colored by category"> | <img src="docs/images/home-light.png" alt="DB Cowboy Home page in the light theme"> |

## Install

Download from the [latest release](https://github.com/afj176/db-cowboy/releases/latest):

| | File | Notes |
| --- | --- | --- |
| Windows installer | `DbCowboy-Setup-x64.exe` | Installs for the current user without administrator rights and adds a Start menu entry and an uninstaller. Requires Windows 11. |
| Windows portable | `DbCowboy-win-x64.zip` | Extract the ZIP and run `DbCowboy.exe` from the extracted folder. |
| macOS | `DbCowboy-mac-arm64.dmg` | Apple silicon. Open the disk image and drag DB Cowboy to Applications. The release also offers a ZIP. |
| Linux | `DbCowboy-linux-amd64.deb` | Install on Ubuntu 24.04 amd64. |

The release page lists the packages available for that version and their SHA-256 checksums. Windows SmartScreen may prompt before running the installer.

The Windows portable ZIP also supports Windows 10 version 2004 (build 19041) or later. Both Windows packages include the .NET and Windows App SDK runtimes.

**Where settings live:** `%LOCALAPPDATA%\DbCowboy` holds `connections.json`, `workspace.json` and `history.json`. Set the `DBCOWBOY_DATA_HOME` environment variable to use another folder. For a self-contained portable copy, create an empty `portable.flag` file next to `DbCowboy.exe`; settings then go to a `data` folder beside it. Saved passwords are protected with Windows data protection for your account, or kept for the app session only.

## Build from source

Prerequisites: Windows 10 2004+ or Windows 11, and the [.NET 10 SDK](https://dotnet.microsoft.com/download). The Windows App SDK and Windows SDK build tools come from NuGet. [Inno Setup 6.5.2 or later](https://jrsoftware.org/isinfo.php) is needed only to build the installer.

```powershell
# Debug build
dotnet build windows/src/DbCowboy/DbCowboy.csproj -c Debug -p:Platform=x64

# Release payload and portable zip in windows\artifacts\DbCowboy-<version>-win-x64
.\windows\scripts\Publish.ps1 -Version 0.43.2

# ...plus the installer
.\windows\scripts\Publish.ps1 -Version 0.43.2 -Installer -InnoCompiler "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
```

`Publish.ps1` refuses to overwrite an existing release folder, so pass a version that has not been published yet. It also checks that no profile data ends up in the payload.

To try the app against a disposable database, start a pgvector container, then run the app with `--integration-ui`; it connects a read-only profile to `127.0.0.1:55439 / cowboy_test`. Set `DBCOWBOY_DATA_HOME` first to keep the run out of your real profile.

```powershell
docker run -d --name cowboy-test -p 127.0.0.1:55439:5432 -e POSTGRES_HOST_AUTH_METHOD=trust -e POSTGRES_DB=cowboy_test pgvector/pgvector:pg17
```

### Checks

```powershell
dotnet run --project windows/tests/DbCowboy.ChartChecks -- --no-db # chart model and rendering only
$env:DBCOWBOY_CHECK_CONNECTION = 'Host=127.0.0.1;Port=55439;Database=cowboy_test;Username=postgres;SSL Mode=Disable'
dotnet run --project windows/tests/DbCowboy.Checks        # writes test data to the disposable PostgreSQL 17 or 18 fixture
.\windows\tests\ReleasePayloadChecks.ps1                  # release payload guard; no database needed
```

`DbCowboy.VectorChecks` and `DbCowboy.ConnectionChecks` are read-only checks against a vector dataset. They need `DBCOWBOY_CHECK_CONNECTION` set to a local database (for example `Host=127.0.0.1;Port=55439;Database=cowboy_vectors;Username=postgres;SSL Mode=Disable`); `windows/tests/DbCowboy.VectorChecks/fixture.sql` builds a suitable dataset in an empty pgvector database.

More on the source layout and the release steps: [docs/README.md](docs/README.md).

## Privacy

DB Cowboy stores workspace data on your computer and connects to the databases you configure. It has no telemetry, accounts or update checks. Extension documentation links open in your browser.

## License

[MIT](LICENSE). Third-party components are listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The Manrope font is under the SIL Open Font License 1.1.
