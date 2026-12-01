#!/usr/bin/env bash
set -euo pipefail

fixture="$(cd "$(dirname "$0")" && pwd)/cql.cql"
for engine in cassandra scylla; do
    (
        unset DBCOWBOY_TEST_SCYLLA_VERSION
        container="dbcowboy-$engine-$$-$RANDOM"
        trap 'docker stop "$container" >/dev/null 2>&1 || true' EXIT
        if [[ "$engine" == cassandra ]]; then
            docker run --detach --rm --name "$container" --publish 127.0.0.1::9042 \
                --tmpfs /var/lib/cassandra -e MAX_HEAP_SIZE=512M -e HEAP_NEWSIZE=128M \
                --entrypoint /bin/bash cassandra:5.0 -ec '
                    sed -i -e s/AllowAllAuthenticator/PasswordAuthenticator/ \
                        -e s/AllowAllAuthorizer/CassandraAuthorizer/ \
                        -e "s/^materialized_views_enabled: false/materialized_views_enabled: true/" \
                        -e "s/^user_defined_functions_enabled: false/user_defined_functions_enabled: true/" \
                        "$CASSANDRA_CONF/cassandra.yaml"
                    grep -q "^materialized_views_enabled: true" "$CASSANDRA_CONF/cassandra.yaml"
                    grep -q "^user_defined_functions_enabled: true" "$CASSANDRA_CONF/cassandra.yaml"
                    exec /usr/local/bin/docker-entrypoint.sh cassandra -f
                '
        else
            docker run --detach --rm --name "$container" --publish 127.0.0.1::9042 \
                --tmpfs /var/lib/scylla scylladb/scylla:6.2 \
                --smp=1 --memory=800M --overprovisioned=1 --developer-mode=1 \
                --rpc-address=0.0.0.0 --broadcast-rpc-address=127.0.0.1 \
                --authenticator=PasswordAuthenticator --authorizer=CassandraAuthorizer \
                --compaction-rows-count-warning-threshold=50
        fi
        ready=false
        for attempt in {1..100}; do
            if docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra --connect-timeout=3 \
                -e 'SELECT release_version FROM system.local' >/dev/null 2>&1; then
                ready=true
                break
            fi
            sleep 1
        done
        if [[ "$ready" != true ]]; then
            docker logs --tail 30 "$container" >&2 || true
            exit 1
        fi
        docker cp "$fixture" "$container:/tmp/cowboy-fixture.cql"
        docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-fixture.cql
        # Reviewed row edits: the cowboy_edits keyspace and the cowboy_writer role (checked with DBCOWBOY_TEST_EDITS=1).
        docker cp "$(dirname "$fixture")/cql-edits.cql" "$container:/tmp/cowboy-edits.cql"
        docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-edits.cql
        if [[ "$engine" == cassandra ]]; then
            # The Server view lists connected clients from this virtual table (ScyllaDB has system.clients instead).
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra                 -e 'GRANT SELECT ON TABLE system_views.clients TO cowboy_reader'
            # Storage-attached indexes and vectors for the Search view (Cassandra 5.0+; ScyllaDB 6 has neither).
            docker cp "$(dirname "$fixture")/cql-search.cql" "$container:/tmp/cowboy-search.cql"
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-search.cql
        fi
        # Types, a materialized view, write times and TTLs, table options and a 60-row partition for the cluster,
        # schema and cell views (README, Cassandra cluster, schema and cells); user-defined functions on Cassandra only.
        docker cp "$(dirname "$fixture")/cql-extras.cql" "$container:/tmp/cowboy-extras.cql"
        docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-extras.cql
        if [[ "$engine" == cassandra ]]; then
            docker cp "$(dirname "$fixture")/cql-extras-udf.cql" "$container:/tmp/cowboy-extras-udf.cql"
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-extras-udf.cql
            # Node health reads these virtual tables (Cassandra 4.0+).
            for table in thread_pools caches sstable_tasks; do
                docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra \
                    -e "GRANT SELECT ON TABLE system_views.$table TO cowboy_reader"
            done
        else
            # Node health, hot spots and the cluster card's tablets read these ScyllaDB system tables.
            for table in clients runtime_info large_partitions large_rows large_cells tablets; do
                docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra \
                    -e "GRANT SELECT ON TABLE system.$table TO cowboy_reader"
            done
            # Flushing writes the readings partition to an SSTable, where its 60 rows pass the lowered
            # compaction_rows_count_warning_threshold and land in system.large_partitions.
            docker exec "$container" curl -fsS -X POST http://localhost:10000/storage_service/keyspace_flush/cowboy_extras
            recorded=false
            for attempt in {1..20}; do
                if docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra \
                    -e "SELECT partition_key FROM system.large_partitions WHERE keyspace_name = 'cowboy_extras' AND table_name = 'readings'" |
                    grep -q probe-1; then
                    recorded=true
                    break
                fi
                sleep 1
            done
            if [[ "$recorded" != true ]]; then
                echo 'ScyllaDB did not record the large fixture partition.' >&2
                exit 1
            fi
        fi
        # Tracing reads back what the server recorded; ScyllaDB doesn't open system_traces to every role.
        docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra             -e 'GRANT SELECT ON KEYSPACE system_traces TO cowboy_reader'
        address=$(docker port "$container" 9042/tcp)
        [[ "$address" =~ ^127\.0\.0\.1:[0-9]+$ ]]
        export DBCOWBOY_TEST_CQL_URI="$engine://cowboy_reader:cowboy-cql-fixture@$address/cowboy_cql_fixture"
        echo "Checking $engine as the read-only fixture role"
        "$@"
        if [[ "$engine" == scylla ]]; then
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra \
                -e 'GRANT SELECT ON TABLE system.versions TO cowboy_reader'
            readable=false
            for attempt in {1..20}; do
                if docker exec "$container" cqlsh 127.0.0.1 -u cowboy_reader -p cowboy-cql-fixture \
                    -e "SELECT version FROM system.versions WHERE key = 'local'" 2>/dev/null |
                    grep -Eq '^[[:space:]]*6\.2\.'; then
                    readable=true
                    break
                fi
                sleep 1
            done
            if [[ "$readable" != true ]]; then
                echo 'ScyllaDB did not make the version grant visible to the fixture role.' >&2
                exit 1
            fi
            echo 'Checking ScyllaDB with permission to read its native version'
            DBCOWBOY_TEST_SCYLLA_VERSION=1 "$@"
        fi
    )
done
