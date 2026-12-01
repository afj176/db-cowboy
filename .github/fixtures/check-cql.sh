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
                        -e s/AllowAllAuthorizer/CassandraAuthorizer/ "$CASSANDRA_CONF/cassandra.yaml"
                    exec /usr/local/bin/docker-entrypoint.sh cassandra -f
                '
        else
            docker run --detach --rm --name "$container" --publish 127.0.0.1::9042 \
                --tmpfs /var/lib/scylla scylladb/scylla:6.2 \
                --smp=1 --memory=800M --overprovisioned=1 --developer-mode=1 \
                --rpc-address=0.0.0.0 --broadcast-rpc-address=127.0.0.1 \
                --authenticator=PasswordAuthenticator --authorizer=CassandraAuthorizer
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
        if [[ "$engine" == cassandra ]]; then
            # The Server view lists connected clients from this virtual table (ScyllaDB has system.clients instead).
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra                 -e 'GRANT SELECT ON TABLE system_views.clients TO cowboy_reader'
            # Storage-attached indexes and vectors for the Search view (Cassandra 5.0+; ScyllaDB 6 has neither).
            docker cp "$(dirname "$fixture")/cql-search.cql" "$container:/tmp/cowboy-search.cql"
            docker exec "$container" cqlsh 127.0.0.1 -u cassandra -p cassandra -f /tmp/cowboy-search.cql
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
