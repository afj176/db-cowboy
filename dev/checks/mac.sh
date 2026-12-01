#!/usr/bin/env bash
# Runs inside the Swift image (dev/checks/swift.Dockerfile) with host networking, the repository at /src, the
# harness binaries at /out and the Linux build (for the Cassandra driver) at /linux-build.
# run.sh passes every DBCOWBOY_* variable, including DBCOWBOY_TEST_EDITS=1 for the reviewed row edit checks.
#
#   mac.sh build <engine>...        compile the Foundation harnesses in mac/tests/foundation
#   mac.sh run <engine>             run one against the servers named by the DBCOWBOY_TEST_* variables
set -euo pipefail

case "${1:?mode}" in
    build)
        shift
        for engine in "$@"; do
            # The harnesses compile with a 2 s type-check limit per expression, which a busy host can push an
            # expression over; a second failure is a real one.
            CQL_DRIVER_BUILD=/linux-build bash /src/mac/tests/foundation/build.sh "$engine" /out || {
                echo "The $engine harness did not compile; trying once more in case the host was busy."
                CQL_DRIVER_BUILD=/linux-build bash /src/mac/tests/foundation/build.sh "$engine" /out
            }
        done ;;
    run)
        engine=$2
        if [[ "$engine" == sqlite ]]; then
            dir=$(mktemp -d)
            export DBCOWBOY_TEST_SQLITE_FILE="$dir/shipments.db"
            sqlite3 "$DBCOWBOY_TEST_SQLITE_FILE" < /src/.github/fixtures/sqlite.sql
            export DBCOWBOY_TEST_SQLITE_FILE_ALIAS="$dir/alias.csv"
            ln "$DBCOWBOY_TEST_SQLITE_FILE" "$DBCOWBOY_TEST_SQLITE_FILE_ALIAS"
            export DBCOWBOY_TEST_SQLITE_FAULTY_FILE="$dir/faulty.db"
            cp "$DBCOWBOY_TEST_SQLITE_FILE" "$DBCOWBOY_TEST_SQLITE_FAULTY_FILE"
            sqlite3 -cmd '.dbconfig defensive off' "$DBCOWBOY_TEST_SQLITE_FAULTY_FILE" \
                < /src/.github/fixtures/sqlite-integrity-errors.sql >/dev/null
        fi
        HOME=$(mktemp -d)
        export HOME
        "/out/$engine" ;;
    *)
        echo "Unknown mode: $1" >&2
        exit 2 ;;
esac
