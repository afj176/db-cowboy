#!/usr/bin/env bash
# Runs inside the Linux check image (dev/checks/linux.Dockerfile) with host networking, the repository at /src, the
# build directory at /build and the runner's scratch directory at /work. run.sh passes the fixture URIs as variables.
# DBCOWBOY_TEST_EDITS=1 (the MySQL, MariaDB and SQLite reviewed row edit checks) arrives with them from run.sh.
#
#   linux.sh build                  configure and build the Linux edition into /build
#   linux.sh cql-driver             build only the Cassandra driver (for the macOS CQL harness)
#   linux.sh check <option>         /build/dbcowboy <option>, e.g. --check-redis
#   linux.sh sqlite                 seed the SQLite files, then --check-sqlite
#   linux.sh postgres               --check with the SSH server, TLS and gnome-keyring fixtures
#   linux.sh startup                --startup-check under Xvfb with the DBCOWBOY_STARTUP_* variables it was given
set -euo pipefail

app=/build/dbcowboy

sqlite_fixtures() {
    local dir
    dir=$(mktemp -d)
    export DBCOWBOY_TEST_SQLITE_FILE="$dir/shipments.db"
    sqlite3 "$DBCOWBOY_TEST_SQLITE_FILE" < /src/.github/fixtures/sqlite.sql
    export DBCOWBOY_TEST_SQLITE_FILE_ALIAS="$dir/alias.csv"
    ln "$DBCOWBOY_TEST_SQLITE_FILE" "$DBCOWBOY_TEST_SQLITE_FILE_ALIAS"
    export DBCOWBOY_TEST_SQLITE_FAULTY_FILE="$dir/faulty.db"
    cp "$DBCOWBOY_TEST_SQLITE_FILE" "$DBCOWBOY_TEST_SQLITE_FAULTY_FILE"
    sqlite3 -cmd '.dbconfig defensive off' "$DBCOWBOY_TEST_SQLITE_FAULTY_FILE" \
        < /src/.github/fixtures/sqlite-integrity-errors.sql >/dev/null
}

gui() {
    export GTK_A11Y=none GSK_RENDERER=cairo G_DEBUG=fatal-criticals
    HOME=$(mktemp -d)
    export HOME
    xvfb-run -a dbus-run-session -- "$@"
}

configure() {
    # With CCACHE_DIR (run.sh mounts CHECKS_CCACHE_DIR there), compile through ccache so CI keeps objects between runs.
    local launcher=()
    [[ -n "${CCACHE_DIR:-}" ]] && launcher=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
    cmake -S /src/linux -B /build -DCMAKE_BUILD_TYPE=Release -DCPACK_PACKAGE_VERSION=0.0.0 "${launcher[@]}" >/dev/null
}

case "${1:?mode}" in
    build)
        configure
        cmake --build /build --parallel
        if [[ -n "${CCACHE_DIR:-}" ]]; then ccache --show-stats; fi ;;
    cql-driver)
        configure
        cmake --build /build --parallel --target cassandra_static ;;
    check)
        "$app" "$2" ;;
    sqlite)
        sqlite_fixtures
        "$app" --check-sqlite ;;
    postgres)
        # The same fixtures as CI's Linux job: an OpenSSH server on 127.0.0.1 with a password and a passphrase key,
        # PostgreSQL TLS with run.sh's certificate, and an unlocked gnome-keyring for saved passwords.
        dir=$(mktemp -d)
        ssh-keygen -q -t ed25519 -N '' -f "$dir/host"
        ssh-keygen -q -t ed25519 -N '' -f "$dir/other"
        ssh-keygen -q -t ed25519 -N cowboy-key-passphrase -f "$dir/client"
        useradd --create-home --user-group --shell /bin/sh cowboy-ssh-check
        printf '%s\n' 'cowboy-ssh-check:cowboy-ssh-password' | chpasswd
        install -d -m 700 -o cowboy-ssh-check -g cowboy-ssh-check /home/cowboy-ssh-check/.ssh
        install -m 600 -o cowboy-ssh-check -g cowboy-ssh-check "$dir/client.pub" /home/cowboy-ssh-check/.ssh/authorized_keys
        mkdir -p /run/sshd
        /usr/sbin/sshd -f /dev/null -h "$dir/host" -p "$DBCOWBOY_TEST_SSH_PORT" -o ListenAddress=127.0.0.1 \
            -o PasswordAuthentication=yes -o KbdInteractiveAuthentication=no -o UsePAM=no -o PidFile="$dir/sshd.pid"
        trap 'kill "$(cat "$dir/sshd.pid")" 2>/dev/null || true' EXIT
        export DBCOWBOY_TEST_SSH_USER=cowboy-ssh-check DBCOWBOY_TEST_SSH_PASSWORD=cowboy-ssh-password
        export DBCOWBOY_TEST_SSH_CERTIFICATE=/work/ca.crt DBCOWBOY_TEST_SSH_KEY_FILE="$dir/client"
        export DBCOWBOY_TEST_SSH_KEY_PASSPHRASE=cowboy-key-passphrase
        export DBCOWBOY_TEST_SSH_WRONG_HOST_KEY="dbcowboy $(cut -d ' ' -f 1,2 "$dir/other.pub")"
        export XDG_DATA_HOME="$dir/data" XDG_RUNTIME_DIR="$dir/runtime"
        mkdir -m 700 -p "$XDG_DATA_HOME" "$XDG_RUNTIME_DIR"
        export DBCOWBOY_TEST_KEYRING=1
        dbus-run-session -- bash -ec '
            printf %s cowboy-keyring-fixture | gnome-keyring-daemon --unlock --components=secrets >/dev/null
            /build/dbcowboy --check
        ' ;;
    startup)
        if [[ "${STARTUP_SQLITE:-}" == 1 ]]; then
            sqlite_fixtures
            export DBCOWBOY_STARTUP_SQLITE_FILE="$DBCOWBOY_TEST_SQLITE_FILE"
            export DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE="$DBCOWBOY_TEST_SQLITE_FAULTY_FILE"
        fi
        gui "$app" --startup-check ;;
    *)
        echo "Unknown mode: $1" >&2
        exit 2 ;;
esac
