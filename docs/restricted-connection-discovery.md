# Restricted database connection discovery

When DB Cowboy connects, it reads the catalog once to build the table list, SQL completion, the relationship diagram and the list of vector columns (`PreparedConnection.Open` in `windows/src/DbCowboy/ConnectionProfiles.cs`). A role that can sign in is often not allowed to use every schema, so this discovery only lists what the role may read.

The defect this guards against: authentication succeeded, but vector discovery included tables in schemas the role could not use. Loading the metadata of such a table called `to_regclass` on an inaccessible qualified name, PostgreSQL returned SQLSTATE 42501, and the connection never finished preparing.

The rules:

- The table explorer includes relations in usable schemas when the role has table-level `SELECT` or can read individual columns. Row previews, column details, and generated browsing SQL use the readable columns. When the full row is unavailable, the workspace does not stage row edits.
- Vector Lab requires `SELECT` on the embedding column and `USAGE` on the embedding type and its extension schema. Samples use readable labels and metadata. Saved row bookmarks require a readable primary key.
- Foreign keys are listed only when both ends are in schemas with `USAGE` and both tables have `SELECT`, so a link to an inaccessible table cannot break preparation or appear in the relationship diagram.

The object explorer also opens for a role with zero readable tables. SQL completion shows columns granted individually. The Home counts, foreign-key lists, relationship diagrams, and lookups use access checks specific to their tools.

None of this grants privileges or bypasses PostgreSQL permissions. SQL you type yourself is still subject to the server's permissions and row-level security policies.
