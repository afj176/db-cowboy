#!/usr/bin/env bash
# Compiles one Foundation harness: the macOS edition's data-layer sources for an engine, without SwiftUI, plus the
# small main.swift in this folder that runs the engine's check() against a live server. It runs on Swift for Linux
# (dev/checks/swift.Dockerfile), so it checks the data layer, not the app's windows.
#
#   build.sh <engine> <output directory>
#
# The CQL harness links the Cassandra driver the Linux build compiles; set CQL_DRIVER_BUILD to that build's
# directory (it holds libcassandra_static.a and _deps/cql_driver-src/include).
# A harness is rebuilt only when its sources or flags change.
set -euo pipefail

engine=$1
out=$2
here=$(cd "$(dirname "$0")" && pwd)
mac=$(cd "$here/../.." && pwd)
mkdir -p "$out"

files=()
flags=(-parse-as-library -swift-version 5 -Xfrontend -solver-expression-time-threshold=2)
add() { for name in "$@"; do files+=("$mac/$name.swift"); done; }
cflags() { pkg-config --cflags "$1" | sed 's/-I/-Xcc -I/g'; }

case "$engine" in
    postgres)
        # The app's --check without the keychain fixture (ProfilePasswords needs Security.framework).
        flags+=(-I "$mac/CLibPQ" $(cflags libpq))
        files+=("$here/postgres/stub.swift")
        # Bundle.main is the executable's folder here; the app bundle keeps the guide in Contents/Resources.
        cp "$mac/Resources/postgresql-extensions.json" "$out/postgresql-extensions.json"
        add Database SshTunnel WorkspaceStore ResultChartModel ResultChartSVG SQLLanguage PlanSteps ServerOverview \
            EngineCompletion CellJSONPreview CommandSearch ExtensionGuide VectorLens PostgresPlan ExtensionInsight Figures \
            AqlLanguage EngineConnectionModel SqliteRecent ;;
    sqlite)
        flags+=(-I "$mac/CSqlite")
        add Figures SqliteSpace SqliteCapabilities SqliteSearch SqliteJson SqliteRtree SqliteTraits SqliteTriggers \
            SqliteRecent SearchHits ServerOverview EngineChanges SqliteWorkspace ;;
    mongo)
        # CWriter is the harness's own writer for the change stream check; the app only reads.
        flags+=(-I "$mac/CMongo" -I "$here/mongo/CWriter" $(cflags libmongoc-1.0))
        add Figures MongoSchema MongoSearch SearchHits ServerOverview MongoWorkspace MongoExtras MongoExtrasChecks
        # Reviewed document edits, and their checks (edits.swift, harness only).
        add DocumentEdits MongoDocumentEdits
        files+=("$here/mongo/edits.swift") ;;
    mysql)
        flags+=(-I "$mac/CMySql" $(cflags mysqlclient))
        add Figures MySqlHealth MySqlPlugins MySqlSearch MySqlExtras SearchHits ServerOverview EngineChanges MySqlWorkspace PlanSteps ;;
    redis)
        add Figures RedisMemory RedisModules RedisSearch SearchHits ServerOverview RedisWorkspace RedisReply RedisFigures \
            RedisLatency RedisStreams RedisPubSub RedisTypes RedisConsole RedisCluster RedisLive RedisExtras RedisExtrasChecks \
            RedisEdits RedisEditsChecks ;;
    arango)
        add Figures ArangoGraph ArangoServices ArangoSearch SearchHits ServerOverview ArangoWorkspace ArangoCollections \
            ArangoQueries PlanSteps AqlLanguage SQLLanguage
        # Reviewed document edits, and their checks (edits.swift, harness only).
        add DocumentEdits ArangoDocumentEdits
        files+=("$here/arango/edits.swift") ;;
    cql)
        driver=${CQL_DRIVER_BUILD:?Set CQL_DRIVER_BUILD to the Linux build directory}
        mkdir -p "$out/cql-lib"
        cp "$driver/libcassandra_static.a" "$out/cql-lib/libcassandra.a"
        flags+=(-I "$mac/CCql" -Xcc -I"$driver/_deps/cql_driver-src/include" -L "$out/cql-lib"
                -lcassandra -luv -lssl -lcrypto -lz -lstdc++)
        add Figures CqlModel CqlSearch SearchHits ServerOverview CqlWorkspace CqlCluster CqlSchema CqlCells EngineChanges CqlEdits CqlEditChecks ;;
    *)
        echo "Unknown harness: $engine" >&2
        exit 2 ;;
esac
files=("$here/$engine/main.swift" "${files[@]}")

stamp=$( { printf '%s\n' "${flags[@]}"; cat "${files[@]}"; [[ $engine == cql ]] && cat "$out/cql-lib/libcassandra.a"; \
           [[ $engine == mongo ]] && cat "$here/mongo/CWriter/"* "$mac/CMongo/"*; true; } | sha256sum | cut -d' ' -f1)
# The stamp covers main.swift and every app source, so an edit to either rebuilds.
if [[ -x "$out/$engine" && -f "$out/$engine.stamp" && "$(cat "$out/$engine.stamp")" == "$stamp" ]]; then
    echo "mac $engine harness is up to date"
    exit 0
fi
rm -f "$out/$engine" "$out/$engine.stamp"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
echo "Compiling the mac $engine harness (${#files[@]} files)"
(cd "$work" && swiftc "${flags[@]}" "${files[@]}" -o "$out/$engine")
echo "$stamp" > "$out/$engine.stamp"
