#!/usr/bin/env bash
set -euo pipefail

server=$1
cqlsh=$2
source_conf=$3
shift 3
fixture=$(cd "$(dirname "$0")" && pwd)/cql.cql
directory=$(mktemp -d /tmp/dbcowboy-cassandra.XXXXXX)
pid=
cleanup() {
    if [[ -n "$pid" ]]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -rf -- "$directory"
}
trap cleanup EXIT

mkdir "$directory/conf" "$directory/log"
cp -RL "$source_conf"/. "$directory/conf"
: > "$directory/cqlshrc"
export CQL_HISTORY="$directory/cql.history"
python3 - "$directory" <<'PY'
import json
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
path = root / "conf/cassandra.yaml"
config = path.read_text()
settings = {
    "authenticator": "PasswordAuthenticator",
    "authorizer": "CassandraAuthorizer",
    "listen_address": "127.0.0.1",
    "broadcast_address": "127.0.0.1",
    "rpc_address": "127.0.0.1",
    "broadcast_rpc_address": "127.0.0.1",
    "native_transport_port": "55497",
    "local_system_data_file_directory": json.dumps(str(root / "system-data")),
    "hints_directory": json.dumps(str(root / "hints")),
    "commitlog_directory": json.dumps(str(root / "commitlog")),
    "saved_caches_directory": json.dumps(str(root / "saved_caches")),
    "cdc_raw_directory": json.dumps(str(root / "cdc_raw")),
    # The Types and views view lists a materialized view and user-defined functions from cql-extras.cql.
    "materialized_views_enabled": "true",
    "user_defined_functions_enabled": "true",
}
for key, value in settings.items():
    config = re.sub(rf"^{key}:[^\n]*\n", "", config, flags=re.MULTILINE)
    config += f"\n{key}: {value}\n"
config = re.sub(r"^data_file_directories:[^\n]*(?:\n +-[^\n]*)*\n", "", config, flags=re.MULTILINE)
config += f"\ndata_file_directories:\n    - {json.dumps(str(root / 'data'))}\n"
path.write_text(config)
PY

CASSANDRA_CONF="$directory/conf" CASSANDRA_LOG_DIR="$directory/log" \
    MAX_HEAP_SIZE=512M HEAP_NEWSIZE=128M "$server" -f \
    -D "cassandra.logdir=$directory/log" -D "cassandra.storagedir=$directory" >"$directory/server.log" 2>&1 &
pid=$!
admin() {
    "$cqlsh" 127.0.0.1 55497 --cqlshrc "$directory/cqlshrc" -u cassandra -p cassandra "$@"
}
ready=false
for attempt in {1..100}; do
    if admin --connect-timeout=3 \
        -e 'SELECT release_version FROM system.local' >/dev/null 2>&1; then
        ready=true
        break
    fi
    if ! kill -0 "$pid" 2>/dev/null; then break; fi
    sleep 1
done
if [[ "$ready" != true ]]; then
    tail -n 50 "$directory/server.log" >&2
    exit 1
fi
if [[ ! -s "$directory/log/system.log" || ! -d "$directory/system-data" ]]; then
    echo 'Cassandra did not use its isolated log and system data directories.' >&2
    tail -n 30 "$directory/server.log" >&2
    exit 1
fi
admin -f "$fixture"
# Reviewed row edits: the cowboy_edits keyspace and the cowboy_writer role (checked with DBCOWBOY_TEST_EDITS=1).
admin -f "$(dirname "$fixture")/cql-edits.cql"
admin -e "GRANT SELECT ON KEYSPACE system_traces TO cowboy_reader"
# Storage-attached indexes and vectors for the Search view (Cassandra 5.0+).
admin -f "$(dirname "$fixture")/cql-search.cql"
# Types, a materialized view, functions, write times and TTLs, and table options for the cluster, schema and cell
# views; node health reads Cassandra's virtual tables.
admin -f "$(dirname "$fixture")/cql-extras.cql"
admin -f "$(dirname "$fixture")/cql-extras-udf.cql"
for table in clients thread_pools caches sstable_tasks; do
    admin -e "GRANT SELECT ON TABLE system_views.$table TO cowboy_reader"
done
export DBCOWBOY_TEST_CQL_URI='cassandra://cowboy_reader:cowboy-cql-fixture@127.0.0.1:55497/cowboy_cql_fixture'
"$@"
