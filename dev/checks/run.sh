#!/usr/bin/env bash
# DB Cowboy's database checks against disposable servers in Docker (dev/checks/compose.yml). Run it locally while
# working; CI's "checks" job runs it too, once per engine on an Ubuntu runner.
#
#   dev/checks/run.sh                                   everything: all engines, all editions
#   dev/checks/run.sh --engine redis --edition linux    one engine on one edition
#   dev/checks/run.sh --engine mysql,arango --keep      leave the servers running afterwards
#   dev/checks/run.sh --reuse --keep --engine redis     reuse running, already seeded servers
#
# Options
#   --engine LIST     postgres, sqlite, mongo, redis, mysql, arango, cql (comma separated, repeatable; default all)
#   --edition LIST    windows, linux, mac (default all)
#   --no-startup      skip the DB-backed window startup checks (Windows app and Linux under Xvfb)
#   --keep            leave the servers running when done
#   --reuse           use servers left by --keep when they were seeded and are still the same containers
#   --rebuild-images  rebuild the Linux and Swift images even if they exist
#   --verbose         stream every check's output (it always goes to dev/checks/.out/logs)
#
# Windows checks run on this machine with dotnet; the Linux edition is built and checked in the Linux image; the
# macOS edition's data layer is compiled with Swift for Linux (mac/tests/foundation) and run in the Swift image.
# Both images use host networking, so every edition reaches the servers at the same 127.0.0.1 addresses.
#
# On a Linux or macOS host the Windows edition's checks still run with dotnet, except what needs Windows itself: the
# net10.0-windows checks projects (charts, vectors and connections from PostgreSQL) and the published app's startup
# check. CHECKS_CCACHE_DIR, when set, is a host directory the Linux build uses as its ccache.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work="$here/.out"
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }
windows_host=0
command -v cygpath >/dev/null 2>&1 && windows_host=1

all_engines=(postgres sqlite mongo redis mysql arango cql)
all_editions=(windows linux mac)
engines=()
editions=()
startup=1 keep=0 reuse=0 rebuild=0 verbose=0
usage() { awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; }
while [[ $# -gt 0 ]]; do
    case "$1" in
        --engine|--engines) IFS=, read -ra list <<< "${2:?}"; engines+=("${list[@]}"); shift 2 ;;
        --edition|--editions) IFS=, read -ra list <<< "${2:?}"; editions+=("${list[@]}"); shift 2 ;;
        --no-startup) startup=0; shift ;;
        --keep) keep=1; shift ;;
        --reuse) reuse=1; shift ;;
        --rebuild-images) rebuild=1; shift ;;
        --verbose|-v) verbose=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done
