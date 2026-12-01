#!/usr/bin/env bash
set -euo pipefail

app="$1"
root=$(cd "$(dirname "$0")/../.." && pwd)
fixtures=$(mktemp -d /tmp/dbcowboy-mysql.XXXXXX)
server_pid=""
stop_server() {
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" || true
    server_pid=""
  fi
}
cleanup() {
  stop_server
  rm -rf -- "$fixtures"
}
trap cleanup EXIT

check_startup() {
  DBCOWBOY_STARTUP_MYSQL_URI="$1" MAC_APP="$app" python3 - <<'PY'
import os
import subprocess

subprocess.run([os.environ["MAC_APP"], "--startup-check"], check=True, timeout=75)
PY
}

mysql=$(brew --prefix mysql@8.4)
mariadb=$(brew --prefix mariadb@11.4)
mkdir "$fixtures/mysql" "$fixtures/mariadb"
"$mysql/bin/mysqld" --no-defaults --initialize-insecure --basedir="$mysql" --datadir="$fixtures/mysql"
"$mariadb/bin/mariadb-install-db" --no-defaults --basedir="$mariadb" --datadir="$fixtures/mariadb" \
  --auth-root-authentication-method=normal --skip-test-db

check_server() {
  local scheme="$1" port="$2" prefix="$3" server="$4" client="$5" admin="$6"
  local socket="$fixtures/$scheme.sock" log="$fixtures/$scheme.log"
  "$prefix/bin/$server" --no-defaults --basedir="$prefix" --datadir="$fixtures/$scheme" \
    --bind-address=127.0.0.1 --port="$port" --socket="$socket" --pid-file="$fixtures/$scheme.pid" \
    --log-error="$log" >"$fixtures/$scheme.stdout" 2>&1 &
  server_pid=$!
  for attempt in {1..45}; do
    if "$prefix/bin/$admin" --no-defaults --protocol=socket --socket="$socket" -uroot ping >/dev/null 2>&1; then break; fi
    if ! kill -0 "$server_pid" 2>/dev/null; then cat "$log" "$fixtures/$scheme.stdout"; return 1; fi
    sleep 1
  done
  "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mysql.sql"
  # The FULLTEXT search fixture; Homebrew's MariaDB 11.4 has no vectors, so the check expects the note about 11.7.
  "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mysql-search.sql"
  # The extras fixture (histograms, routines, a trigger, an event, an ignored index, generated and JSON columns).
  "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mysql-extras.sql"
  local reader="$scheme://cowboy_reader:cowboy-mysql-fixture@127.0.0.1:$port/cowboy_fixture"
  if [[ "$scheme" == mysql ]]; then
    "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mysql-digests.sql"
    local digest_reader="mysql://cowboy_digest_reader:cowboy-mysql-fixture@127.0.0.1:$port/cowboy_fixture"
    DBCOWBOY_TEST_MYSQL_URI="$reader" DBCOWBOY_TEST_MYSQL_DIGEST_URI="$digest_reader" DBCOWBOY_TEST_MYSQL_EXTRAS=1 "$app" --check-mysql
    check_startup "$digest_reader"
  else
    "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mariadb-history.sql"
    # A sequence and a system-versioned table with history at fixed moments, for the MariaDB extras.
    "$prefix/bin/$client" --no-defaults --protocol=socket --socket="$socket" -uroot <"$root/.github/fixtures/mariadb-extras.sql"
    DBCOWBOY_TEST_MYSQL_URI="$reader" DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED=1 DBCOWBOY_TEST_MARIADB_HISTORY=1 DBCOWBOY_TEST_MYSQL_EXTRAS=1 \
      DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI="mariadb://cowboy_history_limited:cowboy-mysql-fixture@127.0.0.1:$port/cowboy_history_visibility" \
      "$app" --check-mysql
    check_startup "$reader"
  fi
  stop_server
}

check_server mysql 55497 "$mysql" mysqld mysql mysqladmin
check_server mariadb 55498 "$mariadb" mariadbd mariadb mariadb-admin
