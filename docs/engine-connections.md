# Saved engine connections and SSH host-key confirmation

This is the shared behaviour for all three editions (Windows, macOS, Linux). Each edition implements it natively,
but a user moving between them should find the same concepts, names and rules.

## Saved connections for MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB and Cassandra/ScyllaDB

PostgreSQL already has profiles. The six other engines get a lighter equivalent: **saved connections**.

### Record

Stored in `engine-connections.json` next to the edition's existing settings files (same directory, same
atomic-write helper, owner-only permissions where the platform supports them).

| Field | Meaning |
| --- | --- |
| `id` | Random UUID |
| `engine` | `mongodb`, `redis`, `sqlite`, `mysql`, `arango` or `cql` |
| `name` | User-facing name; defaults to the endpoint identity the workspace already shows |
| `address` | The connection URI **with the password removed** (SQLite: the file path) |
| `passwordPolicy` | `ask`, `session` or `system` (system credential store) — the same three choices PostgreSQL profiles offer |
| `favorite`, `production` | Booleans; `production` shows the Production badge in that workspace |
| `lastConnected` | Timestamp of the last successful connect |

Passwords never go into the JSON. `system` stores the secret in the platform credential store the edition already
uses for PostgreSQL (Windows: the existing protected store; macOS: Keychain; Linux: libsecret), keyed by the
connection `id`. `session` keeps it in memory until the app exits. `ask` prompts each time.

The URI's password is split out with the engine's own URI parser, so the address stored and displayed is exactly
what the workspace would connect to minus the secret. Removing a saved connection removes its stored secret.

### Interface

In each engine workspace's connection area:

- **Saved connections** picker listing that engine's saved connections (favorites first, then most recent).
  Choosing one fills the address and connects, asking for the password only when the policy requires it.
- **Save connection…** saves the current, successfully connected address: name, password policy, favorite and
  production. Saving before a successful connect is allowed but the dialog says the address is untested.
- **Remove** for the selected saved connection (asks first).

Survey Office (Home) lists the most recent saved connections across all engines in **Recent connections**, next
to PostgreSQL profiles, each labelled with its engine. Choosing one opens that engine's workspace and connects.

## SSH host-key confirmation (PostgreSQL over SSH)

Today the first connection to a bastion silently trusts whatever key it is shown. Instead:

1. If the profile already has a recorded key, require it exactly (unchanged behaviour; a different key blocks).
2. Otherwise, if the user's own `~/.ssh/known_hosts` already lists the bastion (macOS/Linux: `ssh-keygen -F`),
   trust that and record it without asking.
3. Otherwise fetch the key **without authenticating**, show the user the host, key type and SHA256 fingerprint,
   and ask **Trust and connect** / **Cancel**. Only after confirmation is the key recorded and the password or
   key sent. Cancel aborts the connection and records nothing.

The prompt wording, in all editions:

> **Verify the SSH server**
> DB Cowboy has not connected to `user@host:port` before. Check that this fingerprint matches the server's
> before you trust it.
> `ED25519 SHA256:…`

"Reset recorded host key" clears the recorded key, so the next connect goes through step 2/3 again.