[[ ${#engines[@]} -eq 0 ]] && engines=("${all_engines[@]}")
[[ ${#editions[@]} -eq 0 ]] && editions=("${all_editions[@]}")
for engine in "${engines[@]}"; do
    [[ " ${all_engines[*]} " == *" $engine "* ]] || { echo "Unknown engine: $engine" >&2; exit 2; }
done
for edition in "${editions[@]}"; do
    [[ " ${all_editions[*]} " == *" $edition "* ]] || { echo "Unknown edition: $edition" >&2; exit 2; }
done
has_engine() { [[ " ${engines[*]} " == *" $1 "* ]]; }
has_edition() { [[ " ${editions[*]} " == *" $1 "* ]]; }

# Fixture variables from the caller's shell would change what the checks do.
for name in $(compgen -e | grep -E '^(DBCOWBOY_|STARTUP_SQLITE)' || true); do unset "$name"; done

mkdir -p "$work/logs" "$work/seeded"
rm -f "$work/logs/"*
src=$(native "$root")
workm=$(native "$work")
winroot=$src
compose=(docker compose -f "$(native "$here/compose.yml")")
dc() { "${compose[@]}" "$@"; }
run_started=$SECONDS
run_id="$$-$RANDOM"
stop_work() { # background jobs and the build or check containers they started
    kill $(jobs -p) 2>/dev/null
    docker ps -q --filter "label=dbcowboy-checks-run=$run_id" | xargs -r docker rm -f >/dev/null 2>&1
}
trap 'echo "Interrupted."; stop_work; exit 130' INT TERM

# ---------------------------------------------------------------------------------------------------------------
# Steps and the summary

results=()
failed=0
step() {
    local name=$1
    shift
    local log="$work/logs/$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_').log"
    local started=$SECONDS status
    printf '==> %s\n' "$name"
    # A subshell, so a step's variables and shell options stay its own.
    if [[ $verbose == 1 ]]; then
        ( "$@" ) 2>&1 | tee "$log"
        status=${PIPESTATUS[0]}
    else
        ( "$@" ) > "$log" 2>&1
        status=$?
    fi
    local took=$((SECONDS - started))
    if [[ $status == 0 ]]; then
        results+=("PASS|$took|$name")
        printf '    passed in %ss\n' "$took"
    else
        results+=("FAIL|$took|$name")
        failed=$((failed + 1))
        printf '    FAILED in %ss (exit %s); last lines of %s:\n' "$took" "$status" "$log"
        tail -n 25 "$log" | sed 's/^/    | /'
    fi
    return 0
}
envrun() { # NAME=value... command: the command with those variables (steps already run in a subshell)
    while [[ $# -gt 0 && "$1" == *=* ]]; do export "${1?}"; shift; done
    "$@"
}
# Background work whose result becomes a step when it is awaited.
declare -A jobs=() job_start=()
background() {
    local name=$1
    shift
    local log="$work/logs/$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_').log"
    printf '==> %s (in the background)\n' "$name"
    ( started=$(date +%s); "$@"; status=$?; echo $(( $(date +%s) - started )) > "$log.took"; exit $status ) > "$log" 2>&1 &
    jobs[$name]=$!
    job_start[$name]=$SECONDS
}
await() {
    local name=$1 status
    [[ -n "${jobs[$name]:-}" ]] || return 0
    wait "${jobs[$name]}"
    status=$?
    unset "jobs[$name]"
    local log="$work/logs/$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_').log"
    local took; took=$(cat "$log.took" 2>/dev/null || echo $((SECONDS - job_start[$name])))
    if [[ $status == 0 ]]; then
        results+=("PASS|$took|$name")
        printf '==> %s\n    passed in %ss\n' "$name" "$took"
    else
        results+=("FAIL|$took|$name")
        failed=$((failed + 1))
        printf '==> %s\n    FAILED in %ss (exit %s); last lines of %s:\n' "$name" "$took" "$status" "$log"
        tail -n 25 "$log" | sed 's/^/    | /'
    fi
    return $status
}
summary() {
    local total=$((SECONDS - run_started)) pass=0
    printf '\n%-6s %6s  %s\n' Result Time Step
    for entry in "${results[@]}"; do
        IFS='|' read -r status took name <<< "$entry"
        [[ $status == PASS ]] && pass=$((pass + 1))
        printf '%-6s %5ss  %s\n' "$status" "$took" "$name"
    done
    printf '\n%s passed, %s failed, %ss in all. Logs: %s\n' "$pass" "$failed" "$total" "$work/logs"
}

# ---------------------------------------------------------------------------------------------------------------
# Images, builds and harnesses (started early; they run while the servers start)

image() { # name dockerfile
    if [[ $rebuild == 1 ]] || ! docker image inspect "$1" >/dev/null 2>&1; then
        step "Build image $1" docker build -t "$1" -f "$(native "$here/$2")" "$(native "$here")"
    fi
}
need_linux_build=0
has_edition linux && need_linux_build=1
has_edition mac && has_engine cql && need_linux_build=1
[[ $need_linux_build == 1 ]] && image dbcowboy-checks-linux linux.Dockerfile
has_edition mac && image dbcowboy-checks-swift swift.Dockerfile

linux() { # mode [args]: runs dev/checks/linux.sh in the Linux image with the exported fixture variables
    local flags=()
    for name in $(compgen -e | grep -E '^(DBCOWBOY_|STARTUP_SQLITE)' || true); do flags+=(-e "$name"); done
    [[ -n "${CHECKS_CCACHE_DIR:-}" ]] && flags+=(-v "$(native "$CHECKS_CCACHE_DIR"):/ccache" -e CCACHE_DIR=/ccache)
    docker run --rm --label "dbcowboy-checks-run=$run_id" --network host --shm-size 256m -v "$src:/src:ro" -v dbcowboy-checks-linux-build:/build \
        -v "$workm:/work" "${flags[@]}" dbcowboy-checks-linux bash /src/dev/checks/linux.sh "$@"
}
mac() { # mode [args]: runs dev/checks/mac.sh in the Swift image
    local flags=()
    for name in $(compgen -e | grep -E '^DBCOWBOY_' || true); do flags+=(-e "$name"); done
    docker run --rm --label "dbcowboy-checks-run=$run_id" --network host -v "$src:/src:ro" -v dbcowboy-checks-swift-out:/out \
        -v dbcowboy-checks-linux-build:/linux-build:ro "${flags[@]}" dbcowboy-checks-swift bash /src/dev/checks/mac.sh "$@"
}
win() { # project [args]: a Windows checks project, already built
    dotnet run --no-build --project "$winroot/windows/tests/$1" -c Release -- "${@:2}"
}

if [[ $need_linux_build == 1 ]]; then
    if has_edition linux; then background "Linux: build" linux build
    else background "Linux: build the Cassandra driver" linux cql-driver; fi
fi
mac_harnesses=()
if has_edition mac; then
    for engine in "${engines[@]}"; do [[ $engine != cql ]] && mac_harnesses+=("$engine"); done
    [[ ${#mac_harnesses[@]} -gt 0 ]] && background "macOS: compile harnesses (${mac_harnesses[*]})" mac build "${mac_harnesses[@]}"
fi
windows_projects=()
if has_edition windows; then
    for engine in "${engines[@]}"; do
        case $engine in
            postgres)
                windows_projects+=(DbCowboy.Checks)
                [[ $windows_host == 1 ]] && windows_projects+=(DbCowboy.ChartChecks DbCowboy.VectorChecks DbCowboy.ConnectionChecks) ;;
            sqlite) [[ $windows_host == 1 ]] && windows_projects+=(DbCowboy.SqliteChecks) ;;
            mongo) windows_projects+=(DbCowboy.MongoChecks) ;;
            redis) windows_projects+=(DbCowboy.RedisChecks) ;;
            mysql) windows_projects+=(DbCowboy.MySqlChecks) ;;
            arango) windows_projects+=(DbCowboy.ArangoChecks) ;;
            cql) windows_projects+=(DbCowboy.CqlChecks) ;;
        esac
    done
    if [[ $startup == 1 && $windows_host == 1 ]] && ! has_engine sqlite; then windows_projects+=(DbCowboy.SqliteChecks); fi
    build_windows() {
        local pids=() status=0
        for project in "${windows_projects[@]}"; do
            dotnet build "$winroot/windows/tests/$project" -c Release -p:RestoreLockedMode=true -nologo -v q \
                > "$work/logs/windows-build-$project.txt" 2>&1 &
            pids+=($!)
        done
        for index in "${!pids[@]}"; do
            if ! wait "${pids[$index]}"; then
                status=1
                echo "${windows_projects[$index]} did not build:"
                tail -n 30 "$work/logs/windows-build-${windows_projects[$index]}.txt"
            fi
        done
        return $status
    }
    background "Windows: build checks projects" build_windows
    if [[ $startup == 1 && $windows_host == 1 ]]; then
        # The app the way the release ships it (self-contained win-x64), for the DB-backed startup check.
        background "Windows: publish the app" dotnet publish "$winroot/windows/src/DbCowboy/DbCowboy.csproj" -c Release \
            -r win-x64 --self-contained true -p:Platform=x64 -p:NuGetAudit=false -nologo -v q -o "$(native "$work/windows-app")"
    fi
fi

# ---------------------------------------------------------------------------------------------------------------
# Servers: fresh containers for each engine (or reused ones that were seeded), then the fixtures CI loads

services_for() {
    case $1 in
        postgres) echo postgres ;;
        mongo) echo mongo atlas ;;
        redis) echo redis redis-cluster ;;
        mysql) echo mysql mariadb mariadb114 ;;
        arango) echo arango arango-vector ;;
        cql) echo cassandra scylla ;;
    esac
}
container_ids() { local ids=""; for service in "$@"; do ids+="$(dc ps -q "$service" 2>/dev/null)"; done; printf '%s' "$ids"; }

seed_engines=()
fresh=()
for engine in "${engines[@]}"; do
    services=$(services_for "$engine")
    [[ -z "$services" ]] && continue
    # shellcheck disable=SC2086
    if [[ $reuse == 1 && -s "$work/seeded/$engine" && "$(cat "$work/seeded/$engine")" == "$(container_ids $services)" ]]; then
        echo "Reusing the seeded $engine servers"
        continue
    fi
    rm -f "$work/seeded/$engine"
    fresh+=($services)
    seed_engines+=("$engine")
done
start_servers() {
    dc rm --stop --force --volumes "${fresh[@]}"
    local attempt
    for attempt in 1 2 3; do
        # Starting a dozen servers at once now and then makes one stop during its first-run setup; a second
        # "up" restarts it (its data is in tmpfs, so it starts from scratch again).
        dc up --detach --wait --wait-timeout 420 "${fresh[@]}" && return 0
        echo "Attempt $attempt: not every server became healthy."
        dc ps --all "${fresh[@]}"
        for service in "${fresh[@]}"; do
            [[ "$(dc ps --status running -q "$service")" ]] || dc logs --tail 20 "$service"
        done
    done
    return 1
}
servers_ready=1
if [[ ${#fresh[@]} -gt 0 ]]; then
    step "Start servers (${fresh[*]})" start_servers
    [[ "${results[-1]}" == PASS* ]] || servers_ready=0
fi
if [[ $servers_ready == 0 ]]; then
    echo "The servers did not start; see $work/logs. Nothing was checked."
    stop_work
    dc down --volumes --remove-orphans >/dev/null 2>&1
    summary
    exit 1
fi

pg() { dc exec -T postgres "$@"; }
seed_postgres() {
    set -e
    for fixture in shipments.sql vector-lab.sql extension-insights.sql; do
        pg psql -U postgres -v ON_ERROR_STOP=1 -q -f "/fixtures/$fixture"
    done
    pg psql -U postgres -v ON_ERROR_STOP=1 -q -c 'CREATE DATABASE dbcowboy_windows_fixture'
    # The word-embeddings fixture the Windows vector and connection checks read (they only read it).
    pg psql -U postgres -v ON_ERROR_STOP=1 -q -c 'CREATE DATABASE dbcowboy_vectors'
    pg psql -U postgres -v ON_ERROR_STOP=1 -q -d dbcowboy_vectors < "$root/windows/tests/DbCowboy.VectorChecks/fixture.sql" >/dev/null
    # TLS with a certificate for dbcowboy-postgres.test, as CI's Linux job sets up for the SSH checks.
    pg sh -ec '
        openssl req -new -x509 -days 1 -nodes -newkey rsa:2048 -subj /CN=dbcowboy-postgres.test \
            -addext subjectAltName=DNS:dbcowboy-postgres.test -keyout "$PGDATA/server.key" -out "$PGDATA/server.crt" >/dev/null 2>&1
        chown postgres:postgres "$PGDATA/server.key" "$PGDATA/server.crt"
        chmod 600 "$PGDATA/server.key"
        cat "$PGDATA/server.crt"
    ' > "$work/ca.crt"
    # A passwordless superuser "cowboy", as the Mac CI job's initdb -U cowboy -A trust and the Windows packaged check
    # had: the Windows startup check insists on postgresql://cowboy@127.0.0.1:<port>/postgres?sslmode=disable.
    pg psql -U postgres -v ON_ERROR_STOP=1 -q -c 'CREATE ROLE cowboy SUPERUSER LOGIN'
    pg sh -ec 'sed -i "1i host all cowboy all trust" "$PGDATA/pg_hba.conf"'
    pg psql -U postgres -v ON_ERROR_STOP=1 -q -c 'ALTER SYSTEM SET ssl = on' -c 'SELECT pg_reload_conf()'
}
seed_mongo() {
    set -e
    local root_login=(-u cowboy_root -p cowboy-root-fixture --authenticationDatabase admin)
    dc exec -T mongo mongosh --quiet "${root_login[@]}" /fixtures/mongo.js
    # mongot can still be starting when mongod reports healthy ("Error connecting to Search Index Management
    # service"); the search fixture drops and recreates its collection, so it can simply run again.
    local attempt
    for attempt in {1..20}; do
        dc exec -T atlas mongosh --quiet /fixtures/mongo-search.js && break
        [[ $attempt == 20 ]] && return 1
        echo "The search fixture failed (attempt $attempt); waiting for mongot."
        sleep 5
    done
    dc exec -T mongo mongosh --quiet "${root_login[@]}" /fixtures/mongo-extras.js
    dc exec -T atlas mongosh --quiet /fixtures/mongo-extras.js
    # Reviewed document edits: cowboy_edits and its writer on both servers.
    dc exec -T mongo mongosh --quiet "${root_login[@]}" /fixtures/mongo-edits.js
    dc exec -T atlas mongosh --quiet /fixtures/mongo-edits.js
}
seed_redis() {
    set -e
    # redis.sh is not idempotent: it only ever meets a fresh server.
    dc exec -T redis redis-cli CONFIG SET requirepass cowboy-redis-fixture-root
    dc exec -T redis sh /fixtures/redis.sh
    dc exec -T -e DBCOWBOY_FIXTURE_REDIS_CLUSTER_PORT=46701 redis-cluster sh /fixtures/redis-cluster.sh
}
seed_mysql() {
    set -e
    my() { dc exec -T -e MYSQL_PWD=cowboy-root-fixture mysql mysql -uroot -e "source /fixtures/$1"; }
    maria() { dc exec -T -e MYSQL_PWD=cowboy-root-fixture "$1" mariadb -uroot -e "source /fixtures/$2"; }
    for fixture in mysql.sql mysql-digests.sql mysql-search.sql mysql-extras.sql mysql-edits.sql; do my "$fixture"; done
    for fixture in mysql.sql mariadb-history.sql mysql-search.sql mariadb-vectors.sql mysql-extras.sql mariadb-extras.sql \
            mysql-edits.sql; do
        maria mariadb "$fixture"
    done
    # MariaDB 11.4 as on the Mac: no vectors fixture.
    for fixture in mysql.sql mysql-search.sql mysql-extras.sql mariadb-history.sql mariadb-extras.sql mysql-edits.sql; do
        maria mariadb114 "$fixture"
    done
}
seed_arango() {
    set -e
    for service in arango arango-vector; do
        for fixture in arango.js arango-search.js arango-extras.js arango-edits.js; do
            dc exec -T "$service" arangosh --server.endpoint tcp://127.0.0.1:8529 --server.username root \
                --server.password cowboy-root-fixture --quiet --javascript.execute "/fixtures/$fixture"
        done
    done
}
cq() { local service=$1; shift; dc exec -T "$service" cqlsh 127.0.0.1 -u cassandra -p cassandra "$@"; }
seed_cql_server() { # what .github/fixtures/check-cql.sh loads, up to (not including) the ScyllaDB version grant
    set -e
    local service=$1
    cq "$service" -f /fixtures/cql.cql
    # Reviewed row edits: the cowboy_edits keyspace and the cowboy_writer role (after cql.cql, which makes the reader).
    cq "$service" -f /fixtures/cql-edits.cql
    if [[ $service == cassandra ]]; then
        cq cassandra -e 'GRANT SELECT ON TABLE system_views.clients TO cowboy_reader'
        cq cassandra -f /fixtures/cql-search.cql
    fi
    cq "$service" -f /fixtures/cql-extras.cql
    if [[ $service == cassandra ]]; then
        cq cassandra -f /fixtures/cql-extras-udf.cql
        for table in thread_pools caches sstable_tasks; do
            cq cassandra -e "GRANT SELECT ON TABLE system_views.$table TO cowboy_reader"
        done
    else
        for table in clients runtime_info large_partitions large_rows large_cells tablets; do
            cq scylla -e "GRANT SELECT ON TABLE system.$table TO cowboy_reader"
        done
        dc exec -T scylla curl -fsS -X POST http://localhost:10000/storage_service/keyspace_flush/cowboy_extras
        local recorded=false
        for _ in {1..20}; do
            if cq scylla -e "SELECT partition_key FROM system.large_partitions WHERE keyspace_name = 'cowboy_extras' AND table_name = 'readings'" |
                grep -q probe-1; then recorded=true; break; fi
            sleep 1
        done
        [[ $recorded == true ]] || { echo 'ScyllaDB did not record the large fixture partition.' >&2; return 1; }
    fi
    cq "$service" -e 'GRANT SELECT ON KEYSPACE system_traces TO cowboy_reader'
}
seed_cql() {
    seed_cql_server cassandra > "$work/logs/seed-cassandra.txt" 2>&1 &
    local cassandra=$!
    seed_cql_server scylla > "$work/logs/seed-scylla.txt" 2>&1 &
    local scylla=$! status=0
    wait $cassandra || { status=1; cat "$work/logs/seed-cassandra.txt"; }
    wait $scylla || { status=1; cat "$work/logs/seed-scylla.txt"; }
    return $status
}
for engine in "${seed_engines[@]}"; do
    background "Seed $engine" "seed_$engine"
done
for engine in "${seed_engines[@]}"; do
    # shellcheck disable=SC2046
    await "Seed $engine" && container_ids $(services_for "$engine") > "$work/seeded/$engine"
done

for name in "Linux: build" "Linux: build the Cassandra driver" "Windows: build checks projects" \
        "macOS: compile harnesses (${mac_harnesses[*]})"; do
    await "$name"
done
if has_edition mac && has_engine cql; then
    step "macOS: compile harness (cql)" mac build cql
fi

# ---------------------------------------------------------------------------------------------------------------
# Fixture addresses

pg_url='postgresql://postgres:cowboy-fixture@127.0.0.1:46432/postgres?sslmode=disable'
pg_trust_url='postgresql://cowboy@127.0.0.1:46432/postgres?sslmode=disable'
mongo_uri='mongodb://cowboy_reader:cowboy-mongo-fixture@127.0.0.1:46017/cowboy_mongo_fixture'
atlas_uri='mongodb://cowboy_reader:cowboy-mongo-fixture@127.0.0.1:46018/cowboy_search?directConnection=true'
redis_uri='redis://cowboy_reader:cowboy-redis-fixture@127.0.0.1:46379/3'
cluster_uri='redis://cowboy_reader:cowboy-redis-fixture@127.0.0.1:46701'
mysql_uri='mysql://cowboy_reader:cowboy-mysql-fixture@127.0.0.1:46306/cowboy_fixture'
mysql_digest_uri='mysql://cowboy_digest_reader:cowboy-mysql-fixture@127.0.0.1:46306/cowboy_fixture'
maria_uri() { echo "mariadb://cowboy_reader:cowboy-mysql-fixture@127.0.0.1:$1/cowboy_fixture"; }
maria_limited_uri() { echo "mariadb://cowboy_history_limited:cowboy-mysql-fixture@127.0.0.1:$1/cowboy_history_visibility"; }
arango_uri() { echo "http://cowboy_reader:cowboy-arango-fixture@127.0.0.1:$1/cowboy_arango_fixture"; }
cql_uri() { echo "$1://cowboy_reader:cowboy-cql-fixture@127.0.0.1:$2/cowboy_cql_fixture"; }

# ---------------------------------------------------------------------------------------------------------------
# The checks. Each runs in a subshell so its variables stay its own.

checks_postgres() {
    has_edition windows && step "Windows: PostgreSQL (DbCowboy.Checks)" envrun \
        DBCOWBOY_CHECK_CONNECTION="Host=127.0.0.1;Port=46432;Database=dbcowboy_windows_fixture;Username=postgres;Password=cowboy-fixture;SSL Mode=Disable" \
        win DbCowboy.Checks
    if has_edition windows && [[ $windows_host == 1 ]]; then
        local vectors="Host=127.0.0.1;Port=46432;Database=dbcowboy_vectors;Username=postgres;Password=cowboy-fixture;SSL Mode=Disable"
        step "Windows: charts from PostgreSQL (DbCowboy.ChartChecks)" envrun DBCOWBOY_CHECK_CONNECTION="$vectors" win DbCowboy.ChartChecks
        step "Windows: vectors (DbCowboy.VectorChecks)" envrun DBCOWBOY_CHECK_CONNECTION="$vectors" win DbCowboy.VectorChecks
        step "Windows: connections (DbCowboy.ConnectionChecks)" envrun DBCOWBOY_CHECK_CONNECTION="$vectors" win DbCowboy.ConnectionChecks
    fi
    has_edition linux && step "Linux: PostgreSQL --check (SSH, TLS, keyring)" \
        envrun DBCOWBOY_TEST_URL="$pg_url" DBCOWBOY_TEST_PROFILE_PASSWORD=cowboy-fixture DBCOWBOY_TEST_VECTOR=1 \
            DBCOWBOY_TEST_INSIGHTS=1 DBCOWBOY_TEST_SSH_PORT=46022 linux postgres
    # As the Mac CI job: the passwordless superuser, no SSH fixture.
    has_edition mac && step "macOS: PostgreSQL harness" \
        envrun DBCOWBOY_TEST_URL="$pg_trust_url" DBCOWBOY_TEST_VECTOR=1 DBCOWBOY_TEST_INSIGHTS=1 mac run postgres
}
checks_sqlite() {
    # DBCOWBOY_TEST_EDITS=1: every edition also checks reviewed row edits on SQLite files it builds itself.
    local edits=(envrun DBCOWBOY_TEST_EDITS=1)
    # The Windows SQLite workspace identifies files through kernel32, so its checks need Windows.
    has_edition windows && [[ $windows_host == 1 ]] && step "Windows: SQLite (DbCowboy.SqliteChecks)" "${edits[@]}" win DbCowboy.SqliteChecks
    has_edition linux && step "Linux: --check-sqlite" "${edits[@]}" linux sqlite
    has_edition mac && step "macOS: SQLite harness" "${edits[@]}" mac run sqlite
}
checks_mongo() {
    # DBCOWBOY_TEST_EDITS=1: reviewed document edits on cowboy_edits (mongo-edits.js), on the standalone server (one by
    # one, the reader refused) and on Atlas local (one transaction); the writer's address is derived from the reader's.
    has_edition windows && step "Windows: MongoDB (DbCowboy.MongoChecks)" \
        envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_MONGO_TEST_URI="$mongo_uri" DBCOWBOY_MONGO_SEARCH_URI="$atlas_uri" win DbCowboy.MongoChecks
    has_edition linux && step "Linux: --check-mongo" \
        envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_MONGO_URI="$mongo_uri" DBCOWBOY_MONGO_SEARCH_URI="$atlas_uri" linux check --check-mongo
    has_edition mac && step "macOS: MongoDB harness (with Atlas local change streams)" \
        envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_MONGO_URI="$mongo_uri" DBCOWBOY_MONGO_SEARCH_URI="$atlas_uri" mac run mongo
}
checks_redis() {
    # DBCOWBOY_TEST_EDITS=1: reviewed edits on the edits:* keys (redis.sh); the checks derive the writer's address from
    # the reader's (user cowboy_writer, password cowboy-redis-writer) on database 3 and on the cluster node.
    local both=(envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_REDIS_URI="$redis_uri" DBCOWBOY_TEST_REDIS_CLUSTER_URI="$cluster_uri")
    has_edition windows && step "Windows: Redis and Redis Cluster (DbCowboy.RedisChecks)" "${both[@]}" win DbCowboy.RedisChecks
    has_edition linux && step "Linux: --check-redis" "${both[@]}" linux check --check-redis
    has_edition mac && step "macOS: Redis and Redis Cluster harness" "${both[@]}" mac run redis
}
checks_mysql() {
    # DBCOWBOY_TEST_EDITS=1: reviewed row edits on cowboy_edits (mysql-edits.sql); the checks derive the writer's
    # address from the reader's (user cowboy_writer, password cowboy-mysql-writer, database cowboy_edits).
    local mysql=(envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_MYSQL_EXTRAS=1 DBCOWBOY_TEST_MYSQL_URI="$mysql_uri"
        DBCOWBOY_TEST_MYSQL_DIGEST_URI="$mysql_digest_uri")
    maria() { echo envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_MYSQL_EXTRAS=1 DBCOWBOY_TEST_MYSQL_URI="$(maria_uri "$1")" \
        DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED=1 DBCOWBOY_TEST_MARIADB_HISTORY=1 \
        DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI="$(maria_limited_uri "$1")"; }
    local maria118 maria114
    read -ra maria118 <<< "$(maria 46307)"
    read -ra maria114 <<< "$(maria 46308)"
    if has_edition windows; then
        step "Windows: MySQL 8.4 (DbCowboy.MySqlChecks)" "${mysql[@]}" win DbCowboy.MySqlChecks
        step "Windows: MariaDB 11.8 (DbCowboy.MySqlChecks)" "${maria118[@]}" win DbCowboy.MySqlChecks
        step "Windows: MariaDB 11.4 (DbCowboy.MySqlChecks)" "${maria114[@]}" win DbCowboy.MySqlChecks
    fi
    if has_edition linux; then
        step "Linux: --check-mysql on MySQL 8.4" "${mysql[@]}" linux check --check-mysql
        step "Linux: --check-mysql on MariaDB 11.8" "${maria118[@]}" linux check --check-mysql
        step "Linux: --check-mysql on MariaDB 11.4" "${maria114[@]}" linux check --check-mysql
    fi
    if has_edition mac; then
        step "macOS: MySQL 8.4 harness" "${mysql[@]}" mac run mysql
        step "macOS: MariaDB 11.8 harness" "${maria118[@]}" mac run mysql
        step "macOS: MariaDB 11.4 harness (no vectors, as the Mac CI had)" "${maria114[@]}" mac run mysql
    fi
}
checks_arango() {
    local port label
    for port in 46529 46530; do
        label="ArangoDB"; [[ $port == 46530 ]] && label="ArangoDB with --vector-index"
        # DBCOWBOY_TEST_EDITS=1: reviewed document edits on cowboy_edits (arango-edits.js) as cowboy_writer, derived
        # from the reader's address.
        has_edition windows && step "Windows: $label (DbCowboy.ArangoChecks)" \
            envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_ARANGO_URI="$(arango_uri $port)" win DbCowboy.ArangoChecks
        has_edition linux && step "Linux: --check-arango on $label" \
            envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_ARANGO_URI="$(arango_uri $port)" linux check --check-arango
        has_edition mac && step "macOS: $label harness" \
            envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_ARANGO_URI="$(arango_uri $port)" mac run arango
    done
}
cql_pass() { # label uri [extra env...]
    local label=$1 uri=$2
    shift 2
    # DBCOWBOY_TEST_EDITS=1: reviewed row edits on cowboy_edits (cql-edits.cql); the checks derive the writer's
    # address from the reader's (role cowboy_writer, password cowboy-cql-writer, keyspace cowboy_edits).
    local with=(envrun DBCOWBOY_TEST_EDITS=1 DBCOWBOY_TEST_CQL_URI="$uri" "$@")
    has_edition windows && step "Windows: $label (DbCowboy.CqlChecks)" "${with[@]}" win DbCowboy.CqlChecks
    if has_edition linux; then
        step "Linux: --check-cql on $label" "${with[@]}" linux check --check-cql
        [[ $startup == 1 ]] && step "Linux: --startup-check with $label" "${with[@]}" DBCOWBOY_STARTUP_CQL_URI="$uri" \
            linux startup
    fi
    has_edition mac && step "macOS: $label harness" "${with[@]}" mac run cql
}
grant_scylla_version() {
    cq scylla -e 'GRANT SELECT ON TABLE system.versions TO cowboy_reader'
    for _ in {1..20}; do
        if dc exec -T scylla cqlsh 127.0.0.1 -u cowboy_reader -p cowboy-cql-fixture \
            -e "SELECT version FROM system.versions WHERE key = 'local'" 2>/dev/null | grep -Eq '^[[:space:]]*6\.2\.'; then
            return 0
        fi
        sleep 1
    done
    echo 'ScyllaDB did not make the version grant visible to the fixture role.' >&2
    return 1
}
checks_cql() {
    cql_pass "Cassandra 5.0" "$(cql_uri cassandra 46042)"
    cql_pass "ScyllaDB 6.2" "$(cql_uri scylla 46043)"
    # As check-cql.sh: grant system.versions, then check ScyllaDB again reading its native version.
    step "ScyllaDB: grant the native version" grant_scylla_version
    cql_pass "ScyllaDB 6.2 with its native version" "$(cql_uri scylla 46043)" DBCOWBOY_TEST_SCYLLA_VERSION=1
}

for engine in "${engines[@]}"; do
    "checks_$engine"
done

# ---------------------------------------------------------------------------------------------------------------
# Window startup checks against the servers (the CI jobs now run them without databases)

windows_startup() {
    set -e
    local scratch="$work/windows-startup"
    rm -rf "$scratch"
    mkdir -p "$scratch"
    # The SQLite files come from the SQLite checks, as in windows/tests/PackagedDatabaseCheck.ps1.
    dotnet run --no-build --project "$winroot/windows/tests/DbCowboy.SqliteChecks" -c Release -- --startup-fixtures "$(cygpath -w "$scratch")"
    export DBCOWBOY_STARTUP_SQLITE_FILE="$(cygpath -w "$scratch/shipments.db")"
    export DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE="$(cygpath -w "$scratch/faulty.db")"
    has_engine postgres && export DBCOWBOY_STARTUP_POSTGRES_URI="$pg_trust_url"
    has_engine mongo && export DBCOWBOY_STARTUP_MONGO_URI="$mongo_uri"
    has_engine redis && export DBCOWBOY_STARTUP_REDIS_URI="$redis_uri"
    has_engine mysql && export DBCOWBOY_STARTUP_MYSQL_URI="$mysql_digest_uri" DBCOWBOY_STARTUP_MARIADB_URI="$(maria_uri 46307)"
    has_engine arango && export DBCOWBOY_STARTUP_ARANGO_URI="$(arango_uri 46529)"
    # CI never gave the Windows startup check a CQL server, and with one it stops at "CQL page starting at sequence 1"
    # on Cassandra and ScyllaDB alike, so it is opt-in until that is fixed.
    has_engine cql && export DBCOWBOY_STARTUP_CQL_URI="$(cql_uri cassandra 46042)"
    env | grep '^DBCOWBOY_STARTUP_' | sed 's/:[^:@/]*@/:***@/'
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$here/windows-startup.ps1")" \
        -Executable "$(cygpath -w "$work/windows-app/DbCowboy.exe")" -Report "$(cygpath -w "$scratch/startup-report.txt")"
}
linux_startup() {
    has_engine postgres && export DBCOWBOY_TEST_URL="$pg_url" DBCOWBOY_TEST_PROFILE_PASSWORD=cowboy-fixture \
        DBCOWBOY_TEST_VECTOR=1 DBCOWBOY_TEST_INSIGHTS=1
    has_engine sqlite && export STARTUP_SQLITE=1
    has_engine mongo && export DBCOWBOY_STARTUP_MONGO_URI="$mongo_uri"
    has_engine redis && export DBCOWBOY_STARTUP_REDIS_URI="$redis_uri"
    has_engine mysql && export DBCOWBOY_STARTUP_MYSQL_URI="$mysql_digest_uri" DBCOWBOY_STARTUP_MARIADB_URI="$(maria_uri 46307)"
    has_engine arango && export DBCOWBOY_STARTUP_ARANGO_URI="$(arango_uri 46529)"
    linux startup
}
staged_cleanup() {
    local clean
    clean=$(pg psql -U postgres -X -At -v ON_ERROR_STOP=1 -f /fixtures/postgres-staged-cleanup.sql) || return 1
    [[ "$clean" == t ]] || { echo "Expected t, got: $clean"; return 1; }
}

if [[ $startup == 1 ]]; then
    if has_edition windows && [[ $windows_host == 1 ]]; then
        await "Windows: publish the app" && step "Windows: app --startup-check with the servers" windows_startup
    fi
    # CQL's Linux startup checks ran with the CQL checks, one server at a time, as in CI.
    if has_edition linux && [[ " ${engines[*]} " != " cql " ]]; then
        step "Linux: --startup-check with the servers" linux_startup
    fi
fi
has_engine postgres && step "PostgreSQL: no staged rows or tables left behind" staged_cleanup

if [[ $keep == 0 ]]; then
    dc down --volumes --remove-orphans >/dev/null 2>&1
    rm -f "$work/seeded/"*
else
    echo "Servers left running (dev/checks/run.sh --reuse uses them; docker compose -p dbcowboy-checks down -v stops them)."
fi

summary
[[ $failed == 0 ]]
